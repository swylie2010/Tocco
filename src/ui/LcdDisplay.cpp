/**
 * LcdDisplay.cpp — paints the LCD well and its glowing fields.
 * Values come from the handoff README: well gradient #0A1411→#0E1D18,
 * mono 700 17px digits in Glow with a soft halo, 8.5px letter-spaced labels.
 */
#include <ui/LcdDisplay.h>
#include <ui/MetalLookAndFeel.h>

namespace MusiqueBox {

void LcdDisplay::drawWell(juce::Graphics& g, juce::Rectangle<float> r) {
    juce::ColourGradient grad(kLcdWellTop, r.getX(), r.getY(),
                              kLcdWellBottom, r.getX(), r.getBottom(), false);
    g.setGradientFill(grad);
    g.fillRoundedRectangle(r, 7.0f);
    // Inset shadow: a dark band under the top edge sells the recessed glass.
    g.setColour(juce::Colours::black.withAlpha(0.55f));
    g.fillRect(r.getX() + 7.0f, r.getY() + 1.0f, r.getWidth() - 14.0f, 2.0f);
    g.setColour(juce::Colours::black);
    g.drawRoundedRectangle(r.reduced(0.5f), 7.0f, 1.0f);
}

void LcdDisplay::drawField(juce::Graphics& g, juce::Rectangle<float> area,
                           const juce::String& label, const juce::String& value,
                           juce::Colour glow, CachedField& cache) {
    auto labelArea = area.removeFromTop(11.0f);
    g.setColour(glow.withAlpha(0.55f));
    g.setFont(juce::Font(8.5f).withExtraKerningFactor(0.18f));
    g.drawText(label.toUpperCase(), labelArea, juce::Justification::centred, false);

    juce::Font mono("Consolas", 17.0f, juce::Font::bold);
    g.setFont(mono);
    
    auto ib = area.getSmallestIntegerContainer();
    if (! ib.isEmpty()) {
        if (cache.cachedImage.isNull() || cache.lastValue != value || cache.lastGlow != glow
            || cache.lastW != ib.getWidth() || cache.lastH != ib.getHeight()) {
            
            cache.lastValue = value;
            cache.lastGlow = glow;
            cache.lastW = ib.getWidth();
            cache.lastH = ib.getHeight();
            
            juce::Image txt(juce::Image::ARGB, ib.getWidth(), ib.getHeight(), true);
            {
                juce::Graphics tg(txt);
                tg.setFont(mono);
                tg.setColour(glow);
                tg.drawText(value, txt.getBounds().toFloat(),
                            juce::Justification::centred, false);
            }
            // The cache holds ONLY the halo now. The readable glyphs are drawn
            // straight to the screen below, because text rendered into a
            // transparent ARGB image cannot use ClearType: subpixel antialiasing
            // has to know the real background pixels behind each glyph, and a
            // transparent surface has none. That is why the LCD stayed soft when
            // the Direct2D ClearType fix sharpened every other label in the app --
            // these digits never travelled through that path at all.
            cache.cachedImage = juce::Image(juce::Image::ARGB, ib.getWidth(), ib.getHeight(), true);
            {
                juce::Graphics fg(cache.cachedImage);
                juce::DropShadow(glow.withAlpha(0.9f), 6, {}).drawForImage(fg, txt);
            }
        }
        g.drawImageAt(cache.cachedImage, ib.getX(), ib.getY()); // soft bloom behind
        g.setFont(mono);
        g.setColour(glow);
        g.drawText(value, area, juce::Justification::centred, false); // crisp core, on-screen
    }
}

void LcdDisplay::paint(juce::Graphics& g) {
    auto r = getLocalBounds().toFloat();
    drawWell(g, r);
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    auto inner = r.reduced(8.0f, 4.0f);
    
    juce::String pos = juce::String(mBar) + "." + juce::String(mBeat) + "."
                       + juce::String(mTick).paddedLeft('0', 3);
                       
    // The BPM field's rectangle comes from bpmArea() so the tempo control laid
    // over the digits and the digits themselves can never drift apart.
    const auto bpm = bpmArea();
    drawField(g, bpm, "BPM", juce::String(mBpm, 1), f.glow, mBpmCache);
    if (mShowBpmOnly) return;
    // Bar.Beat.Tick fills everything left of BPM.
    drawField(g, inner.withRight(bpm.getX()), "Bar.Beat.Tick", pos, f.glow, mPosCache);
    if (mShowSig) {
        auto rest = inner.withLeft(bpm.getRight());
        drawField(g, rest.removeFromLeft(rest.getWidth() * 0.50f), "Sig", mSig, f.glow, mSigCache);
        drawField(g, rest, "Key", mKey, f.glow, mKeyCache);
    }
}

juce::Rectangle<float> LcdDisplay::bpmArea() const {
    auto inner = getLocalBounds().toFloat().reduced(8.0f, 4.0f);
    if (mShowBpmOnly) return inner;                     // one field: BPM only
    if (mShowSig) {                                     // BAR.BEAT.TICK | BPM | SIG | KEY
        inner.removeFromLeft(inner.getWidth() * 0.40f);
        return inner.removeFromLeft(inner.getWidth() * 0.45f);
    }
    inner.removeFromLeft(inner.getWidth() * 0.65f);     // BAR.BEAT.TICK | BPM
    return inner;
}

void LcdDisplay::placeBpmControl() {
    if (mBpmControl != nullptr) mBpmControl->setBounds(bpmArea().getSmallestIntegerContainer());
}
void LcdDisplay::mouseDown(const juce::MouseEvent& event) {
    if (event.mods.isPopupMenu() || event.mods.isLeftButtonDown()) {
        float w = getLocalBounds().toFloat().getWidth() - 16.0f;
        float xVal = event.position.x - 8.0f;
        if (w > 0.0f) {
            float pct = xVal / w;
            if (mShowSig) {
                if (pct >= 0.67f && pct < 0.835f) {
                    if (onSigClicked) onSigClicked();
                } else if (pct >= 0.835f) {
                    if (onKeyClicked) onKeyClicked();
                } else if (pct >= 0.40f && pct < 0.67f) {
                    if (onBpmClicked) onBpmClicked();
                }
            }
        }
    }
}

} // namespace MusiqueBox
