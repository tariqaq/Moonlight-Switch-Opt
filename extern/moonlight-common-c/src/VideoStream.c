#include "Limelight-internal.h"

#define FIRST_FRAME_MAX 1500
#define FIRST_FRAME_TIMEOUT_SEC 10

#define FIRST_FRAME_PORT 47996

// We can't request an IDR frame until the depacketizer knows
// that a packet was lost. This timeout bounds the time that
// the RTP queue will wait for missing/reordered packets.
#define RTP_QUEUE_DELAY 10

// This is the desired number of video packets that can be
// stored in the socket's receive buffer and pre-allocated
// in our zero-malloc packet pool. 2048 (power of 2) is large
// enough for several frames in flight across the SPSC ring,
// FEC queue, and decode unit queue.
#define RTP_RECV_PACKETS_BUFFERED 2048

// Lock-free SPSC ring capacity between VideoRecv (Core 1) and VideoProc (Core 2).
#define VIDEO_PACKET_RING_CAPACITY 1024u

// Maximum number of datagrams drained per non-blocking batch before
// re-checking thread interruption and outer timeout logic.
#define VIDEO_RECV_MAX_BATCH 128

static RTP_VIDEO_QUEUE rtpQueue;

static SOCKET rtpSocket = INVALID_SOCKET;
static SOCKET firstFrameSocket = INVALID_SOCKET;

static PPLT_CRYPTO_CONTEXT decryptionCtx;

static PLT_THREAD udpPingThread;
static PLT_THREAD receiveThread;
static PLT_THREAD processThread;
static PLT_THREAD decoderThread;

static VIDEO_SLAB_POOL videoPacketPool;
static VIDEO_PACKET_RING videoPacketRing;
static PLT_MUTEX videoProcWakeMutex;
static PLT_COND videoProcWakeCond;
static bool videoProcWakeInitialized;

static atomic_bool receivedDataFromPeer; // Read by stopVideoStream()
static uint64_t firstDataTimeMs;
static atomic_bool receivedFullFrame;

static size_t getVideoPacketPoolSlotSize(void) {
    size_t decryptedSize = (size_t)StreamConfig.packetSize + MAX_RTP_HEADER_SIZE;
    size_t trailingSize = sizeof(RTPV_QUEUE_ENTRY) > sizeof(ENC_VIDEO_HEADER)
                              ? sizeof(RTPV_QUEUE_ENTRY)
                              : sizeof(ENC_VIDEO_HEADER);
    return decryptedSize + trailingSize;
}

void* allocateVideoPacketBuffer(size_t size) {
    return videoSlabPoolAlloc(&videoPacketPool, size);
}

void freeVideoPacketBuffer(void* buffer) {
    videoSlabPoolFree(&videoPacketPool, buffer);
}

static void wakeVideoProcIfWaiting(void) {
    if (videoPacketRingShouldWakeConsumer(&videoPacketRing)) {
        PltLockMutex(&videoProcWakeMutex);
        PltSignalConditionVariable(&videoProcWakeCond);
        PltUnlockMutex(&videoProcWakeMutex);
    }
}

static void signalVideoProcShutdown(void) {
    if (!videoProcWakeInitialized) {
        videoPacketRingSignalShutdown(&videoPacketRing);
        return;
    }

    PltLockMutex(&videoProcWakeMutex);
    videoPacketRingSignalShutdown(&videoPacketRing);
    PltBroadcastConditionVariable(&videoProcWakeCond);
    PltUnlockMutex(&videoProcWakeMutex);
}

static void drainVideoPacketRing(void) {
    VIDEO_PACKET_RING_ITEM item;
    while (videoPacketRingPop(&videoPacketRing, &item)) {
        freeVideoPacketBuffer(item.buffer);
    }
}

static bool waitForVideoRingItem(VIDEO_PACKET_RING_ITEM* outItem) {
    // Fast path: lock-free pop without taking any mutex
    if (videoPacketRingPop(&videoPacketRing, outItem)) {
        return true;
    }

    // Slow path: ring is empty; coordinate blocking wait with Dekker fence
    for (;;) {
        if (PltIsThreadInterrupted(&processThread) || videoPacketRingIsShutdown(&videoPacketRing)) {
            return false;
        }

        PltLockMutex(&videoProcWakeMutex);
        videoPacketRingSetConsumerWaiting(&videoPacketRing, true);

        // Re-check ring after publishing consumerWaiting + seq_cst fence
        if (videoPacketRingPop(&videoPacketRing, outItem)) {
            videoPacketRingSetConsumerWaiting(&videoPacketRing, false);
            PltUnlockMutex(&videoProcWakeMutex);
            return true;
        }

        if (PltIsThreadInterrupted(&processThread) || videoPacketRingIsShutdown(&videoPacketRing)) {
            videoPacketRingSetConsumerWaiting(&videoPacketRing, false);
            PltUnlockMutex(&videoProcWakeMutex);
            return false;
        }

        PltWaitForConditionVariable(&videoProcWakeCond, &videoProcWakeMutex);
        videoPacketRingSetConsumerWaiting(&videoPacketRing, false);
        PltUnlockMutex(&videoProcWakeMutex);

        if (videoPacketRingPop(&videoPacketRing, outItem)) {
            return true;
        }
    }
}

// Initialize the video stream
void initializeVideoStream(void) {
    size_t slotSize = getVideoPacketPoolSlotSize();

    if (!videoSlabPoolInit(&videoPacketPool, RTP_RECV_PACKETS_BUFFERED, slotSize)) {
        Limelog("Video Stream: packet pool init failed, falling back to heap allocations\n");
    }

    if (!videoPacketRingInit(&videoPacketRing, VIDEO_PACKET_RING_CAPACITY)) {
        Limelog("Video Stream: packet ring init failed\n");
    }

    videoProcWakeInitialized = false;
    if (PltCreateMutex(&videoProcWakeMutex) == 0) {
        if (PltCreateConditionVariable(&videoProcWakeCond, &videoProcWakeMutex) == 0) {
            videoProcWakeInitialized = true;
        }
        else {
            PltDeleteMutex(&videoProcWakeMutex);
        }
    }

    initializeVideoDepacketizer(StreamConfig.packetSize);
    RtpvInitializeQueue(&rtpQueue);
    decryptionCtx = PltCreateCryptoContext(0);
    atomic_store_explicit(&receivedDataFromPeer, false, memory_order_relaxed);
    firstDataTimeMs = 0;
    atomic_store_explicit(&receivedFullFrame, false, memory_order_relaxed);
}

// Clean up the video stream
void destroyVideoStream(void) {
    drainVideoPacketRing();

    PltDestroyCryptoContext(decryptionCtx);
    decryptionCtx = NULL;

    destroyVideoDepacketizer();
    RtpvCleanupQueue(&rtpQueue);

    LC_ASSERT(videoSlabPoolInUse(&videoPacketPool) == 0);
    videoPacketRingDestroy(&videoPacketRing);
    videoSlabPoolDestroy(&videoPacketPool);

    if (videoProcWakeInitialized) {
        PltDeleteConditionVariable(&videoProcWakeCond);
        PltDeleteMutex(&videoProcWakeMutex);
        videoProcWakeInitialized = false;
    }
}

// UDP Ping proc
static void VideoPingThreadProc(void* context) {
    char legacyPingData[] = { 0x50, 0x49, 0x4E, 0x47 };
    LC_SOCKADDR saddr;

    LC_ASSERT(VideoPortNumber != 0);

    memcpy(&saddr, &RemoteAddr, sizeof(saddr));
    SET_PORT(&saddr, VideoPortNumber);

    // We do not check for errors here. Socket errors will be handled
    // on the read-side in VideoReceiveThreadProc(). This avoids potential
    // issues related to receiving ICMP port unreachable messages due
    // to sending a packet prior to the host PC binding to that port.
    int pingCount = 0;
    while (!PltIsThreadInterrupted(&udpPingThread)) {
        if (VideoPingPayload.payload[0] != 0) {
            pingCount++;
            VideoPingPayload.sequenceNumber = BE32(pingCount);

            sendto(rtpSocket, (char*)&VideoPingPayload, sizeof(VideoPingPayload), 0, (struct sockaddr*)&saddr, AddrLen);
        }
        else {
            sendto(rtpSocket, legacyPingData, sizeof(legacyPingData), 0, (struct sockaddr*)&saddr, AddrLen);
        }

        PltSleepMsInterruptible(&udpPingThread, 500);
    }
}

// Receive thread proc (Core 1): pure UDP socket drain into lock-free SPSC ring
static void VideoReceiveThreadProc(void* context) {
    int err;
    int decryptedSize, receiveSize, minSize;
    size_t poolSlotSize;
    char* buffer;
    bool useSelect;
    int waitingForVideoMs;
    bool encrypted;

    encrypted = !!(EncryptionFeaturesEnabled & SS_ENC_VIDEO);
    decryptedSize = StreamConfig.packetSize + MAX_RTP_HEADER_SIZE;
    minSize = (int)sizeof(RTP_PACKET) + (encrypted ? (int)sizeof(ENC_VIDEO_HEADER) : 0);
    receiveSize = decryptedSize + (encrypted ? (int)sizeof(ENC_VIDEO_HEADER) : 0);
    poolSlotSize = getVideoPacketPoolSlotSize();
    buffer = NULL;

    if (setNonFatalRecvTimeoutMs(rtpSocket, UDP_RECV_POLL_TIMEOUT_MS) < 0) {
        // SO_RCVTIMEO failed, so use poll() to wait
        useSelect = true;
    }
    else {
        // SO_RCVTIMEO timeout set for recv()
        useSelect = false;
    }

    bool hasReceivedData = false;
    bool hasReceivedFullFrame = false;
    uint64_t lastPacketUs = 0;
    int prevBatchCount = 0;

    waitingForVideoMs = 0;
    while (!PltIsThreadInterrupted(&receiveThread)) {
        if (buffer == NULL) {
            buffer = (char*)allocateVideoPacketBuffer(poolSlotSize);
            if (buffer == NULL) {
                Limelog("Video Receive: packet buffer allocation failed\n");
                ListenerCallbacks.connectionTerminated(-1);
                break;
            }
        }

        // Wait for the first available datagram using a single blocking/polled IPC
        err = recvUdpSocket(rtpSocket, buffer, receiveSize, useSelect, NULL, NULL);
        if (err < 0) {
            Limelog("Video Receive: recvUdpSocket() failed: %d\n", (int)LastSocketError());
            ListenerCallbacks.connectionTerminated(LastSocketFail());
            break;
        }
        else if (err == 0) {
            if (!atomic_load_explicit(&receivedDataFromPeer, memory_order_relaxed)) {
                // If we wait many seconds without ever receiving a video packet,
                // assume something is broken and terminate the connection.
                waitingForVideoMs += UDP_RECV_POLL_TIMEOUT_MS;
                if (waitingForVideoMs >= FIRST_FRAME_TIMEOUT_SEC * 1000) {
                    Limelog("Terminating connection due to lack of video traffic\n");
                    ListenerCallbacks.connectionTerminated(ML_ERROR_NO_VIDEO_TRAFFIC);
                    break;
                }
            }

            // Receive timed out; try again
            prevBatchCount = 0;
            continue;
        }

        // Adaptive MSG_DONTWAIT burst drain: only probe non-blocking when packets
        // are arriving back-to-back (<= 250 us apart or previous burst drained > 1).
        // Avoids guaranteed-EAGAIN bsd:u IPCs on Core 3 for Wi-Fi-paced traffic.
        uint64_t nowUs = PltGetMicroseconds();
        bool drainBurst = (lastPacketUs != 0 && (nowUs - lastPacketUs) <= 250) || prevBatchCount > 1;

        bool fatalError = false;
        int batchCount = 0;
        int pushedInBatch = 0;
        for (;;) {
            if (!hasReceivedData) {
                hasReceivedData = true;
                atomic_store_explicit(&receivedDataFromPeer, true, memory_order_relaxed);
                Limelog("Received first video packet after %d ms\n", waitingForVideoMs);

                firstDataTimeMs = PltGetMillis();
            }

#ifndef LC_FUZZING
            if (!hasReceivedFullFrame) {
                if (atomic_load_explicit(&receivedFullFrame, memory_order_acquire)) {
                    hasReceivedFullFrame = true;
                }
                else if (PltGetMillis() - firstDataTimeMs >= FIRST_FRAME_TIMEOUT_SEC * 1000) {
                    Limelog("Terminating connection due to lack of a successful video frame\n");
                    ListenerCallbacks.connectionTerminated(ML_ERROR_NO_VIDEO_FRAME);
                    fatalError = true;
                    break;
                }
            }
#endif

            if (err >= minSize) {
                uint64_t pktRecvTimeUs = (batchCount == 0) ? nowUs : PltGetMicroseconds();
                if (videoPacketRingPush(&videoPacketRing, buffer, err, pktRecvTimeUs)) {
                    // Ownership transferred to VideoProc via the SPSC ring
                    buffer = NULL;
                    pushedInBatch++;
                    if (pushedInBatch == 1) {
                        // Wake VideoProc immediately on the first packet of a burst
                        // for minimum latency while Core 1 drains the remaining datagrams.
                        wakeVideoProcIfWaiting();
                    }
                }
                else {
                    // Ring is full (or shutting down): wake consumer and reuse buffer
                    wakeVideoProcIfWaiting();
                }
            }

            batchCount++;
            if (!drainBurst || batchCount >= VIDEO_RECV_MAX_BATCH || PltIsThreadInterrupted(&receiveThread)) {
                break;
            }

            if (buffer == NULL) {
                buffer = (char*)allocateVideoPacketBuffer(poolSlotSize);
                if (buffer == NULL) {
                    Limelog("Video Receive: packet buffer allocation failed\n");
                    ListenerCallbacks.connectionTerminated(-1);
                    fatalError = true;
                    break;
                }
            }

            err = recvUdpSocketNonBlocking(rtpSocket, buffer, receiveSize, NULL, NULL);
            if (err < 0) {
                Limelog("Video Receive: recvUdpSocketNonBlocking() failed: %d\n", (int)LastSocketError());
                ListenerCallbacks.connectionTerminated(LastSocketFail());
                fatalError = true;
                break;
            }
            else if (err == 0) {
                // Socket buffer drained
                break;
            }
        }

        // If additional packets were pushed after the initial burst wake,
        // perform one final Dekker check in case VideoProc went to sleep mid-burst.
        if (pushedInBatch > 1) {
            wakeVideoProcIfWaiting();
        }

        lastPacketUs = (batchCount > 1) ? PltGetMicroseconds() : nowUs;
        prevBatchCount = batchCount;

        if (fatalError) {
            break;
        }
    }

    if (buffer != NULL) {
        freeVideoPacketBuffer(buffer);
    }
}

// Video packet processing thread proc (Core 2): decrypt + RTP/FEC queue + depacketizer
static void VideoProcessThreadProc(void* context) {
    int decryptedSize = StreamConfig.packetSize + MAX_RTP_HEADER_SIZE;
    size_t bufferSize = (size_t)decryptedSize + sizeof(RTPV_QUEUE_ENTRY);
    bool encrypted = !!(EncryptionFeaturesEnabled & SS_ENC_VIDEO);
    char* decryptBuffer = NULL;

    while (!PltIsThreadInterrupted(&processThread)) {
        VIDEO_PACKET_RING_ITEM item;
        if (!waitForVideoRingItem(&item)) {
            break;
        }

        char* rawBuffer = (char*)item.buffer;
        int pktLen = item.length;
        char* packetBuffer;

        if (encrypted) {
            PENC_VIDEO_HEADER encHeader = (PENC_VIDEO_HEADER)rawBuffer;

            // If this frame is below our current frame number, discard it before decryption
            // to save CPU cycles decrypting FEC shards for a frame we already reassembled.
            if (encHeader->frameNumber && LE32(encHeader->frameNumber) < RtpvGetCurrentFrameNumber(&rtpQueue)) {
                freeVideoPacketBuffer(rawBuffer);
                continue;
            }

            if (decryptBuffer == NULL) {
                decryptBuffer = (char*)allocateVideoPacketBuffer(bufferSize);
                if (decryptBuffer == NULL) {
                    freeVideoPacketBuffer(rawBuffer);
                    Limelog("Video Process: packet buffer allocation failed\n");
                    ListenerCallbacks.connectionTerminated(-1);
                    break;
                }
            }

            int plaintextLen = 0;
            bool decryptedOk = PltDecryptMessage(
                decryptionCtx, ALGORITHM_AES_GCM, CIPHER_FLAG_NO_REPLAY_CHECK, 0, 0,
                (unsigned char*)StreamConfig.remoteInputAesKey, sizeof(StreamConfig.remoteInputAesKey),
                encHeader->iv, sizeof(encHeader->iv),
                encHeader->tag, sizeof(encHeader->tag),
                (unsigned char*)(encHeader + 1), pktLen - (int)sizeof(ENC_VIDEO_HEADER),
                (unsigned char*)decryptBuffer, &plaintextLen);

            // Return the raw encrypted packet buffer immediately
            freeVideoPacketBuffer(rawBuffer);

            if (!decryptedOk || plaintextLen < (int)sizeof(RTP_PACKET)) {
                Limelog("Failed to decrypt video packet!\n");
                continue;
            }

            packetBuffer = decryptBuffer;
            pktLen = plaintextLen;
        }
        else {
            packetBuffer = rawBuffer;
        }

        // Convert fields to host byte-order
        PRTP_PACKET packet = (PRTP_PACKET)&packetBuffer[0];
        packet->sequenceNumber = BE16(packet->sequenceNumber);
        packet->timestamp = BE32(packet->timestamp);
        packet->ssrc = BE32(packet->ssrc);

        PRTPV_QUEUE_ENTRY queueEntry = (PRTPV_QUEUE_ENTRY)&packetBuffer[decryptedSize];
        queueEntry->receiveTimeUs = item.recvTimeUs;

        int queueStatus = RtpvAddPacket(&rtpQueue, packet, pktLen, queueEntry);

        if (encrypted) {
            if (queueStatus == RTPF_RET_QUEUED) {
                // The RTP queue owns decryptBuffer now
                decryptBuffer = NULL;
            }
        }
        else {
            if (queueStatus != RTPF_RET_QUEUED) {
                // Rejected packet: recycle the raw buffer back to the pool
                freeVideoPacketBuffer(packetBuffer);
            }
        }
    }

    if (decryptBuffer != NULL) {
        freeVideoPacketBuffer(decryptBuffer);
    }
}

void notifyKeyFrameReceived(void) {
    // Remember that we got a full frame successfully
    atomic_store_explicit(&receivedFullFrame, true, memory_order_release);
}

// Decoder thread proc
static void VideoDecoderThreadProc(void* context) {
    while (!PltIsThreadInterrupted(&decoderThread)) {
        VIDEO_FRAME_HANDLE frameHandle;
        PDECODE_UNIT decodeUnit;

        if (!LiWaitForNextVideoFrame(&frameHandle, &decodeUnit)) {
            return;
        }

        LiCompleteVideoFrame(frameHandle, VideoCallbacks.submitDecodeUnit(decodeUnit));
    }
}

// Read the first frame of the video stream
int readFirstFrame(void) {
    // All that matters is that we close this socket.
    // This starts the flow of video on Gen 3 servers.

    closeSocket(firstFrameSocket);
    firstFrameSocket = INVALID_SOCKET;

    return 0;
}

static void stopVideoWorkers(bool hasPing, bool hasReceive, bool hasProcess, bool hasDecoder) {
    if (hasPing) {
        PltInterruptThread(&udpPingThread);
    }
    if (hasReceive) {
        PltInterruptThread(&receiveThread);
    }
    if (hasProcess) {
        PltInterruptThread(&processThread);
        signalVideoProcShutdown();
    }
    if (hasDecoder) {
        PltInterruptThread(&decoderThread);
    }

    if (firstFrameSocket != INVALID_SOCKET) {
        shutdownTcpSocket(firstFrameSocket);
    }

    if (hasPing) {
        PltJoinThread(&udpPingThread);
    }
    if (hasReceive) {
        PltJoinThread(&receiveThread);
    }
    if (hasProcess) {
        signalVideoProcShutdown();
        PltJoinThread(&processThread);
    }
    if (hasDecoder) {
        PltJoinThread(&decoderThread);
    }

    drainVideoPacketRing();
}

// Terminate the video stream
void stopVideoStream(void) {
    bool hasDecoder = (VideoCallbacks.capabilities & (CAPABILITY_DIRECT_SUBMIT | CAPABILITY_PULL_RENDERER)) == 0;

    if (!atomic_load_explicit(&receivedDataFromPeer, memory_order_relaxed)) {
        Limelog("No video traffic was ever received from the host!\n");
    }

    VideoCallbacks.stop();

    // Wake up client code that may be waiting on the decode unit queue
    stopVideoDepacketizer();

    stopVideoWorkers(true, true, true, hasDecoder);

    if (firstFrameSocket != INVALID_SOCKET) {
        closeSocket(firstFrameSocket);
        firstFrameSocket = INVALID_SOCKET;
    }
    if (rtpSocket != INVALID_SOCKET) {
        closeSocket(rtpSocket);
        rtpSocket = INVALID_SOCKET;
    }

    VideoCallbacks.cleanup();
}

// Start the video stream
int startVideoStream(void* rendererContext, int drFlags) {
    int err;
    bool hasDecoder = (VideoCallbacks.capabilities & (CAPABILITY_DIRECT_SUBMIT | CAPABILITY_PULL_RENDERER)) == 0;

    firstFrameSocket = INVALID_SOCKET;

    if (videoPacketRing.items == NULL || !videoProcWakeInitialized) {
        return -1;
    }

    // This must be called before the decoder thread starts submitting
    // decode units
    LC_ASSERT(NegotiatedVideoFormat != 0);
    err = VideoCallbacks.setup(NegotiatedVideoFormat, StreamConfig.width,
        StreamConfig.height, StreamConfig.fps, rendererContext, drFlags);
    if (err != 0) {
        return err;
    }

    rtpSocket = bindUdpSocket(RemoteAddr.ss_family, &LocalAddr, AddrLen,
                              RTP_RECV_PACKETS_BUFFERED * (StreamConfig.packetSize + MAX_RTP_HEADER_SIZE),
                              SOCK_QOS_TYPE_VIDEO);
    if (rtpSocket == INVALID_SOCKET) {
        VideoCallbacks.cleanup();
        return LastSocketError();
    }

    VideoCallbacks.start();

    err = PltCreateThread("VideoProc", VideoProcessThreadProc, NULL, &processThread);
    if (err != 0) {
        VideoCallbacks.stop();
        closeSocket(rtpSocket);
        rtpSocket = INVALID_SOCKET;
        VideoCallbacks.cleanup();
        return err;
    }

    err = PltCreateThread("VideoRecv", VideoReceiveThreadProc, NULL, &receiveThread);
    if (err != 0) {
        VideoCallbacks.stop();
        stopVideoWorkers(false, false, true, false);
        closeSocket(rtpSocket);
        rtpSocket = INVALID_SOCKET;
        VideoCallbacks.cleanup();
        return err;
    }

    if (hasDecoder) {
        err = PltCreateThread("VideoDec", VideoDecoderThreadProc, NULL, &decoderThread);
        if (err != 0) {
            VideoCallbacks.stop();
            stopVideoDepacketizer();
            stopVideoWorkers(false, true, true, false);
            closeSocket(rtpSocket);
            rtpSocket = INVALID_SOCKET;
            VideoCallbacks.cleanup();
            return err;
        }
    }

    if (AppVersionQuad[0] == 3) {
        // Connect this socket to open port 47998 for our ping thread
        firstFrameSocket = connectTcpSocket(&RemoteAddr, AddrLen,
                                            FIRST_FRAME_PORT, FIRST_FRAME_TIMEOUT_SEC);
        if (firstFrameSocket == INVALID_SOCKET) {
            int sockErr = LastSocketError();
            VideoCallbacks.stop();
            stopVideoDepacketizer();
            stopVideoWorkers(false, true, true, hasDecoder);
            closeSocket(rtpSocket);
            rtpSocket = INVALID_SOCKET;
            VideoCallbacks.cleanup();
            return sockErr;
        }
    }

    // Start pinging before reading the first frame so GFE knows where
    // to send UDP data
    err = PltCreateThread("VideoPing", VideoPingThreadProc, NULL, &udpPingThread);
    if (err != 0) {
        VideoCallbacks.stop();
        stopVideoDepacketizer();
        stopVideoWorkers(false, true, true, hasDecoder);
        closeSocket(rtpSocket);
        rtpSocket = INVALID_SOCKET;
        if (firstFrameSocket != INVALID_SOCKET) {
            closeSocket(firstFrameSocket);
            firstFrameSocket = INVALID_SOCKET;
        }
        VideoCallbacks.cleanup();
        return err;
    }

    if (AppVersionQuad[0] == 3) {
        // Read the first frame to start the flow of video
        err = readFirstFrame();
        if (err != 0) {
            stopVideoStream();
            return err;
        }
    }

    return 0;
}

void LiGetRTPVideoStats(PRTP_VIDEO_STATS stats) {
    RtpvGetStats(&rtpQueue, stats);
}
