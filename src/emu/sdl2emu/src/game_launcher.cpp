#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <yaml-cpp/yaml.h>
#include "game_launcher_firmware.h"
#include "game_launcher_render_scale.h"
#include "game_launcher_keymap.h"
#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <sstream>
#include <vector>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
namespace fs = std::filesystem;
struct Device { int id; std::string name, code, legacy_name; };
struct Game { std::string uid, name, icon, launch; bool removable; };
enum class Page { Games, Devices, Files, Actions, Confirm, Keymap };
enum class Key { None, Up, Down, Left, Right, A, B, Install, Refresh, Save };

class Launcher {
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    TTF_Font *font = nullptr;
    std::vector<SDL_Joystick *> pads;
    std::map<std::string, SDL_Texture *> icons;
    int width = 1024, height = 768, selection = 0, first = 0, device = 0, chosen_game = -1;
    static constexpr int logical_width = 640, logical_height = 480, logical_font_pixels = 20;
    int saved_selection = 3, logical_font_height = 24, render_scale_index = 0;
    float output_scale = 1.0f;
    game_launcher::Keymap edited_keymap = game_launcher::default_keymap();
    game_launcher::Keymap original_keymap = edited_keymap;
    bool use_global_keymap = true, original_global_keymap = true;
    bool keymap_changed() const {
        return edited_keymap != original_keymap || use_global_keymap != original_global_keymap;
    }
    std::vector<Device> devices;
    std::vector<Game> games;
    std::vector<fs::path> files;
    fs::path app_dir, root;
    Page page = Page::Games;
    bool running = true, dirty = true, install_confirm = false, first_game_load = true;
    std::string message, operation, firmware_warning;
    pid_t child = -1;
    bool game_child = false;
    Key held = Key::None;
    Uint32 repeat_at = 0;
    std::string reply_path = "cache/launcher/reply.yaml";

    std::string firmware() const { return devices.empty() ? "未发现固件" : devices[device].name; }
    void clear_icons() {
        for (auto &entry : icons) SDL_DestroyTexture(entry.second);
        icons.clear();
    }
    void open_pads() {
        for (auto *pad : pads) SDL_JoystickClose(pad);
        pads.clear();
        for (int i = 0; i < SDL_NumJoysticks(); ++i)
            if (auto *pad = SDL_JoystickOpen(i)) pads.push_back(pad);
    }
    bool open_ui() {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS) < 0 || TTF_Init() < 0) return false;
        // Use the same resolution formats as native's size.cfg reader.
        std::ifstream input("size.cfg"); std::string line;
        if (std::getline(input, line)) {
            for (auto &c : line) if (c == ',' || c == 'x' || c == '*') c = ' ';
            std::istringstream values(line); int w, h;
            if (values >> w >> h && w >= 320 && h >= 240) { width = w; height = h; }
        }
        SDL_DisplayMode display{};
        const bool detected_display = SDL_GetDesktopDisplayMode(0, &display) == 0
            && display.w > 0 && display.h > 0;
        if (detected_display) { width = display.w; height = display.h; }
        window = SDL_CreateWindow("NOKIA 游戏启动器", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            width, height, SDL_WINDOW_SHOWN | (detected_display ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
        if (!window) return false;
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
        SDL_SetHint(SDL_HINT_RENDER_LOGICAL_SIZE_MODE, "letterbox");
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer) return false;
        if (SDL_GetRendererOutputSize(renderer, &width, &height) < 0 || width <= 0 || height <= 0)
            return false;
        if (SDL_RenderSetIntegerScale(renderer, SDL_FALSE) < 0
            || SDL_RenderSetLogicalSize(renderer, logical_width, logical_height) < 0)
            return false;
        output_scale = std::min(float(width) / logical_width, float(height) / logical_height);
        const char *font_path = "MiSans-Normal.ttf";
        font = TTF_OpenFont(font_path, logical_font_pixels);
        if (!font) { font_path = "Roboto-Regular.ttf"; font = TTF_OpenFont(font_path, logical_font_pixels); }
        if (!font) return false;
        // Measure layout using the base font on every screen. Rasterize the
        // actual text at output density, then map it back to logical units.
        logical_font_height = TTF_FontHeight(font);
        const int raster_font_pixels = std::max(1, int(std::lround(logical_font_pixels * output_scale)));
        if (raster_font_pixels != logical_font_pixels) {
            TTF_CloseFont(font);
            font = TTF_OpenFont(font_path, raster_font_pixels);
            if (!font) return false;
        }
        open_pads(); SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
        held = Key::None; dirty = true;
        return true;
    }
    void close_ui() {
        clear_icons();
        for (auto *pad : pads) SDL_JoystickClose(pad);
        pads.clear();
        if (font) TTF_CloseFont(font);
        font = nullptr;
        if (renderer) SDL_DestroyRenderer(renderer);
        renderer = nullptr;
        if (window) SDL_DestroyWindow(window);
        window = nullptr;
        TTF_Quit(); SDL_Quit(); held = Key::None;
    }
    pid_t spawn(const std::vector<std::string> &args, const char *log, const char *render_scale = nullptr, const std::string &keymap = {}) {
        // Build argv before fork: the parent may have SDL driver threads.
        std::vector<char *> argv;
        for (const auto &arg : args) argv.push_back(const_cast<char *>(arg.c_str()));
        argv.push_back(nullptr);
        // Assemble a child-only environment before fork; never mutate the UI's
        // environment or the shared config.yml to pass a per-launch setting.
        std::vector<std::string> environment;
        std::vector<char *> envp;
        if (render_scale) {
            const std::string prefix = std::string(game_launcher::render_scale_environment) + "=";
            for (char **entry = environ; *entry; ++entry)
                if (std::string(*entry).rfind(prefix, 0) != 0
                    && std::string(*entry).rfind(std::string(game_launcher::keymap_environment) + "=", 0) != 0)
                    environment.emplace_back(*entry);
            environment.push_back(prefix + render_scale);
            environment.push_back(std::string(game_launcher::keymap_environment) + "=" + keymap);
            for (auto &entry : environment) envp.push_back(entry.data());
            envp.push_back(nullptr);
        }
        const pid_t pid = fork();
        if (pid == 0) {
            const int fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); }
            if (render_scale) execve(argv[0], argv.data(), envp.data());
            else execv(argv[0], argv.data());
            _exit(127);
        }
        return pid;
    }
    void request(const std::string &op, const std::string &arg = "") {
        if (child > 0) return;
        fs::remove(reply_path);
        std::vector<std::string> args{(root / "launcher-backend").string(), op, reply_path};
        if (op != "devices" && op != "rescan") args.push_back(std::to_string(devices[device].id));
        if (!arg.empty()) args.push_back(arg);
        operation = op; held = Key::None;
        child = spawn(args, "cache/launcher/backend.log");
        if (child < 0) { message = "无法启动后台进程"; dirty = true; return; }
        message = op == "rescan" ? "正在刷新固件，请稍候…" : op == "install" ? "正在安装，请勿关机…" : op == "uninstall" ? "正在卸载，请勿关机…" : "正在读取，请稍候…";
        dirty = true;
    }
    void poll_child() {
        if (child <= 0) return;
        int status = 0;
        const auto result = waitpid(child, &status, WNOHANG);
        if (result == 0 || (result < 0 && errno == EINTR)) return;
        child = -1;
        if (game_child) {
            game_child = false;
            if (!open_ui()) { std::cerr << "恢复启动器失败: " << SDL_GetError() << '\n'; running = false; return; }
            page = Page::Games; selection = saved_selection;
            message = WIFEXITED(status) && WEXITSTATUS(status) == 127 ? "无法执行 native，请检查文件和动态库" : "游戏已退出";
            // Refresh registrations after an application changes its own installation.
            request("games"); return;
        }
        dirty = true;
        try {
            if (result < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
                throw std::runtime_error("后台操作失败，请查看 cache/launcher/backend.log");
            const auto reply = YAML::LoadFile(reply_path);
            if (!reply["ok"].as<bool>()) throw std::runtime_error(reply["error"].as<std::string>());
            message.clear();
            if (operation == "devices" || operation == "rescan") {
                const auto active_code = devices.empty() ? "" : devices[device].code;
                devices.clear(); device = 0; games.clear(); clear_icons();
                firmware_warning = reply["warning"].as<std::string>("");
                if (operation == "rescan") {
                    page = Page::Games; selection = first = 0; chosen_game = -1; first_game_load = true;
                }
                for (const auto &item : reply["devices"]) {
                    const auto model = item["name"].as<std::string>();
                    const auto code = item["code"].as<std::string>();
                    devices.push_back({item["id"].as<int>(), game_launcher::firmware_label(model, code),
                        code, model + "  " + code});
                }
                if (devices.empty()) { message = firmware_warning.empty() ? "未发现固件，请先安装固件" : firmware_warning; return; }
                try {
                    const auto settings = YAML::LoadFile("cache/launcher/selection.yaml");
                    const auto code = active_code.empty() ? settings["firmware-code"].as<std::string>("") : active_code;
                    const auto name = settings["firmware"].as<std::string>("");
                    for (std::size_t i = 0; i < devices.size(); ++i) {
                        if ((!code.empty() && devices[i].code == code) || (code.empty()
                            && (devices[i].legacy_name == name || devices[i].name == name))) {
                            device = i; break;
                        }
                    }
                } catch (...) {
                    for (std::size_t i = 0; i < devices.size(); ++i) if (devices[i].code == active_code) device = i;
                }
                request("games");
            } else if (operation == "games") {
                games.clear(); clear_icons(); message = firmware_warning; firmware_warning.clear();
                for (const auto &item : reply["games"]) games.push_back({item["uid"].as<std::string>(),
                    item["name"].as<std::string>(), item["icon"].as<std::string>(),
                    item["launch"].as<std::string>(), item["removable"].as<bool>()});
                std::sort(games.begin(), games.end(), [](const Game &a, const Game &b) { return a.name < b.name; });
                if (first_game_load) {
                    selection = games.empty() ? 0 : 3; first = 0; first_game_load = false;
                } else selection = std::min(selection, static_cast<int>(games.size()) + 2);
            } else {
                page = Page::Games; selection = 3; first = 0; request("games");
            }
        } catch (const std::exception &error) {
            // Prefer the worker's specific error over a generic nonzero exit status.
            try {
                const auto reply = YAML::LoadFile(reply_path);
                message = reply["error"] ? reply["error"].as<std::string>() : error.what();
            } catch (...) { message = error.what(); }
        }
    }
    fs::path game_keymap_path() const {
        // Use the product code, rather than the changeable numeric firmware index.
        auto component = [](std::string value) {
            for (auto &c : value) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') c = '_';
            return value.empty() ? std::string("unknown") : value;
        };
        return root / "keymaps" / component(devices[device].code) / (component(games[chosen_game].uid) + ".cfg");
    }
    void open_keymap() {
        message.clear();
        edited_keymap = game_launcher::load_keymap(root / "keymap.cfg", game_launcher::default_keymap(), &message);
        use_global_keymap = !fs::exists(game_keymap_path());
        if (!use_global_keymap) edited_keymap = game_launcher::load_keymap(game_keymap_path(), edited_keymap, &message);
        original_keymap = edited_keymap; original_global_keymap = use_global_keymap;
        page = Page::Keymap; selection = first = 0;
    }
    void save_game_keymap() {
        try {
            if (use_global_keymap) fs::remove(game_keymap_path());
            else game_launcher::save_keymap(game_keymap_path(), edited_keymap);
            page = Page::Actions; selection = 2; first = 0;
            message = use_global_keymap ? "已使用全局按键映射" : "此游戏的按键映射已保存";
        } catch (const std::exception &error) {
            message = "保存按键映射失败: " + std::string(error.what());
        }
    }
    void launch_game() {
        const auto game = games.at(chosen_game);
        saved_selection = chosen_game + 3;
        const auto keymap = fs::exists(game_keymap_path()) ? game_keymap_path() : root / "keymap.cfg";
        std::cerr << "[launcher] Launch uid=" << game.uid << " action=" << selection
            << " firmware=" << devices[device].id << " render-scale="
            << game_launcher::render_scale_labels[render_scale_index] << " keymap=" << keymap.string() << '\n';
        held = Key::None;
        // SDL teardown can expose an older swapchain image on the handheld.
        // Paint every buffer black before releasing the window to native's EGL surface.
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        for (int i = 0; i < 3; ++i) {
            SDL_RenderClear(renderer);
            SDL_RenderPresent(renderer);
        }
        // Fully release display ownership and input handles before EGL creates its surface.
        close_ui();
        child = spawn({(root / "native").string(), "4", game.launch, "0", std::to_string(devices[device].id)},
            "cache/launcher/game.log", game_launcher::render_scale_labels[render_scale_index], keymap.string());
        game_child = child > 0;
        if (!game_child) {
            if (!open_ui()) { running = false; return; }
            message = "无法启动游戏进程";
        }
    }
    void scan_files() {
        files.clear();
        std::error_code ec;
        for (fs::directory_iterator it(app_dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            auto ext = it->path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
            if (ext == ".sis" || ext == ".sisx") files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        page = Page::Files; selection = first = 0;
        message = ec ? "无法读取安装目录: " + app_dir.string() : files.empty() ? "目录中没有 SIS / SISX 文件" : "";
    }
    int count() const {
        switch (page) {
        case Page::Games: return 3 + games.size();
        case Page::Devices: return devices.size() + 1;
        case Page::Files: return files.size();
        case Page::Actions: return 5;
        case Page::Keymap: return game_launcher::pad_names.size() + 3;
        case Page::Confirm: return 2;
        }
        return 0;
    }
    void change_device(int next) {
        if (devices.empty()) return;
        device = (next + static_cast<int>(devices.size())) % devices.size();
        first_game_load = true;
        games.clear(); clear_icons(); page = Page::Games; selection = first = 0; chosen_game = -1;
        YAML::Node saved; saved["firmware"] = firmware(); saved["firmware-code"] = devices[device].code;
        std::ofstream settings("cache/launcher/selection.yaml"); settings << saved;
        request("games");
    }
    void action(Key key) {
        if (key == Key::None) return;
        dirty = true;
        if (child > 0) return; // Installation/uninstallation must finish before exit or another request.
        // A direction held on the previous page must not wrap the new page's selection.
        if (key == Key::A || key == Key::B || key == Key::Save) held = Key::None;
        if (key == Key::B) {
            if (page == Page::Games) { running = false; return; }
            if (page == Page::Keymap) { page = Page::Actions; selection = 2; }
            else if (page == Page::Confirm) { page = install_confirm ? Page::Files : Page::Actions; selection = 0; }
            else { page = Page::Games; selection = std::min(saved_selection, count() - 1); }
            first = 0; message.clear(); return;
        }
        if (page == Page::Keymap) {
            if (key == Key::Save) { save_game_keymap(); return; }
            if (selection < static_cast<int>(game_launcher::pad_names.size())
                && (key == Key::Left || key == Key::Right)) {
                const int n = game_launcher::phone_keys.size();
                edited_keymap[selection] = (edited_keymap[selection] + (key == Key::Left ? n - 1 : 1)) % n;
                use_global_keymap = false; message.clear(); return;
            }
        }
        if (key == Key::Up || key == Key::Down) {
            const int n = count();
            if (n > 0) selection = (selection + (key == Key::Up ? n - 1 : 1)) % n;
            return;
        }
        if (page == Page::Actions && selection == 1 && (key == Key::A || key == Key::Left || key == Key::Right)) {
            render_scale_index = (render_scale_index + (key == Key::Left ? 2 : 1)) % 3;
            return;
        }
        if (page == Page::Games && !devices.empty()) {
            if (key == Key::Left || key == Key::Right) { change_device(device + (key == Key::Left ? -1 : 1)); return; }
            if (key == Key::Install) { scan_files(); return; }
            if (key == Key::Refresh) { request("games"); return; }
        }
        if (key != Key::A || count() == 0) return;
        if (page == Page::Games) {
            if (devices.empty()) { request("rescan"); return; }
            saved_selection = selection;
            if (selection == 0) { page = Page::Devices; selection = device; first = 0; }
            else if (selection == 1) scan_files();
            else if (selection == 2) request("games");
            else { chosen_game = selection - 3; page = Page::Actions; selection = first = 0; }
        } else if (page == Page::Devices) {
            if (selection == static_cast<int>(devices.size())) request("rescan");
            else change_device(selection);
        }
        else if (page == Page::Files) {
            install_confirm = true; page = Page::Confirm; // Retain file selection separately.
            selected_file = files[selection].string(); selection = 1; first = 0;
        } else if (page == Page::Actions) {
            if (selection == 0) launch_game();
            else if (selection == 2) open_keymap();
            else if (selection == 3) {
                if (!games[chosen_game].removable) { message = "此游戏没有唯一可卸载安装包（可能为固件自带或手动复制）"; return; }
                install_confirm = false; page = Page::Confirm; selection = 1; first = 0;
            } else { page = Page::Games; selection = saved_selection; first = 0; }
        } else if (page == Page::Keymap) {
            const int bindings = game_launcher::pad_names.size();
            if (selection < bindings) return;
            if (selection == bindings) {
                edited_keymap = game_launcher::default_keymap(); use_global_keymap = false;
                message = "已恢复默认，请选择保存";
            } else if (selection == bindings + 1) {
                edited_keymap = game_launcher::load_keymap(root / "keymap.cfg", game_launcher::default_keymap(), &message);
                use_global_keymap = true; message = "已选择全局映射，请选择保存";
            } else save_game_keymap();
        } else if (page == Page::Confirm) {
            if (selection == 1) { page = install_confirm ? Page::Files : Page::Actions; selection = first = 0; }
            else request(install_confirm ? "install" : "uninstall", install_confirm ? selected_file : games[chosen_game].uid);
        }
    }
    std::string selected_file;
    void text(const std::string &value, int x, int y, int max_width, SDL_Color color) {
        auto *surface = TTF_RenderUTF8_Blended(font, value.c_str(), color);
        if (!surface) return;
        auto *texture = SDL_CreateTextureFromSurface(renderer, surface);
        if (texture) {
            // Clip long names rather than deforming the glyphs.
            const int w = std::min(surface->w, std::max(0, int(std::floor(max_width * output_scale))));
            SDL_Rect src{0, 0, w, surface->h};
            SDL_FRect dst{float(x), float(y), w / output_scale, surface->h / output_scale};
            SDL_RenderCopyF(renderer, texture, &src, &dst); SDL_DestroyTexture(texture);
        }
        SDL_FreeSurface(surface);
    }
    SDL_Texture *icon(const std::string &path) {
        if (path.empty()) return nullptr;
        if (icons.count(path)) return icons[path];
        if (icons.size() >= 32) clear_icons();
        int w, h, channels;
        auto *pixels = stbi_load(path.c_str(), &w, &h, &channels, 4);
        SDL_Texture *texture = nullptr;
        if (pixels) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
            if (texture) { SDL_UpdateTexture(texture, nullptr, pixels, w * 4); SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND); }
            stbi_image_free(pixels);
        }
        icons[path] = texture; return texture;
    }
    void draw() {
        const SDL_Color white{235, 239, 246, 255}, gray{156, 173, 195, 255}, blue{110, 193, 255, 255}, yellow{255, 212, 80, 255};
        SDL_SetRenderDrawColor(renderer, 18, 25, 37, 255); SDL_RenderClear(renderer);
        const int margin = std::max(8, std::min(logical_width, logical_height) / 64);
        const int gap = std::max(4, margin / 2), font_height = logical_font_height;
        const int title_y = margin + font_height + gap;
        const int top = title_y + font_height + gap;
        const int footer_y = logical_height - margin - font_height;
        // Reserve a status line only when there is a message. The list takes
        // all remaining space, instead of stopping at a fixed screen fraction.
        const int status_y = message.empty() ? footer_y : footer_y - gap - font_height;
        const int bottom = status_y - gap;
        const int list_height = std::max(1, bottom - top);
        const int preferred_row_height = std::max(font_height + 2 * gap, logical_font_pixels * 2);
        const int visible = std::max(1, list_height / preferred_row_height);
        text("NOKIA  /  " + firmware(), margin, margin, logical_width - 2 * margin, blue);
        std::string title;
        switch (page) {
        case Page::Games: title = "游戏库  ·  " + std::to_string(games.size()) + " 个应用"; break;
        case Page::Devices: title = "选择固件"; break;
        case Page::Files: title = "安装目录: " + app_dir.string(); break;
        case Page::Actions: title = games[chosen_game].name; break;
        case Page::Keymap: title = "按键设置 · " + games[chosen_game].name + (use_global_keymap ? "（全局）" : "（游戏专用）"); break;
        case Page::Confirm: title = install_confirm ? "确认安装: " + fs::path(selected_file).filename().string() : "确认卸载: " + games[chosen_game].name; break;
        }
        text(title, margin, title_y, logical_width - 2 * margin, white);
        if (selection < first) first = selection;
        if (selection >= first + visible) first = selection - visible + 1;
        for (int i = first; i < std::min(count(), first + visible); ++i) {
            // Divide the available logical_height among complete rows, including the
            // division remainder, so the last row ends just above the footer.
            const int row = i - first;
            const int y = top + row * list_height / visible;
            const int row_height = top + (row + 1) * list_height / visible - y;
            if (i == selection) {
                SDL_SetRenderDrawColor(renderer, 42, 73, 108, 255);
                SDL_Rect rect{margin / 2, y, logical_width - margin, row_height - 2}; SDL_RenderFillRect(renderer, &rect);
            }
            std::string label; int x = margin;
            if (page == Page::Games) {
                if (i < 3) label = i == 0 ? "切换固件  >" : i == 1 ? "安装游戏  >" : "刷新游戏列表";
                else {
                    const auto &game = games[i - 3]; label = game.name;
                    const int size = std::max(1, row_height - 2 * gap);
                    SDL_Rect dst{margin, y + gap, size, size};
                    if (auto *texture = icon(game.icon)) SDL_RenderCopy(renderer, texture, nullptr, &dst);
                    else { SDL_SetRenderDrawColor(renderer, 65, 91, 118, 255); SDL_RenderFillRect(renderer, &dst); }
                    x += row_height;
                }
            } else if (page == Page::Devices) label = i == static_cast<int>(devices.size()) ? "刷新固件列表" : devices[i].name;
            else if (page == Page::Files) label = files[i].filename().string();
            else if (page == Page::Actions) {
                if (i == 0) label = "启动游戏";
                else if (i == 1) label = "渲染比例: " + std::string(game_launcher::render_scale_labels[render_scale_index]) + "  (A / ←→ 切换)";
                else if (i == 2) label = "按键设置  >";
                else if (i == 3) label = games[chosen_game].removable ? "卸载游戏" : "卸载游戏（无可移除安装包）";
                else label = "返回游戏库";
            }
            else if (page == Page::Keymap) {
                const int bindings = game_launcher::pad_names.size();
                if (i < bindings) label = std::string(game_launcher::pad_names[i]) + "  =  " + game_launcher::phone_keys[edited_keymap[i]].name;
                else label = i == bindings ? "恢复默认映射" : i == bindings + 1 ? "使用全局映射" : "保存并返回";
            }
            else label = i == 0 ? (install_confirm ? "确认安装" : "确认卸载") : "取消";
            const bool pending_save = page == Page::Keymap && i == count() - 1 && keymap_changed();
            text(label, x, y + (row_height - logical_font_height) / 2, logical_width - x - margin, pending_save ? yellow : white);
        }
        if (!message.empty()) text(message, margin, status_y, logical_width - margin * 2, blue);
        const char *hint = page == Page::Actions ? (selection == 1
            ? "↑↓选择  A/←→调整渲染比例  B返回" : "↑↓选择  A确认  B返回")
            : "↑↓选择  A确认  B返回  ←→固件  X安装  Y刷新";
        if (page == Page::Keymap) {
            const int save_x = logical_width - margin - 220;
            text("↑↓选择  ←→改键  B取消", margin, footer_y, save_x - margin - gap, gray);
            text("Start 保存并返回", save_x, footer_y, 220, keymap_changed() ? yellow : gray);
        } else text(hint, margin, footer_y, logical_width - margin * 2, gray);
        SDL_RenderPresent(renderer); dirty = false;
    }
    Key translate(const SDL_Event &e) {
        if (e.type == SDL_KEYDOWN) {
            if (e.key.repeat) return Key::None;
            switch (e.key.keysym.sym) {
            case SDLK_UP: return Key::Up; case SDLK_DOWN: return Key::Down;
            case SDLK_LEFT: return Key::Left; case SDLK_RIGHT: return Key::Right;
            case SDLK_RETURN: return Key::A; case SDLK_ESCAPE: return Key::B;
            case SDLK_F5: return Key::Save;
            default: return Key::None;
            }
        }
        if (e.type == SDL_JOYBUTTONDOWN) {
            switch (e.jbutton.button) {
            case 1: return Key::A; case 0: return Key::B;
            case 13: return Key::Up; case 14: return Key::Down;
            case 15: case 4: return Key::Left; case 16: case 5: return Key::Right;
            case 3: return Key::Install; case 2: return Key::Refresh;
            case 7: return Key::Save;
            }
        }
        return Key::None;
    }
public:
    explicit Launcher(const fs::path &directory) : app_dir(fs::absolute(directory)), root(fs::current_path()) {}
    ~Launcher() { close_ui(); }
    int run() {
        fs::create_directories("cache/launcher");
        try {
            const float configured = YAML::LoadFile("config.yml")["render-scale"].as<float>(1.0f);
            for (std::size_t i = 0; i < game_launcher::render_scale_values.size(); ++i)
                if (std::fabs(configured - game_launcher::render_scale_values[i]) < 0.0001f) render_scale_index = i;
        } catch (...) {}
        if (!open_ui()) { std::cerr << "SDL 初始化失败: " << SDL_GetError() << " / " << TTF_GetError() << '\n'; return 1; }
        request("devices");
        while (running) {
            poll_child();
            if (!running) break;
            if (game_child) { usleep(50000); continue; }
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT) { if (child <= 0) running = false; continue; }
                if (event.type == SDL_JOYDEVICEADDED || event.type == SDL_JOYDEVICEREMOVED) { open_pads(); held = Key::None; }
                if (event.type == SDL_RENDER_DEVICE_RESET) { clear_icons(); dirty = true; }
                if (event.type == SDL_WINDOWEVENT) dirty = true;
                Key key = translate(event);
                if (event.type == SDL_JOYHATMOTION || (event.type == SDL_JOYAXISMOTION && event.jaxis.axis == 1)) {
                    key = event.type == SDL_JOYHATMOTION ? (event.jhat.value & SDL_HAT_UP ? Key::Up : event.jhat.value & SDL_HAT_DOWN ? Key::Down
                        : event.jhat.value & SDL_HAT_LEFT ? Key::Left : event.jhat.value & SDL_HAT_RIGHT ? Key::Right : Key::None)
                        : event.jaxis.value < -16000 ? Key::Up : event.jaxis.value > 16000 ? Key::Down : Key::None;
                    held = key == Key::Up || key == Key::Down ? key : Key::None; repeat_at = SDL_GetTicks() + 350;
                }
                if (event.type == SDL_JOYBUTTONUP && (event.jbutton.button == 13 || event.jbutton.button == 14)) held = Key::None;
                if (event.type == SDL_JOYBUTTONDOWN && (key == Key::Up || key == Key::Down)) { held = key; repeat_at = SDL_GetTicks() + 350; }
                action(key);
                if (game_child) break;
            }
            if (game_child) continue;
            if (held != Key::None && static_cast<Sint32>(SDL_GetTicks() - repeat_at) >= 0) { action(held); repeat_at = SDL_GetTicks() + 100; }
            if (dirty) draw();
            SDL_Delay(16);
        }
        return 0;
    }
};

int main(int argc, char **argv) {
    try {
        if (argc > 1 && std::string(argv[1]) == "--help") {
            std::cout << "用法: ./game-launcher [SIS安装目录，默认 ./app]\n"
                << "上下选择，A确认，B返回，左右/LR切换固件，X安装，Y刷新。\n";
            return 0;
        }
        if (argc > 2) throw std::runtime_error("只接受一个安装目录参数；路径含空格时请加引号");
        // Resource paths are relative to the executable, independently of the caller's cwd.
        const auto exe = fs::canonical("/proc/self/exe"); fs::current_path(exe.parent_path());
        setenv("HOME", fs::current_path().c_str(), 1);
        const auto lock_path = fs::temp_directory_path() / ("eka-launcher-" + std::to_string(getuid()) + ".lock");
        const int lock = open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) throw std::runtime_error("启动器已经运行，或无法获取锁");
        Launcher launcher(argc > 1 ? argv[1] : "./app");
        return launcher.run();
    } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
