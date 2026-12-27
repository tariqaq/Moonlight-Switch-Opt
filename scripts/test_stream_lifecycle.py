#!/usr/bin/env python3
"""Run production lifecycle, input, and decoder methods with host fixtures.

Extract methods to avoid linking UI, network, and console SDKs. Class
declarations come from the real headers; external services are stubbed.
This tests ordering/lifetime behavior, not console sleep services.
"""

import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def method(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


FIXTURE = r"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
static const auto mainThread = std::this_thread::get_id();
static std::vector<std::string> events;
static int starts=0, draws=0;
namespace brls {
struct Logger { template<class... T> static void info(T...) {} };
static std::mutex queueMutex;
static std::vector<std::function<void()>> queue;
void sync(std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(queueMutex);queue.push_back(fn);
}
void drain() {
    std::vector<std::function<void()>> pending;
    {std::lock_guard<std::mutex> lock(queueMutex);pending.swap(queue);}
    for(auto& fn:pending)fn();
}
}
struct VideoDecodeStats {};
struct VideoRenderStats {};
struct NVGcontext {};
struct AVFrame {};
struct STREAM_CONFIGURATION {};
struct CONNECTION_LISTENER_CALLBACKS {};
struct DECODER_RENDERER_CALLBACKS {};
struct AUDIO_RENDERER_CALLBACKS {};
struct OPUS_MULTISTREAM_CONFIGURATION {};
using POPUS_MULTISTREAM_CONFIGURATION=OPUS_MULTISTREAM_CONFIGURATION*;
using PDECODE_UNIT=void*;
template<class T> struct GSResult {
    bool ok; static GSResult success(T){return {true};}
    bool isSuccess()const{return ok;}
};
template<class T> using ServerCallback=const std::function<void(GSResult<T>)>;
struct IFFmpegVideoDecoder {
    virtual ~IFFmpegVideoDecoder()=default;
    VideoDecodeStats stats;
    VideoDecodeStats* video_decode_stats(){return &stats;}
};
struct IVideoRenderer {
    virtual ~IVideoRenderer()=default;
    VideoRenderStats stats;
    void invalidateHardwareResources(){
        assert(std::this_thread::get_id()==mainThread);events.push_back("invalidate");
    }
    void draw(NVGcontext*,int,int,AVFrame*,int){++draws;}
    VideoRenderStats* video_render_stats(){return &stats;}
};
struct IAudioRenderer {virtual ~IAudioRenderer()=default;};
struct MoonlightSessionDecoderAndRenderProvider {
    IFFmpegVideoDecoder* video_decoder(){return new IFFmpegVideoDecoder;}
    IVideoRenderer* video_renderer(){return new IVideoRenderer;}
    IAudioRenderer* audio_renderer(){return new IAudioRenderer;}
};
struct GameStreamClient {
    static GameStreamClient& instance(){static GameStreamClient c;return c;}
    template<class F> void quit(const std::string&,F){}
};
struct MoonlightInputManager {
    static MoonlightInputManager& instance(){static MoonlightInputManager i;return i;}
    void resetControllerState(){}
};
enum class StreamStatsMode : int { OFF = 0, COMPACT = 1, DETAILED = 2 };
struct Settings {
    static Settings& instance(){static Settings s;return s;}
    StreamStatsMode stream_stats_mode() const { return StreamStatsMode::OFF; }
};
struct AVFrameHolder {
    static AVFrameHolder& instance(){static AVFrameHolder h;return h;}
    template<class F> void get(F fn,bool* consumed){
        AVFrame f;*consumed=true;fn(&f);
    }
    void setTrackArrivals(bool){}
    void cleanup(){}
};
void LiStopConnection(){
    assert(std::this_thread::get_id()==mainThread);events.push_back("stop");
}
uint64_t LiGetMillis(){return 1000;}
#define ML_ERROR_NO_VIDEO_TRAFFIC -100
"""

SCENARIOS = r"""
void MoonlightSession::start(ServerCallback<bool> cb,bool sunshine) {
    ++starts;events.push_back("start");m_is_sunshine=sunshine;
    connection_started();cb(GSResult<bool>::success(true));
}
int main() {
    MoonlightSessionDecoderAndRenderProvider provider;
    MoonlightSession::set_provider(&provider);
    auto* old=new MoonlightSession("host",1);
    std::thread([]{MoonlightSession::connection_terminated(-1);}).join();
    assert(events.empty()); // worker only posts work
    delete old;
    auto* s=new MoonlightSession("host",1);
    MoonlightSession::connection_started();
    brls::drain();assert(events.empty()); // stale termination cannot reach s

    std::thread([]{
        MoonlightSession::requestRestart();MoonlightSession::requestRestart();
    }).join();
    brls::drain();
    assert((events==std::vector<std::string>{"invalidate","stop","start"}));
    assert(starts==1); // duplicate queued work belongs to the old connection

    events.clear();s->set_suspended(true);
    std::thread([]{MoonlightSession::connection_terminated(-1);}).join();
    brls::drain();s->draw(nullptr,1280,720);
    assert(events.empty()&&draws==0); // no GPU or teardown while asleep
    s->set_suspended(false);s->draw(nullptr,1280,720);
    assert((events==std::vector<std::string>{"invalidate","stop","start"}));
    assert(starts==2&&draws==1);

    events.clear();s->set_suspended(true);s->set_suspended(false);
    s->draw(nullptr,1280,720);s->draw(nullptr,1280,720);
    assert((events==std::vector<std::string>{"invalidate"}));
    assert(draws==3); // resume without a drop invalidates once, without reconnect

    events.clear();MoonlightSession::requestRestart();s->stop(false);
    brls::drain();
    assert((events==std::vector<std::string>{"invalidate","stop"}));
    assert(starts==2);s->stop(false);assert(events.size()==2);
    s->draw(nullptr,1280,720);assert(draws==3);
    delete s;

    old=new MoonlightSession("host",1);
    MoonlightSession::requestRestart();delete old;
    s=new MoonlightSession("host",1);events.clear();brls::drain();
    assert(events.empty()); // stale decoder reconnect cannot reach a new session

    MoonlightSession::connection_started();
    std::thread([]{
        MoonlightSession::connection_terminated(ML_ERROR_NO_VIDEO_TRAFFIC);
    }).join();
    brls::drain();
    assert(events.empty()&&starts==2); // no video at all is reported, not retried
    assert(s->is_terminated()&&s->termination_error()==ML_ERROR_NO_VIDEO_TRAFFIC);
    delete s;
}
"""

CONTROLLERS = r"""
#include <array>
#include <atomic>
#include <bitset>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
constexpr int GAMEPADS_MAX=5,LI_CTYPE_UNKNOWN=0,LI_CTYPE_XBOX=1,LI_CTYPE_PS=2;
constexpr uint8_t LI_MOTION_TYPE_ACCEL=1,LI_MOTION_TYPE_GYRO=2;
constexpr uint32_t SUPPORTED_BUTTONS=0x7FF;
constexpr uint16_t CONTROLLER_CAPABILITIES_XBOX=3;
constexpr uint16_t CONTROLLER_CAPABILITIES_PS=0x33;
enum class ControllerType : int { XBOX = 0, PLAYSTATION = 1 };
static unsigned connectedMask=1;
static int arrivals=0,states=0,removals=0,failArrival=0;
static bool motionSensorsEnabled=false;
namespace brls {
struct Point {float x=0,y=0;};
struct PanGestureStatus {};
enum ControllerButton {_BUTTON_MAX=32};
enum BrlsKeyboardScancode {};
struct ControllerState {};
struct Logger {
    template<class... T> static void info(T...){}
    template<class... T> static void debug(T...){}
    template<class... T> static void warning(T...){}
};
struct Input {
    std::array<uint16_t, 4> motors[GAMEPADS_MAX] = {};
    std::function<void()> beforeRumble;
    int rumbleCalls = 0;
    unsigned getControllersConnectedMask(){return connectedMask;}
    void sendRumble(unsigned short pad, uint16_t low, uint16_t high, uint16_t left, uint16_t right) {
        beforeRumble();
        motors[pad] = {low, high, left, right};
        ++rumbleCalls;
    }
    void setMotionSensorsEnabled(bool enabled){motionSensorsEnabled=enabled;}
};
using SwitchInputManager = Input;
struct Platform {Input input;Input* getInputManager(){return &input;}};
struct Application {
    static Platform* getPlatform(){static Platform p;return &p;}
    static void setSwapHalfJoyconStickToDpad(bool){}
};
}
using namespace brls;
template<class T> class Singleton {};
struct KeyComboOptions {
    int holdTime = 0;
    std::vector<brls::ControllerButton> buttons;
};
struct Settings {
    static Settings& instance() { static Settings settings; return settings; }
    float get_rumble_force() const { return 1.0f; }
    bool swap_joycon_stick_to_dpad() const { return false; }
    bool zero_delay_combos() const { return false; }
    ControllerType controller_type() const { return ControllerType::XBOX; }
    const KeyComboOptions& overlay_options() const { static KeyComboOptions o; return o; }
    const KeyComboOptions& mouse_input_options() const { static KeyComboOptions o; return o; }
    const KeyComboOptions& disconnect_options() const { static KeyComboOptions o; return o; }
};
template<class... T> int LiSendControllerArrivalEvent(int,short,T...){
    ++arrivals;return failArrival ? --failArrival,-1 : 0;
}
template<class... T> int LiSendMultiControllerEvent(int i,int mask,T...){
    ++states;removals+=!(mask&(1<<i));return 0;
}
static bool sent(int a,int s,int r){
    bool same=arrivals==a&&states==s&&removals==r;
    arrivals=states=removals=0;return same;
}
"""

CONTROLLER_SCENARIOS = r"""
MoonlightInputManager::MoonlightInputManager(){}
GamepadState MoonlightInputManager::getControllerState(
    int, bool, const uint32_t[3], bool, std::chrono::steady_clock::time_point) {
    return {};
}

static void checkRumble(MoonlightInputManager& input) {
    auto& device = *Application::getPlatform()->getInputManager();
    device.beforeRumble = [&input] {
        // A second thread must be excluded until the hardware send returns.
        std::thread contender([&input] {
            const bool acquired = input.rumbleMutex.try_lock();
            if (acquired)
                input.rumbleMutex.unlock();
            assert(!acquired);
        });
        contender.join();
    };
    input.handleRumble(0, 100, 200);
    input.handleRumbleTriggers(0, 300, 400);
    input.handleRumble(0, 500, 600);
    assert((device.motors[0] == std::array<uint16_t, 4>{500, 600, 300, 400}));

    input.setRumbleEnabled(false);
    assert(device.motors[0] == (std::array<uint16_t, 4>{}));
    const int pausedCalls = device.rumbleCalls;
    input.handleRumble(0, 100, 200);
    input.handleRumbleTriggers(0, 300, 400);
    assert(device.rumbleCalls == pausedCalls);
    input.setRumbleEnabled(true);
    input.handleRumbleTriggers(0, 0, 0);
    assert((device.motors[0] == std::array<uint16_t, 4>{100, 200, 0, 0}));
}

int main(){
    MoonlightInputManager input;
    checkRumble(input);
    // A new stream announces player 1 and sends its state without unplugging
    // existing virtual pads (activeGamepadMask=0 would break rejoin).
    input.heldWhileDisabled[0] = ~0U;
    input.handleControllers(false);assert(sent(1,1,0));
    assert(input.heldWhileDisabled[0] == 0);
    input.handleControllers(false);assert(sent(0,0,0));
    input.setMotionEventState(0, LI_MOTION_TYPE_GYRO, 60);
    assert(motionSensorsEnabled);
    input.resetControllerState();
    assert(!motionSensorsEnabled);
    input.handleControllers(false);
    assert(sent(1,1,0)); // re-announced without unplugging, neutral state sent
    input.resetControllerState();failArrival=1;input.handleControllers(false);
    assert(sent(1,0,0));
    input.handleControllers(false);assert(sent(1,0,0)); // retried
    connectedMask=0b011;input.handleControllers(false);assert(sent(1,0,0));
    // Player 2 leaves and player 3 arrives: only player 2 is removed.
    connectedMask=0b101;input.handleControllers(false);assert(sent(1,1,1));
    // Player 1 stays on the host with nothing connected.
    connectedMask=0;input.handleControllers(false);assert(sent(0,1,1));
    connectedMask=0x7F;input.handleControllers(false);
    assert(sent(GAMEPADS_MAX-1,0,0)); // a fifth pad gets its bit, nothing past it
}
"""

TERMINATION = r"""
#include <atomic>
#include <cassert>
#include <thread>
#include <vector>
using std::memory_order_acq_rel;
using ThreadEntry=void(*)(void*);
struct PLT_THREAD {std::thread thread;};
static std::atomic<bool> alreadyTerminated{false},ConnectionInterrupted{false};
static PLT_THREAD terminationCallbackThread;
static int terminationCallbackErrorCode,joins=0,detaches=0,failCreate=0;
static std::atomic<int> callbacks{0};
static void (*originalTerminationCallback)(int)=[](int err){assert(err==-7);++callbacks;};
int PltCreateThread(const char*,ThreadEntry fn,void* ctx,PLT_THREAD* thread){
    if(failCreate)return -1;
    thread->thread=std::thread(fn,ctx);return 0;
}
void PltJoinThread(PLT_THREAD* thread){++joins;thread->thread.join();}
void PltDetachThread(PLT_THREAD* thread){++detaches;thread->thread.join();}
void Limelog(const char*,...){}
#define LC_ASSERT(x) ((void)0)
"""

TERMINATION_SCENARIOS = r"""
int main(){
    std::vector<std::thread> workers;
    for(int i=0;i<16;++i)workers.emplace_back([]{ClInternalConnectionTerminated(-7);});
    for(auto& thread:workers)thread.join();
    assert(callbacks==1&&joins==1&&detaches==0);
    alreadyTerminated=false;ConnectionInterrupted=true;
    ClInternalConnectionTerminated(-7);assert(callbacks==1);
    alreadyTerminated=false;ConnectionInterrupted=false;failCreate=1;
    ClInternalConnectionTerminated(-7);assert(joins==1&&detaches==0);
}
"""

FFMPEG = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
constexpr int DR_OK=0,DR_NEED_IDR=-1,AV_INPUT_BUFFER_PADDING_SIZE=64;
constexpr size_t kPacketPoolAlignment=64,kMaxPacketPoolSize=1024*1024;
struct AVFrame {};struct AVPacket {int64_t pts;};
struct AVBufferRef {uint8_t* data=nullptr;size_t size=0;};
struct AVBufferPool {size_t size=0;};
struct AVCodec {};
struct AVCodecContext {};
enum AVCodecID {AV_CODEC_ID_NONE};
struct LENTRY {LENTRY* next;char* data;int length;};
using PLENTRY=LENTRY*;
struct DECODE_UNIT {
    int fullLength;PLENTRY bufferList;uint32_t frameNumber;uint64_t receiveTimeUs;uint64_t presentationTimeUs;
};
using PDECODE_UNIT=DECODE_UNIT*;
static int decodedResult=1,decodeCalls=0,flushes=0,restarts=0;
static int poolAllocCalls=0,directAllocCalls=0;
static std::vector<char> lastDecodedBytes;
static uint64_t nowUs=1000000;
uint64_t LiGetMillis(){return nowUs/1000;}
uint64_t LiGetMicroseconds(){return nowUs;}
void avcodec_flush_buffers(AVCodecContext*){++flushes;}
AVBufferPool* av_buffer_pool_init(size_t size, AVBufferRef*(*)(size_t)){
    return new AVBufferPool{size};
}
void av_buffer_pool_uninit(AVBufferPool** pool){
    if(pool&&*pool){delete *pool;*pool=nullptr;}
}
AVBufferRef* av_buffer_alloc(size_t size){
    ++directAllocCalls;
    auto* data=static_cast<uint8_t*>(std::malloc(size));
    return data?new AVBufferRef{data,size}:nullptr;
}
AVBufferRef* av_buffer_pool_get(AVBufferPool* pool){
    ++poolAllocCalls;
    auto* data=static_cast<uint8_t*>(std::malloc(pool->size));
    return data?new AVBufferRef{data,pool->size}:nullptr;
}
void av_buffer_unref(AVBufferRef** buf){
    if(buf&&*buf){std::free((*buf)->data);delete *buf;*buf=nullptr;}
}
struct MoonlightSession {static void requestRestart(){++restarts;}};
namespace brls {struct Logger {
    template<class... T> static void info(T...){}
    template<class... T> static void error(T...){}
};}
"""

FFMPEG_SCENARIOS = r"""
FFmpegVideoDecoder::FFmpegVideoDecoder(){
    m_decoder_ready=true;m_stream_fps=60;m_frame_duration_ms=1000/60;
    static AVCodecContext context;m_decoder_context=&context;
    static AVPacket packet;m_packet=&packet;
    m_packet_pool_size=256*1024+AV_INPUT_BUFFER_PADDING_SIZE;
    m_packet_pool=av_buffer_pool_init(m_packet_pool_size,nullptr);
}
FFmpegVideoDecoder::~FFmpegVideoDecoder(){av_buffer_pool_uninit(&m_packet_pool);}
int FFmpegVideoDecoder::setup(int,int,int,int,void*,int){return 0;}
void FFmpegVideoDecoder::cleanup(){}
int FFmpegVideoDecoder::capabilities()const{return 0;}
VideoDecodeStats* FFmpegVideoDecoder::video_decode_stats(){return &m_video_decode_stats_snapshot;}
int FFmpegVideoDecoder::decode(AVBufferRef* buf,int length,int64_t){
    ++decodeCalls;nowUs+=250;
    for(int i=0;i<AV_INPUT_BUFFER_PADDING_SIZE;++i)assert(buf->data[length+i]==0);
    lastDecodedBytes.assign(reinterpret_cast<const char*>(buf->data),
                            reinterpret_cast<const char*>(buf->data)+length);
    av_buffer_unref(&buf);
    return decodedResult;
}
int main(){
    FFmpegVideoDecoder d;
    assert(d.submit_decode_unit(nullptr)==DR_NEED_IDR);
    // 800 KB frame grows pool clamped to kMaxPacketPoolSize (1 MB).
    std::vector<char> midBytes(800*1024,21);
    LENTRY midEntry{nullptr,midBytes.data(),int(midBytes.size())};
    DECODE_UNIT midUnit{midEntry.length,&midEntry,1,LiGetMicroseconds(),0};
    assert(d.submit_decode_unit(&midUnit)==DR_OK&&decodeCalls==1);
    assert(d.m_packet_pool_size==kMaxPacketPoolSize);
    assert(poolAllocCalls==1&&directAllocCalls==0);
    assert(lastDecodedBytes==midBytes);

    // 2 MB IDR spike uses direct av_buffer_alloc without growing pool past 1 MB.
    std::vector<char> bytes(2*1024*1024,42);
    LENTRY entry{nullptr,bytes.data(),int(bytes.size())};
    DECODE_UNIT unit{entry.length,&entry,2,LiGetMicroseconds(),0};
    assert(d.submit_decode_unit(&unit)==DR_OK&&decodeCalls==2);
    assert(d.m_packet_pool_size==kMaxPacketPoolSize);
    assert(directAllocCalls==1);
    assert(lastDecodedBytes==bytes);
    entry.length++;assert(d.submit_decode_unit(&unit)==DR_NEED_IDR&&decodeCalls==2);
    entry.length-=2;assert(d.submit_decode_unit(&unit)==DR_NEED_IDR&&decodeCalls==2);
    entry.length++;decodedResult=-1;
    for(int i=0;i<9;++i){++unit.frameNumber;assert(d.submit_decode_unit(&unit)==DR_NEED_IDR);}
    assert(flushes==9&&restarts==0);++unit.frameNumber;
    assert(d.submit_decode_unit(&unit)==DR_NEED_IDR&&restarts==1);
    for(int i=0;i<5;++i){++unit.frameNumber;d.submit_decode_unit(&unit);}
    assert(restarts==1); // persistent errors queue only one reconnect per setup
    decodedResult=1;++unit.frameNumber;assert(d.submit_decode_unit(&unit)==DR_OK);
    assert(d.m_consecutive_decode_errors==0);
}
"""


def stripped_header(path):
    return re.sub(r"^#(?:include|pragma)[^\n]*\n", "", path.read_text(), flags=re.M)


def main():
    cxx = shutil.which("c++") or shutil.which("g++")
    if not cxx:
        raise SystemExit("A host C++ compiler is required for lifecycle tests")
    source = (ROOT / "app/src/streaming/MoonlightSession.cpp").read_text()
    header = stripped_header(ROOT / "app/src/streaming/MoonlightSession.hpp")
    globals_ = source[source.index("int m_video_format;"):source.index("MoonlightSession* MoonlightSession::activeSession()")]
    signatures = (
        "MoonlightSession* MoonlightSession::activeSession()",
        "void MoonlightSession::requestRestart()",
        "void MoonlightSession::set_provider(",
        "MoonlightSession::MoonlightSession(",
        "MoonlightSession::~MoonlightSession()",
        "void MoonlightSession::connection_started()",
        "void MoonlightSession::connection_terminated(",
        "void MoonlightSession::handle_connection_terminated(",
        "void MoonlightSession::stop(",
        "void MoonlightSession::restart()",
        "void MoonlightSession::set_suspended(",
        "void MoonlightSession::draw(",
    )
    harness = FIXTURE + "\n#define private public\n" + header
    harness += "\n#undef private\n" + globals_
    harness += "\n".join(method(source, signature) for signature in signatures)
    harness += SCENARIOS
    input_source = (ROOT / "app/src/streaming/InputManager.cpp").read_text()
    controllers = CONTROLLERS + "\n#define private public\n"
    controllers += stripped_header(ROOT / "app/src/streaming/InputManager.hpp")
    controllers += "\n#undef private\n"
    controllers += method(input_source, "void MoonlightInputManager::handleControllers(")
    controllers += method(input_source, "short MoonlightInputManager::connectedControllers(")
    for signature in ("handleRumble(", "handleRumbleTriggers(", "setRumbleEnabled(",
                      "setMotionEventState(", "resetControllerState("):
        controllers += method(input_source, "void MoonlightInputManager::" + signature)
    controllers += CONTROLLER_SCENARIOS
    library = (ROOT / "extern/moonlight-common-c/src/Connection.c").read_text()
    termination = TERMINATION
    termination += method(library, "static void terminationCallbackThreadFunc(")
    termination += method(library, "static void ClInternalConnectionTerminated(")
    termination += TERMINATION_SCENARIOS
    ffmpeg_source = (ROOT / "app/src/streaming/ffmpeg/FFmpegVideoDecoder.cpp").read_text()
    ffmpeg = FFMPEG + stripped_header(ROOT / "app/src/streaming/ffmpeg/IFFmpegVideoDecoder.hpp")
    ffmpeg += "\n#define private public\n"
    ffmpeg += stripped_header(ROOT / "app/src/streaming/ffmpeg/FFmpegVideoDecoder.hpp")
    ffmpeg += "\n#undef private\n"
    ffmpeg += method(ffmpeg_source, "int FFmpegVideoDecoder::submit_decode_unit(")
    ffmpeg += FFMPEG_SCENARIOS
    with tempfile.TemporaryDirectory(prefix="moonlight-lifecycle-") as directory:
        tmp = Path(directory)
        for name, code in (("session", harness), ("controllers", controllers),
                           ("termination", termination), ("ffmpeg", ffmpeg)):
            path = tmp / (name + ".cpp")
            path.write_text(code)
            binary = tmp / (name + "_switch1")
            subprocess.run(
                [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Wno-unused-parameter", "-pthread",
                 "-D__SWITCH__",
                 str(path), "-o", str(binary)], check=True,
            )
            subprocess.run([str(binary)], check=True)
    print("Session sleep/lifetime, controller announcements, rumble ordering, termination threads, and FFmpeg recovery passed")


if __name__ == "__main__":
    main()
