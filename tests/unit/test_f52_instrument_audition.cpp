/** F52 preview: one rendered synth phrase, actual installed catalog queries,
 * and PreviewOwner output/cancellation. Cost: ~15 seconds of offline audio,
 * heap engine only, no MainComponent, no microphone, no writes to the song.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/InstrumentAudition.h>
#include <engine/PreviewSources.h>
#include <shadow/ShadowState.h>
#include <cmath>
#include "AuditionLifetimeProof.h"
using namespace MusiqueBox;

TEST_CASE("F52 audition: measured phrase trim preserves dynamics and bypass is unity", "[f52][f52_audition]") {
    auto trimmed = renderInstrumentAudition("sine_lead", 22050, false);
    INFO(trimmed.error); REQUIRE(trimmed.ok);
    auto original = renderInstrumentAudition("sine_lead", 22050, true);
    INFO(original.error); REQUIRE(original.ok);
    REQUIRE(trimmed.audio->getNumSamples() == 330750); // 30 beats at 120 BPM
    CHECK(static_cast<double>(original.metadata["applied_trim_db"]) == 0.0);
    const double gain = std::pow(10.0, static_cast<double>(trimmed.metadata["applied_trim_db"]) / 20.0);
    double maxError = 0.0, peak = 0.0;
    for (int c = 0; c < trimmed.audio->getNumChannels(); ++c)
        for (int i = 0; i < trimmed.audio->getNumSamples(); ++i) {
            maxError = std::max(maxError, std::abs(trimmed.audio->getSample(c, i) - original.audio->getSample(c, i) * gain));
            peak = std::max(peak, double(std::abs(trimmed.audio->getSample(c, i))));
        }
    CHECK(maxError < 1.0e-6);
    CHECK(peak <= 0.501188); // -6 dBFS conservative peak ceiling
    CHECK(peak > 0.001);
    // F64: Use on track plays at the patch's own measured trim (the preset file's
    // insertion_trim_db, 0 when it has none) -- never at the preview's correction.
    const auto preset = juce::JSON::parse(juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets/sine_lead.json"));
    CHECK(static_cast<double>(trimmed.metadata["insertion_trim_db"])
          == Catch::Approx(static_cast<double>(preset.getProperty("insertion_trim_db", 0.0))));
    // ...and the two really are different numbers here, so the check above could not
    // pass by reporting the preview's correction under the patch's name (review 11).
    REQUIRE(static_cast<double>(preset.getProperty("insertion_trim_db", 0.0)) != 0.0);
    CHECK(static_cast<double>(trimmed.metadata["insertion_trim_db"])
          != Catch::Approx(static_cast<double>(trimmed.metadata["applied_trim_db"])));
    REQUIRE(trimmed.metadata["reference_notes"].size() == 9);
    for (const auto& row : *trimmed.metadata["reference_notes"].getArray())
        CHECK(static_cast<double>(row["rms"]) > 1.0e-5);
}

TEST_CASE("F52 audition: Stop or another preview invalidates a late prepared delivery", "[f52][f52_audition]") {
    auto owner = std::make_unique<PreviewOwner>(); owner->prepare(44100, 256);
    auto audio = std::make_shared<juce::AudioBuffer<float>>(1, 4410); audio->clear();
    audio->setSample(0, 0, 0.25f);
    auto pending = owner->prepareDelivery(PreviewKind::Instrument, "pending");
    owner->stopAll();
    std::string why;
    CHECK_FALSE(pending(std::make_shared<SharedBufferSource>(audio), why));
    CHECK(why == "Preview cancelled or replaced while preparing.");
    auto replaced = owner->prepareDelivery(PreviewKind::Instrument, "replaced");
    REQUIRE(owner->claim(PreviewKind::Loop, "new", std::make_shared<SharedBufferSource>(audio)).valid());
    CHECK_FALSE(replaced(std::make_shared<SharedBufferSource>(audio), why));
    CHECK(owner->state().label == "new");
    auto destroyed = owner->prepareDelivery(PreviewKind::Instrument, "destroyed"); owner.reset();
    CHECK_FALSE(destroyed(std::make_shared<SharedBufferSource>(audio), why));
}

TEST_CASE("F52 audition: catalog is paged and unavailable names do not become a piano", "[f52][f52_audition]") {
    const auto catalog = instrumentAuditionCatalog(0, 2);
    CHECK(static_cast<int>(catalog["total"]) >= 12);
    REQUIRE(catalog["items"].size() == 2);
    CHECK(catalog["items"][0]["asset_id"].toString().startsWith("preset:"));
    CHECK_FALSE(renderInstrumentAudition("not-an-installed-patch", 22050, false).ok);
    ProjectState song; const auto before = serializeProject(song, 0.0, false);
    PreviewOwner owner;
    AuditionInstrumentCommand command("sine_lead", 44100, false, {}, &owner);
    CHECK_FALSE(command.execute(song));
    CHECK(command.getErrorMessage() == "No audio output is open for instrument preview.");
    CHECK(serializeProject(song, 0.0, false) == before);
}

// Two 15-second synth reference renders, heap engine, five-second delivery bound.
TEST_CASE("F52 audition: retained job history releases instrument PCM after Stop", "[f52][f52_audition_lifetime]") {
    for (const bool earlyStop : {false, true}) {
        ProjectState song; PreviewOwner owner; owner.prepare(22050, 256);
        auto probe = std::make_shared<AuditionLifetimeProbe<InstrumentAuditionResult>>();
        AuditionInstrumentCommand command("sine_lead", 22050, false, keepAuditionReceipt(probe), &owner);
        REQUIRE(command.execute(song));
        if (earlyStop) owner.stopAll();
        requireAuditionReleased(command.getCreatedId(), owner, probe, earlyStop);
    }
}
