//
//  settings_tab.cpp
//  Moonlight
//
//  Created by XITRIX on 26.05.2021.
//

#include <borealis/platforms/switch/switch_input.hpp>

#include "settings_tab.hpp"
#include "MouseScrollSettings.hpp"
#include "Settings.hpp"
#include "SystemButtonSettings.hpp"
#include "button_selecting_dialog.hpp"
#include "halfcon_mapping_view.hpp"
#include "helper.hpp"
#include "mapping_layout_editor.hpp"
#include <algorithm>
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

using namespace brls::literals;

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

SettingsTab::SettingsTab() {
    // Inflate the tab from the XML file
    this->inflateFromXMLRes("xml/tabs/settings.xml");

    std::vector<std::string> resolutions = {
        "settings/resolution_native"_i18n,
        "360p",
        "480p",
        "540p",
        "720p (1280x720)",
        "900p (1600x900)",
        "1080p (1920x1080)",
    };
    resolution->setText("settings/resolution"_i18n);
    resolution->setData(resolutions);
    switch (Settings::instance().resolution()) {
        GET_SETTINGS(resolution, -1, 0);
        GET_SETTINGS(resolution, 360, 1);
        GET_SETTINGS(resolution, 480, 2);
        GET_SETTINGS(resolution, 540, 3);
        GET_SETTINGS(resolution, 720, 4);
        GET_SETTINGS(resolution, 900, 5);
        GET_SETTINGS(resolution, 1080, 6);
        default:
            resolution->setSelection(4);
            break;
    }

    std::vector<std::string> nativeResolutionScales = {
        "0.5x", "0.75x", "1.0x", "2.0x",
    };
    resolutionScale->setText("settings/resolution_scale"_i18n);
    resolutionScale->setData(nativeResolutionScales);
    switch (Settings::instance().native_resolution_scale()) {
        GET_SETTINGS(resolutionScale, 50, 0);
        GET_SETTINGS(resolutionScale, 75, 1);
        GET_SETTINGS(resolutionScale, 100, 2);
        GET_SETTINGS(resolutionScale, 200, 3);
        default:
            resolutionScale->setSelection(2);
            break;
    }
    resolutionScale->getEvent()->subscribe([](int selected) {
        switch (selected) {
            SET_SETTING(0, set_native_resolution_scale(50));
            SET_SETTING(1, set_native_resolution_scale(75));
            SET_SETTING(2, set_native_resolution_scale(100));
            SET_SETTING(3, set_native_resolution_scale(200));
            DEFAULT;
        }
    });

    auto updateSharpnessVisibility = [this](ClarityMode mode) {
        const auto visibility =
            mode == ClarityMode::OFF ? brls::Visibility::GONE
                                     : brls::Visibility::VISIBLE;
        sharpnessHeader->setVisibility(visibility);
        sharpnessSlider->setVisibility(visibility);
    };

    clarityMode->init(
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
            debanding, enabled,
            getDebandingStrengthText(Settings::instance().debanding_strength()));
    };

    debanding->init("settings/debanding"_i18n, Settings::instance().debanding(),
                    [updateDebandingControls](bool value) {
                        Settings::instance().set_debanding(value);
                        updateDebandingControls(value);
                    });
    const float debandingStrength = Settings::instance().debanding_strength();
    debanding->getProgressEvent()->subscribe([this](float value) {
        const float strength = sliderProgressToDebandingStrength(value);
        Settings::instance().set_debanding_strength(strength);
        updateStrengthControl(debanding, Settings::instance().debanding(),
                              getDebandingStrengthText(strength));
    });
    debanding->setProgress(debandingStrengthToSliderProgress(debandingStrength));
    updateDebandingControls(Settings::instance().debanding());

    upscaling->init("settings/upscaling"_i18n, Settings::instance().upscaling(),
                    [](bool value) { Settings::instance().set_upscaling(value); });

    auto updateNativeResolutionScaleVisibility = [this]() {
        resolutionScale->setVisibility(
            resolution->getSelection() == 0 ? brls::Visibility::VISIBLE
                                            : brls::Visibility::GONE);
    };
    updateNativeResolutionScaleVisibility();

    resolution->getEvent()->subscribe([updateNativeResolutionScaleVisibility](int selected) {
        switch (selected) {
            SET_SETTING(0, set_resolution(-1));
            SET_SETTING(1, set_resolution(360));
            SET_SETTING(2, set_resolution(480));
            SET_SETTING(3, set_resolution(540));
            SET_SETTING(4, set_resolution(720));
            SET_SETTING(5, set_resolution(900));
            SET_SETTING(6, set_resolution(1080));
            DEFAULT;
        }
        updateNativeResolutionScaleVisibility();
    });

    std::vector<std::string> fpss = {
        "30",
        "40",
        "60",
    };
    fps->setText("settings/fps"_i18n);
    fps->setData(fpss);
    switch (Settings::instance().fps()) {
        GET_SETTINGS(fps, 30, 0);
        GET_SETTINGS(fps, 40, 1);
        GET_SETTINGS(fps, 60, 2);
        default:
            fps->setSelection(2);
            break;
    }
    fps->getEvent()->subscribe([](int selected) {
        switch (selected) {
            SET_SETTING(0, set_fps(30));
            SET_SETTING(1, set_fps(40));
            SET_SETTING(2, set_fps(60));
            DEFAULT;
        }
    });

    // HEVC is the primary recommended codec on Switch 1 NVDEC.
    std::vector<VideoCodec> supportedCodecs = {
        H265,
        H264,
    };
    std::vector<std::string> supportedCodecNames;
    for (VideoCodec candidate : supportedCodecs) {
        supportedCodecNames.push_back(getVideoCodecName(candidate));
    }

    auto it = std::find(supportedCodecs.begin(), supportedCodecs.end(),
                        Settings::instance().video_codec());
    int selectedCodec =
        it != supportedCodecs.end() ? static_cast<int>(it - supportedCodecs.begin()) : 0;

    codec->init("settings/video_codec"_i18n, supportedCodecNames, selectedCodec,
                [supportedCodecs](int selected) {
                    Settings::instance().set_video_codec(supportedCodecs[selected]);
                });

    const float mbpsMaxLimit = 100000;
    const float limitOffset = 500;
    const float limit = mbpsMaxLimit - limitOffset;

    float progress = (Settings::instance().bitrate() - limitOffset) / limit;
    slider->getProgressEvent()->subscribe([this, limitOffset, limit](float value) {
        int bitrate = static_cast<int>(value * limit + limitOffset);
        float fbitrate = bitrate / 1000.0f;
        std::stringstream stream;
        stream << std::fixed << std::setprecision(1) << fbitrate;
        header->setSubtitle(stream.str() + " Mbps");
        Settings::instance().set_bitrate(bitrate);
    });
    slider->setProgress(progress);

    framePacingMode->init(
        "settings/frame_pacing_mode"_i18n,
        {"settings/frame_pacing_low_latency"_i18n,
         "settings/frame_pacing_smooth"_i18n},
        static_cast<int>(Settings::instance().frame_pacing_mode()),
        [](int selected) {
            Settings::instance().set_frame_pacing_mode(
                static_cast<FramePacingMode>(selected));
        });

    vsync->init("settings/vsync"_i18n, Settings::instance().vsync(),
                [](bool value) {
                    Settings::instance().set_vsync(value);
                    Settings::instance().save();
                });

    streamEncryption->init(
        "settings/stream_encryption"_i18n,
        Settings::instance().stream_encryption(),
        [](bool value) { Settings::instance().set_stream_encryption(value); });

    optimal->init("settings/usops"_i18n, Settings::instance().sops(),
                  [](bool value) { Settings::instance().set_sops(value); });

    pcAudio->init("settings/paop"_i18n, Settings::instance().play_audio(),
                  [](bool value) { Settings::instance().set_play_audio(value); });

    controllerTypeSelector->init(
        "settings/controller_type"_i18n,
        {"settings/controller_type_xbox"_i18n,
         "settings/controller_type_playstation"_i18n},
        static_cast<int>(Settings::instance().controller_type()),
        [](int selected) {
            Settings::instance().set_controller_type(
                static_cast<ControllerType>(selected));
            Settings::instance().save();
        });

    swapUi->init("settings/swap_ui"_i18n, Settings::instance().swap_ui_keys(),
                 [](bool value) {
                     Settings::instance().set_swap_ui_keys(value);
                     brls::async([value] {
                         brls::sync([value] {
                             brls::Application::setSwapInputKeys(value);
                         });
                     });
                 });

    std::vector<std::string> layouts;
    for (const KeyMappingLayout& layout : *Settings::instance().get_mapping_laouts())
        layouts.push_back(layout.title);
    layouts.push_back("settings/keys_mapping_create_new"_i18n);

    swapGame->setText("settings/keys_mapping_title"_i18n);
    halfconMapping->setText("halfcon/title"_i18n);
    halfconMapping->registerClickAction([this](View*) {
        this->present(new HalfConMappingView());
        return true;
    });
    swapGame->setDetailTextColor(Application::getTheme()["brls/list/listItem_value_color"]);
    swapGame->setDetailText(layouts[Settings::instance().get_current_mapping_layout()]);

    swapGame->registerClickAction([this](View* view) {
        (void)view;
        auto layouts = *Settings::instance().get_mapping_laouts();
        int current = Settings::instance().get_current_mapping_layout();

        std::vector<std::string> layoutTexts;
        for (const KeyMappingLayout& layout : layouts)
            layoutTexts.push_back(layout.title);
        layoutTexts.push_back("settings/keys_mapping_create_new"_i18n);

        Dropdown* dropdown = new Dropdown(
            swapGame->title->getFullText(), layoutTexts,
            [this, layoutTexts](int selected) {
                if (selected <
                    static_cast<int>(Settings::instance().get_mapping_laouts()->size())) {
                    Settings::instance().set_current_mapping_layout(selected);
                    swapGame->setDetailText(layoutTexts[selected]);
                }
            },
            Settings::instance().get_current_mapping_layout(),
            [this](int selected) {
                if (static_cast<int>(Settings::instance().get_mapping_laouts()->size()) ==
                    selected) {
                    KeyMappingLayout layout;
                    layout.title = "settings/keys_mapping_new_title"_i18n;
                    layout.editable = true;
                    Settings::instance().get_mapping_laouts()->push_back(layout);
                    Settings::instance().set_current_mapping_layout(selected);
                    swapGame->setDetailText(layout.title);

                    MappingLayoutEditor* editor =
                        new MappingLayoutEditor(selected, [this] {
                            auto currentLayout =
                                Settings::instance().get_mapping_laouts()->at(
                                    Settings::instance().get_current_mapping_layout());
                            this->swapGame->setDetailText(currentLayout.title);
                        });
                    this->present(editor);
                }
            });

        dropdown->registerAction(
            "common/edit"_i18n, BUTTON_Y, [this, dropdown](View* v) {
                (void)v;
                Application::popActivity(
                    brls::TransitionAnimation::FADE, [this, dropdown]() {
                        RecyclerCell* cell = dynamic_cast<RecyclerCell*>(
                            dropdown->getDefaultFocus());
                        if (cell) {
                            int index = cell->getIndexPath().row;
                            MappingLayoutEditor* editor =
                                new MappingLayoutEditor(index, [this] {
                                    auto currentLayout =
                                        Settings::instance()
                                            .get_mapping_laouts()
                                            ->at(Settings::instance()
                                                     .get_current_mapping_layout());
                                    this->swapGame->setDetailText(currentLayout.title);
                                });
                            this->present(editor);
                        }
                    });
                return true;
            });
        dropdown->setActionAvailable(
            BUTTON_Y, current < static_cast<int>(layouts.size()) &&
                          layouts[current].editable);

        dropdown->getCellFocusDidChangeEvent()->subscribe(
            [dropdown](RecyclerCell* cell) {
                auto layoutsPtr = Settings::instance().get_mapping_laouts();
                int index = cell->getIndexPath().row;
                int layoutsCount = static_cast<int>(layoutsPtr->size());
                dropdown->setActionAvailable(
                    BUTTON_Y,
                    index < layoutsCount && layoutsPtr->at(index).editable);
            });

        Application::pushActivity(new Activity(dropdown));
        return true;
    });

    deadzoneStickLeft->setText("settings/deadzone/stick_left"_i18n);
    deadzoneStickRight->setText("settings/deadzone/stick_right"_i18n);

    updateDeadZoneItems();

    deadzoneStickLeft->registerClickAction([this](View* view) {
        (void)view;
        int currentValue = int(Settings::instance().get_deadzone_stick_left() * 100);
        bool res = Application::getImeManager()->openForNumber(
            [&](long number) {
                Settings::instance().set_deadzone_stick_left(float(number) / 100.f);
                this->updateDeadZoneItems();
            },
            "settings/deadzone/stick_left"_i18n,
            "settings/deadzone/input_hint"_i18n, 2,
            currentValue > 0 ? std::to_string(currentValue) : "", "", "", 0);

        if (!res) {
            Settings::instance().set_deadzone_stick_left(0);
            this->updateDeadZoneItems();
        }

        return true;
    });

    deadzoneStickRight->registerClickAction([this](View* view) {
        (void)view;
        int currentValue = int(Settings::instance().get_deadzone_stick_right() * 100);
        bool res = Application::getImeManager()->openForNumber(
            [&](long number) {
                Settings::instance().set_deadzone_stick_right(float(number) / 100.f);
                this->updateDeadZoneItems();
            },
            "settings/deadzone/stick_right"_i18n,
            "settings/deadzone/input_hint"_i18n, 2,
            currentValue > 0 ? std::to_string(currentValue) : "", "", "", 0);

        if (!res) {
            Settings::instance().set_deadzone_stick_right(0);
            this->updateDeadZoneItems();
        }

        return true;
    });

    float rumbleForceProgress = Settings::instance().get_rumble_force();
    rumbleForceSlider->getProgressEvent()->subscribe([this](float value) {
        std::stringstream stream;
        stream << std::fixed << std::setprecision(1) << int(value * 100);
        rumbleForceHeader->setSubtitle(stream.str() + "%");
        Settings::instance().set_rumble_force(value);
    });
    rumbleForceSlider->setProgress(rumbleForceProgress);

    swapStickToDpad->init(
        "settings/swap_stick_to_dpad"_i18n,
        Settings::instance().swap_joycon_stick_to_dpad(),
        [](bool value) { Settings::instance().set_swap_joycon_stick_to_dpad(value); });

    zeroDelayCombos->init(
        "settings/zero_delay_combos"_i18n,
        Settings::instance().zero_delay_combos(),
        [](bool value) {
            Settings::instance().set_zero_delay_combos(value);
            Settings::instance().save();
        });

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

    overlayBySystemButton->init(
        "settings/use_system_button"_i18n,
        systemButtonOptions(),
        (int)Settings::instance().get_overlay_system_button(), [this](int value) {
            if (value != 0 && Settings::instance().get_guide_system_button() == (ButtonOverrideType)value) {
                brls::sync([]() {
                    showError("settings/system_button_duplication_error"_i18n, []() {});
                });
                overlayBySystemButton->setSelection(
                    (int)Settings::instance().get_overlay_system_button(), true);
                return;
            }

            Settings::instance().set_overlay_system_button((ButtonOverrideType)value);

            auto c = Settings::instance().get_overlay_system_button() == ButtonOverrideType::NONE
                         ? Application::getTheme()["brls/text_disabled"]
                         : Application::getTheme()["brls/accent"];
            overlayBySystemButton->setDetailTextColor(c);
        });
    color = Settings::instance().get_overlay_system_button() == ButtonOverrideType::NONE
                ? Application::getTheme()["brls/text_disabled"]
                : Application::getTheme()["brls/accent"];
    overlayBySystemButton->setDetailTextColor(color);

    overlayTime->init(
        "settings/overlay_time"_i18n,
        {"settings/overlay_zero_time"_i18n, "1", "2", "3", "4", "5"},
        Settings::instance().overlay_options().holdTime, [](int value) {
            auto options = Settings::instance().overlay_options();
            options.holdTime = value;
            Settings::instance().set_overlay_options(options);
        });

    overlayButtons->setText("settings/overlay_buttons"_i18n);
    setupButtonsSelectorCell(overlayButtons,
                             Settings::instance().overlay_options().buttons);
    overlayButtons->registerClickAction([this](View* view) {
        (void)view;
        ButtonSelectingDialog* dialog = ButtonSelectingDialog::create(
            "settings/overlay_setup_message"_i18n, [this](auto buttons) {
                if (buttons.empty())
                    return;

                auto options = Settings::instance().overlay_options();
                options.buttons = buttons;
                Settings::instance().set_overlay_options(options);
                setupButtonsSelectorCell(overlayButtons, buttons);
            });

        dialog->open();
        return true;
    });

    mouseInputTime->init(
        "settings/overlay_time"_i18n,
        {"settings/overlay_zero_time"_i18n, "1", "2", "3", "4", "5"},
        Settings::instance().mouse_input_options().holdTime, [](int value) {
            auto options = Settings::instance().mouse_input_options();
            options.holdTime = value;
            Settings::instance().set_mouse_input_options(options);
        });

    mouseInputButtons->setText("settings/overlay_buttons"_i18n);
    setupButtonsSelectorCell(
        mouseInputButtons, Settings::instance().mouse_input_options().buttons);
    mouseInputButtons->registerClickAction([this](View* view) {
        (void)view;
        ButtonSelectingDialog* dialog = ButtonSelectingDialog::create(
            "settings/mouse_input_setup_message"_i18n, [this](auto buttons) {
                auto options = Settings::instance().mouse_input_options();
                options.buttons = buttons;
                Settings::instance().set_mouse_input_options(options);
                setupButtonsSelectorCell(mouseInputButtons, buttons);
            });

        dialog->open();
        return true;
    });

    disconnectTime->init(
        "settings/disconnect_time"_i18n,
        {"settings/overlay_zero_time"_i18n, "1", "2", "3", "4", "5"},
        Settings::instance().disconnect_options().holdTime, [](int value) {
            auto options = Settings::instance().disconnect_options();
            options.holdTime = value;
            Settings::instance().set_disconnect_options(options);
        });

    disconnectButtons->setText("settings/overlay_buttons"_i18n);
    setupButtonsSelectorCell(
        disconnectButtons, Settings::instance().disconnect_options().buttons);
    disconnectButtons->registerClickAction([this](View*) {
        ButtonSelectingDialog* dialog = ButtonSelectingDialog::create(
            "settings/disconnect_setup_message"_i18n, [this](auto buttons) {
                auto options = Settings::instance().disconnect_options();
                options.buttons = buttons;
                Settings::instance().set_disconnect_options(options);
                setupButtonsSelectorCell(disconnectButtons, buttons);
            });

        dialog->open();
        return true;
    });

    std::vector<std::string> keyboardTypes = {
        "settings/keyboard_compact"_i18n, "settings/keyboard_fullsized"_i18n};
    keyboardType->setText("settings/keyboard_type"_i18n);
    keyboardType->setData(keyboardTypes);
    switch (Settings::instance().get_keyboard_type()) {
        GET_SETTINGS(keyboardType, COMPACT, 0);
        GET_SETTINGS(keyboardType, FULLSIZED, 1);
        DEFAULT;
    }
    keyboardType->getEvent()->subscribe([](int selected) {
        switch (selected) {
            SET_SETTING(0, set_keyboard_type(COMPACT));
            SET_SETTING(1, set_keyboard_type(FULLSIZED));
            DEFAULT;
        }
    });

    std::vector<std::string> keyboardFingersOptions = {
        "3", "4", "5", "hints/off"_i18n};
    keyboardFingers->setText("settings/keyboard_fingers"_i18n);
    keyboardFingers->setData(keyboardFingersOptions);
    switch (Settings::instance().get_keyboard_fingers()) {
        GET_SETTINGS(keyboardFingers, 3, 0);
        GET_SETTINGS(keyboardFingers, 4, 1);
        GET_SETTINGS(keyboardFingers, 5, 2);
        GET_SETTINGS(keyboardFingers, -1, 3);
        DEFAULT;
    }
    keyboardFingers->getEvent()->subscribe([](int selected) {
        switch (selected) {
            SET_SETTING(0, set_keyboard_fingers(3));
            SET_SETTING(1, set_keyboard_fingers(4));
            SET_SETTING(2, set_keyboard_fingers(5));
            SET_SETTING(3, set_keyboard_fingers(-1));
            DEFAULT;
        }
    });

    volumeAmplification->init(
        "settings/volume_amplification"_i18n,
        Settings::instance().get_volume_amplification(), [](auto value) {
            Settings::instance().set_volume_amplification(value);

            if (!value && Settings::instance().get_volume() > 100)
                Settings::instance().set_volume(100);
        });

    touchscreenMouseMode->init(
        "settings/touchscreen_mouse_mode"_i18n,
        Settings::instance().touchscreen_mouse_mode(),
        [](bool value) { Settings::instance().set_touchscreen_mouse_mode(value); });

    swapMouseKeys->init(
        "settings/swap_mouse_keys"_i18n,
        Settings::instance().swap_mouse_keys(),
        [](bool value) { Settings::instance().set_swap_mouse_keys(value); });

    swapMouseScroll->init(
        "settings/swap_mouse_scroll"_i18n,
        Settings::instance().swap_mouse_scroll(),
        [](bool value) { Settings::instance().set_swap_mouse_scroll(value); });

    float mouseProgress =
        (Settings::instance().get_mouse_speed_multiplier() / 100.0f);
    mouseSpeedSlider->getProgressEvent()->subscribe([this](float value) {
        float multiplier = value * 1.5f + 0.5f;
        std::stringstream stream;
        stream << std::fixed << std::setprecision(1) << multiplier;
        mouseSpeedHeader->setSubtitle("x" + stream.str());
        Settings::instance().set_mouse_speed_multiplier(static_cast<int>(value * 100));
    });
    mouseSpeedSlider->setProgress(mouseProgress);
    setupMouseScrollSettings(mouseScrollHeader, mouseScrollSlider);

    writeLog->init("settings/debugging_view"_i18n,
                   Settings::instance().write_log(), [](bool value) {
                       Settings::instance().set_write_log(value);
                       brls::Application::enableDebuggingView(value);
                   });

    streamStats->init("settings/stream_stats"_i18n,
                      {"hints/off"_i18n, "settings/stream_stats_compact"_i18n,
                       "settings/stream_stats_detailed"_i18n},
                      (int)Settings::instance().stream_stats_mode(),
                      [](int selected) {
                          Settings::instance().set_stream_stats_mode(
                              (StreamStatsMode)selected);
                      });
}

void SettingsTab::willAppear(bool resetState) {
    Box::willAppear(resetState);
    mouseSpeedSlider->setProgress(Settings::instance().get_mouse_speed_multiplier() / 100.0f);
    refreshMouseScrollSettings(mouseScrollSlider);
}

void SettingsTab::updateDeadZoneItems() {
    if (Settings::instance().get_deadzone_stick_left() > 0) {
        deadzoneStickLeft->setDetailTextColor(Application::getTheme()["brls/list/listItem_value_color"]);
        deadzoneStickLeft->setDetailText(fmt::format("{}%", int(Settings::instance().get_deadzone_stick_left() * 100.f)));
    } else {
        deadzoneStickLeft->setDetailTextColor(Application::getTheme()["brls/text_disabled"]);
        deadzoneStickLeft->setDetailText("hints/off"_i18n);
    }

    if (Settings::instance().get_deadzone_stick_right() > 0) {
        deadzoneStickRight->setDetailTextColor(Application::getTheme()["brls/list/listItem_value_color"]);
        deadzoneStickRight->setDetailText(fmt::format("{}%", int(Settings::instance().get_deadzone_stick_right() * 100.f)));
    } else {
        deadzoneStickRight->setDetailTextColor(Application::getTheme()["brls/text_disabled"]);
        deadzoneStickRight->setDetailText("hints/off"_i18n);
    }
}

void SettingsTab::setupButtonsSelectorCell(
    brls::DetailCell* cell, std::vector<ControllerButton> buttons) {
    cell->setDetailText(getTextFromButtons(buttons));
    cell->setDetailTextColor(getColorFromButtons(buttons));
}

std::string
SettingsTab::getTextFromButtons(std::vector<ControllerButton> buttons) {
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
SettingsTab::getColorFromButtons(std::vector<brls::ControllerButton> buttons) {
    Theme theme = Application::getTheme();
    return buttons.empty() ? theme["brls/text_disabled"]
                           : theme["brls/list/listItem_value_color"];
}

SettingsTab::~SettingsTab() { Settings::instance().save(); }

brls::View* SettingsTab::create() { return new SettingsTab(); }
