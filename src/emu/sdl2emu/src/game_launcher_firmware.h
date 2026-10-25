#pragma once
#include <algorithm>
#include <cctype>
#include <string>

namespace game_launcher {
// Product codes identify the handset even when the ROM's model string is only
// a software version (for example RH-29 reports "V 04.24").
inline std::string firmware_label(const std::string &model, const std::string &product_code) {
    std::string code = product_code;
    std::transform(code.begin(), code.end(), code.begin(), [](unsigned char c) { return std::toupper(c); });
    const char *handset = nullptr;
    if (code == "NEM-4") handset = "诺基亚 N-Gage";
    else if (code == "RH-29") handset = "诺基亚 N-Gage QD";
    else if (code == "RM-409") handset = "诺基亚 5320";
    else if (code == "RM-437") handset = "诺基亚 E63";
    else if (code == "RM-99") handset = "诺基亚 N70-5";
    else if (code == "RM-84") handset = "诺基亚 N70";
    std::string label = handset ? handset : model;
    if (!product_code.empty()) label += " / " + product_code;
    if (handset && !model.empty()) label += " / " + model;
    return label;
}
}
