// SPDX-License-Identifier: MIT
#pragma once

#include "libglass.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sys/file.h>
#include <type_traits>
#include <vector>

namespace LibGlassKde {

struct OrionGlassSlot {
    int32_t pid;
    uint32_t active;
    float win_w, win_h, sidebar_w, radius, opacity;
    uint32_t is_light, seq;
};

struct OrionGlassShm {
    uint32_t magic, version, plugin_alive, slot_count;
    OrionGlassSlot entries[8];
};

// A writable client mapping can be truncated at any time. Never dereference
// one in KWin (SIGBUS). Read bounded snapshots outside the paint hooks.
template<typename Header>
class Segment {
public:
    Segment() = default;
    Segment(const Segment &) = delete;
    Segment &operator=(const Segment &) = delete;
    ~Segment() { closeHost(); }

    void openHost(const char *name, Header initial) {
        const int fd = shm_open(name, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return;
        struct stat st {};
        if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid()
            || (st.st_mode & 0077) || flock(fd, LOCK_EX | LOCK_NB)) {
            close(fd);
            return;
        }
        Header current {};
        if (!st.st_size) {
            if (pwrite(fd, &initial, sizeof(initial), 0) != sizeof(initial)) {
                close(fd);
                return;
            }
        } else if (st.st_size != sizeof(current)
                   || pread(fd, &current, sizeof(current), 0) != sizeof(current)
                   || current.magic != initial.magic || current.version != initial.version
                   || current.plugin_alive != 0) {
            // Do not reset an incompatible or already hosted segment.
            close(fd);
            return;
        }
        if (st.st_size && currentCount(current) != currentCount(initial)) {
            close(fd);
            return;
        }
        if constexpr (std::is_same_v<Header, LibGlassShm>) {
            if (pwrite(fd, &initial.protocol_caps, 4, offsetof(Header, protocol_caps)) != 4) {
                close(fd);
                return;
            }
        }
        const uint32_t alive = 1;
        if (pwrite(fd, &alive, 4, offsetof(Header, plugin_alive)) != 4) {
            close(fd);
            return;
        }
        m_fd = fd;
        m_magic = initial.magic;
        m_version = initial.version;
    }

    void closeHost() {
        if (m_fd < 0) return;
        const uint32_t alive = 0;
        const auto result = pwrite(m_fd, &alive, 4, offsetof(Header, plugin_alive));
        (void)result;
        close(m_fd);
        m_fd = -1;
    }

    bool read(Header &value) const {
        return m_fd >= 0 && pread(m_fd, &value, sizeof(value), 0) == sizeof(value)
            && value.magic == m_magic && value.version == m_version && value.plugin_alive == 1;
    }

private:
    static uint32_t currentCount(const LibGlassShm &data) { return data.region_count; }
    static uint32_t currentCount(const OrionGlassShm &data) { return data.slot_count; }
    int m_fd = -1;
    uint32_t m_magic = 0, m_version = 0;
};

class GlassShmHost {
public:
    void init() {
        char name[64];
        libglass_shm_name(name, sizeof(name));
        LibGlassShm native {};
        native.magic = LIBGLASS_MAGIC;
        native.version = LIBGLASS_VERSION;
        native.region_count = LIBGLASS_MAX_REGIONS;
        native.protocol_caps = LIBGLASS_CAP_UNIFORM_BLUR | LIBGLASS_CAP_PER_CORNER_SDF
                             | LIBGLASS_CAP_MULTI_REGION;
        m_native.openHost(name, native);

        snprintf(name, sizeof(name), "/orion-glass-%u", unsigned(geteuid()));
        m_legacy.openHost(name, {0x4F52474Cu, 1, 0, 8, {}});
    }

    static bool valid(const LibGlassRegion &r) {
        if (r.pid <= 0 || !(r.flags & LIBGLASS_FLAG_ACTIVE) || (r.seq & 1)
            || r.material > LIBGLASS_MATERIAL_CUSTOM) return false;
        // All ABI fields from win_w through canvas_pad are binary32.
        std::array<float, (offsetof(LibGlassRegion, material) - offsetof(LibGlassRegion, win_w)) / 4> values;
        std::memcpy(values.data(), &r.win_w, sizeof(values));
        for (float v : values) {
            if (!std::isfinite(v) || std::abs(v) > 32768) return false;
        }
        return r.win_w >= 0 && r.win_h >= 0 && r.x >= 0 && r.y >= 0 && r.w >= 2 && r.h >= 2
            && r.opacity > 0.001f && r.opacity <= 1 && r.scale > 0 && r.scale <= 1.5f
            && r.blur_sigma >= 0 && r.blur_sigma <= 48 && r.canvas_pad >= 0 && r.canvas_pad <= 96
            && r.bevel_w >= 0 && r.bevel_w <= 128 && r.refract_px >= 0 && r.refract_px <= 128
            && r.shadow_strength >= 0 && r.shadow_strength <= 1 && r.spec_power >= 0 && r.spec_power <= 4
            && r.adaptive_max >= 0 && r.adaptive_max <= 1 && r.saturation >= 0 && r.saturation <= 4
            && std::ranges::all_of(r.tint, [](float v) { return v >= 0 && v <= 1; });
    }

    static bool matches(const LibGlassRegion &r, int pid, double w, double h) {
        return r.pid == pid && (r.win_w == 0 || std::abs(r.win_w - w) <= 1)
            && (r.win_h == 0 || std::abs(r.win_h - h) <= 1)
            && r.x + r.w <= w + 1 && r.y + r.h <= h + 1;
    }

    // Check the entire slot in two consecutive snapshots, including PID,
    // flags and sequence. Ignore busy writers until the next timer tick.
    std::vector<LibGlassRegion> readRegions() {
        const auto now = std::chrono::steady_clock::now();
        const bool checkPids = now >= m_nextCheck;
        if (checkPids) m_nextCheck = now + std::chrono::seconds(1);
        std::vector<LibGlassRegion> out;
        LibGlassShm a, b;
        if (m_native.read(a) && m_native.read(b) && a.region_count == LIBGLASS_MAX_REGIONS
            && b.region_count == a.region_count) {
            for (unsigned i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
                const auto &r = a.regions[i];
                if (valid(r) && !std::memcmp(&r, &b.regions[i], sizeof(r))
                    && m_owners[i].live(r, checkPids)) out.push_back(r);
            }
        }
        OrionGlassShm c, d;
        if (m_legacy.read(c) && m_legacy.read(d) && c.slot_count == 8 && d.slot_count == 8) {
            for (unsigned i = 0; i < 8; ++i) {
                const auto &s = c.entries[i];
                if (s.pid <= 0 || !s.active || (s.seq & 1) || std::memcmp(&s, &d.entries[i], sizeof(s))
                    || std::ranges::any_of(out, [&](const auto &r) { return r.pid == s.pid; })) continue;
                auto r = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, s.is_light);
                r.pid = s.pid;
                r.seq = s.seq;
                r.win_w = s.win_w;
                r.h = r.win_h = s.win_h;
                r.w = s.sidebar_w;
                r.opacity = s.opacity;
                r.radii[0] = r.radii[3] = s.radius;
                if (valid(r) && m_owners[LIBGLASS_MAX_REGIONS + i].live(r, checkPids)) out.push_back(r);
            }
        }
        return out;
    }

private:
    // Remember dead owners without clearing a slot another client may
    // already be reclaiming. A reused PID must publish a new sequence.
    struct Owner {
        int pid = 0;
        uint32_t seq = 0;
        bool dead = false;
        bool live(const LibGlassRegion &r, bool check) {
            if (pid == r.pid && seq == r.seq && dead) return false;
            if (pid != r.pid || dead || check) {
                dead = kill(r.pid, 0) < 0 && errno == ESRCH;
            }
            pid = r.pid;
            seq = r.seq;
            return !dead;
        }
    };
    std::array<Owner, LIBGLASS_MAX_REGIONS + 8> m_owners {};
    std::chrono::steady_clock::time_point m_nextCheck {};
    Segment<LibGlassShm> m_native;
    Segment<OrionGlassShm> m_legacy;
};

} // namespace LibGlassKde
