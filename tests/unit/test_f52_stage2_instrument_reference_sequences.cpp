/*
==============================================================================
    F52 stage 2 -- the installed sampled instruments answer at three velocities.

    Cost (Rule 28): reads the twelve shipped SFZ preset descriptors and renders
    one six-beat reference sequence per preset through OfflineRenderService.
    It constructs no MainComponent or AudioEngine on the stack. This is expected
    to add more than five seconds to the complete suite because it deliberately
    opens and plays every retained sampled instrument; the F52 notes report the
    measured focused and suite costs.

    The thresholds come from the product promise, not the sampler arithmetic:
      * every reference note must be audible (no dead notes),
      * adjacent velocity steps may not jump by 12 dB (4x RMS), and
      * the rendered attack may not clip at full scale.
    Timbre is deliberately not graded by this test.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>

#include <engine/OfflineRenderService.h>
#include <state/PathUtils.h>
#include <state/StateModels.h>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

constexpr int kSampleRate = 44100;

struct SampledPreset {
    std::string name;
    std::string relativeSfz;
};

std::vector<SampledPreset> sampledPresets() {
    std::vector<SampledPreset> presets;
    const auto folder = juce::File::getCurrentWorkingDirectory()
                            .getChildFile("assets").getChildFile("presets");
    juce::Array<juce::File> files;
    folder.findChildFiles(files, juce::File::findFiles, false, "*.json");
    for (const auto& file : files) {
        const auto parsed = juce::JSON::parse(file);
        auto* object = parsed.getDynamicObject();
        if (object == nullptr || object->getProperty("type").toString() != "sfz") continue;
        presets.push_back({object->getProperty("name").toString().toStdString(),
                           object->getProperty("sfz_path").toString().toStdString()});
    }
    std::sort(presets.begin(), presets.end(), [](const auto& a, const auto& b) {
        return a.name < b.name;
    });
    return presets;
}

int parseSfzNote(const juce::String& token) {
    if (token.isNotEmpty() && token.containsOnly("-0123456789")) return token.getIntValue();
    const auto lower = token.toLowerCase();
    if (lower.isEmpty()) return -1;
    const int letter = juce::String("cdefgab").indexOfChar(lower[0]);
    static const int semitones[] = {0, 2, 4, 5, 7, 9, 11};
    if (letter < 0) return -1;
    int cursor = 1;
    int accidental = 0;
    if (cursor < lower.length() && lower[cursor] == '#') { accidental = 1; ++cursor; }
    else if (cursor < lower.length() && lower[cursor] == 'b') { accidental = -1; ++cursor; }
    if (cursor >= lower.length()) return -1;
    return semitones[letter] + accidental + (lower.substring(cursor).getIntValue() + 1) * 12;
}

/** Pick a mapped note from the instrument's own declared range: the key some region
    really answers that is nearest the middle of the range. Drum/percussion maps have
    gaps -- F64 (2026-10-13) found this test had been probing the drum kit's middle
    key, which no drum answers, and passing on the sine wave the player then
    substituted. The player no longer substitutes, so the probe must hit a drum. */
int representativeNote(const juce::File& sfz) {
    std::set<int> mapped;
    juce::StringArray lines;
    sfz.readLines(lines);
    int lo = -1, hi = -1;   // this region's range; files write hikey before lokey too
    auto closeRegion = [&] {
        if (lo >= 0 && hi >= lo) for (int k = lo; k <= hi; ++k) mapped.insert(k);
        lo = hi = -1;
    };
    for (const auto& line : lines) {
        if (line.contains("<region>")) closeRegion();
        juce::StringArray tokens;
        tokens.addTokens(line, " \t", "");
        for (const auto& token : tokens) {
            const int equals = token.indexOfChar('=');
            if (equals <= 0) continue;
            const auto opcode = token.substring(0, equals).toLowerCase();
            const int note = parseSfzNote(token.substring(equals + 1).trim());
            if (note < 0 || note > 127) continue;
            if (opcode == "key") mapped.insert(note);
            if (opcode == "lokey") lo = note;
            if (opcode == "hikey") hi = note;
        }
    }
    closeRegion();
    if (mapped.empty()) return -1;
    const int middle = *mapped.begin() + (*mapped.rbegin() - *mapped.begin()) / 2;
    return *std::min_element(mapped.begin(), mapped.end(),
                             [middle](int a, int b) { return std::abs(a - middle) < std::abs(b - middle); });
}

double windowRms(const juce::AudioBuffer<float>& audio, int first, int count) {
    first = juce::jlimit(0, audio.getNumSamples(), first);
    count = juce::jlimit(0, audio.getNumSamples() - first, count);
    if (count == 0) return 0.0;
    double energy = 0.0;
    for (int channel = 0; channel < audio.getNumChannels(); ++channel) {
        const auto* samples = audio.getReadPointer(channel, first);
        for (int i = 0; i < count; ++i) energy += static_cast<double>(samples[i]) * samples[i];
    }
    return std::sqrt(energy / static_cast<double>(count * audio.getNumChannels()));
}

float windowPeak(const juce::AudioBuffer<float>& audio, int first, int count) {
    first = juce::jlimit(0, audio.getNumSamples(), first);
    count = juce::jlimit(0, audio.getNumSamples() - first, count);
    float peak = 0.0f;
    for (int channel = 0; channel < audio.getNumChannels(); ++channel) {
        const auto* samples = audio.getReadPointer(channel, first);
        for (int i = 0; i < count; ++i) peak = std::max(peak, std::abs(samples[i]));
    }
    return peak;
}

ProjectState referenceSong(const SampledPreset& preset, int note) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("f52-reference.tocco")
                                  .getFullPathName().toStdString();
    Track track;
    track.id = "reference";
    track.name = preset.name;
    track.type = TrackType::Midi;
    track.synthWaveShape = 4;
    track.sfzPath = preset.relativeSfz;
    Region region;
    region.id = "three-velocities";
    region.type = RegionType::Midi;
    region.lengthBeats = 6.0;
    const float velocities[] = {0.25f, 0.55f, 0.90f};
    for (int i = 0; i < 3; ++i)
        region.midiNotes.push_back({"v" + std::to_string(i), note, i * 2.0, 0.75, velocities[i]});
    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

} // namespace

TEST_CASE("F52 s2: every retained sampled instrument answers a three-velocity reference sequence",
          "[f52][f52_stage2][instrument_reference]") {
    const auto presets = sampledPresets();
    REQUIRE(presets.size() >= 12);

    for (const auto& preset : presets) {
        INFO("preset: " << preset.name << " / " << preset.relativeSfz);
        ProjectState project;
        const auto sfz = resolveAssetPath(preset.relativeSfz, project);
        REQUIRE(sfz.existsAsFile());
        const int note = representativeNote(sfz);
        REQUIRE(note >= 0);

        project = referenceSong(preset, note);
        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = 6.0;
        params.sampleRate = kSampleRate;
        const auto rendered = OfflineRenderService::renderToBuffer(project, params);
        INFO(rendered.errorMessage);
        REQUIRE(rendered.success);

        double rms[3]{};
        float peak[3]{};
        for (int i = 0; i < 3; ++i) {
            const int start = i * kSampleRate; // two beats at 120 BPM = one second
            const int measure = kSampleRate / 2;
            rms[i] = windowRms(rendered.buffer, start, measure);
            peak[i] = windowPeak(rendered.buffer, start, measure);
            INFO("velocity index " << i << ", rms " << rms[i] << ", peak " << peak[i]);
            CHECK(rms[i] > 0.0001);          // no dead reference note
            CHECK(peak[i] < 0.999f);         // no clipped attack
        }

        // A 12 dB step is a factor of four in amplitude. The three reference
        // velocities should grow, but adjacent notes must not contain that jump.
        // F64 (2026-10-13): the seven VSCO presets that broke this on 10-12 (their soft
        // recordings were boosted for the SFZ standard's steeper velocity curve) were
        // rebalanced by tools/f64_content/balance_velocity_layers.py; no exceptions remain.
        CHECK(rms[1] >= rms[0] * 0.75);
        CHECK(rms[2] >= rms[1] * 0.75);
        CHECK(rms[1] < rms[0] * 4.0);
        CHECK(rms[2] < rms[1] * 4.0);

        std::printf("[F52 s2] %-28s note %3d  rms %.6f / %.6f / %.6f  peak %.4f / %.4f / %.4f\n",
                    preset.name.c_str(), note, rms[0], rms[1], rms[2], peak[0], peak[1], peak[2]);
    }
}
