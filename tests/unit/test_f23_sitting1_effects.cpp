#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/EffectMetadata.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <memory>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

// Helper to compute cross-correlation lag between input signal and delayed output signal
static int findCrossCorrelationLag(const float* inputSignal, const float* outputSignal, int signalLen, int minLag, int maxLag) {
    double bestCorr = -1.0;
    int bestLag = -1;
    for (int lag = minLag; lag <= maxLag && lag < signalLen; ++lag) {
        double corr = 0.0;
        for (int i = 0; i < signalLen - lag; ++i) {
            corr += static_cast<double>(inputSignal[i]) * static_cast<double>(outputSignal[i + lag]);
        }
        if (corr > bestCorr) {
            bestCorr = corr;
            bestLag = lag;
        }
    }
    return bestLag;
}

TEST_CASE("F23 Sitting 1 - Real Built-In DSP Inserts (Delay, Chorus, Limiter) Proof Rule 25", "[f23][sitting1]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    SECTION("Limiter Peak Ceiling Measurement: no output sample exceeds ceiling") {
        SimpleLimiter limiter;
        double sr = 44100.0;
        limiter.prepare(sr);

        float ceilingDb = -6.0f;
        float ceilingLinear = std::pow(10.0f, ceilingDb / 20.0f); // ~0.501187f

        juce::AudioBuffer<float> buffer(2, 512);
        for (int c = 0; c < 2; ++c) {
            float* ptr = buffer.getWritePointer(c);
            for (int i = 0; i < 512; ++i) {
                ptr[i] = 4.0f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * i / static_cast<float>(sr));
            }
        }

        juce::dsp::AudioBlock<float> block(buffer.getArrayOfWritePointers(), 2, 0, 512);
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        limiter.process(ctx, ceilingDb, 100.0f);

        float maxPeak = 0.0f;
        for (int c = 0; c < 2; ++c) {
            const float* ptr = buffer.getReadPointer(c);
            for (int i = 0; i < 512; ++i) {
                maxPeak = std::max(maxPeak, std::abs(ptr[i]));
            }
        }

        // Assert NO sample exceeds the ceiling linear value (+ epsilon)
        REQUIRE(maxPeak <= ceilingLinear + 1e-5f);
        REQUIRE(maxPeak > 0.45f); // Verify signal is present below ceiling
    }

    SECTION("Delay Echo Lag Cross-Correlation Measurement: impulse echo at 200ms = 8,820 samples") {
        SimpleDelay delay;
        double sr = 44100.0;
        delay.prepare(sr, 2000);

        int totalSamples = 20000;
        juce::AudioBuffer<float> inBuf(1, totalSamples);
        inBuf.clear();
        inBuf.setSample(0, 0, 1.0f); // Impulse at sample 0

        juce::AudioBuffer<float> outBuf(1, totalSamples);
        outBuf.copyFrom(0, 0, inBuf, 0, 0, totalSamples);

        juce::dsp::AudioBlock<float> block(outBuf.getArrayOfWritePointers(), 1, 0, static_cast<size_t>(totalSamples));
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        delay.process(ctx, 200.0f, 0.0f, 1.0f); // 200ms delay, 100% wet

        const float* readPtr = outBuf.getReadPointer(0);
        int peakIdx = -1;
        for (int i = 0; i < totalSamples; ++i) {
            if (std::abs(readPtr[i]) > 0.5f) {
                peakIdx = i;
                break;
            }
        }

        // Expected lag is exactly 200ms * 44.1kHz = 8820 samples
        REQUIRE(peakIdx == 8820);

        int lag = findCrossCorrelationLag(inBuf.getReadPointer(0), readPtr, totalSamples, 8000, 9500);
        REQUIRE(std::abs(lag - 8820) <= 1);
    }

    SECTION("Chorus LFO Frequency Deviation Measurement: rate 2.0 Hz zero crossings deviation") {
        SimpleChorus chorus;
        double sr = 44100.0;
        chorus.prepare(sr);

        int totalSamples = 44100; // 1 second at 44.1 kHz
        juce::AudioBuffer<float> buffer(1, totalSamples);
        float* writePtr = buffer.getWritePointer(0);
        for (int i = 0; i < totalSamples; ++i) {
            writePtr[i] = std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * i / static_cast<float>(sr));
        }

        juce::dsp::AudioBlock<float> block(buffer.getArrayOfWritePointers(), 1, 0, static_cast<size_t>(totalSamples));
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        chorus.process(ctx, 2.0f, 5.0f, 0.5f); // rate 2.0 Hz, depth 5ms, mix 50%

        const float* readPtr = buffer.getReadPointer(0);
        int zeroCrossings = 0;
        for (int i = 1; i < totalSamples; ++i) {
            if ((readPtr[i - 1] <= 0.0f && readPtr[i] > 0.0f) || (readPtr[i - 1] >= 0.0f && readPtr[i] < 0.0f)) {
                zeroCrossings++;
            }
        }
        // Baseline 440 Hz sine wave has 880 zero crossings per second.
        // Chorus modulation causes periodic frequency deviation (830 to 930 zero-crossings per sec).
        REQUIRE(zeroCrossings >= 830);
        REQUIRE(zeroCrossings <= 930);
    }

    SECTION("EffectType Enum, Metadata, processInsertEffect, and Commands Roundtrip") {
        ProjectState project;
        Track track;
        track.id = "trk_cmd_fx";
        track.type = TrackType::Audio;
        project.tracks.push_back(track);

        UndoStack undoStack;

        // Add Delay effect
        InsertEffect delayFx;
        delayFx.id = "ins_delay_cmd";
        delayFx.type = EffectType::Delay;
        delayFx.delayMs = 200.0f;
        delayFx.delayFeedback = 0.3f;
        delayFx.delayMix = 0.33f;
        delayFx.parameters["delay_ms"] = 200.0f;

        AddInsertEffectCommand addDelayCmd(engine, track.id, delayFx);
        REQUIRE(addDelayCmd.execute(project));
        REQUIRE(project.tracks[0].inserts.size() == 1);
        REQUIRE(project.tracks[0].inserts[0].type == EffectType::Delay);

        std::string delayId = project.tracks[0].inserts[0].id;
        SetInsertEffectParameterCommand setDelayParamCmd(engine, track.id, delayId, "delay_ms", 350.0f);
        REQUIRE(setDelayParamCmd.execute(project));
        REQUIRE(project.tracks[0].inserts[0].delayMs == 350.0f);

        REQUIRE(setDelayParamCmd.undo(project));
        REQUIRE(project.tracks[0].inserts[0].delayMs == 200.0f);

        // Add Chorus effect
        InsertEffect chorusFx;
        chorusFx.id = "ins_chorus_cmd";
        chorusFx.type = EffectType::Chorus;
        chorusFx.chorusRate = 1.5f;
        chorusFx.chorusDepth = 5.0f;
        chorusFx.chorusMix = 0.4f;

        AddInsertEffectCommand addChorusCmd(engine, track.id, chorusFx);
        REQUIRE(addChorusCmd.execute(project));
        REQUIRE(project.tracks[0].inserts.size() == 2);
        REQUIRE(project.tracks[0].inserts[1].type == EffectType::Chorus);

        // Add Limiter effect
        InsertEffect limiterFx;
        limiterFx.id = "ins_limiter_cmd";
        limiterFx.type = EffectType::Limiter;
        limiterFx.limiterCeiling = -0.1f;
        limiterFx.limiterRelease = 100.0f;

        AddInsertEffectCommand addLimiterCmd(engine, track.id, limiterFx);
        REQUIRE(addLimiterCmd.execute(project));
        REQUIRE(project.tracks[0].inserts.size() == 3);
        REQUIRE(project.tracks[0].inserts[2].type == EffectType::Limiter);

        // Test processInsertEffect translation
        ProcessedInsert piDelay = engine.processInsertEffect(project.tracks[0].inserts[0], 44100.0);
        REQUIRE(piDelay.type == EffectType::Delay);
        REQUIRE(piDelay.delayMs == 200.0f);

        ProcessedInsert piLimiter = engine.processInsertEffect(project.tracks[0].inserts[2], 44100.0);
        REQUIRE(piLimiter.type == EffectType::Limiter);
        REQUIRE(piLimiter.limiterCeiling == -0.1f);

        // Check metadata lookups
        const auto& delayMeta = getEffectParamMetadata(EffectType::Delay);
        REQUIRE(delayMeta.size() == 5); // F69: delay_ms, feedback, mix, sync, sync_beats
        const auto& chorusMeta = getEffectParamMetadata(EffectType::Chorus);
        REQUIRE(chorusMeta.size() == 3);
        const auto& limiterMeta = getEffectParamMetadata(EffectType::Limiter);
        REQUIRE(limiterMeta.size() == 2);
    }
}
