#pragma once

#include "Singleton.hpp"
#include <array>
#include <borealis.hpp>
#include <borealis/platforms/switch/half_joycon_mapping.hpp>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

enum VideoCodec : int { H264, H265 };
std::string getVideoCodecName(VideoCodec codec);

enum UpscalingMode : int { UPSCALING_OFF, UPSCALING_FSR1 };

enum AudioBackend : int { AUDREN };

enum KeyboardType : int { COMPACT, FULLSIZED };

enum class ButtonOverrideType : int { NONE, SCREENSHOT, HOME };

enum class StreamStatsMode : int { OFF, COMPACT, DETAILED };

enum class ClarityMode : int { OFF = 0, BALANCED = 1, CRISP = 2 };

enum class FramePacingMode : int { ULTRA_LOW_LATENCY = 0, SMOOTH = 1 };

enum class ControllerType : int { XBOX = 0, PLAYSTATION = 1 };

struct KeyMappingLayout {
    std::string title;
    bool editable;
    std::map<int, int> mapping;
};

struct KeyComboOptions {
    int holdTime;
    std::vector<brls::ControllerButton> buttons;
};

struct App {
    std::string name;
    int app_id;
};

struct Host {
    std::string address;
    std::string remoteAddress;
    std::string hostname;
    std::string mac;
    std::string serverCert;
    std::vector<App> favorites;

    [[nodiscard]] std::vector<std::string> connection_addresses() const {
        std::vector<std::string> addresses;
        if (!address.empty())
            addresses.push_back(address);
        if (!remoteAddress.empty() && remoteAddress != address)
            addresses.push_back(remoteAddress);
        return addresses;
    }

    [[nodiscard]] std::string preferred_address() const {
        return !address.empty() ? address : remoteAddress;
    }

    [[nodiscard]] bool has_address(const std::string& value) const {
        return !value.empty() &&
               (address == value || remoteAddress == value);
    }
};

inline bool hosts_match(const Host& lhs, const Host& rhs) {
    if (!lhs.mac.empty() && !rhs.mac.empty())
        return lhs.mac == rhs.mac;

    for (const auto& address : lhs.connection_addresses()) {
        if (rhs.has_address(address))
            return true;
    }

    return false;
}

class Settings : public Singleton<Settings> {
  public:
    [[nodiscard]] std::string working_dir() const { return m_working_dir; }

    void set_working_dir(const std::string& working_dir);

    [[nodiscard]] std::string launch_path() const { return m_launch_path; }
    void set_launch_path(const std::string& launch_path) { m_launch_path = launch_path; }

    [[nodiscard]] std::string key_dir() const { return m_key_dir; }

    [[nodiscard]] std::string boxart_dir() const { return m_boxart_dir; }

    [[nodiscard]] std::string log_path() const { return m_log_path; }

    [[nodiscard]] std::string gamepad_mapping_path() const { return m_gamepad_mapping_path; }

    [[nodiscard]] std::vector<Host> hosts() const { return m_hosts; }

    void add_host(const Host& host);
    void remove_host(const Host& host);

    void add_favorite(const Host& host, const App& app);
    void remove_favorite(const Host& host, int app_id);
    bool is_favorite(const Host& host, int app_id);
    bool has_any_favorite();

    [[nodiscard]] int resolution() const { return m_resolution; }
    void set_resolution(int resolution) { m_resolution = resolution; }

    [[nodiscard]] int native_resolution_scale() const {
        return m_native_resolution_scale;
    }
    void set_native_resolution_scale(int native_resolution_scale) {
        switch (native_resolution_scale) {
        case 50:
        case 75:
        case 100:
        case 200:
            m_native_resolution_scale = native_resolution_scale;
            break;
        default:
            m_native_resolution_scale = 100;
            break;
        }
    }

    [[nodiscard]] int fps() const { return m_fps; }
    void set_fps(int fps) { m_fps = fps; }

    [[nodiscard]] VideoCodec video_codec() const { return m_video_codec; }
    void set_video_codec(VideoCodec video_codec) {
        m_video_codec = (video_codec == H264 || video_codec == H265) ? video_codec : H265;
    }

    [[nodiscard]] AudioBackend audio_backend() const { return AUDREN; }
    void set_audio_backend(AudioBackend) { m_audio_backend = AUDREN; }

    [[nodiscard]] int bitrate() const { return m_bitrate; }
    void set_bitrate(int bitrate) { m_bitrate = bitrate; }

    [[nodiscard]] bool stream_encryption() const { return m_stream_encryption; }
    void set_stream_encryption(bool enabled) { m_stream_encryption = enabled; }

    [[nodiscard]] FramePacingMode frame_pacing_mode() const { return m_frame_pacing_mode; }
    void set_frame_pacing_mode(FramePacingMode mode) {
        m_frame_pacing_mode = (mode == FramePacingMode::SMOOTH)
                                  ? FramePacingMode::SMOOTH
                                  : FramePacingMode::ULTRA_LOW_LATENCY;
    }
    [[nodiscard]] bool ultra_low_latency() const {
        return m_frame_pacing_mode == FramePacingMode::ULTRA_LOW_LATENCY;
    }
    [[nodiscard]] int frames_queue_size() const {
        return ultra_low_latency() ? 1 : 3;
    }

    [[nodiscard]] bool vsync() const { return m_vsync; }
    void set_vsync(bool value) { m_vsync = value; }

    [[nodiscard]] ClarityMode clarity_mode() const { return m_clarity_mode; }
    void set_clarity_mode(ClarityMode mode) {
        if (mode == ClarityMode::OFF || mode == ClarityMode::BALANCED ||
            mode == ClarityMode::CRISP) {
            m_clarity_mode = mode;
        } else {
            m_clarity_mode = ClarityMode::BALANCED;
        }
    }

    [[nodiscard]] float sharpness() const {
        return static_cast<float>(m_sharpness) / 100.0f;
    }
    void set_sharpness(float strength) {
        if (strength < 0.0f)
            strength = 0.0f;
        else if (strength > 1.0f)
            strength = 1.0f;

        m_sharpness = static_cast<int>(strength * 100.0f + 0.5f);
    }

    [[nodiscard]] bool debanding() const { return m_debanding; }
    void set_debanding(bool enabled) { m_debanding = enabled; }

    [[nodiscard]] float debanding_strength() const {
        return static_cast<float>(m_debanding_strength);
    }
    void set_debanding_strength(float strength) {
        if (strength < 1.0f)
            strength = 1.0f;
        else if (strength > 10.0f)
            strength = 10.0f;

        m_debanding_strength = static_cast<int>(strength + 0.5f);
    }

    [[nodiscard]] bool upscaling() const { return m_upscaling_mode != UPSCALING_OFF; }
    void set_upscaling(bool upscaling) {
        m_upscaling_mode = upscaling ? UPSCALING_FSR1 : UPSCALING_OFF;
    }
    [[nodiscard]] UpscalingMode upscaling_mode() const { return m_upscaling_mode; }
    void set_upscaling_mode(UpscalingMode mode) {
        m_upscaling_mode = mode == UPSCALING_OFF ? UPSCALING_OFF : UPSCALING_FSR1;
    }

    [[nodiscard]] bool click_by_tap() const { return m_click_by_tap; }
    void set_click_by_tap(bool click_by_tap) { m_click_by_tap = click_by_tap; }

    void set_sops(bool sops) { m_sops = sops; }
    [[nodiscard]] bool sops() const { return m_sops; }

    void set_play_audio(bool play_audio) { m_play_audio = play_audio; }
    [[nodiscard]] bool play_audio() const { return m_play_audio; }

    void set_write_log(bool write_log) { m_write_log = write_log; }
    [[nodiscard]] bool write_log() const { return m_write_log; }

    void set_stream_stats_mode(StreamStatsMode mode) { m_stream_stats_mode = mode; }
    [[nodiscard]] StreamStatsMode stream_stats_mode() const { return m_stream_stats_mode; }

    void set_swap_ui_keys(bool swap_ui_keys) { m_swap_ui_keys = swap_ui_keys; }
    [[nodiscard]] bool swap_ui_keys() const { return m_swap_ui_keys; }

    [[nodiscard]] ControllerType controller_type() const { return m_controller_type; }
    void set_controller_type(ControllerType type) {
        m_controller_type = (type == ControllerType::PLAYSTATION)
                                ? ControllerType::PLAYSTATION
                                : ControllerType::XBOX;
    }

    void set_swap_joycon_stick_to_dpad(bool value) { m_swap_joycon_stick_to_dpad = value; }
    [[nodiscard]] bool swap_joycon_stick_to_dpad() const { return m_swap_joycon_stick_to_dpad; }

    void set_zero_delay_combos(bool value) { m_zero_delay_combos = value; }
    [[nodiscard]] bool zero_delay_combos() const { return m_zero_delay_combos; }

    void set_swap_mouse_keys(bool swap_mouse_keys) { m_swap_mouse_keys = swap_mouse_keys; }
    [[nodiscard]] bool touchscreen_mouse_mode() const { return m_touchscreen_mouse_mode; }

    void set_touchscreen_mouse_mode(bool touchscreen_mouse_mode) { m_touchscreen_mouse_mode = touchscreen_mouse_mode; }
    [[nodiscard]] bool swap_mouse_keys() const { return m_swap_mouse_keys; }

    void set_swap_mouse_scroll(bool swap_mouse_scroll) { m_swap_mouse_scroll = swap_mouse_scroll; }
    [[nodiscard]] bool swap_mouse_scroll() const { return m_swap_mouse_scroll; }

    void set_guide_key_options(KeyComboOptions options) { m_guide_key_options = std::move(options); }
    [[nodiscard]] const KeyComboOptions& guide_key_options() const { return m_guide_key_options; }

    void set_overlay_options(KeyComboOptions options) { m_overlay_options = std::move(options); }
    [[nodiscard]] const KeyComboOptions& overlay_options() const { return m_overlay_options; }

    void set_mouse_input_options(KeyComboOptions options) { m_mouse_input_options = std::move(options); }
    [[nodiscard]] const KeyComboOptions& mouse_input_options() const { return m_mouse_input_options; }

    void set_disconnect_options(KeyComboOptions options) { m_disconnect_options = std::move(options); }
    [[nodiscard]] const KeyComboOptions& disconnect_options() const { return m_disconnect_options; }

    void set_volume_amplification(bool allow) { m_volume_amplification = allow; }
    [[nodiscard]] bool get_volume_amplification() const { return m_volume_amplification; }

    void set_volume(int volume) { m_volume = volume; }
    [[nodiscard]] int get_volume() const { return m_volume; }

    void set_keyboard_type(KeyboardType type) { m_keyboard_type = type; }
    [[nodiscard]] KeyboardType get_keyboard_type() const { return m_keyboard_type; }

    void set_overlay_system_button(ButtonOverrideType type) { m_overlay_system_button = type; }
    [[nodiscard]] ButtonOverrideType get_overlay_system_button() const { return m_overlay_system_button; }

    void set_guide_system_button(ButtonOverrideType type) { m_guide_system_button = type; }
    [[nodiscard]] ButtonOverrideType get_guide_system_button() const { return m_guide_system_button; }

    void set_keyboard_fingers(int fingers) { m_keyboard_fingers = fingers; }
    [[nodiscard]] int get_keyboard_fingers() const { return m_keyboard_fingers; }

    void set_keyboard_locale(int locale) { m_keyboard_locale = locale; }
    [[nodiscard]] int get_keyboard_locale() const { return m_keyboard_locale; }

    void set_rumble_force(float rumble_force) { m_rumble_force = int(rumble_force * 100); }
    [[nodiscard]] float get_rumble_force() const { return float(m_rumble_force) / 100.f; }

    void set_mouse_speed_multiplier(int mouse_speed_multiplier);
    [[nodiscard]] int get_mouse_speed_multiplier() const { return m_mouse_speed_multiplier; }

    void set_mouse_scroll_multiplier(int percent);
    [[nodiscard]] float get_mouse_scroll_multiplier() const { return m_mouse_scroll_multiplier / 100.0f; }

    void set_deadzone_stick_left(float deadzone) { m_deadzone_stick_left = deadzone; }
    [[nodiscard]] float get_deadzone_stick_left() const { return m_deadzone_stick_left; }

    void set_deadzone_stick_right(float deadzone) { m_deadzone_stick_right = deadzone; }
    [[nodiscard]] float get_deadzone_stick_right() const { return m_deadzone_stick_right; }

    int get_current_mapping_layout();
    void set_current_mapping_layout(int layout) { m_current_mapping_layout = layout; }

    const brls::HalfJoyConMapping& get_halfcon_mapping(brls::HalfJoyConSide side) const;
    void set_halfcon_mapping(brls::HalfJoyConSide side, const brls::HalfJoyConMapping& mapping);

    std::vector<KeyMappingLayout>* get_mapping_laouts() { return &m_mapping_laouts; }

    void load();
    void save();

  private:
    std::string m_working_dir;
    std::string m_launch_path;
    std::string m_key_dir;
    std::string m_boxart_dir;
    std::string m_log_path;
    std::string m_gamepad_mapping_path;

    std::vector<Host> m_hosts;
    int m_resolution = 720;
    int m_native_resolution_scale = 100;
    int m_fps = 60;
    VideoCodec m_video_codec = H265;
    AudioBackend m_audio_backend = AUDREN;
    int m_bitrate = 10000;
    bool m_stream_encryption = false;
    FramePacingMode m_frame_pacing_mode = FramePacingMode::ULTRA_LOW_LATENCY;
    bool m_vsync = true;
    ClarityMode m_clarity_mode = ClarityMode::BALANCED;
    int m_sharpness = 30;
    bool m_debanding = true;
    int m_debanding_strength = 3;
    UpscalingMode m_upscaling_mode = UPSCALING_OFF;
    bool m_click_by_tap = false;
    bool m_sops = false;
    bool m_play_audio = false;
    bool m_write_log = false;
    StreamStatsMode m_stream_stats_mode = StreamStatsMode::OFF;
    bool m_swap_ui_keys = false;
    ControllerType m_controller_type = ControllerType::XBOX;
    bool m_swap_joycon_stick_to_dpad = false;
    bool m_zero_delay_combos = false;
    bool m_touchscreen_mouse_mode = false;
    bool m_swap_mouse_keys = false;
    bool m_swap_mouse_scroll = false;
    int m_rumble_force = 100;
    int m_volume = 100;
    KeyboardType m_keyboard_type = COMPACT;
    ButtonOverrideType m_overlay_system_button = ButtonOverrideType::NONE;
    ButtonOverrideType m_guide_system_button = ButtonOverrideType::NONE;
    int m_keyboard_fingers = 3;
    int m_keyboard_locale = 0;
    bool m_volume_amplification = false;
    int m_mouse_speed_multiplier = 34;
    int m_mouse_scroll_multiplier = 100;
    int m_current_mapping_layout = 0;
    std::array<brls::HalfJoyConMapping, 2> m_halfcon_mappings = {
        brls::defaultHalfJoyConMapping(brls::HalfJoyConSide::LEFT),
        brls::defaultHalfJoyConMapping(brls::HalfJoyConSide::RIGHT)
    };
    std::vector<KeyMappingLayout> m_mapping_laouts;
    KeyComboOptions m_guide_key_options {
        .holdTime = 0,
        .buttons  = { },
    };
    KeyComboOptions m_overlay_options {
        .holdTime = 0,
        .buttons  = { brls::ControllerButton::BUTTON_BACK, brls::ControllerButton::BUTTON_START },
    };
    KeyComboOptions m_mouse_input_options{
        .holdTime = 0,
        .buttons = {},
    };
    KeyComboOptions m_disconnect_options{
        .holdTime = 0,
        .buttons = {},
    };

    float m_deadzone_stick_left = 0;
    float m_deadzone_stick_right = 0;

    void loadBaseLayouts();
};
