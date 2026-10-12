/**
 * MetalLookAndFeel.cpp — implementation of the brushed-metal widget painting.
 * See the header for the architecture story. Every routine here follows the
 * handoff README's formulas; the README (and its HTML reference) is the spec.
 */
#include <ui/MetalLookAndFeel.h>
#include <ui/Icons.h>

namespace MusiqueBox {

MetalLookAndFeel::MetalLookAndFeel() {
    // Why: unstyled widgets (sliders, popups) should sit comfortably on the
    // dark arrange area until their own milestone reskins them.
    setColourScheme(getDarkColourScheme());
    setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xff1B1D22));
    applyFinishColours();
}

void MetalLookAndFeel::setFinish(FinishId id) {
    if (mFinishId == id) return;
    mFinishId = id;
    mFinish = finishFor(id);
    // Why: cached panel images are baked in the old palette — drop them all
    // so the next paint re-renders every surface in the new finish.
    mPanelCache.clear();
    applyFinishColours();
}

void MetalLookAndFeel::applyFinishColours() {
    // Widgets that draw their own text (combo labels) read these colour ids;
    // setting them here — never during paint — avoids repaint feedback loops.
    setColour(juce::ComboBox::textColourId, finish().ink);
    setColour(juce::ComboBox::arrowColourId, finish().ink);
}

const Finish& MetalLookAndFeel::activeFinish(const juce::Component& c) {
    if (auto* metal = dynamic_cast<const MetalLookAndFeel*>(&c.getLookAndFeel())) {
        return metal->finish();
    }
    static const Finish sFallback = finishFor(FinishId::Steel);
    return sFallback;
}

// --- The metal formula (README "Metal as a Formula", steps 1-4) ---

void MetalLookAndFeel::fillMetalBase(juce::Graphics& g, juce::Rectangle<float> r,
                                     const Finish& f, float cornerRadius) {
    // Step 1: 4-stop vertical gradient. The B->C jump between 45% and 58%
    // is what reads as the polished-metal band.
    juce::ColourGradient grad(f.a, r.getX(), r.getY(), f.d, r.getX(), r.getBottom(), false);
    grad.addColour(0.45, f.b);
    grad.addColour(0.58, f.c);
    g.setGradientFill(grad);
    g.fillRoundedRectangle(r, cornerRadius);
}

void MetalLookAndFeel::overlayGrain(juce::Graphics& g, juce::Rectangle<float> r,
                                    bool horizontalGrain, float cornerRadius) {
    // Step 2: 1px alternating stripes every 3px — the "brushed" texture.
    // Grain follows the panel's long axis (vertical stripes on horizontal
    // panels, per the README).
    juce::Graphics::ScopedSaveState clip(g);
    juce::Path rounded;
    rounded.addRoundedRectangle(r, cornerRadius);
    g.reduceClipRegion(rounded);
    const juce::Colour light = juce::Colours::white.withAlpha(0.085f);
    const juce::Colour dark = juce::Colours::black.withAlpha(0.045f);
    float end = horizontalGrain ? r.getBottom() : r.getRight();
    for (float p = horizontalGrain ? r.getY() : r.getX(); p < end; p += 3.0f) {
        g.setColour(light);
        if (horizontalGrain) g.fillRect(r.getX(), p, r.getWidth(), 1.0f);
        else                 g.fillRect(p, r.getY(), 1.0f, r.getHeight());
        g.setColour(dark);
        if (horizontalGrain) g.fillRect(r.getX(), p + 1.0f, r.getWidth(), 1.0f);
        else                 g.fillRect(p + 1.0f, r.getY(), 1.0f, r.getHeight());
    }
}

void MetalLookAndFeel::drawEdges(juce::Graphics& g, juce::Rectangle<float> r,
                                 const Finish& f, float cornerRadius) {
    // Step 3: top inner highlight — near-white on light finishes, subtle on
    // dark ones (a bright line on Gunmetal would read as a glitch).
    g.setColour(juce::Colours::white.withAlpha(f.isDark ? 0.18f : 0.85f));
    g.fillRect(r.getX() + cornerRadius, r.getY() + 1.0f,
               r.getWidth() - cornerRadius * 2.0f, 1.0f);
    // Step 4: 1px border in the finish's line colour.
    g.setColour(f.line);
    g.drawRoundedRectangle(r.reduced(0.5f), cornerRadius, 1.0f);
}

void MetalLookAndFeel::drawMetalPanel(juce::Graphics& g, juce::Rectangle<float> r,
                                      const Finish& f, bool horizontalGrain,
                                      float cornerRadius) {
    if (r.isEmpty()) return; // Startup layouts can hand us zero-size rects.
    fillMetalBase(g, r, f, cornerRadius);
    overlayGrain(g, r, horizontalGrain, cornerRadius);
    drawEdges(g, r, f, cornerRadius);
}

void MetalLookAndFeel::paintCachedPanel(juce::Graphics& g, juce::Rectangle<int> r,
                                        bool horizontalGrain, float cornerRadius) {
    paintCachedPanel(g, r, finish(), horizontalGrain, cornerRadius);
}

void MetalLookAndFeel::paintCachedPanel(juce::Graphics& g, juce::Rectangle<int> r,
                                        const Finish& finish, bool horizontalGrain, float cornerRadius) {
    if (r.isEmpty()) return;
    juce::String key = juce::String(r.getWidth()) + "x" + juce::String(r.getHeight())
                       + (horizontalGrain ? "h" : "v") + juce::String(cornerRadius)
                       + "_" + finish.a.toString() + "_" + finish.b.toString()
                       + "_" + finish.c.toString() + "_" + finish.d.toString();
    auto it = mPanelCache.find(key);
    if (it == mPanelCache.end()) {
        // Why a cap: window resizing generates many one-off sizes; without a
        // limit the cache would grow for the whole session.
        if (mPanelCache.size() > 64) mPanelCache.clear();
        juce::Image img(juce::Image::ARGB, r.getWidth(), r.getHeight(), true);
        juce::Graphics ig(img);
        drawMetalPanel(ig, { 0.0f, 0.0f, (float)r.getWidth(), (float)r.getHeight() },
                       finish, horizontalGrain, cornerRadius);
        it = mPanelCache.emplace(key, std::move(img)).first;
    }
    // Why full opacity: JUCE pastes an image at the opacity of the last colour
    // the caller set. The arrange paint sets faint grid colours just before the
    // ruler, so the ruler's metal came out at 18% — nearly black in light
    // Finishes (F51 s1 notes §2.2). A panel is solid metal whatever came before.
    juce::Graphics::ScopedSaveState keepCallerColour(g);
    g.setOpacity(1.0f);
    g.drawImageAt(it->second, r.getX(), r.getY());
}

void MetalLookAndFeel::paintCachedPanel(juce::Graphics& g, juce::Component& c, juce::Rectangle<int> r,
                                        bool horizontalGrain, float cornerRadius) {
    if (auto* ml = dynamic_cast<MetalLookAndFeel*>(&c.getLookAndFeel())) {
        ml->paintCachedPanel(g, r, horizontalGrain, cornerRadius);
    } else {
        drawMetalPanel(g, r.toFloat(), finishFor(FinishId::Steel), horizontalGrain, cornerRadius);
    }
}

void MetalLookAndFeel::paintCachedPanel(juce::Graphics& g, juce::Component& c, juce::Rectangle<int> r,
                                        const Finish& finish, bool horizontalGrain, float cornerRadius) {
    if (auto* ml = dynamic_cast<MetalLookAndFeel*>(&c.getLookAndFeel())) {
        ml->paintCachedPanel(g, r, finish, horizontalGrain, cornerRadius);
    } else {
        drawMetalPanel(g, r.toFloat(), finish, horizontalGrain, cornerRadius);
    }
}

// --- Buttons ---

juce::ColourGradient MetalLookAndFeel::buttonGradient(juce::Rectangle<float> r,
                                                      const Finish& f, bool toggledOn,
                                                      bool down, bool highlighted) {
    auto stop = [&](int i) {
        juce::Colour c = toggledOn ? f.chipOnStop(i) : f.buttonStop(i);
        if (down) c = c.darker(0.08f);              // README: pressed darkens ~8%
        else if (highlighted) c = c.brighter(0.05f); // README: hover brightens ~5%
        return c;
    };
    // Pressed inverts the gradient (light at bottom) so the button reads as
    // physically pushed in.
    juce::ColourGradient grad(stop(down ? 3 : 0), r.getX(), r.getY(),
                              stop(down ? 0 : 3), r.getX(), r.getBottom(), false);
    grad.addColour(0.45, stop(down ? 2 : 1));
    grad.addColour(0.58, stop(down ? 1 : 2));
    return grad;
}

void MetalLookAndFeel::drawMetalButton(juce::Graphics& g, juce::Button& b,
                                       bool highlighted, bool down) {
    auto r = b.getLocalBounds().toFloat().reduced(0.5f);
    const Finish& f = finish();
    bool on = b.getToggleState();
    g.setGradientFill(buttonGradient(r, f, on, down, highlighted));
    g.fillRoundedRectangle(r, 5.0f);
    // Inset top highlight makes the face read as a raised machined surface.
    g.setColour(juce::Colours::white.withAlpha(on ? 0.6f : (f.isDark ? 0.2f : 0.9f)));
    g.fillRect(r.getX() + 5.0f, r.getY() + 1.0f, r.getWidth() - 10.0f, 1.0f);
    g.setColour(on ? f.chipOnBorder() : f.buttonBorder());
    g.drawRoundedRectangle(r, 5.0f, 1.0f);
}

void MetalLookAndFeel::drawAccentButton(juce::Graphics& g, juce::Rectangle<float> r) {
    const Finish& f = finish();
    // Active panel toggles fill with the Glow-derived accent (README toolbar
    // spec: "active = filled accent gradient, white text").
    juce::ColourGradient grad(f.accentStop(0), r.getX(), r.getY(),
                              f.accentStop(2), r.getX(), r.getBottom(), false);
    grad.addColour(0.5, f.accentStop(1));
    g.setGradientFill(grad);
    g.fillRoundedRectangle(r, 5.0f);
    g.setColour(f.accentStop(2).darker(0.2f));
    g.drawRoundedRectangle(r, 5.0f, 1.0f);
}

void MetalLookAndFeel::drawTransportButton(juce::Graphics& g, juce::Button& b) {
    auto bounds = b.getLocalBounds().toFloat();
    float dia = juce::jmin(bounds.getWidth(), bounds.getHeight()) - 2.0f;
    auto circle = bounds.withSizeKeepingCentre(dia, dia);
    const Finish& f = finish();
    bool lit = b.getToggleState();
    // Radial chrome: bright centre falling to a dark rim (README transport
    // spec), derived from the finish's button stops so all finishes match.
    juce::ColourGradient grad(f.buttonStop(0), circle.getCentreX(),
                              circle.getCentreY() - dia * 0.22f,
                              f.buttonStop(2).darker(0.15f),
                              circle.getCentreX(), circle.getBottom(), true);
    grad.addColour(0.4, f.buttonStop(1));
    grad.addColour(0.75, f.buttonStop(2));
    g.setGradientFill(grad);
    g.fillEllipse(circle);
    if (b.isDown()) { // Pressed: darken the whole face.
        g.setColour(juce::Colours::black.withAlpha(0.15f));
        g.fillEllipse(circle);
    }
    g.setColour(f.line);
    g.drawEllipse(circle.reduced(0.5f), 1.0f);
    drawTransportGlyph(g, b.getProperties()["metalStyle"].toString(), circle, lit);
}

void MetalLookAndFeel::drawTransportGlyph(juce::Graphics& g, const juce::String& style,
                                          juce::Rectangle<float> circle, bool lit) {
    auto inner = circle.reduced(circle.getWidth() * 0.32f);
    if (style == "transportPlay") {
        Icons::drawIcon(g, Icons::Play, inner, kPlayGreen, false);
    } else if (style == "transportStop") {
        Icons::drawIcon(g, Icons::Stop, inner, finish().ink, false);
    } else if (style == "transportRecord") {
        if (lit) { // Recording: a soft red halo behind the dot (README glow spec).
            g.setColour(kRecordRed.withAlpha(0.4f));
            g.fillEllipse(inner.expanded(inner.getWidth() * 0.45f));
        }
        Icons::drawIcon(g, Icons::Record, inner, kRecordRed, false);
    }
}

void MetalLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& b,
                                            const juce::Colour&, bool highlighted,
                                            bool down) {
    juce::String style = b.getProperties()["metalStyle"].toString();
    auto r = b.getLocalBounds().toFloat().reduced(0.5f);
    if (style.startsWith("transport")) {
        drawTransportButton(g, b);
    } else if (style == "accent" && b.getToggleState()) {
        drawAccentButton(g, r);
    } else if (style == "activeTool") {
        juce::ColourGradient cg(juce::Colour(0xffd8ecfa), r.getX(), r.getY(),
                                 juce::Colour(0xff8fbfe0), r.getX(), r.getBottom(), false);
        cg.addColour(0.55, juce::Colour(0xffa9cfec));
        g.setGradientFill(cg);
        g.fillRoundedRectangle(r, 5.0f);
        g.setColour(juce::Colours::white.withAlpha(0.9f));
        g.fillRect(r.getX() + 5.0f, r.getY() + 1.0f, r.getWidth() - 10.0f, 1.0f);
        g.setColour(juce::Colour(0xff5f87a8));
        g.drawRoundedRectangle(r, 5.0f, 1.0f);
    } else {
        drawMetalButton(g, b, highlighted, down);
    }
}

void MetalLookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& b,
                                      bool, bool) {
    juce::String style = b.getProperties()["metalStyle"].toString();
    if (style.startsWith("transport")) return; // Glyph already painted.
    const Finish& f = finish();
    juce::Colour textColour = f.ink;
    if (b.getToggleState()) {
        if (style == "armChip")          textColour = kRecordRed;          // armed: the dot glyph itself glows red
        else if (style == "accent")      textColour = juce::Colours::white;
        else                             textColour = f.chipOnInk();
    }
    if (style == "activeTool")           textColour = juce::Colour(0xff0c3a5c);
    if (!b.isEnabled()) textColour = textColour.withAlpha(0.4f);

    auto iconVar = b.getProperties()["iconType"];
    if (!iconVar.isVoid()) {
        Icons::IconType icon = static_cast<Icons::IconType>(static_cast<int>(iconVar));
        auto r = b.getLocalBounds().toFloat().reduced(4.0f, 2.0f);
        
        bool iconOnly = b.getButtonText().isEmpty() || (bool)b.getProperties()["iconOnly"] || b.getProperties()["iconOnly"].toString() == "1";

        // F34c s2b: a setting an icon cannot say.
        //
        // The toolbar is icon-only in BOTH of its layouts -- `setToolbarLabeled`
        // is never called with true anywhere in the program -- so a button's
        // caption is always empty, and any code that writes a value into that
        // caption has never run. The Count-In button knows how many bars of
        // click are coming and had nowhere to say it except a tooltip you have
        // to hover and wait for. Sowily set it to 2, heard clicks, and could not
        // tell whether he had got 2 bars or 1.
        //
        // So: `iconBadge` is a short string drawn BESIDE the icon, at the same
        // 12px the rest of the toolbar uses and in the same ink as the glyph.
        // Not a corner badge -- a corner badge on a 28px chip is 8px type, and
        // small type is the thing this project keeps having to undo.
        juce::String badge = b.getProperties()["iconBadge"].toString();
        if (iconOnly && badge.isNotEmpty()) {
            auto iconArea = r.removeFromLeft(16.0f);
            Icons::drawIcon(g, icon, iconArea, textColour, !b.getToggleState());
            r.removeFromLeft(2.0f);
            g.setColour(textColour);
            g.setFont(getTextButtonFont(b, b.getHeight()));
            g.drawText(badge, r, juce::Justification::centredLeft, false);
            return;
        }

        if (iconOnly) {
            // Draw only the icon centered
            bool mirror = b.getProperties()["mirrorIcon"].toString() == "1" || (bool)b.getProperties()["mirrorIcon"];
            if (mirror) {
                g.saveState();
                g.addTransform(juce::AffineTransform::scale(-1.0f, 1.0f, r.getCentreX(), r.getCentreY()));
                Icons::drawIcon(g, icon, r, textColour, !b.getToggleState());
                g.restoreState();
            } else {
                Icons::drawIcon(g, icon, r, textColour, !b.getToggleState());
            }
            return;
        } else {
            // Draw icon on the left, text on the right
            auto iconArea = r.removeFromLeft(16.0f);
            Icons::drawIcon(g, icon, iconArea, textColour, false);
            r.removeFromLeft(4.0f); // Spacing
            
            g.setColour(textColour);
            g.setFont(getTextButtonFont(b, b.getHeight()));
            g.drawText(b.getButtonText(), r, juce::Justification::centredLeft, true);
            return;
        }
    }

    g.setColour(textColour);
    g.setFont(getTextButtonFont(b, b.getHeight()));
    g.drawText(b.getButtonText(), b.getLocalBounds().reduced(4, 0),
               juce::Justification::centred, true);
}

juce::Font MetalLookAndFeel::getTextButtonFont(juce::TextButton&, int) {
    // README toolbar type: system UI font, ~11.5-12px medium weight.
    return juce::Font(12.0f, juce::Font::bold);
}

void MetalLookAndFeel::drawComboBox(juce::Graphics& g, int width, int height, bool isDown,
                                    int, int, int, int, juce::ComboBox& box) {
    auto r = juce::Rectangle<float>(0.0f, 0.0f, (float)width, (float)height).reduced(0.5f);
    const Finish& f = finish();
    g.setGradientFill(buttonGradient(r, f, false, isDown, false));
    g.fillRoundedRectangle(r, 5.0f);
    g.setColour(f.buttonBorder());
    g.drawRoundedRectangle(r, 5.0f, 1.0f);

    auto rArea = r.reduced(4.0f, 2.0f);
    const bool isSnap = (bool)box.getProperties()["isSnap"]
                     || box.getProperties()["isSnap"].toString() == "1";
    // The toolbar gives this selector 80-100 px in its supported layouts.
    // Painting a 16 px icon underneath JUCE's label changed "Snap" into the
    // visibly false "Shap". Keep the icon only when there is room for both.
    if (isSnap && width >= 120) {
        auto iconArea = rArea.removeFromLeft(16.0f);
        Icons::drawIcon(g, Icons::Snap, iconArea, f.ink, false);
        rArea.removeFromLeft(4.0f); // gap
    }

    // Arrow in ink, right-aligned like the README's "Snap: Beat (arrow)" chip.
    juce::Path arrow;
    float ax = (float)width - 14.0f, ay = (float)height * 0.5f;
    arrow.addTriangle(ax - 4.0f, ay - 2.5f, ax + 4.0f, ay - 2.5f, ax, ay + 3.5f);
    g.setColour(f.ink);
    g.fillPath(arrow);
}

void MetalLookAndFeel::positionComboBoxText(juce::ComboBox& box, juce::Label& label) {
    juce::LookAndFeel_V4::positionComboBoxText(box, label);
    const bool isSnap = (bool)box.getProperties()["isSnap"]
                     || box.getProperties()["isSnap"].toString() == "1";
    if (isSnap && box.getWidth() >= 120)
        label.setBounds(label.getBounds().withTrimmedLeft(20));
}

void MetalLookAndFeel::drawMenuBarBackground(juce::Graphics& g, int width, int height,
                                             bool, juce::MenuBarComponent&) {
    // Design handoff: a thin FLAT metal strip (no brushed grain, unlike the
    // toolbar) -- a two-stop a->b vertical gradient reproduces its
    // "#DFE3E8 -> #C9CFD5" look on Steel while staying finish-aware (S2), so
    // it re-tints along with every other panel when the user swaps finish.
    const Finish& f = finish();
    juce::Rectangle<float> r(0.0f, 0.0f, (float)width, (float)height);
    g.setGradientFill(juce::ColourGradient(f.a, r.getX(), r.getY(), f.b, r.getX(), r.getBottom(), false));
    g.fillRect(r);
    g.setColour(f.line.withAlpha(0.6f));
    g.drawLine(0.0f, r.getBottom() - 0.5f, r.getWidth(), r.getBottom() - 0.5f, 1.0f);
}

void MetalLookAndFeel::drawMenuBarItem(juce::Graphics& g, int width, int height, int,
                                       const juce::String& itemText, bool isMouseOverItem,
                                       bool isMenuOpen, bool, juce::MenuBarComponent& menuBar) {
    const Finish& f = finish();
    if (!menuBar.isEnabled()) {
        g.setColour(f.ink.withAlpha(0.4f));
    } else if (isMenuOpen || isMouseOverItem) {
        // Same accent tint the toolbar's active panel toggles use, so an open
        // menu reads consistently with the rest of the chrome.
        g.setColour(f.accentStop(0).withAlpha(0.30f));
        g.fillRect(0, 0, width, height);
        g.setColour(f.ink);
    } else {
        g.setColour(f.ink);
    }
    g.setFont(getMenuBarFont(menuBar, 0, itemText));
    g.drawFittedText(itemText, 0, 0, width, height, juce::Justification::centred, 1);
}

juce::Font MetalLookAndFeel::getMenuBarFont(juce::MenuBarComponent&, int, const juce::String&) {
    return juce::Font(14.0f, juce::Font::plain);
}

int MetalLookAndFeel::getMenuBarItemWidth(juce::MenuBarComponent&, int, const juce::String& itemText) {
    return itemText.length() * 9 + 24;
}

void MetalLookAndFeel::drawDocumentWindowTitleBar(juce::DocumentWindow&, juce::Graphics& g,
                                                int, int, int, int,
                                                const juce::Image*, bool) {
    const Finish& f = finish();
    g.fillAll(f.b);
}

// M2.5 Task 5 (free polish): the design's chrome fader thumb, on a recessed
// metal track. Applies to every linear slider app-wide (console faders, tile
// mini-fader, tempo, pan, ADSR) -- intentional, this is the one metal formula
// for the widget (skin rule S4), so any linear slider under this LookAndFeel
// gets the same chrome look for free.
void MetalLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                                        float sliderPos, float minSliderPos, float maxSliderPos,
                                        juce::Slider::SliderStyle style, juce::Slider& slider) {
    juce::ignoreUnused(minSliderPos, maxSliderPos);
    const Finish& f = activeFinish(slider);
    const bool vertical = (style == juce::Slider::LinearVertical);

    // Recessed track down the centre.
    auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat();
    const float trackThick = 4.0f;
    juce::Rectangle<float> track = vertical
        ? juce::Rectangle<float>(bounds.getCentreX() - trackThick * 0.5f, bounds.getY(), trackThick, bounds.getHeight())
        : juce::Rectangle<float>(bounds.getX(), bounds.getCentreY() - trackThick * 0.5f, bounds.getWidth(), trackThick);
    g.setColour(f.ink.withAlpha(0.25f));
    g.fillRoundedRectangle(track, trackThick * 0.5f);

    // 13px chrome thumb centred on sliderPos (design spec).
    const float thumb = 13.0f;
    juce::Point<float> c = vertical
        ? juce::Point<float>(bounds.getCentreX(), sliderPos)
        : juce::Point<float>(sliderPos, bounds.getCentreY());
    juce::Rectangle<float> thumbR(c.x - thumb * 0.5f, c.y - thumb * 0.5f, thumb, thumb);
    // Chrome ball from the SAME derivations buttons use (S2): near-white top
    // stop -> dark mid stop, bordered with the button border. No new colours.
    juce::ColourGradient chrome(f.buttonStop(0), thumbR.getX(), thumbR.getY(),
                                f.c, thumbR.getX(), thumbR.getBottom(), false);
    g.setGradientFill(chrome);
    g.fillEllipse(thumbR);
    g.setColour(f.buttonBorder());
    g.drawEllipse(thumbR, 1.0f);
}

} // namespace MusiqueBox
