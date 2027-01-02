#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

namespace structfix::preview {

// Vanilla piston facing / push direction (0:-Y, 1:+Y, 2:+Z, 3:-Z, 4:+X, 5:-X).
// Opposite direction is `f ^ 1`.
inline constexpr int kFacingDir[6][3] = {
    {0, -1, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}
};

// Shape-aware face-culling side order (0:-X, 1:+X, 2:-Y, 3:+Y, 4:-Z, 5:+Z).
// Opposite side is `s ^ 1`.  Different order from kFacingDir -- do not mix.
inline constexpr int kSideOffset[6][3] = {
    {-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}
};

// Two DISTINCT position key spaces; never compare a Biased key with a Xor key.
// Biased: 21 bits per axis with a +2^20 bias (world coords within +-1,048,576).
inline std::uint64_t packPosKeyBiased(int x, int y, int z) {
    constexpr std::uint64_t kMask = (1ull << 21) - 1;
    auto const              enc   = [](int v) { return static_cast<std::uint64_t>(v + (1 << 20)) & kMask; };
    return (enc(x) << 42) | (enc(y) << 21) | enc(z);
}

// Xor: 21-bit two's-complement slice per axis, combined with XOR.
inline std::uint64_t packPosKeyXor(int x, int y, int z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 42)
        ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y)) << 21)
        ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(z));
}

// Rate-limited one-shot diagnostic logging (no-op once the cap is reached).
inline bool diagLogCapped(std::atomic<int>& counter, int limit) {
    return counter.fetch_add(1, std::memory_order_relaxed) < limit;
}

inline bool diagLogOnce(bool& done) {
    if (done) return false;
    done = true;
    return true;
}

struct PreviewConfig {
    std::optional<float> pistonDuration;
    std::optional<bool>  smoothLight;
    std::optional<bool>  shotSupersample;
};

// One JSON parse of config.json for the hot-reloaded preview keys.
// Missing or invalid values stay unset so callers keep their current state.
// (The retired "directionLight" key is simply ignored if still present.)
inline PreviewConfig readPreviewConfig(std::string const& content) {
    PreviewConfig out;
    auto const    j = nlohmann::json::parse(content, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return out;
    if (auto it = j.find("pistonDuration"); it != j.end() && it->is_number()) {
        out.pistonDuration = it->get<float>();
    }
    if (auto it = j.find("smoothLight"); it != j.end()) {
        if (it->is_boolean()) {
            out.smoothLight = it->get<bool>();
        } else if (it->is_number_integer()) {
            out.smoothLight = (it->get<long long>() != 0);
        }
    }
    if (auto it = j.find("shotSupersample"); it != j.end()) {
        if (it->is_boolean()) {
            out.shotSupersample = it->get<bool>();
        } else if (it->is_number_integer()) {
            out.shotSupersample = (it->get<long long>() != 0);
        }
    }
    return out;
}

} // namespace structfix::preview
