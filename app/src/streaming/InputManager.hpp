//
//  InputManager.hpp
//  Moonlight
//
//  Created by Даниил Виноградов on 27.05.2021.
//

#pragma once

#include "Singleton.hpp"
#include "keyboard_view.hpp"
#include <borealis.hpp>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <mutex>
#include <optional>

// Moonlight ready gamepad
struct GamepadState {
    short buttonFlags = 0;
    unsigned char leftTrigger = 0;
    unsigned char rightTrigger = 0;
    short leftStickX = 0;
    short leftStickY = 0;
    short rightStickX = 0;
    short rightStickY = 0;

    bool is_equal(const GamepadState& other) const {
        return buttonFlags == other.buttonFlags &&
               leftTrigger == other.leftTrigger &&
               rightTrigger == other.rightTrigger &&
               leftStickX == other.leftStickX &&
               leftStickY == other.leftStickY &&
               rightStickX == other.rightStickX &&
               rightStickY == other.rightStickY;
    }
};

struct MouseStateS {
    float scroll_y = 0;
    bool l_pressed = 0;
    bool m_pressed = 0;
    bool r_pressed = 0;
};

// Keeps the buttons of a local combo, like the overlay one, away from the
// host. A lone combo button is held back for a moment in case the rest of the
// combo follows; once the whole combo is down, its buttons stay held back
// until they are let go.
class ComboHold {
  public:
    uint32_t update(uint32_t buttons, uint32_t combo,
                    std::chrono::steady_clock::time_point now);

  private:
    uint32_t forwarded = 0;
    uint32_t waiting = 0;
    uint32_t suppressed = 0;
    std::chrono::steady_clock::time_point since;
};

struct RumbleValues {
    unsigned short lowFreqMotor = 0;
    unsigned short highFreqMotor = 0;
    uint16_t leftTriggerMotor = 0;
    uint16_t rightTriggerMotor = 0;
};

class MoonlightInputManager : public Singleton<MoonlightInputManager> {
  public:
    MoonlightInputManager();
    void dropInput();
    void resetControllerState();
    void handleInput(bool ignoreTouch = false);
    void sendMouseScroll(brls::Point scroll);
    void handleRumble(unsigned short controller, unsigned short lowFreqMotor, unsigned short highFreqMotor);
    void handleRumbleTriggers(unsigned short controller, unsigned short lowFreqMotor, unsigned short highFreqMotor);
    void setMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);
    void updateTouchScreenPanDelta(brls::PanGestureStatus panStatus);
    void reloadButtonMappingLayout();
    void setInputEnabled(bool enabled);
    void setRumbleEnabled(bool enabled);
    static void leftMouseClick();
    static void rightMouseClick();

  private:
    enum class DesktopScrollAxis {
        None,
        Horizontal,
        Vertical,
    };

    struct MotionState {
        std::atomic<uint16_t> accelRateHz{0};
        std::atomic<uint16_t> gyroRateHz{0};
    };

    std::mutex rumbleMutex;
    RumbleValues rumbleCache[GAMEPADS_MAX];
    MotionState motionStates[GAMEPADS_MAX];
    bool rumbleEnabled = true;
    GamepadState lastGamepadStates[GAMEPADS_MAX];
    ComboHold comboHolds[GAMEPADS_MAX][3];
    uint32_t heldWhileDisabled[GAMEPADS_MAX] = {};
    brls::ControllerButton mappingButtons[brls::_BUTTON_MAX];
    std::optional<brls::PanGestureStatus> panStatus;
    std::array<uint32_t, 16> activeTouchIDs{};
    size_t activeTouchCount = 0;
    brls::Point desktopMouseRemainder = {0, 0};
    brls::Point desktopScrollRemainder = {0, 0};
    brls::Point scrollLogInput = {0, 0};
    int64_t scrollLogSentX = 0;
    int64_t scrollLogSentY = 0;
    unsigned scrollLogEvents = 0;
    float loggedScrollSensitivity = -1;
    std::chrono::steady_clock::time_point lastScrollLog = {};
    float pendingHorizontalScroll = 0;
    unsigned pendingHorizontalScrollEvents = 0;
    DesktopScrollAxis desktopScrollAxis = DesktopScrollAxis::None;
    std::chrono::steady_clock::time_point lastDesktopScrollEvent;
    bool inputDropped = false;
    bool inputEnabled = true;
    std::bitset<256> pressedVkKeys;
    std::atomic<bool> resetControllers = true;
    short announcedControllers = 0;

    brls::ControllerState mapController(const brls::ControllerState& controller) const;
    static short glfwKeyToVKKey(brls::BrlsKeyboardScancode key);
    void sendRelativeMouseMove(brls::Point offset);
    void handleDesktopMouseScroll(brls::Point scroll);
    void addActiveTouchID(uint32_t id);
    void removeActiveTouchID(uint32_t id);

    GamepadState getControllerState(int controllerNum, bool specialKey,
                                    const uint32_t comboMasks[3],
                                    bool anyMultiButtonCombo,
                                    std::chrono::steady_clock::time_point now);
    void holdBackLocalCombos(int controllerNum, brls::ControllerState& controller,
                             const uint32_t comboMasks[3],
                             std::chrono::steady_clock::time_point now);
    void holdBackHeldWhileDisabled(int controllerNum, brls::ControllerState& controller);
    void handleControllers(bool specialKey);

    static short connectedControllers();
};
