// Short-lived emulator worker. The SDL launcher never hosts an emulator instance.
#include <state.h>
#include <launcher.h>
#include <input_dialog.h>
#include <common/cvt.h>
#include <common/algorithm.h>
#include <services/applist/applist.h>
#include <package/manager.h>
#include <system/epoc.h>
#include <kernel/kernel.h>
#include <drivers/audio/audio.h>
#include <drivers/graphics/graphics.h>
#include <yaml-cpp/yaml.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <system/software.h>
#include <common/log.h>
#include <common/ini.h>
#include <common/dynamicfile.h>
#include <common/pystr.h>
#include "game_launcher_inventory.h"

static std::unique_ptr<eka2l1::sdl2::emulator> worker;
// native-lib references the platform entry point's display cleanup hook.
void cleanup() {}
namespace fs = std::filesystem;

// The legacy metadata readers assume complete key/value records. Do not send
// half-copied product/platform files to those readers.
static bool metadata_ready(const fs::path &directory) {
    auto valid_ini = [](const fs::path &path, std::initializer_list<const char *> keys, bool required = true) {
        eka2l1::common::ini_file ini;
        if (ini.load(path.string().c_str(), false) != 0) return false;
        for (const auto *key : keys) {
            auto node = ini.find(key);
            if (!node && !required) continue;
            if (!node || node->get_node_type() != eka2l1::common::INI_NODE_PAIR) return false;
            if (node->get_as<eka2l1::common::ini_pair>()->get_value_count() == 0) return false;
        }
        return true;
    };
    const auto resource = directory / "resource/versions";
    if (fs::exists(resource / "platform.txt")
        && !valid_ini(resource / "platform.txt", {"SymbianOSMajorVersion", "SymbianOSMinorVersion"}, false)) return false;
    if (fs::exists(resource / "product.txt"))
        return valid_ini(resource / "product.txt", {"Manufacturer", "Product", "Model"});
    const auto versions = fs::exists(resource) ? resource : directory / "system/versions";
    if (fs::exists(versions)) {
        const auto sw = fs::exists(versions / "sw.txt") ? versions / "sw.txt" : versions / "langsw.txt";
        eka2l1::common::dynamic_ifile input(sw.string()); std::string line;
        if (input.fail() || !input.getline(line) || eka2l1::common::pystr(line).split("\\n").size() < 3) return false;
    }
    return true;
}

static std::vector<std::pair<std::uint32_t, int>> owners(std::uint32_t app_uid) {
    auto *server = reinterpret_cast<eka2l1::applist_server *>(worker->symsys->get_kernel_system()->get_by_name<eka2l1::service::server>(
        eka2l1::get_app_list_server_name_by_epocver(worker->symsys->get_symbian_version_use())));
    auto *reg = server ? server->get_registration(app_uid) : nullptr;
    const auto app_path = reg ? eka2l1::common::lowercase_ucs2_string(reg->mandatory_info.app_path.to_std_string(nullptr)) : u"";
    std::vector<std::pair<std::uint32_t, int>> result;
    for (const auto &entry : *worker->symsys->get_packages()) {
        const auto &pkg = entry.second;
        if (!pkg.is_removable) continue;
        bool matches = pkg.uid == app_uid;
        for (const auto &file : pkg.file_descriptions) {
            const auto target = eka2l1::common::lowercase_ucs2_string(file.target);
            matches = matches || file.sid == app_uid || (!app_path.empty() && target.size() > 2
                && app_path.size() > 2 && target.substr(2) == app_path.substr(2));
        }
        if (matches) result.emplace_back(pkg.uid, pkg.index);
    }
    return result;
}

int main(int argc, char **argv) {
    // launcher-backend OP OUTPUT [DEVICE] [SIS_PATH|APP_UID]
    if (argc < 3) return 2;
    YAML::Node reply;
    int status = 1;
    try {
        const std::string op = argv[1];
        if (op == "devices" || op == "rescan") {
            eka2l1::log::setup_log(nullptr);
            eka2l1::config::state config; config.deserialize(false);
            const auto refreshed = game_launcher::refresh_inventory(config.storage,
                "cache/launcher/firmware-inventory.yaml", op == "rescan",
                [](const fs::path &directory, game_launcher::FirmwareRecord &record) {
                    if (!metadata_ready(directory)) return false;
                    std::string manufacturer, code, model;
                    if (!eka2l1::loader::determine_rpkg_product_info(directory.string(), manufacturer, code, model))
                        return false;
                    record.code = code;
                    record.metadata["firmcode"] = code; record.metadata["model"] = model;
                    record.metadata["manufacturer"] = manufacturer;
                    record.metadata["platver"] = epocver_to_string(
                        eka2l1::loader::determine_rpkg_symbian_version(directory.string()));
                    return true;
                });
            reply["refreshed"] = refreshed.refreshed; reply["warning"] = refreshed.warning;
        }
        worker = std::make_unique<eka2l1::sdl2::emulator>();
        worker->stage_one();
        const auto models = worker->launcher->get_devices();
        const auto codes = worker->launcher->get_device_firwmare_codes();
        if (op == "devices" || op == "rescan") {
            reply["devices"] = YAML::Node(YAML::NodeType::Sequence);
            for (std::size_t i = 0; i < models.size(); ++i) {
                YAML::Node item;
                item["id"] = i; item["name"] = models[i];
                item["code"] = i < codes.size() ? codes[i] : "";
                reply["devices"].push_back(item);
            }
        } else {
            if (argc < 4) throw std::runtime_error("缺少固件序号");
            const auto device = std::stoul(argv[3]);
            if (device >= models.size()) throw std::runtime_error("固件序号无效");
            worker->launcher->set_current_device(device, true);
            if (!worker->stage_two()) throw std::runtime_error("模拟器初始化失败，请检查固件");
            worker->launcher = std::make_unique<eka2l1::sdl2::launcher>(worker->symsys.get());
            eka2l1::drivers::ui::launcher_instance = worker->launcher.get();
            // No graphics/OS execution threads: management must never claim EGL's display.
            if (op == "games") {
                reply["games"] = YAML::Node(YAML::NodeType::Sequence);
                const auto apps = worker->launcher->get_apps();
                for (std::size_t i = 0; i + 1 < apps.size(); i += 2) {
                    const auto uid = static_cast<std::uint32_t>(std::stoul(apps[i]));
                    const auto dir = fs::path("cache/launcher") / std::to_string(device) / apps[i];
                    fs::create_directories(dir);
                    worker->launcher->get_app_icon_path(uid, dir.string() + "/");
                    YAML::Node game;
                    game["uid"] = uid; game["name"] = apps[i + 1]; game["icon"] = "";
                    for (const auto &file : fs::directory_iterator(dir)) {
                        if (file.path().extension() == ".png") { game["icon"] = file.path().string(); break; }
                    }
                    const auto st = dir / "launch.st";
                    std::ofstream launch(st); launch << uid << '\n'; launch.close();
                    if (!launch) throw std::runtime_error("无法写入游戏启动文件");
                    game["launch"] = st.string();
                    game["removable"] = owners(uid).size() == 1;
                    reply["games"].push_back(game);
                }
            } else if (op == "install" && argc == 5) {
                std::string path = argv[4];
                if (!fs::is_regular_file(path)) throw std::runtime_error("安装文件不存在");
                const int result = worker->launcher->install_app(path);
                if (result != 0) throw std::runtime_error("安装未完成，错误码 " + std::to_string(result));
            } else if (op == "uninstall" && argc == 5) {
                const auto uid = static_cast<std::uint32_t>(std::stoul(argv[4]));
                const auto packages = owners(uid);
                if (packages.size() != 1) throw std::runtime_error("无法唯一确定游戏安装包，未执行卸载");
                worker->launcher->uninstall_package(packages[0].first, packages[0].second);
                if (!owners(uid).empty()) throw std::runtime_error("卸载未完成，请检查日志");
            } else throw std::runtime_error("未知操作");
        }
        reply["ok"] = true; status = 0;
    } catch (const std::exception &error) {
        reply["ok"] = false; reply["error"] = error.what();
    }
    try {
        const std::string temp = std::string(argv[2]) + ".tmp";
        std::ofstream output(temp); output << reply; output.close();
        if (!output) throw std::runtime_error("无法写入结果");
        fs::rename(temp, argv[2]);
    } catch (const std::exception &error) { std::cerr << error.what() << '\n'; status = 1; }
    std::cout.flush(); std::cerr.flush();
    // All synchronous registry writes are complete. Avoid the interactive
    // emulator teardown path; the OS reclaims this worker's mappings and drivers.
    std::_Exit(status);
}
