#pragma once

#include "libglass.h"
#include <hyprutils/math/Region.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace GlassDamage {
using Hyprutils::Math::CBox;
using Hyprutils::Math::CRegion;
using Hyprutils::Math::Vector2D;

// Hyprland tracks damage in monitor-local device pixels. Round outwards at
// fractional scales so even a single changed edge pixel invalidates the glass.
inline CBox pixels(const CBox& local, double scale) {
    const double x = std::floor(local.x * scale);
    const double y = std::floor(local.y * scale);
    return {x, y, std::ceil((local.x + local.w) * scale) - x, std::ceil((local.y + local.h) * scale) - y};
}

inline bool intersects(const CRegion& damage, const CBox& box) {
    return !damage.copy().intersect(box).empty();
}

inline double samplingMargin(const LibGlassRegion& region) {
    const double sigma = region.blur_sigma > 0.1f ? region.blur_sigma : 6.0;
    return std::max<double>(region.canvas_pad, std::ceil(3.0 * sigma + std::abs(region.refract_px)));
}

struct State {
    CBox box;
    double pad;
    LibGlassRegion region{};
    float alpha = 1.0f;
    float rounding = 0.0f;
    bool focused = false;

    bool operator==(const State& other) const {
        // The 128-byte ABI has no padding. Include PID, surface_id, rect, seq
        // and every material field, independent of SHM slot/iteration order.
        return box == other.box && pad == other.pad && alpha == other.alpha
            && rounding == other.rounding && focused == other.focused
            && std::memcmp(&region, &other.region, sizeof(region)) == 0;
    }
};

class History {
  public:
    void add(const State& state) { current.push_back(state); }

    CRegion finish(const CRegion& original, const Vector2D& origin, double scale) {
        CRegion extra;
        const bool sameOutput = origin == previousOrigin && scale == previousScale;
        for (const auto& state : current) {
            const auto box = pixels(state.box.copy().translate(-origin).expand(state.pad), scale);
            auto old = sameOutput ? std::find(previous.begin(), previous.end(), state) : previous.end();
            if (old == previous.end() || intersects(original, box))
                extra.add(box);
            if (old != previous.end()) {
                *old = previous.back();
                previous.pop_back();
            }
        }
        // Unmatched states moved, changed or disappeared. Clear their old
        // footprints once, even when no decoration draw ran for this frame.
        for (const auto& old : previous)
            extra.add(pixels(old.box.copy().translate(-previousOrigin).expand(old.pad), previousScale));
        previousOrigin = origin;
        previousScale = scale;
        previous.clear();
        previous.swap(current);
        return extra;
    }

  private:
    Vector2D previousOrigin{};
    double previousScale = 1.0;
    std::vector<State> previous, current;
};
} // namespace GlassDamage
