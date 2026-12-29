/*
 * shm_host.h — Lock-free POSIX SHM host for KWin 6 libglass compositor effect.
 *
 * Exposes `/dev/shm/libglass-<euid>` (and legacy `/dev/shm/orion-glass-<euid>`)
 * with `plugin_alive = 1` so every libglass / cupertino-kit / Rune / Cirrus /
 * Spotlight / ActivityMonitor / Passwords / Lyra client automatically renders
 * compositor-native Liquid Glass on KDE Plasma 6 with zero app changes.
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "libglass.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace LibGlassKde {

static constexpr uint32_t ORION_GLASS_MAGIC     = 0x4F52474Cu; // "ORGL"
static constexpr uint32_t ORION_GLASS_VERSION   = 1u;
static constexpr uint32_t ORION_GLASS_MAX_SLOTS = 8u;

struct OrionGlassSlot {
    int32_t  pid;
    uint32_t active;
    float    win_w;
    float    win_h;
    float    sidebar_w;
    float    radius;
    float    opacity;
    uint32_t is_light;
    uint32_t seq;
};

struct OrionGlassShm {
    uint32_t       magic;
    uint32_t       version;
    uint32_t       plugin_alive;
    uint32_t       slot_count;
    OrionGlassSlot slots[ORION_GLASS_MAX_SLOTS];
};

class GlassShmHost {
public:
    GlassShmHost() = default;
    ~GlassShmHost() { shutdown(); }

    GlassShmHost(const GlassShmHost &) = delete;
    GlassShmHost &operator=(const GlassShmHost &) = delete;

    void init() {
        initNative();
        initOrionLegacy();
    }

    void shutdown() {
        if (m_shm) {
            __atomic_store_n(&m_shm->plugin_alive, 0u, __ATOMIC_RELEASE);
            munmap(m_shm, sizeof(LibGlassShm));
            m_shm = nullptr;
        }
        if (m_fd >= 0) {
            close(m_fd);
            m_fd = -1;
        }
        if (m_orionShm) {
            __atomic_store_n(&m_orionShm->plugin_alive, 0u, __ATOMIC_RELEASE);
            munmap(m_orionShm, sizeof(OrionGlassShm));
            m_orionShm = nullptr;
        }
        if (m_orionFd >= 0) {
            close(m_orionFd);
            m_orionFd = -1;
        }
    }

    bool hasActivePid(int32_t pid) const {
        if (pid <= 0) return false;
        if (m_shm) {
            for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
                const auto &r = m_shm->regions[i];
                if (__atomic_load_n(&r.pid, __ATOMIC_ACQUIRE) == pid
                    && (__atomic_load_n(&r.flags, __ATOMIC_ACQUIRE) & LIBGLASS_FLAG_ACTIVE)) {
                    return true;
                }
            }
        }
        if (m_orionShm) {
            for (uint32_t i = 0; i < ORION_GLASS_MAX_SLOTS; ++i) {
                const auto &s = m_orionShm->slots[i];
                if (__atomic_load_n(&s.pid, __ATOMIC_ACQUIRE) == pid
                    && __atomic_load_n(&s.active, __ATOMIC_ACQUIRE) != 0u) {
                    return true;
                }
            }
        }
        return false;
    }

    void collectNativeRegions(int32_t pid, float winW, float winH,
                              std::vector<LibGlassRegion> &out) const {
        if (!m_shm || pid <= 0) return;

        for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
            const LibGlassRegion *src = &m_shm->regions[i];
            if (__atomic_load_n(&src->pid, __ATOMIC_ACQUIRE) != pid)
                continue;

            LibGlassRegion copy {};
            bool ok = false;
            for (int attempt = 0; attempt < 4; ++attempt) {
                uint32_t seq1 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
                if (seq1 & 1u) continue;
                std::memcpy(&copy, src, sizeof(LibGlassRegion));
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                uint32_t seq2 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
                if (seq1 == seq2) {
                    ok = true;
                    break;
                }
            }
            if (!ok) continue;
            if (copy.pid != pid) continue;
            if (!(copy.flags & LIBGLASS_FLAG_ACTIVE)) continue;
            if (copy.opacity <= 0.001f || copy.w < 2.0f || copy.h < 2.0f) continue;

            // Match multi-window apps by declared window size when provided.
            if (copy.win_w > 1.0f && copy.win_h > 1.0f) {
                if (std::fabs(copy.win_w - winW) > 64.0f || std::fabs(copy.win_h - winH) > 64.0f) {
                    continue;
                }
            }
            out.push_back(copy);
        }
    }

    bool collectOrionLegacyRegion(int32_t pid, float winW, float winH,
                                  LibGlassRegion &out) const {
        if (!m_orionShm || pid <= 0) return false;

        for (uint32_t i = 0; i < ORION_GLASS_MAX_SLOTS; ++i) {
            OrionGlassSlot s = m_orionShm->slots[i];
            if (s.pid != pid || s.active == 0u || s.sidebar_w < 8.0f || s.opacity <= 0.001f)
                continue;
            if (s.win_w > 1.0f && s.win_h > 1.0f) {
                if (std::fabs(s.win_w - winW) > 64.0f || std::fabs(s.win_h - winH) > 64.0f)
                    continue;
            }
            out = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, s.is_light != 0u);
            out.pid     = pid;
            out.win_w   = winW;
            out.win_h   = winH;
            out.x       = 0.0f;
            out.y       = 0.0f;
            out.w       = s.sidebar_w;
            out.h       = winH;
            out.opacity = s.opacity;
            if (s.radius > 0.5f) {
                out.radii[0] = s.radius;
                out.radii[3] = s.radius;
            }
            return true;
        }
        return false;
    }

private:
    void initNative() {
        char name[64];
        libglass_shm_name(name, sizeof(name));
        m_fd = shm_open(name, O_RDWR | O_CREAT, 0600);
        if (m_fd < 0) return;

        struct stat st {};
        if (fstat(m_fd, &st) != 0 || static_cast<size_t>(st.st_size) < sizeof(LibGlassShm)) {
            if (ftruncate(m_fd, static_cast<off_t>(sizeof(LibGlassShm))) != 0) {
                close(m_fd);
                m_fd = -1;
                return;
            }
        }

        void *ptr = mmap(nullptr, sizeof(LibGlassShm), PROT_READ | PROT_WRITE, MAP_SHARED, m_fd, 0);
        if (ptr == MAP_FAILED) {
            close(m_fd);
            m_fd = -1;
            return;
        }

        m_shm = static_cast<LibGlassShm *>(ptr);
        uint32_t magic   = __atomic_load_n(&m_shm->magic, __ATOMIC_ACQUIRE);
        uint32_t version = __atomic_load_n(&m_shm->version, __ATOMIC_ACQUIRE);
        if (magic != LIBGLASS_MAGIC || version != LIBGLASS_VERSION) {
            std::memset(m_shm, 0, sizeof(LibGlassShm));
            m_shm->region_count = LIBGLASS_MAX_REGIONS;
            __atomic_store_n(&m_shm->version, LIBGLASS_VERSION, __ATOMIC_RELEASE);
            __atomic_store_n(&m_shm->magic, LIBGLASS_MAGIC, __ATOMIC_RELEASE);
        }

        __atomic_store_n(&m_shm->protocol_caps,
                         LIBGLASS_CAP_UNIFORM_BLUR
                             | LIBGLASS_CAP_PER_CORNER_SDF
                             | LIBGLASS_CAP_MULTI_REGION
                             | LIBGLASS_CAP_POPUP_GLASS,
                         __ATOMIC_RELEASE);
        __atomic_store_n(&m_shm->plugin_alive, 1u, __ATOMIC_RELEASE);
    }

    void initOrionLegacy() {
        std::string name = "/orion-glass-" + std::to_string(geteuid());
        m_orionFd        = shm_open(name.c_str(), O_RDWR | O_CREAT, 0600);
        if (m_orionFd < 0) return;

        if (ftruncate(m_orionFd, static_cast<off_t>(sizeof(OrionGlassShm))) != 0) {
            close(m_orionFd);
            m_orionFd = -1;
            return;
        }

        void *ptr = mmap(nullptr, sizeof(OrionGlassShm), PROT_READ | PROT_WRITE, MAP_SHARED, m_orionFd, 0);
        if (ptr == MAP_FAILED) {
            close(m_orionFd);
            m_orionFd = -1;
            return;
        }

        m_orionShm = static_cast<OrionGlassShm *>(ptr);
        if (m_orionShm->magic != ORION_GLASS_MAGIC || m_orionShm->version != ORION_GLASS_VERSION) {
            std::memset(m_orionShm, 0, sizeof(OrionGlassShm));
            m_orionShm->magic      = ORION_GLASS_MAGIC;
            m_orionShm->version    = ORION_GLASS_VERSION;
            m_orionShm->slot_count = ORION_GLASS_MAX_SLOTS;
        }
        __atomic_store_n(&m_orionShm->plugin_alive, 1u, __ATOMIC_RELEASE);
    }

    int            m_fd       = -1;
    LibGlassShm   *m_shm      = nullptr;
    int            m_orionFd  = -1;
    OrionGlassShm *m_orionShm = nullptr;
};

} // namespace LibGlassKde
