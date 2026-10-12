/**
 * MetalStatusBar.cpp — paints the metal status strip, LED, and CPU meter.
 */
#include <ui/MetalStatusBar.h>
#include <ui/MetalLookAndFeel.h>

namespace MusiqueBox {

juce::Colour MetalStatusBar::ledColour() const {
    switch (mSeverity) {
        case Severity::Ok:    return kStatusOk;
        case Severity::Warn:  return kStatusWarn;
        case Severity::Error: return kStatusError;
    }
    return kStatusWarn;
}

void MetalStatusBar::drawLed(juce::Graphics& g, juce::Rectangle<float> r) {
    juce::Colour c = ledColour();
    // Outer glow, then a radial light-centre dot (README status LED spec).
    g.setColour(c.withAlpha(0.35f));
    g.fillEllipse(r.expanded(3.0f));
    juce::ColourGradient grad(c.interpolatedWith(juce::Colours::white, 0.6f),
                              r.getCentreX(), r.getCentreY(), c,
                              r.getRight(), r.getBottom(), true);
    g.setGradientFill(grad);
    g.fillEllipse(r);
}

void MetalStatusBar::paint(juce::Graphics& g) {
    init();
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    auto r = getLocalBounds().toFloat();
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, false, 0.0f);

    auto content = r.reduced(10.0f, 0.0f);
    drawLed(g, content.removeFromLeft(9.0f).withSizeKeepingCentre(9.0f, 9.0f));
    content.removeFromLeft(8.0f);

    auto meterArea = content.removeFromRight(110.0f);
    g.setColour(f.ink.withAlpha(0.75f));
    g.setFont(juce::Font(9.5f));
    g.drawText("CPU", meterArea.removeFromLeft(26.0f), juce::Justification::centredLeft, false);

    g.setColour(f.ink);
    g.setFont(juce::Font(10.5f));
    g.drawText(mText, content, juce::Justification::centredLeft, true);
}

void MetalStatusBar::resized() {
    init();
    auto r = getLocalBounds();
    auto content = r.reduced(10, 0);
    content.removeFromLeft(17); // skip LED + gap
    auto meterArea = content.removeFromRight(110);
    meterArea.removeFromLeft(26); // skip "CPU" label
    mCpuMeter.setBounds(meterArea.withSizeKeepingCentre(meterArea.getWidth(), 5));

    if (mJobTrayPanel != nullptr) {
        auto trayArea = content.removeFromRight(100);
        mJobTrayPanel->setBounds(trayArea);
    }
}

} // namespace MusiqueBox
