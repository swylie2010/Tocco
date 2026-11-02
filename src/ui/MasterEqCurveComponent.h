/**
 * MasterEqCurveComponent.h — Visual Frequency Response Curve for Master EQ
 *
 * Renders an interactive, visual frequency response curve (20 Hz - 20 kHz, -24 dB to +24 dB)
 * for EQ insert effects on the Master Bus.
 */
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <state/StateModels.h>
#include <state/EffectMetadata.h>
#include <vector>
#include <cmath>
#include <functional>
#include <string>

namespace MusiqueBox {

/*
 * F33c sitting 3 rule 4 -- THE CURVE IS A CONTROL, NOT A PICTURE.
 *
 * The mapping between a point on this display and an EQ setting lives in the
 * four free functions below rather than inside the component, for two reasons.
 * A drag can then be PROVED without constructing a juce::Component -- Rule 28,
 * and the reason the last sitting's first attempt hung a whole Debug shard for
 * twenty minutes at teardown. And the picture and the gesture read the same
 * numbers, so the node cannot be drawn in one place and grabbed in another.
 *
 * THE DISPLAY, IN WORDS A PERSON CAN CHECK: left edge 20 Hz, right edge 20 kHz,
 * logarithmic -- so the MIDDLE of the width is the geometric mean, 632.5 Hz, not
 * 10 kHz. Top edge +24 dB, bottom edge -24 dB, linear -- so a quarter of the way
 * down from the top is +12 dB.
 */
inline constexpr float kEqDisplayMinHz = 20.0f;
inline constexpr float kEqDisplayMaxHz = 20000.0f;
inline constexpr float kEqDisplayRangeDb = 24.0f;

inline float eqXForFrequency(float freqHz, float width) {
    float minLog = std::log10(kEqDisplayMinHz);
    float maxLog = std::log10(kEqDisplayMaxHz);
    float fLog = std::log10(std::clamp(freqHz, kEqDisplayMinHz, kEqDisplayMaxHz));
    return ((fLog - minLog) / (maxLog - minLog)) * width;
}

inline float eqFrequencyForX(float x, float width) {
    if (width <= 0.0f) return kEqDisplayMinHz;
    float minLog = std::log10(kEqDisplayMinHz);
    float maxLog = std::log10(kEqDisplayMaxHz);
    float frac = std::clamp(x / width, 0.0f, 1.0f);
    return std::pow(10.0f, minLog + frac * (maxLog - minLog));
}

inline float eqYForGainDb(float db, float height) {
    float clamped = std::clamp(db, -kEqDisplayRangeDb, kEqDisplayRangeDb);
    float norm = (clamped + kEqDisplayRangeDb) / (2.0f * kEqDisplayRangeDb);
    return height * (1.0f - norm);
}

inline float eqGainDbForY(float y, float height) {
    if (height <= 0.0f) return 0.0f;
    float norm = std::clamp(1.0f - (y / height), 0.0f, 1.0f);
    return (norm * 2.0f * kEqDisplayRangeDb) - kEqDisplayRangeDb;
}

/** Keep a dragged value inside the range the EQ itself declares.
    The display spans 20 Hz to 20 kHz, but the high-pass corner only goes to
    1 kHz -- so without this the node would follow the mouse past the limit and
    SetInsertEffectParameterCommand would refuse the value on release, leaving
    the curve to snap back with nothing said. A node that stops where its
    parameter stops is the honest picture. */
inline float eqClampToParamRange(const char* paramId, float value) {
    if (const ParamMeta* meta = findParamMeta(EffectType::EQ, paramId)) {
        return std::clamp(value, meta->minValue, meta->maxValue);
    }
    return value;
}

/** Which node a click at (x, y) has hold of, if any.
    Peak and Shelf bands are checked first: they move in both frequency and gain,
    and when two handles sit on top of each other the 2D band wins over a 1D cut. */
enum class EqDragNode { None, Peak, HighPass, LowShelf, HighShelf, LowPass };

/** How near a click has to land to count as grabbing a node, in pixels.
    Big enough for a mouse on a 55-pixel-tall strip; small enough that the two
    nodes do not fight over the same click unless they are genuinely on top of
    one another. */
inline constexpr float kEqNodeGrabRadiusPx = 14.0f;

inline EqDragNode eqNodeAtPoint(float peakFreqHz, float peakGainDb, float highPassHz,
                                float x, float y, float width, float height) {
    if (width <= 0.0f || height <= 0.0f) return EqDragNode::None;
    float peakDx = x - eqXForFrequency(peakFreqHz, width);
    float peakDy = y - eqYForGainDb(peakGainDb, height);
    if (std::sqrt(peakDx * peakDx + peakDy * peakDy) <= kEqNodeGrabRadiusPx) return EqDragNode::Peak;
    // The high-pass corner has no gain of its own, so only the horizontal
    // distance decides: anywhere in its column of the display grabs it.
    if (std::abs(x - eqXForFrequency(highPassHz, width)) <= kEqNodeGrabRadiusPx) return EqDragNode::HighPass;
    return EqDragNode::None;
}

inline EqDragNode eqNodeAtPoint(const InsertEffect& eqFx, float x, float y, float width, float height) {
    if (width <= 0.0f || height <= 0.0f) return EqDragNode::None;
    auto rd = [&](const char* id, float def) {
        auto it = eqFx.parameters.find(id);
        return it != eqFx.parameters.end() ? it->second : def;
    };
    auto within2D = [&](float freqHz, float gainDb) {
        const float dx = x - eqXForFrequency(freqHz, width);
        const float dy = y - eqYForGainDb(gainDb, height);
        return std::sqrt(dx * dx + dy * dy) <= kEqNodeGrabRadiusPx;
    };
    if (within2D(rd("peak_freq", 1000.0f), rd("peak_gain", 0.0f))) return EqDragNode::Peak;
    if (within2D(rd("low_freq", 100.0f), rd("low_gain", eqFx.eqLowGain))) return EqDragNode::LowShelf;
    if (within2D(rd("high_freq", 6000.0f), rd("high_gain", eqFx.eqHighGain))) return EqDragNode::HighShelf;
    if (std::abs(x - eqXForFrequency(rd("hp_freq", 20.0f), width)) <= kEqNodeGrabRadiusPx) return EqDragNode::HighPass;
    if (std::abs(x - eqXForFrequency(rd("lp_freq", 20000.0f), width)) <= kEqNodeGrabRadiusPx) return EqDragNode::LowPass;
    return EqDragNode::None;
}

class MasterEqCurveComponent : public juce::Component {
public:
    MasterEqCurveComponent() {
        setOpaque(true);
    }

    void setEqEffect(const InsertEffect& eqFx) {
        if (mDragging != EqDragNode::None) return;
        mEqFx = eqFx;
        repaint();
    }

    const InsertEffect& eqEffect() const { return mEqFx; }

    void setMasterInserts(const std::vector<InsertEffect>& inserts) {
        // A refresh mid-drag would snap the node back to the stored value under
        // the user's finger, because the command that stores the new one does not
        // go out until the button is released.
        if (mDragging != EqDragNode::None) return;
        mEqFx = InsertEffect{};
        for (const auto& fx : inserts) {
            if (fx.type == EffectType::EQ && !fx.isBypassed) {
                mEqFx = fx;
                break;
            }
        }
        repaint();
    }

    /** Called on mouse-up with the parameters the drag changed, so MainComponent
        or BuiltInInsertEditorPanel can put them through SetInsertEffectParameterCommand
        and the drag lands on the undo stack (rule S3: this component owns no commands). */
    std::function<void(const std::string& effectId,
                       const std::vector<std::pair<std::string, float>>& changed)> onBandDragged;

    void mouseDown(const juce::MouseEvent& e) override {
        if (mEqFx.type != EffectType::EQ) return;
        auto bounds = getLocalBounds().toFloat();
        mDragging = eqNodeAtPoint(mEqFx, static_cast<float>(e.x), static_cast<float>(e.y),
                                  bounds.getWidth(), bounds.getHeight());
        if (mDragging != EqDragNode::None) {
            mDragStartFreq = param(freqParamForNode(mDragging), defaultFreqForNode(mDragging));
            const char* gainId = gainParamForNode(mDragging);
            mDragStartGain = (gainId[0] != '\0') ? param(gainId, defaultGainForNode(mDragging)) : 0.0f;
            repaint();
        }
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (mDragging == EqDragNode::None) return;
        auto bounds = getLocalBounds().toFloat();
        const float freq = eqFrequencyForX(static_cast<float>(e.x), bounds.getWidth());
        const char* freqId = freqParamForNode(mDragging);
        if (freqId[0] != '\0')
            writeInsertParameter(mEqFx, freqId, clampToParamRange(freqId, freq));
        const char* gainId = gainParamForNode(mDragging);
        if (gainId[0] != '\0')
            writeInsertParameter(mEqFx, gainId, clampToParamRange(gainId, eqGainDbForY(static_cast<float>(e.y), bounds.getHeight())));
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override {
        if (mDragging == EqDragNode::None) return;
        std::vector<std::pair<std::string, float>> changed;
        const char* freqId = freqParamForNode(mDragging);
        if (freqId[0] != '\0') {
            const float curFreq = param(freqId, defaultFreqForNode(mDragging));
            if (curFreq != mDragStartFreq) changed.emplace_back(freqId, curFreq);
        }
        const char* gainId = gainParamForNode(mDragging);
        if (gainId[0] != '\0') {
            const float curGain = param(gainId, defaultGainForNode(mDragging));
            if (curGain != mDragStartGain) changed.emplace_back(gainId, curGain);
        }
        mDragging = EqDragNode::None;
        if (!changed.empty() && onBandDragged) onBandDragged(mEqFx.id, changed);
        repaint();
    }

    float getGainDbAtFrequency(float freqHz, double sampleRate = 44100.0) const {
        if (mEqFx.type != EffectType::EQ || mEqFx.isBypassed) return 0.0f;
        const float hpFreq = param("hp_freq", 20.0f);
        const float hpQ = param("hp_q", 0.707f);
        const float lowFreq = param("low_freq", 100.0f);
        const float lowGain = param("low_gain", mEqFx.eqLowGain);
        const float peakFreq = param("peak_freq", 1000.0f);
        const float peakQ = param("peak_q", 0.707f);
        const float peakGain = param("peak_gain", 0.0f);
        const float highFreq = param("high_freq", 8000.0f);
        const float highGain = param("high_gain", mEqFx.eqHighGain);
        const float lpFreq = param("lp_freq", 20000.0f);
        const float lpQ = param("lp_q", 0.707f);

        auto hp = juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, hpFreq, hpQ);
        auto low = juce::dsp::IIR::Coefficients<float>::makeLowShelf(sampleRate, lowFreq, 0.707f, std::pow(10.0f, lowGain / 20.0f));
        auto peak = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sampleRate, peakFreq, peakQ, std::pow(10.0f, peakGain / 20.0f));
        auto high = juce::dsp::IIR::Coefficients<float>::makeHighShelf(sampleRate, highFreq, 0.707f, std::pow(10.0f, highGain / 20.0f));
        float totalMag = (hp ? static_cast<float>(hp->getMagnitudeForFrequency(freqHz, sampleRate)) : 1.0f)
                       * (low ? static_cast<float>(low->getMagnitudeForFrequency(freqHz, sampleRate)) : 1.0f)
                       * (peak ? static_cast<float>(peak->getMagnitudeForFrequency(freqHz, sampleRate)) : 1.0f)
                       * (high ? static_cast<float>(high->getMagnitudeForFrequency(freqHz, sampleRate)) : 1.0f);
        if (lpFreq < 19999.0f) {
            auto lp = juce::dsp::IIR::Coefficients<float>::makeLowPass(sampleRate, lpFreq, lpQ);
            if (lp) totalMag *= static_cast<float>(lp->getMagnitudeForFrequency(freqHz, sampleRate));
        }
        return (totalMag > 1e-6f) ? (20.0f * std::log10(totalMag)) : -120.0f;
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds().toFloat();
        g.fillAll(juce::Colour(0xff181820));

        // Draw border
        g.setColour(juce::Colour(0xff323240));
        g.drawRect(bounds, 1.0f);

        float width = bounds.getWidth();
        float height = bounds.getHeight();
        if (width <= 0.0f || height <= 0.0f) return;

        // Grid lines: 100Hz, 1kHz, 10kHz
        g.setColour(juce::Colour(0xff282835));
        const float gridFreqs[] = { 100.0f, 1000.0f, 10000.0f };
        for (float f : gridFreqs) {
            float x = freqToX(f, width);
            g.drawVerticalLine(juce::roundToInt(x), 0.0f, height);
        }

        // 0 dB center line
        float zeroY = dbToY(0.0f, height);
        g.setColour(juce::Colour(0xff3a3a4c));
        g.drawHorizontalLine(juce::roundToInt(zeroY), 0.0f, width);

        // +12dB and -12dB lines
        g.setColour(juce::Colour(0xff242430));
        g.drawHorizontalLine(juce::roundToInt(dbToY(12.0f, height)), 0.0f, width);
        g.drawHorizontalLine(juce::roundToInt(dbToY(-12.0f, height)), 0.0f, width);

        // Labels
        g.setColour(juce::Colour(0xff808095));
        g.setFont(11.0f);
        g.drawText("0dB", 4, juce::roundToInt(zeroY) - 12, 30, 12, juce::Justification::left);
        g.drawText("100Hz", juce::roundToInt(freqToX(100.0f, width)) + 2, juce::roundToInt(height) - 14, 40, 12, juce::Justification::left);
        g.drawText("1kHz", juce::roundToInt(freqToX(1000.0f, width)) + 2, juce::roundToInt(height) - 14, 40, 12, juce::Justification::left);
        g.drawText("10kHz", juce::roundToInt(freqToX(10000.0f, width)) + 2, juce::roundToInt(height) - 14, 40, 12, juce::Justification::left);

        // Draw EQ curve
        juce::Path curvePath;
        int numPoints = std::max(30, juce::roundToInt(width));
        for (int i = 0; i < numPoints; ++i) {
            float x = (static_cast<float>(i) / (numPoints - 1)) * width;
            float freq = xToFreq(x, width);
            float gainDb = getGainDbAtFrequency(freq);
            float y = dbToY(gainDb, height);

            if (i == 0) curvePath.startNewSubPath(x, y);
            else curvePath.lineTo(x, y);
        }

        g.setColour(juce::Colour(0xff00e5ff)); // Vibrant cyan
        g.strokePath(curvePath, juce::PathStrokeType(2.0f));

        // The five band handles (F33c s3 + F69): HighPass, LowShelf, Peak, HighShelf, LowPass.
        if (mEqFx.type == EffectType::EQ) {
            drawEqHandles(g, width, height);
        }
    }

private:
    InsertEffect mEqFx;
    EqDragNode mDragging{EqDragNode::None};
    float mDragStartFreq{0.0f};
    float mDragStartGain{0.0f};

    void drawEqHandles(juce::Graphics& g, float width, float height) const {
        drawNode(g, freqToX(param("hp_freq", 20.0f), width), dbToY(0.0f, height), mDragging == EqDragNode::HighPass);
        drawNode(g, freqToX(param("low_freq", 100.0f), width), dbToY(param("low_gain", mEqFx.eqLowGain), height), mDragging == EqDragNode::LowShelf);
        drawNode(g, freqToX(param("peak_freq", 1000.0f), width), dbToY(param("peak_gain", 0.0f), height), mDragging == EqDragNode::Peak);
        drawNode(g, freqToX(param("high_freq", 6000.0f), width), dbToY(param("high_gain", mEqFx.eqHighGain), height), mDragging == EqDragNode::HighShelf);
        drawNode(g, freqToX(param("lp_freq", 20000.0f), width), dbToY(0.0f, height), mDragging == EqDragNode::LowPass);
    }

    static const char* freqParamForNode(EqDragNode node) {
        switch (node) {
            case EqDragNode::Peak: return "peak_freq";
            case EqDragNode::LowShelf: return "low_freq";
            case EqDragNode::HighShelf: return "high_freq";
            case EqDragNode::HighPass: return "hp_freq";
            case EqDragNode::LowPass: return "lp_freq";
            default: return "";
        }
    }

    static const char* gainParamForNode(EqDragNode node) {
        switch (node) {
            case EqDragNode::Peak: return "peak_gain";
            case EqDragNode::LowShelf: return "low_gain";
            case EqDragNode::HighShelf: return "high_gain";
            default: return "";
        }
    }

    static float defaultFreqForNode(EqDragNode node) {
        switch (node) {
            case EqDragNode::Peak: return 1000.0f;
            case EqDragNode::LowShelf: return 100.0f;
            case EqDragNode::HighShelf: return 6000.0f;
            case EqDragNode::HighPass: return 20.0f;
            case EqDragNode::LowPass: return 20000.0f;
            default: return 1000.0f;
        }
    }

    float defaultGainForNode(EqDragNode node) const {
        if (node == EqDragNode::LowShelf) return mEqFx.eqLowGain;
        if (node == EqDragNode::HighShelf) return mEqFx.eqHighGain;
        return 0.0f;
    }

    /** A grab handle: filled while it is being dragged, hollow the rest of the
        time, so the user can tell which one they have hold of. */
    static void drawNode(juce::Graphics& g, float x, float y, bool held) {
        const float r = 4.5f;
        juce::Rectangle<float> dot(x - r, y - r, r * 2.0f, r * 2.0f);
        g.setColour(held ? juce::Colour(0xffffffff) : juce::Colour(0xff181820));
        g.fillEllipse(dot);
        g.setColour(juce::Colour(0xff00e5ff));
        g.drawEllipse(dot, 2.0f);
    }

    float param(const char* name, float fallback) const {
        auto it = mEqFx.parameters.find(name);
        return it != mEqFx.parameters.end() ? it->second : fallback;
    }

    static float clampToParamRange(const char* name, float value) { return eqClampToParamRange(name, value); }

    // The picture and the gesture read one mapping (see the free functions above).
    static float freqToX(float freq, float width) { return eqXForFrequency(freq, width); }
    static float xToFreq(float x, float width) { return eqFrequencyForX(x, width); }
    static float dbToY(float db, float height) { return eqYForGainDb(db, height); }
};

} // namespace MusiqueBox
