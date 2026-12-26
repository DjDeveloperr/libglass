#include "libglass.h"

#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    static_assert(sizeof(LibGlassRegion) == 128);
    static_assert(offsetof(LibGlassShm, regions) == 64);

    LibGlassRegion hud = libglass_region_preset(LIBGLASS_MATERIAL_HUD, false);
    assert(hud.material == LIBGLASS_MATERIAL_HUD);
    assert((hud.flags & LIBGLASS_FLAG_ACTIVE) != 0);
    assert((hud.flags & LIBGLASS_FLAG_SHADOW) != 0);
    assert(hud.tint[0] == 0.0f && hud.tint[1] == 0.0f && hud.tint[2] == 0.0f);

    LibGlassRegion sidebar = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, false);
    assert(sidebar.radii[0] < 0.0f && sidebar.radii[1] == 0.0f);
    assert(sidebar.radii[2] == 0.0f && sidebar.radii[3] < 0.0f);

    LibGlassClient client{};
    assert(libglass_open(&client));
    int slot = libglass_alloc_slot(&client, 9999u);
    assert(slot >= 0);

    hud.surface_id = 9999u;
    hud.x = 10.0f;
    hud.y = 20.0f;
    hud.w = 640.0f;
    hud.h = 56.0f;
    assert(libglass_update_slot(&client, slot, &hud));
    assert((client.shm->regions[slot].seq & 1u) == 0u);
    assert(client.shm->regions[slot].w == 640.0f);

    libglass_clear_slot(&client, slot);
    assert(client.shm->regions[slot].pid == 0);
    libglass_close(&client);

    std::printf("libglass C++20 ABI test passed (sizeof(LibGlassRegion)=%zu, sizeof(LibGlassShm)=%zu)\n",
                sizeof(LibGlassRegion), sizeof(LibGlassShm));
    return 0;
}
