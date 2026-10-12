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
    Peak is checked first: it is the node that moves in both directions, and when
    the two sit on top of each other the one with more to change wins. */
enum class EqDragNode { None, Peak, HighPass };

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

class MasterEqCurveComponent : public juce::Component {
public:
    MasterEqCurveComponent() {
        setOpaque(true);
    }

    void setEqEffect(const InsertEffect& eqFx) {
        mEqFx = eqFx;
        repaint();
    }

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
        can put them through SetInsertEffectParameterCommand and the drag lands on
        the undo stack (rule S3: this component owns no commands). The first
        argument is the EQ effect's id on the master chain. */
    std::function<void(const std::string& effectId,
                       const std::vector<std::pair<std::string, float>>& changed)> onBandDragged;

    void mouseDown(const juce::MouseEvent& e) override {
        if (mEqFx.type != EffectType::EQ) return;
        auto bounds = getLocalBounds().toFloat();
        mDragging = eqNodeAtPoint(param("peak_freq", 1000.0f), param("peak_gain", 0.0f),
                                  param("hp_freq", 20.0f),
                                  static_cast<float>(e.x), static_cast<float>(e.y),
                                  bounds.getWidth(), bounds.getHeight());
        if (mDragging != EqDragNode::None) {
            mDragStartFreq = (mDragging == EqDragNode::Peak) ? param("peak_freq", 1000.0f)
                                                             : param("hp_freq", 20.0f);
            mDragStartGain = param("peak_gain", 0.0f);
            repaint();
        }
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (mDragging == EqDragNode::None) return;
        auto bounds = getLocalBounds().toFloat();
        float freq = eqFrequencyForX(static_cast<float>(e.x), bounds.getWidth());
        if (mDragging == EqDragNode::Peak) {
            mEqFx.parameters["peak_freq"] = clampToParamRange("peak_freq", freq);
            mEqFx.parameters["peak_gain"] = clampToParamRange("peak_gain", eqGainDbForY(static_cast<float>(e.y), bounds.getHeight()));
        } else {
            mEqFx.parameters["hp_freq"] = clampToParamRange("hp_freq", freq);
        }
        // The curve follows the finger. Without this the display only catches up
        // when the command lands, and a drag that is doing something looks like a
        // drag that is doing nothing.
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override {
        if (mDragging == EqDragNode::None) return;
        std::vector<std::pair<std::string, float>> changed;
        if (mDragging == EqDragNode::Peak) {
            if (param("peak_freq", 1000.0f) != mDragStartFreq) changed.emplace_back("peak_freq", param("peak_freq", 1000.0f));
            if (param("peak_gain", 0.0f) != mDragStartGain) changed.emplace_back("peak_gain", param("peak_gain", 0.0f));
        } else {
            if (param("hp_freq", 20.0f) != mDragStartFreq) changed.emplace_back("hp_freq", param("hp_freq", 20.0f));
        }
        mDragging = EqDragNode::None;
        // A click that moved nothing issues nothing: an undo step for a gesture
        // that changed no sound is an undo step that hides a real one.
        if (!changed.empty() && onBandDragged) onBandDragged(mEqFx.id, changed);
        repaint();
    }

    float getGainDbAtFrequency(float freqHz, double sampleRate = 44100.0) const {
        if (mEqFx.type != EffectType::EQ || mEqFx.isBypassed) {
            return 0.0f;
        }

        float hpFreq = mEqFx.parameters.count("hp_freq") ? mEqFx.parameters.at("hp_freq") : 20.0f;
        float hpQ = mEqFx.parameters.count("hp_q") ? mEqFx.parameters.at("hp_q") : 0.707f;
        float peakFreq = mEqFx.parameters.count("peak_freq") ? mEqFx.parameters.at("peak_freq") : 1000.0f;
        float peakQ = mEqFx.parameters.count("peak_q") ? mEqFx.parameters.at("peak_q") : 0.707f;
        float peakGain = mEqFx.parameters.count("peak_gain") ? mEqFx.parameters.at("peak_gain") : 0.0f;

        auto hpCoeffs = juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, hpFreq, hpQ);
        auto peakCoeffs = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sampleRate, peakFreq, peakQ, std::pow(10.0f, peakGain / 20.0f));

        float magHp = hpCoeffs ? hpCoeffs->getMagnitudeForFrequency(freqHz, sampleRate) : 1.0f;
        float magPeak = peakCoeffs ? peakCoeffs->getMagnitudeForFrequency(freqHz, sampleRate) : 1.0f;

        float totalMag = magHp * magPeak;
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

        // The two handles. Until F33c s3 the curve had none: it was a drawing of
        // an EQ nobody could touch, and nothing on screen said the numbers came
        // from somewhere else. A control the user cannot see is not a control.
        if (mEqFx.type == EffectType::EQ) {
            drawNode(g, freqToX(param("peak_freq", 1000.0f), width),
                     dbToY(param("peak_gain", 0.0f), height), mDragging == EqDragNode::Peak);
            drawNode(g, freqToX(param("hp_freq", 20.0f), width),
                     dbToY(0.0f, height), mDragging == EqDragNode::HighPass);
        }
    }

private:
    InsertEffect mEqFx;
    EqDragNode mDragging{EqDragNode::None};
    float mDragStartFreq{0.0f};
    float mDragStartGain{0.0f};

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
