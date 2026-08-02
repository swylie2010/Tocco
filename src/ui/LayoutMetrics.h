/**
 * LayoutMetrics: the single source of truth for the arrange-view column
 * geometry. Before this, the left/right bands were spelled with competing
 * magic numbers (150/160/275/280 on the left, 100/130 on the right) that had
 * to be kept in sync by hand. These named constants let every layout and
 * paint site derive its origin from one place.
 *
 * Header-only by design (no .cpp): they are compile-time constants, so there
 * is nothing to link.
 */
#pragma once

namespace MusiqueBox {
namespace Layout {

    constexpr float kLeftColumnW   = 230.0f;  // design 4 left sidebar / arrange origin
    constexpr float kRightColumnW  = 280.0f;  // design 4 Loops/Mixer column (END STATE; wired in T6)
    constexpr float kRulerH        = 30.0f;   // arrange ruler height (design 26; keep 30 until M4 reskin)
    constexpr float kDefaultTrackH = 64.0f;   // design header height; tracks stay resizable

} // namespace Layout
} // namespace MusiqueBox
