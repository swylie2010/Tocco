/*
==============================================================================
    Instrument levels (2026-10-03, after Sowily heard F54's demo clip).
    Resource cost: loads each bundled SFZ once and renders three short
    phrases per instrument offline (no live audio, no files written except
    the hidden survey's table in the system temp folder).

    The hidden case "[.instrument-level-survey]" prints, per bundled
    instrument, the loudest raw sample and the rendered peak of one loud
    note, a 4-note chord at velocity 0.7 and the same chord at velocity 1.0.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <state/StateModels.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <memory>
#include <set>
#include <sstream>

using namespace MusiqueBox;

namespace {
struct InstrumentFile { std::string name; juce::File sfz; };

std::vector<InstrumentFile> bundledInstruments() {
    std::vector<InstrumentFile> out;
    auto root = juce::File::getCurrentWorkingDirectory().getChildFile("assets/sounds");
    for (const auto& dir : root.findChildFiles(juce::File::findDirectories, false)) {
        auto files = dir.findChildFiles(juce::File::findFiles, false, "*.sfz");
        if (files.isEmpty()) continue;
        std::sort(files.begin(), files.end(), [](const juce::File& a, const juce::File& b) {
            const bool sa = a.getFileName().containsIgnoreCase("small"), sb = b.getFileName().containsIgnoreCase("small");
            return sa != sb ? sa : a.getFileName() < b.getFileName(); });
        out.push_back({dir.getFileName().toStdString(), files[0]});
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return out;
}

/** Loudest raw sample in any region, and the key the instrument is centred on. */
std::pair<float, int> rawPeakAndCentre(AudioEngine& engine, const juce::File& sfz) {
    std::vector<SampledInstrumentSound> sounds; std::string error;
    REQUIRE(engine.validateAndParseSFZ(sfz.getFullPathName().toStdString(), sounds, error));
    float peak = 0.0f; int lo = 127, hi = 0;
    std::set<int> mapped;
    for (const auto& s : sounds) {
        peak = std::max(peak, s.buffer->getMagnitude(0, s.buffer->getNumSamples()));
        lo = std::min(lo, s.loNote); hi = std::max(hi, s.hiNote);
        for (int k = std::max(0, s.loNote); k <= std::min(115, s.hiNote); ++k) mapped.insert(k);
    }
    // The mapped key nearest the middle: a drum kit's middle key may have no drum, and
    // since F64 an unanswered key is silent (it used to play a sine, which this test
    // then measured as "the drum kit"). 2026-10-13.
    const int middle = std::clamp((lo + hi) / 2, std::max(lo, 0), std::min(hi, 115));
    if (mapped.empty()) return {peak, middle};
    return {peak, *std::min_element(mapped.begin(), mapped.end(),
                                    [middle](int a, int b) { return std::abs(a - middle) < std::abs(b - middle); })};
}

ProjectState phraseSong(const juce::File& sfz, int root) {
    ProjectState song; song.bpm = 120;
    Track t; t.id = "trk"; t.name = "Instrument"; t.synthWaveShape = 4; t.sfzPath = sfz.getFullPathName().toStdString();
    t.volumeDb = -24.0f;   // measured 24 dB down so nothing reaches the output ceiling; added back below
    Region r; r.id = "rgn"; r.startBeat = 0; r.lengthBeats = 12;
    r.midiNotes.push_back({"single", root, 0.0, 3.0, 1.0f});
    int n = 0;
    for (double at : {4.0, 8.0})
        for (int step : {0, 4, 7, 12})
            r.midiNotes.push_back({"c" + std::to_string(n++), root + step, at, 3.0, at < 6.0 ? 0.7f : 1.0f});
    t.regions.push_back(r); song.tracks.push_back(t);
    return song;
}

float windowPeak(const juce::AudioBuffer<float>& audio, double fromSec, double toSec) {
    const int a = static_cast<int>(fromSec * 44100), b = std::min(audio.getNumSamples(), static_cast<int>(toSec * 44100));
    float peak = 0.0f;
    for (int c = 0; c < audio.getNumChannels(); ++c) peak = std::max(peak, audio.getMagnitude(c, a, b - a));
    return peak;
}

/** Level in dBFS as the instrument would play at its normal track volume (0 dB): +24 restores the probe's trim. */
std::string dbfs(float x, double trim = 24.0) {
    std::ostringstream s; s << std::fixed << std::setprecision(1) << (x > 0 ? 20.0 * std::log10(x) + trim : -999.0);
    return s.str();
}
} // namespace

TEST_CASE("Instrument level survey: raw peak, one loud note, chord at 0.7 and 1.0", "[.instrument-level-survey]") {
    auto engine = std::make_unique<AudioEngine>();
    std::ostringstream table;
    table << "instrument | raw sample peak dBFS | one note v1.0 | 4-note chord v0.7 | 4-note chord v1.0\n";
    for (const auto& inst : bundledInstruments()) {
        const auto [raw, root] = rawPeakAndCentre(*engine, inst.sfz);
        OfflineRenderParams params; params.startBeat = 0; params.endBeat = 12; params.sampleRate = 44100;
        const auto rendered = OfflineRenderService::renderToBuffer(phraseSong(inst.sfz, root), params);
        REQUIRE(rendered.success);
        table << inst.name << " | " << dbfs(raw, 0.0) << " | " << dbfs(windowPeak(rendered.buffer, 0, 2))
              << " | " << dbfs(windowPeak(rendered.buffer, 2, 4)) << " | " << dbfs(windowPeak(rendered.buffer, 4, 6)) << "\n";
    }
    std::cout << table.str();
    juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_instrument_levels.txt").replaceWithText(table.str());
}

TEST_CASE("Every bundled instrument plays a loud 4-note chord under the output ceiling", "[levels]") {
    // The rule Sowily's ears found broken on 2026-10-03: a chord must not be chopped flat.
    // Rendered at the track's normal 0 dB (no probe trim), through the real offline engine.
    auto engine = std::make_unique<AudioEngine>();
    for (const auto& inst : bundledInstruments()) {
        const auto centre = rawPeakAndCentre(*engine, inst.sfz).second;
        auto song = phraseSong(inst.sfz, centre);
        song.tracks[0].volumeDb = 0.0f;
        OfflineRenderParams params; params.startBeat = 0; params.endBeat = 12; params.sampleRate = 44100;
        const auto rendered = OfflineRenderService::renderToBuffer(song, params);
        REQUIRE(rendered.success);
        const float chordPeak = windowPeak(rendered.buffer, 4, 6);
        INFO(inst.name << " loud chord peak " << chordPeak << " (" << dbfs(chordPeak, 0.0) << " dBFS)");
        CHECK(chordPeak < 0.999f);
        CHECK(windowPeak(rendered.buffer, 0, 2) > 0.02f);   // and it is still clearly audible
    }
}
