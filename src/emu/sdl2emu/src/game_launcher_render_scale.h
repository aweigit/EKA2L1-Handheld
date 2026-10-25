#pragma once
#include <array>
#include <cstring>
#include <optional>

namespace game_launcher {
inline constexpr const char *render_scale_environment = "EKA2L1_RENDER_SCALE";
inline constexpr std::array<const char *, 3> render_scale_labels{{"1.0", "0.75", "0.5"}};
inline constexpr std::array<float, 3> render_scale_values{{1.0f, 0.75f, 0.5f}};
inline std::optional<float> parse_render_scale(const char *value) {
    if (value) for (std::size_t i = 0; i < render_scale_labels.size(); ++i)
        if (std::strcmp(value, render_scale_labels[i]) == 0) return render_scale_values[i];
    return std::nullopt;
}
}
