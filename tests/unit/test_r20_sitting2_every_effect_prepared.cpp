/*
==============================================================================
    test_r20_sitting2_every_effect_prepared.cpp
    Milestone R20 Sitting 2 — Every effect is prepared before it runs.

    (a) Add each of the fourteen built-in insert types to a track in turn and
        process one block under a deadline. Before R20 s2, Modulation Delay
        spun forever on an unprepared, zero-length delay buffer and the runner
        never reported at all; that is what the deadline is for.

    (b) Call process() directly on a default-constructed instance of each of
        the eight previously-unprepared classes with no prepare() at all, and
        require each one to return. Then, prepared: a 440 Hz tone shifted up
        twelve semitones must come out at 880 Hz. Twelve semitones up is one
        octave -- the expected value is the musical fact, not a number read
        back out of the shifter (Rule 25).
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <juce_dsp/juce_dsp.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

constexpr double kTestSampleRate = 48000.0;
constexpr int kBlockSize = 512;

const std::vector<EffectType> kBuiltInEffects = {
    EffectType::EQ,        EffectType::Compressor, EffectType::Reverb,
    EffectType::Delay,     EffectType::Chorus,     EffectType::Limiter,
    EffectType::AmpSim,    EffectType::Pedalboard, EffectType::Gate,
    EffectType::DeEsser,   EffectType::Saturation, EffectType::StereoWidth,
    EffectType::PitchShift, EffectType::ModulationDelay,
};

/** Run `work` on its own thread and report whether it finished inside
    `timeout`. On a timeout the thread is deliberately abandoned: the failure
    this guards against is an infinite loop, and there is nothing safe to join.
    Two seconds is four orders of magnitude more than one 512-sample block at
    48 kHz needs. */
bool finishesWithin(std::chrono::milliseconds timeout, std::function<void()> work) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread runner([done, work] {
        work();
        done->store(true);
    });
    runner.detach();

    auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (done->load()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done->load();
}

/** One audio-free MIDI track carrying a single insert of the given type. */
ProjectState projectWithInsert(EffectType type) {
    ProjectState project;
    project.bpm = 120.0;

    Track track;
    track.id = "trk_1";
    track.name = "Insert Under Test";
    track.type = TrackType::Midi;

    InsertEffect fx;
    fx.id = "fx_1";
    fx.type = type;
    track.inserts.push_back(fx);

    project.tracks.push_back(track);
    return project;
}

/** Fill a stereo block with a tone and hand back a context over it. */
void fillWithTone(juce::AudioBuffer<float>& buffer, float hz, int startSample) {
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
        for (int s = 0; s < buffer.getNumSamples(); ++s) {
            buffer.setSample(ch, s, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * hz
                                                    * static_cast<float>(startSample + s)
                                                    / static_cast<float>(kTestSampleRate)));
        }
    }
}

/** Frequency of the loudest FFT bin in `mono`, in Hz. */
double dominantFrequency(const std::vector<float>& mono) {
    constexpr int kOrder = 12;          // 4096-point FFT
    constexpr int kSize = 1 << kOrder;
    REQUIRE(static_cast<int>(mono.size()) >= kSize);

    juce::dsp::FFT fft(kOrder);
    std::vector<float> data(static_cast<size_t>(kSize) * 2, 0.0f);
    // Take the tail, so the shifter's start-up transient is not what is measured.
    size_t offset = mono.size() - static_cast<size_t>(kSize);
    for (int i = 0; i < kSize; ++i) {
        // Hann window: without it the block edges alone put energy everywhere.
        float w = 0.5f * (1.0f - std::cos(2.0f * juce::MathConstants<float>::pi * i / (kSize - 1)));
        data[static_cast<size_t>(i)] = mono[offset + static_cast<size_t>(i)] * w;
    }
    fft.performFrequencyOnlyForwardTransform(data.data());

    int bestBin = 0;
    float bestMag = 0.0f;
    for (int bin = 1; bin < kSize / 2; ++bin) {
        if (data[static_cast<size_t>(bin)] > bestMag) {
            bestMag = data[static_cast<size_t>(bin)];
            bestBin = bin;
        }
    }
    return static_cast<double>(bestBin) * kTestSampleRate / kSize;
}

} // namespace

TEST_CASE("R20 Sitting 2 - every insert type processes a block and returns", "[r20][sitting2][dsp]") {
    for (EffectType type : kBuiltInEffects) {
        DYNAMIC_SECTION("insert type " << effectTypeToString(type)) {
            ProjectState project = projectWithInsert(type);

            bool returned = finishesWithin(std::chrono::milliseconds(2000), [&project] {
                auto engineOwner = TestFixtures::makeEngine();
                AudioEngine& engine = *engineOwner;
                engine.mIsOffline = true;
                engine.prepareToPlay(kTestSampleRate, kBlockSize);
                engine.syncProjectGlobalState(project);
                std::string err;
                syncEngineTracks(project, engine, &err);
                engine.setPlaying(true);

                juce::AudioBuffer<float> in(2, kBlockSize);
                juce::AudioBuffer<float> out(2, kBlockSize);
                in.clear();
                out.clear();
                juce::MidiBuffer midi;
                engine.processBlock(in, out, midi);
            });

            INFO("Insert type: " << effectTypeToString(type));
            REQUIRE(returned);
        }
    }
}

TEST_CASE("R20 Sitting 2 - an unprepared DSP object degrades to silence, never to a hang",
          "[r20][sitting2][dsp]") {
    // Belt and braces on top of prepareToPlay: if a future member is ever added
    // to TrackDsp and forgotten, this is the behaviour it must fall back to.
    bool returned = finishesWithin(std::chrono::milliseconds(2000), [] {
        juce::AudioBuffer<float> buffer(2, kBlockSize);
        buffer.clear();
        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> ctx(block);

        AmpSimulator amp;              amp.process(ctx, 5.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f);
        SimpleNoiseGate gate;          gate.process(ctx, -30.0f, 100.0f);
        SimpleDeEsser deEsser;         deEsser.process(ctx, 6000.0f, -20.0f, 0.5f);
        SimpleSaturation saturation;   saturation.process(ctx, 0.5f, 0.5f, 0.5f);
        SimpleStereoWidth width;       width.process(ctx, 150.0f);
        SimplePitchShift shifter;      shifter.process(ctx, 12.0f, 0.0f);
        SimpleModulationDelay modDly;  modDly.process(ctx, 20.0f, 0.5f, 5.0f, 0.3f, 0.5f);

        // Every pedal switched on, so the flanger's delay line -- the one that
        // is only sized inside Pedalboard::prepare -- is actually reached.
        Pedalboard pedals;
        PedalboardParams params;
        params.overdriveEnable = 1.0f;
        params.fuzzEnable = 1.0f;
        params.phaserEnable = 1.0f;
        params.flangerEnable = 1.0f;
        params.tremoloEnable = 1.0f;
        params.autowahEnable = 1.0f;
        pedals.process(ctx, params);
    });
    REQUIRE(returned);
}

TEST_CASE("R20 Sitting 2 - twelve semitones up is one octave up", "[r20][sitting2][dsp]") {
    SimplePitchShift shifter;
    shifter.prepare(kTestSampleRate);

    constexpr int kTotalBlocks = 24; // 12288 samples: past the start-up transient.
    std::vector<float> captured;
    captured.reserve(static_cast<size_t>(kTotalBlocks) * kBlockSize);

    juce::AudioBuffer<float> buffer(1, kBlockSize);
    for (int b = 0; b < kTotalBlocks; ++b) {
        fillWithTone(buffer, 440.0f, b * kBlockSize);
        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        shifter.process(ctx, 12.0f, 0.0f);
        for (int s = 0; s < kBlockSize; ++s) captured.push_back(buffer.getSample(0, s));
    }

    // 440 Hz up an octave is 880 Hz. That is the requirement, in the units a
    // musician uses; nothing here asks the shifter what it thinks it produced.
    double measured = dominantFrequency(captured);
    INFO("measured dominant frequency: " << measured << " Hz");
    REQUIRE(std::abs(measured - 880.0) <= 880.0 * 0.02);
}
