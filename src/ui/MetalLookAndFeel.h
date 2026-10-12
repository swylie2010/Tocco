/**
 * MetalLookAndFeel.h — the single implementation of the brushed-metal look.
 *
 * Implements the handoff README's "Metal as a Formula": a 4-stop vertical
 * gradient with a hard band at ~55%, 1px brushed-grain stripes, a top inner
 * highlight, and a 1px border. drawMetalPanel() is THE one routine (skin
 * rule S4 — a second copy anywhere is a defect); everything else here maps
 * JUCE widget painting (buttons, combos) onto the active Finish palette.
 *
 * Interactions: MainComponent owns one instance, sets it as its LookAndFeel
 * (children inherit it), and calls setFinish() when the user picks from the
 * Finish menu. Large panels are cached as images because the app repaints at
 * 60fps and re-striping grain every frame would waste CPU on the UI thread.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <ui/Finish.h>
#include <map>

namespace MusiqueBox {

class MetalLookAndFeel : public juce::LookAndFeel_V4 {
public:
    MetalLookAndFeel();

    /** Swap the active finish; clears the panel image cache so every metal
        surface re-renders in the new palette on the next paint. */
    void setFinish(FinishId id);
    FinishId finishId() const { return mFinishId; }
    const Finish& finish() const { return mFinish; }

    /** The one metal formula. Draws directly (uncached) into g. */
    static void drawMetalPanel(juce::Graphics& g, juce::Rectangle<float> r,
                               const Finish& f, bool horizontalGrain,
                               float cornerRadius);

    /** Cached variant for big, stable panels (toolbar, status bar): renders
        once per (size, finish) into an image, then blits every frame. */
    void paintCachedPanel(juce::Graphics& g, juce::Rectangle<int> r,
                          bool horizontalGrain, float cornerRadius);
    void paintCachedPanel(juce::Graphics& g, juce::Rectangle<int> r,
                          const Finish& finish, bool horizontalGrain, float cornerRadius);

    static void paintCachedPanel(juce::Graphics& g, juce::Component& c, juce::Rectangle<int> r,
                                 bool horizontalGrain, float cornerRadius);
    static void paintCachedPanel(juce::Graphics& g, juce::Component& c, juce::Rectangle<int> r,
                                 const Finish& finish, bool horizontalGrain, float cornerRadius);

    // --- JUCE widget hooks ---
    void drawButtonBackground(juce::Graphics& g, juce::Button& b,
                              const juce::Colour& bg, bool highlighted,
                              bool down) override;
    void drawButtonText(juce::Graphics& g, juce::TextButton& b,
                        bool highlighted, bool down) override;
    juce::Font getTextButtonFont(juce::TextButton& b, int buttonHeight) override;
    void drawComboBox(juce::Graphics& g, int width, int height, bool isDown,
                      int buttonX, int buttonY, int buttonW, int buttonH,
                      juce::ComboBox& box) override;
    void positionComboBoxText(juce::ComboBox& box, juce::Label& label) override;
    // M2.5 Task 7: the always-visible menu bar is chrome like the toolbar, so
    // it reads from the active Finish too (skin rule S2) instead of falling
    // back to LookAndFeel_V4's default dark-theme menu bar colours.
    void drawMenuBarBackground(juce::Graphics& g, int width, int height,
                               bool isMouseOverBar, juce::MenuBarComponent& menuBar) override;
    void drawMenuBarItem(juce::Graphics& g, int width, int height, int itemIndex,
                         const juce::String& itemText, bool isMouseOverItem,
                         bool isMenuOpen, bool isMouseOverBar,
                         juce::MenuBarComponent& menuBar) override;
    juce::Font getMenuBarFont(juce::MenuBarComponent&, int, const juce::String&) override;
    int getMenuBarItemWidth(juce::MenuBarComponent&, int, const juce::String& itemText) override;
    void drawDocumentWindowTitleBar(juce::DocumentWindow& window, juce::Graphics& g,
                                    int w, int h, int titleSpaceX, int titleSpaceW,
                                    const juce::Image* icon, bool drawTitleTextOnLeft) override;
    void drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float minSliderPos, float maxSliderPos,
                          juce::Slider::SliderStyle style, juce::Slider& slider) override;

    /** Resolve the active finish from any component in the tree; falls back
        to Steel when the component isn't under a MetalLookAndFeel (tests). */
    static const Finish& activeFinish(const juce::Component& c);

private:
    void applyFinishColours();
    static void fillMetalBase(juce::Graphics& g, juce::Rectangle<float> r,
                              const Finish& f, float cornerRadius);
    static void overlayGrain(juce::Graphics& g, juce::Rectangle<float> r,
                             bool horizontalGrain, float cornerRadius);
    static void drawEdges(juce::Graphics& g, juce::Rectangle<float> r,
                          const Finish& f, float cornerRadius);
    void drawMetalButton(juce::Graphics& g, juce::Button& b, bool highlighted,
                         bool down);
    void drawAccentButton(juce::Graphics& g, juce::Rectangle<float> r);
    void drawTransportButton(juce::Graphics& g, juce::Button& b);
    void drawTransportGlyph(juce::Graphics& g, const juce::String& style,
                            juce::Rectangle<float> circle, bool lit);
    static juce::ColourGradient buttonGradient(juce::Rectangle<float> r,
                                               const Finish& f, bool toggledOn,
                                               bool down, bool highlighted);

    FinishId mFinishId{ FinishId::Steel };
    Finish mFinish{ finishFor(FinishId::Steel) };
    std::map<juce::String, juce::Image> mPanelCache;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MetalLookAndFeel)
};

} // namespace MusiqueBox
