//
//  ingame_overlay.cpp
//  Moonlight
//
//  Created by Даниил Виноградов on 29.05.2021.
//

#include <borealis/platforms/switch/switch_input.hpp>

#include "AVFrameHolder.hpp"
#include "MouseScrollSettings.hpp"
#include "SystemButtonSettings.hpp"
#include "button_selecting_dialog.hpp"
#include "helper.hpp"
#include "ingame_overlay_view.hpp"
#include "streaming_input_overlay.hpp"

#include <cmath>
#include <iomanip>
#include <sstream>

#define SET_SETTING(n, func)                                                   \
    case n:                                                                    \
        Settings::instance().func;                                             \
        break;

#define GET_SETTINGS(combo_box, n, i)                                          \
    case n:                                                                    \
        combo_box->setSelection(i);                                            \
        break;

#define DEFAULT                                                                \
    default:                                                                   \
        break;

using namespace brls;

namespace {
void updateStrengthControl(BooleanSliderCell* cell,
                           bool enabled, const std::string& detailText) {
    cell->setSliderVisibility(enabled ? brls::Visibility::VISIBLE
                                      : brls::Visibility::GONE);
    cell->setValueText(enabled ? detailText : "");
}

float sliderProgressToDebandingStrength(float progress) {
    return static_cast<float>(int(progress * 9.0f + 0.5f) + 1);
}

float debandingStrengthToSliderProgress(float strength) {
    if (strength < 1.0f)
        strength = 1.0f;
    else if (strength > 10.0f)
        strength = 10.0f;

    return (strength - 1.0f) / 9.0f;
}

std::string getDebandingStrengthText(float strength) {
    return std::to_string(int(strength));
}

std::string getSharpnessText(float strength) {
    return std::to_string(int(strength * 100.0f + 0.5f)) + "%";
}
} // namespace

bool debug = false;

// MARK: - Ingame Overlay View
IngameOverlay::IngameOverlay(StreamingView* streamView)
    : streamView(streamView) {
    brls::Application::registerXMLView(
        "LogoutTab", [streamView]() { return new LogoutTab(streamView); });
    brls::Application::registerXMLView(
        "OptionsTab", [streamView]() { return new OptionsTab(streamView); });

    this->inflateFromXMLRes("xml/views/ingame_overlay/overlay.xml");

    addGestureRecognizer(
        new TapGestureRecognizer([this](TapGestureStatus status, Sound* sound) {
            (void)sound;
            if (status.state == GestureState::END)
                this->dismiss();
        }));

    applet->addGestureRecognizer(new TapGestureRecognizer(
        [](TapGestureStatus status, Sound* sound) {
            (void)status;
            (void)sound;
        }));

    getAppletFrameItem()->title =
        streamView->getHost().hostname + ": " + streamView->getApp().name;
    updateAppletFrameItem();
}

brls::AppletFrame* IngameOverlay::getAppletFrame() { return applet; }

// MARK: - Logout Tab
LogoutTab::LogoutTab(StreamingView* streamView) : streamView(streamView) {
    this->inflateFromXMLRes("xml/views/ingame_overlay/logout_tab.xml");

    disconnect->setText("streaming/disconnect"_i18n);
    disconnect->registerClickAction([this, streamView](View* view) {
        (void)view;
        this->dismiss([streamView] { streamView->terminate(false); });
        return true;
    });

    terminateButton->setText("streaming/terminate"_i18n);
    terminateButton->registerClickAction([this, streamView](View* view) {
        (void)view;
        this->dismiss([streamView] { streamView->terminate(true); });
        return true;
    });
}

// MARK: - Options Tab
OptionsTab::OptionsTab(StreamingView* streamView) : streamView(streamView) {
    this->inflateFromXMLRes("xml/views/ingame_overlay/options_tab.xml");

    guideKeyButtons->setText("settings/guide_key_buttons"_i18n);
    setupButtonsSelectorCell(guideKeyButtons,
                             Settings::instance().guide_key_options().buttons);
    guideKeyButtons->registerClickAction([this](View* view) {
        (void)view;
        ButtonSelectingDialog* dialog = ButtonSelectingDialog::create(
            "settings/guide_key_setup_message"_i18n, [this](auto buttons) {
                auto options = Settings::instance().guide_key_options();
                options.buttons = buttons;
                Settings::instance().set_guide_key_options(options);
                setupButtonsSelectorCell(guideKeyButtons, buttons);
            });

        dialog->open();
        return true;
    });

    guideBySystemButton->init(
        "settings/use_system_button"_i18n,
        systemButtonOptions(),
        (int)Settings::instance().get_guide_system_button(), [this](int value) {
            if (value != 0 && Settings::instance().get_overlay_system_button() == (ButtonOverrideType)value) {
                brls::sync([]() {
                    showError("settings/system_button_duplication_error"_i18n, []() {});
                });
                guideBySystemButton->setSelection(
                    (int)Settings::instance().get_guide_system_button(), true);
                return;
            }

            Settings::instance().set_guide_system_button((ButtonOverrideType)value);

            auto color = Settings::instance().get_guide_system_button() == ButtonOverrideType::NONE
                             ? Application::getTheme()["brls/text_disabled"]
                             : Application::getTheme()["brls/accent"];
            guideBySystemButton->setDetailTextColor(color);
        });
    auto color = Settings::instance().get_guide_system_button() == ButtonOverrideType::NONE
                     ? Application::getTheme()["brls/text_disabled"]
                     : Application::getTheme()["brls/accent"];
    guideBySystemButton->setDetailTextColor(color);

    volumeHeader->setSubtitle(
        std::to_string(Settings::instance().get_volume()) + "%");
    float amplification =
        Settings::instance().get_volume_amplification() ? 500.0f : 100.0f;
    float progress = (float)Settings::instance().get_volume() / amplification;
    volumeSlider->getProgressEvent()->subscribe(
        [this, amplification](float value) {
            int volume = int(value * amplification);
            Settings::instance().set_volume(volume);
            volumeHeader->setSubtitle(std::to_string(volume) + "%");
        });
    volumeSlider->setProgress(progress);

    float rumbleForceProgress = Settings::instance().get_rumble_force();
    rumbleForceSlider->getProgressEvent()->subscribe([this](float value) {
        std::stringstream stream;
        stream << std::fixed << std::setprecision(1) << int(value * 100);
        rumbleForceHeader->setSubtitle(stream.str() + "%");
        Settings::instance().set_rumble_force(value);
    });
    rumbleForceSlider->setProgress(rumbleForceProgress);

    float mouseProgress =
        ((float)Settings::instance().get_mouse_speed_multiplier() / 100.0f);
    mouseSlider->getProgressEvent()->subscribe([this](float value) {
        float multiplier = value * 1.5f + 0.5f;
        std::stringstream stream;
        stream << std::fixed << std::setprecision(1) << multiplier;
        mouseHeader->setSubtitle("x" + stream.str());
        Settings::instance().set_mouse_speed_multiplier(int(value * 100));
    });
    mouseSlider->setProgress(mouseProgress);
    setupMouseScrollSettings(mouseScrollHeader, mouseScrollSlider);

    inputOverlayButton->setText("streaming/mouse_input"_i18n);
    inputOverlayButton->registerClickAction([this](View* view) {
        (void)view;
        this->dismiss([this]() {
            auto* overlay = new StreamingInputOverlay(this->streamView);
            Application::pushActivity(new Activity(overlay));
        });
        return true;
    });

    std::vector<std::string> keyboardTypes = {
        "settings/keyboard_compact"_i18n, "settings/keyboard_fullsized"_i18n};
    keyboardType->setText("settings/keyboard_type"_i18n);
    keyboardType->setData(keyboardTypes);
    switch (Settings::instance().get_keyboard_type()) {
        GET_SETTINGS(keyboardType, COMPACT, 0)
        GET_SETTINGS(keyboardType, FULLSIZED, 1)
        DEFAULT
    }
    keyboardType->getEvent()->subscribe([](int selected) {
        switch (selected) {
            SET_SETTING(0, set_keyboard_type(COMPACT))
            SET_SETTING(1, set_keyboard_type(FULLSIZED))
            DEFAULT
        }
    });

    std::vector<std::string> keyboardFingersOptions = {
        "3", "4", "5", "hints/off"_i18n};
    keyboardFingers->setText("settings/keyboard_fingers"_i18n);
    keyboardFingers->setData(keyboardFingersOptions);
    switch (Settings::instance().get_keyboard_fingers()) {
        GET_SETTINGS(keyboardFingers, 3, 0)
        GET_SETTINGS(keyboardFingers, 4, 1)
        GET_SETTINGS(keyboardFingers, 5, 2)
        GET_SETTINGS(keyboardFingers, -1, 3)
        DEFAULT
    }
    keyboardFingers->getEvent()->subscribe([](int selected) {
        switch (selected) {
            SET_SETTING(0, set_keyboard_fingers(3))
            SET_SETTING(1, set_keyboard_fingers(4))
            SET_SETTING(2, set_keyboard_fingers(5))
            SET_SETTING(3, set_keyboard_fingers(-1))
            DEFAULT
        }
    });

    touchscreenMouseMode->init(
        "settings/touchscreen_mouse_mode"_i18n,
        Settings::instance().touchscreen_mouse_mode(),
        [](bool value) { Settings::instance().set_touchscreen_mouse_mode(value); });

    swapStickToDpad->init(
        "settings/swap_stick_to_dpad"_i18n,
        Settings::instance().swap_joycon_stick_to_dpad(),
        [](bool value) { Settings::instance().set_swap_joycon_stick_to_dpad(value); });

    auto updateSharpnessVisibility = [this](ClarityMode mode) {
        const auto visibility =
            mode == ClarityMode::OFF ? brls::Visibility::GONE
                                     : brls::Visibility::VISIBLE;
        sharpnessHeader->setVisibility(visibility);
        sharpnessSlider->setVisibility(visibility);
    };

    clarityModeButton->init(
        "settings/clarity_mode"_i18n,
        {"hints/off"_i18n, "settings/clarity_balanced"_i18n,
         "settings/clarity_crisp"_i18n},
        static_cast<int>(Settings::instance().clarity_mode()),
        [updateSharpnessVisibility](int selected) {
            const auto mode = static_cast<ClarityMode>(selected);
            Settings::instance().set_clarity_mode(mode);
            updateSharpnessVisibility(mode);
        });

    const float sharpnessValue = Settings::instance().sharpness();
    sharpnessHeader->setSubtitle(getSharpnessText(sharpnessValue));
    sharpnessSlider->getProgressEvent()->subscribe([this](float value) {
        Settings::instance().set_sharpness(value);
        sharpnessHeader->setSubtitle(getSharpnessText(value));
    });
    sharpnessSlider->setProgress(sharpnessValue);
    updateSharpnessVisibility(Settings::instance().clarity_mode());

    auto updateDebandingControls = [this](bool enabled) {
        updateStrengthControl(
            debandingButton, enabled,
            getDebandingStrengthText(Settings::instance().debanding_strength()));
    };

    debandingButton->init(
        "settings/debanding"_i18n, Settings::instance().debanding(),
        [updateDebandingControls](bool value) {
            Settings::instance().set_debanding(value);
            updateDebandingControls(value);
        });
    const float debandingStrength = Settings::instance().debanding_strength();
    debandingButton->getProgressEvent()->subscribe([this](float value) {
        const float strength = sliderProgressToDebandingStrength(value);
        Settings::instance().set_debanding_strength(strength);
        updateStrengthControl(debandingButton, Settings::instance().debanding(),
                              getDebandingStrengthText(strength));
    });
    debandingButton->setProgress(debandingStrengthToSliderProgress(debandingStrength));
    updateDebandingControls(Settings::instance().debanding());

    upscalingButton->init(
        "settings/upscaling"_i18n, Settings::instance().upscaling(),
        [](bool value) { Settings::instance().set_upscaling(value); });

    framePacingModeButton->init(
        "settings/frame_pacing_mode"_i18n,
        {"settings/frame_pacing_low_latency"_i18n,
         "settings/frame_pacing_smooth"_i18n},
        static_cast<int>(Settings::instance().frame_pacing_mode()),
        [](int selected) {
            const auto mode = static_cast<FramePacingMode>(selected);
            Settings::instance().set_frame_pacing_mode(mode);
            AVFrameHolder::instance().setLowLatencyMode(
                mode == FramePacingMode::ULTRA_LOW_LATENCY);
        });

    onscreenLogButton->init(
        "streaming/show_logs"_i18n,
        Settings::instance().write_log(), [](bool value) {
            Settings::instance().set_write_log(value);
            brls::Application::enableDebuggingView(value);
        });

    debugButton->init(
        "settings/stream_stats"_i18n,
        {"hints/off"_i18n, "settings/stream_stats_compact"_i18n,
         "settings/stream_stats_detailed"_i18n},
        (int)Settings::instance().stream_stats_mode(),
        [](int selected) {
            Settings::instance().set_stream_stats_mode((StreamStatsMode)selected);
        });
}

OptionsTab::~OptionsTab() { Settings::instance().save(); }

std::string
OptionsTab::getTextFromButtons(std::vector<ControllerButton> buttons) {
    std::string buttonsText;
    if (!buttons.empty()) {
        for (size_t i = 0; i < buttons.size(); i++) {
            buttonsText += brls::Hint::getKeyIcon(buttons[i], true);
            if (i < buttons.size() - 1)
                buttonsText += " + ";
        }
    } else {
        buttonsText = "hints/off"_i18n;
    }
    return buttonsText;
}

NVGcolor
OptionsTab::getColorFromButtons(const std::vector<brls::ControllerButton>& buttons) {
    Theme theme = Application::getTheme();
    return buttons.empty() ? theme["brls/text_disabled"]
                           : theme["brls/list/listItem_value_color"];
}

void OptionsTab::setupButtonsSelectorCell(
    brls::DetailCell* cell, const std::vector<ControllerButton>& buttons) {
    cell->setDetailText(getTextFromButtons(buttons));
    cell->setDetailTextColor(getColorFromButtons(buttons));
}
