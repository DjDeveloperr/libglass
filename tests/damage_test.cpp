// Build with -std=c++23 -Iinclude $(pkg-config --cflags --libs hyprutils pixman-1).
#include "../hypr-plugin/glass_damage.hpp"
#include <cassert>

int main() {
    using namespace GlassDamage;

    // Exercise the C allocator without opening the compositor's SHM segment.
    LibGlassShm shm{};
    LibGlassClient client{-1, &shm};
    const int left = libglass_alloc_slot(&client, 1);
    const int right = libglass_alloc_slot(&client, 2);
    assert(left >= 0 && right >= 0 && left != right);
    assert(libglass_alloc_slot(&client, 1) == left);
    assert(libglass_alloc_slot(&client, 2) == right);

    // A 1.5x monitor with a non-zero global origin. The two sampling margins
    // overlap, but a repaint in the sidebar should not propagate to the inspector.
    auto& sidebar = shm.regions[left];
    sidebar.blur_sigma = 6;
    sidebar.refract_px = 12;
    assert(samplingMargin(sidebar) == 30);
    State a{{1100, 300, 100, 200}, samplingMargin(sidebar), sidebar};
    State b{{1240, 300, 100, 200}, 30, shm.regions[right]};
    History history;
    auto frame = [&](const CRegion& damage) {
        history.add(a);
        history.add(b);
        return history.finish(damage, {1000, 200}, 1.5);
    };

    const CRegion unrelated = CRegion(0, 0, 1, 1).add(900, 900, 1, 1);
    assert(!frame({}).empty());
    assert(frame(unrelated).empty());
    assert(frame({}).empty());
    // One pixel just inside the left sampling margin, outside the actual canvas.
    auto changed = frame(CRegion(105, 150, 1, 1));
    assert(changed.containsPoint({200, 200}));
    assert(!changed.containsPoint({450, 200}));
    assert(frame(CRegion(104, 150, 1, 1)).empty());

    // A slot reorder is harmless. A generation or tint change is not.
    std::swap(a, b);
    assert(frame(unrelated).empty());
    a.region.seq += 2;
    changed = frame({});
    assert(!changed.containsPoint({200, 200}));
    assert(changed.containsPoint({450, 200}));
    a.region.tint[3] = 0.5f;
    assert(!frame({}).empty());

    a.box.x += 300;
    changed = frame({});
    assert(changed.containsPoint({450, 200}));
    assert(changed.containsPoint({900, 200}));
    history.add(b);
    changed = history.finish({}, {1000, 200}, 1.5);
    assert(changed.containsPoint({900, 200}));
    assert(!changed.containsPoint({200, 200}));
    history.add(b);
    assert(history.finish({}, {1000, 200}, 1.5).empty());

    // An output layout change must clear the previous device pixels too.
    history.add(b);
    changed = history.finish({}, {500, 200}, 1.25);
    assert(changed.containsPoint({200, 200}));
    assert(changed.containsPoint({800, 200}));
    assert(pixels({0.5, 0.5, 2, 2}, 1.5) == CBox(0, 0, 4, 4));
}
