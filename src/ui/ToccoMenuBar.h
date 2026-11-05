/**
 * ToccoMenuBar -- JUCE's menu bar, minus the one rule that made menus flash shut.
 *
 * WHY (Sowily, 2026-11-05, on both his computers): "when I hit file as if to save or export or
 * whatever, the menu there might flash up but go away immediately. It doesn't always do this
 * ... And this is true of any of the menu items."
 *
 * Measured the same day: a 100 ms click on File opened the menu and closed it again within
 * 50 ms, 30 times out of 30. The File menu is taller than the room below the bar on a
 * 1080-pixel screen at 125 %, so JUCE places it higher -- over the bar, under the mouse. On
 * release, juce::MenuBarComponent::mouseUp asks which bar item is under the mouse; the menu is
 * on top, so the answer is "none", and its rule "released over the bar but not on an item"
 * closes every menu. Whether it happens depends on the menu's height, the screen and the
 * window's position -- hence "it doesn't always".
 *
 * The repair keeps every other behaviour and changes only that: a release over an open menu
 * that covers the bar is a release over the MENU, so the bar leaves it alone. (Releasing on a
 * menu item straight after opening does not choose it: JUCE ignores the release of the press
 * that opened the menu.)
 */
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {

class ToccoMenuBar : public juce::MenuBarComponent {
public:
    using juce::MenuBarComponent::MenuBarComponent;

    void mouseUp(const juce::MouseEvent& e) override {
        if (releasedOverSomethingElse(e)) return;
        juce::MenuBarComponent::mouseUp(e);
    }

    /** True when the topmost thing under the release point is not this bar (a menu over it). */
    bool releasedOverSomethingElse(const juce::MouseEvent& e) const {
        auto* under = juce::Desktop::getInstance().findComponentAt(e.getScreenPosition());
        return under != nullptr && under != this && !isParentOf(under);
    }
};

} // namespace MusiqueBox
