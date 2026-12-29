// SPDX-License-Identifier: MIT
// Exercises ABI validation without opening the user's shared memory.
#include "shm_host.h"
#include <limits>

using LibGlassKde::GlassShmHost;

int main() {
    auto r = libglass_region_preset(LIBGLASS_MATERIAL_HUD, false);
    r.win_w = 456;
    r.win_h = 142;
    r.x = 23;
    r.y = 17;
    r.w = 386;
    r.h = 92;
    if (!GlassShmHost::valid(r) || !GlassShmHost::matches(r, r.pid, 456, 142)
        || GlassShmHost::matches(r, r.pid + 1, 456, 142)
        || GlassShmHost::matches(r, r.pid, 456, 165)) return 1;
    for (auto bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        for (auto offset = offsetof(LibGlassRegion, win_w); offset < offsetof(LibGlassRegion, material); offset += sizeof(float)) {
            auto copy = r;
            std::memcpy(reinterpret_cast<char *>(&copy) + offset, &bad, sizeof(bad));
            if (GlassShmHost::valid(copy)) return 2;
        }
    }
    r.seq = 1;
    if (GlassShmHost::valid(r)) return 3;
    r.seq = 2;
    r.w = 0;
    if (GlassShmHost::valid(r)) return 4;
    r.w = 500;
    if (GlassShmHost::matches(r, r.pid, 456, 142)) return 5;
    return 0;
}
