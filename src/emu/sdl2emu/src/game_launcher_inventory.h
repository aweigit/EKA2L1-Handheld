#pragma once
#include <yaml-cpp/yaml.h>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cctype>
#include <map>
#include <vector>
#include <string>
#include <stdexcept>

namespace game_launcher {
namespace inventory_fs = std::filesystem;
struct FirmwareRecord { std::string code; YAML::Node metadata; };
struct RefreshResult { bool refreshed = false; std::string warning; };
inline std::string product_key(std::string code) {
    std::transform(code.begin(), code.end(), code.begin(), [](unsigned char c) { return std::tolower(c); });
    return code;
}
inline void atomic_yaml(const inventory_fs::path &path, const YAML::Node &value) {
    const auto temp = path.string() + ".launcher.tmp";
    std::ofstream output(temp); output << value; output.close();
    if (!output) throw std::runtime_error("无法写入 " + temp);
    inventory_fs::rename(temp, path);
}
inline std::string registry_keys(const YAML::Node &registry) {
    std::vector<std::string> keys;
    if (registry.IsMap()) for (const auto &entry : registry) keys.push_back(entry.first.as<std::string>());
    std::sort(keys.begin(), keys.end());
    std::string result;
    for (const auto &key : keys) result += key + "\n";
    return result;
}

// Inspect only the ROM manifest and the small metadata directories. Never hash
// SYM.ROM or walk the entire firmware filesystem on the handheld's SD card.
template <typename Parse>
RefreshResult refresh_inventory(const inventory_fs::path &storage, const inventory_fs::path &cache,
    bool force, Parse parse) {
    namespace fs = inventory_fs;
    const auto registry_path = storage / "devices.yml";
    YAML::Node old;
    try { old = YAML::LoadFile(registry_path.string()); } catch (...) {}
    std::vector<fs::path> directories;
    std::vector<std::string> stamps{fs::absolute(storage).lexically_normal().string()};
    auto stamp = [&](const fs::path &path) {
        if (!fs::exists(path)) { stamps.push_back(path.string() + ":missing"); return; }
        std::string entry = path.string() + ":" + std::to_string(fs::last_write_time(path).time_since_epoch().count());
        if (fs::is_regular_file(path)) entry += ":" + std::to_string(fs::file_size(path));
        stamps.push_back(entry);
    };
    const auto z = storage / "drives/z", roms = storage / "roms";
    if (fs::is_directory(z)) {
        for (const auto &entry : fs::directory_iterator(z)) if (entry.is_directory()) {
            directories.push_back(entry.path()); stamp(entry.path());
            for (const auto &sub : {"resource/versions", "system/versions", "system/install"}) {
                const auto meta = entry.path() / sub; stamp(meta);
                if (fs::is_directory(meta)) for (const auto &file : fs::directory_iterator(meta))
                    if (file.is_regular_file()) stamp(file.path());
            }
        }
    } else stamp(z);
    if (fs::is_directory(roms)) {
        for (const auto &entry : fs::directory_iterator(roms)) if (entry.is_directory()) {
            stamp(entry.path()); stamp(entry.path() / "SYM.ROM");
        }
    } else stamp(roms);
    std::sort(directories.begin(), directories.end()); std::sort(stamps.begin(), stamps.end());
    YAML::Node signature; signature["version"] = 1; signature["files"] = stamps;
    signature["registry-keys"] = registry_keys(old);
    bool valid_registry = old.IsMap() && old.size() > 0;
    if (old.IsMap()) for (const auto &entry : old) {
        for (const auto *field : {"manufacturer", "model", "firmcode", "platver"})
            if (!entry.second.IsMap() || !entry.second[field] || !entry.second[field].IsScalar()) valid_registry = false;
    }
    if (!force && valid_registry) {
        try {
            if (YAML::Dump(signature) == YAML::Dump(YAML::LoadFile(cache.string()))) return {};
        } catch (...) {}
    }
    std::map<std::string, FirmwareRecord> found;
    std::vector<std::string> skipped;
    for (const auto &directory : directories) {
        const auto rom = roms / product_key(directory.filename().string()) / "SYM.ROM";
        if (!fs::is_regular_file(rom) || fs::file_size(rom) == 0) {
            skipped.push_back(directory.filename().string()); continue;
        }
        FirmwareRecord record;
        if (!parse(directory, record) || record.code.empty()
            || product_key(record.code) != product_key(directory.filename().string())) {
            skipped.push_back(directory.filename().string()); continue;
        }
        if (!found.emplace(product_key(record.code), record).second)
            throw std::runtime_error("重复的固件产品代码: " + record.code);
    }
    if (found.empty()) return {false, "未发现完整固件，已保留原设备列表；请检查 drives/z 和 roms/SYM.ROM"};
    YAML::Node next(YAML::NodeType::Map);
    auto append = [&](const FirmwareRecord &record, const YAML::Node &previous) {
        YAML::Node metadata = previous.IsMap() ? YAML::Clone(previous) : YAML::Node(YAML::NodeType::Map);
        for (const auto &field : record.metadata) metadata[field.first.as<std::string>()] = field.second;
        // Keep an explicitly configured machine UID across scans.
        if (!metadata["machine-uid"]) metadata["machine-uid"] = 0;
        next[record.code] = metadata;
    };
    // Keep old ordering where possible. UI selection still follows product code,
    // because additions/removals can change numeric device indices.
    if (old.IsMap()) for (const auto &entry : old) {
        const auto it = found.find(product_key(entry.first.as<std::string>()));
        if (it != found.end()) { append(it->second, entry.second); found.erase(it); }
    }
    for (const auto &entry : found) append(entry.second, YAML::Node());
    if (YAML::Dump(next) != YAML::Dump(old)) {
        if (fs::is_regular_file(registry_path))
            fs::copy_file(registry_path, registry_path.string() + ".launcher.bak", fs::copy_options::overwrite_existing);
        atomic_yaml(registry_path, next);
    }
    signature["registry-keys"] = registry_keys(next);
    fs::create_directories(cache.parent_path()); atomic_yaml(cache, signature);
    return {true, skipped.empty() ? "" : "已跳过 " + std::to_string(skipped.size()) + " 个不完整或无法识别的固件目录"};
}
}
