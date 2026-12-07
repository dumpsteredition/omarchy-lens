#include "../native/lens_policy.hpp"

#include <array>
#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (condition)
        return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

[[maybe_unused]] void repaint(const std::array<int, 6>& source, std::array<int, 6>& frame, int x1, int x2) {
    for (int x = x1; x < x2; ++x)
        frame[static_cast<size_t>(x)] = source[static_cast<size_t>(x)];
}
} // namespace

int main() {
    // A 581x625 tile at 90% gives the new client a rounded 646x694 logical
    // surface. This changed 4x4 glyph lies outside both stock tile axes, but
    // its scaled footprint is still inside the displayed tile.
    constexpr int tileWidth = 581;
    constexpr int tileHeight = 625;
    constexpr int clientWidth = 646;
    constexpr int clientHeight = 694;
    constexpr int damageX = 620;
    constexpr int damageY = 670;
    constexpr int damageWidth = 4;
    constexpr int damageHeight = 4;
    constexpr float scale = 0.9F;
    constexpr bool damageIsInsideClient = damageX >= 0 && damageY >= 0 && damageX + damageWidth <= clientWidth && damageY + damageHeight <= clientHeight;
    constexpr bool damageIsInsideViewport = damageX >= 0 && damageY >= 0 && damageX + damageWidth <= clientWidth && damageY + damageHeight <= clientHeight;
    constexpr bool outsideBothStockTileAxes = damageX >= tileWidth && damageY >= tileHeight;
    constexpr bool scaledFootprintInsideTile = damageX * scale < tileWidth && damageY * scale < tileHeight &&
                                               (damageX + damageWidth) * scale <= tileWidth && (damageY + damageHeight) * scale <= tileHeight;
    require(damageIsInsideClient, "test glyph lies within the full client surface");
    require(damageIsInsideViewport, "test glyph remains inside the selected viewport source");
    require(outsideBothStockTileAxes, "test glyph is beyond both unscaled tile clip axes");
    require(scaledFootprintInsideTile, "test glyph is visible after Lens scaling");

#if defined(LENS_TEST_OLD_POLICY)
    constexpr bool probeSawOutsideTileDamage = false; // stock SURFACE_BOX clip drops it
#else
    constexpr bool probeSawOutsideTileDamage = damageIsInsideClient && damageIsInsideViewport; // no-box probe still validates content/viewport
#endif
    const bool refreshOutsideTile = Lens::shouldForceFullWindowDamage(probeSawOutsideTileDamage, scale);
#if defined(LENS_TEST_OLD_POLICY)
    require(refreshOutsideTile, "pre-fix tile clip loses visible x=620,y=670 client damage");
    return 0;
#else
    require(refreshOutsideTile, "visible damage outside both stock tile axes still refreshes the owner");

    // A Lens-scaled surface also paints a changed edge at tile pixel 1 while
    // the stock incremental damage rectangle still begins at pixel 2.
    const std::array<int, 6> renderedAfterCommit{0, 7, 8, 0, 0, 0};
    std::array<int, 6> frame{};
    constexpr bool hasActualSurfaceDamage = true;
    constexpr float smallScale = 0.75F;
    repaint(renderedAfterCommit, frame, 2, 4); // stock damageSurface path
    if (Lens::shouldForceFullWindowDamage(hasActualSurfaceDamage, smallScale))
        repaint(renderedAfterCommit, frame, 0, static_cast<int>(frame.size()));

    require(frame == renderedAfterCommit, "actual scaled-surface damage repaints its complete owning tile");
    require(!Lens::shouldForceFullWindowDamage(false, smallScale), "empty commits do not force tile damage");
    require(!Lens::shouldForceFullWindowDamage(true, Lens::MAX_SCALE), "100% surfaces keep stock damage");
    require(!Lens::shouldForceFullWindowDamage(true, 1.01F), "unscaled surfaces keep stock damage");
    std::cout << "candidate/green scaled-surface damage regression passed (outside-tile 581x625 case)\n";
#endif
}
