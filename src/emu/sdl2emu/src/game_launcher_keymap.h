#pragma once

#include <SDL2/SDL.h>
#include <yaml-cpp/yaml.h>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <set>

namespace game_launcher {
inline constexpr const char *keymap_environment = "EKA2L1_KEYMAP";
enum class PadKey { A, B, X, Y, L, R, L2, R2, L3, R3, Start, Select, Up, Down, Left, Right, Count };
struct PhoneKey { const char *name; SDL_Keycode code; };
// Cycle phone keys by keypad order, independently of the default pad bindings.
inline constexpr std::array<PhoneKey, 20> phone_keys{{
    {"0", SDLK_0}, {"1", SDLK_1}, {"2", SDLK_2}, {"3", SDLK_3}, {"4", SDLK_4},
    {"5", SDLK_5}, {"6", SDLK_6}, {"7", SDLK_7}, {"8", SDLK_8}, {"9", SDLK_9},
    {"*键", SDLK_e}, {"#键", SDLK_r},
    {"左软键", SDLK_q}, {"右软键", SDLK_w}, {"确认键", SDLK_RETURN},
    {"上", SDLK_UP}, {"下", SDLK_DOWN}, {"左", SDLK_LEFT}, {"右", SDLK_RIGHT},
    {"未映射", SDLK_UNKNOWN}
}};
inline constexpr std::array<const char *, 16> pad_names{{
    "A", "B", "X", "Y", "L", "R", "L2", "R2", "L3", "R3", "Start", "Select", "Up", "Down", "Left", "Right"
}};
using Keymap = std::array<int, pad_names.size()>;
inline std::string trim_keymap(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}
inline int pad_index(std::string name) {
    if (name == "START") name = "Start";
    if (name == "SELECT") name = "Select";
    for (std::size_t i = 0; i < pad_names.size(); ++i) if (name == pad_names[i]) return int(i);
    return -1;
}
inline int phone_index(std::string name) {
    if (name == "左键") name = "左软键";
    if (name == "右键") name = "右软键";
    if (name == "OK") name = "确认键";
    if (name == "*") name = "*键";
    if (name == "#") name = "#键";
    for (std::size_t i = 0; i < phone_keys.size(); ++i) if (name == phone_keys[i].name) return int(i);
    return -1;
}
inline Keymap default_keymap() {
    const std::array<const char *, pad_names.size()> bindings{{
        "右软键", "5", "确认键", "左软键", "*键", "#键", "1", "3",
        "7", "9", "2", "0", "上", "下", "左", "右"
    }};
    Keymap map{};
    for (std::size_t i = 0; i < bindings.size(); ++i) map[i] = phone_index(bindings[i]);
    return map;
}
// Read both the new physical=phone format and the previous reversed JSON format.
// Missing fields inherit the supplied base; malformed entries never erase other bindings.
inline Keymap load_keymap(const std::filesystem::path &path, Keymap base = default_keymap(), std::string *warning = nullptr) {
    std::ifstream input(path);
    if (!input) {
        std::error_code error;
        if (warning && (std::filesystem::exists(path, error) || error))
            *warning = "无法读取按键文件: " + path.string();
        return base;
    }
    std::string content((std::istreambuf_iterator<char>(input)), {});
    content = trim_keymap(content);
    try {
        auto apply = [&](const std::string &left, const std::string &right, bool legacy) {
            const int pad = pad_index(legacy ? right : left), phone = phone_index(legacy ? left : right);
            if (pad >= 0 && phone >= 0) base[pad] = phone;
            else if (warning) *warning = "按键文件有无效条目，已保留默认映射";
        };
        if (!content.empty() && content.front() == '{') {
            const auto node = YAML::Load(content);
            if (!node.IsMap()) throw std::runtime_error("not a map");
            for (const auto &entry : node) {
                const auto left = entry.first.as<std::string>(), right = entry.second.as<std::string>();
                apply(left, right, pad_index(left) < 0);
            }
        } else {
            std::istringstream lines(content); std::string line;
            while (std::getline(lines, line)) {
                line = trim_keymap(line);
                if (line.empty() || line.front() == '#' || line.front() == ';') continue;
                const auto equal = line.find('=');
                if (equal == std::string::npos) { if (warning) *warning = "按键文件格式有误，应为 掌机按键=模拟器按键"; continue; }
                apply(trim_keymap(line.substr(0, equal)), trim_keymap(line.substr(equal + 1)), false);
            }
        }
    } catch (const std::exception &) {
        if (warning) *warning = "无法解析按键文件，已保留默认映射";
    }
    return base;
}
inline std::string keymap_text(const Keymap &map) {
    std::ostringstream output;
    for (std::size_t i = 0; i < pad_names.size(); ++i)
        output << pad_names[i] << '=' << phone_keys.at(map[i]).name << '\n';
    return output.str();
}
inline void save_keymap(const std::filesystem::path &path, const Keymap &map) {
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    const auto temporary = path.string() + ".tmp";
    try {
        std::ofstream output(temporary, std::ios::trunc);
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output << keymap_text(map); output.close();
        std::filesystem::rename(temporary, path);
    } catch (...) {
        std::error_code error; std::filesystem::remove(temporary, error); throw;
    }
}
inline SDL_Keycode mapped_key(const Keymap &map, PadKey key) {
    return phone_keys.at(map.at(static_cast<std::size_t>(key))).code;
}
// SDL reports Xbox face-button positions; these handhelds use Nintendo labels.
inline SDL_Keycode controller_key(const Keymap &map, int button) {
    switch (button) {
    case SDL_CONTROLLER_BUTTON_B: return mapped_key(map, PadKey::A);
    case SDL_CONTROLLER_BUTTON_A: return mapped_key(map, PadKey::B);
    case SDL_CONTROLLER_BUTTON_Y: return mapped_key(map, PadKey::X);
    case SDL_CONTROLLER_BUTTON_X: return mapped_key(map, PadKey::Y);
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return mapped_key(map, PadKey::L);
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return mapped_key(map, PadKey::R);
    case 100: return mapped_key(map, PadKey::L2);
    case 101: return mapped_key(map, PadKey::R2);
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return mapped_key(map, PadKey::L3);
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return mapped_key(map, PadKey::R3);
    case SDL_CONTROLLER_BUTTON_START: return mapped_key(map, PadKey::Start);
    case SDL_CONTROLLER_BUTTON_BACK: return mapped_key(map, PadKey::Select);
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return mapped_key(map, PadKey::Up);
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return mapped_key(map, PadKey::Down);
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return mapped_key(map, PadKey::Left);
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return mapped_key(map, PadKey::Right);
    default: return SDLK_UNKNOWN;
    }
}
enum class ChordAction { Mapped, Rotate, Consumed };
class RotationChord {
    std::set<SDL_JoystickID> select_down, consumed_b;
public:
    ChordAction handle(SDL_JoystickID id, int button, bool pressed) {
        if (button == SDL_CONTROLLER_BUTTON_BACK) {
            if (pressed) select_down.insert(id); else select_down.erase(id);
        }
        if (button == SDL_CONTROLLER_BUTTON_A) { // Physical B
            if (pressed && consumed_b.count(id)) return ChordAction::Consumed;
            if (pressed && select_down.count(id)) {
                consumed_b.insert(id);
                return ChordAction::Rotate;
            }
            if (!pressed && consumed_b.erase(id)) return ChordAction::Consumed;
        }
        return ChordAction::Mapped;
    }
    void remove(SDL_JoystickID id) { select_down.erase(id); consumed_b.erase(id); }
};

}
