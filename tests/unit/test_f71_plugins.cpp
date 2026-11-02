/** F71 domain proofs. Heap engines for project restoration; no devices or real plugin installs.
 * Uses isolated files; expected stale evidence follows user edits, not hash internals.
 * Costs include engine setup and bounded file hashing; measure in governed test runs. */
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <agent/CollaborationFingerprint.h>
#include <engine/ClapPluginFormat.h>
#include <engine/PluginParameters.h>
#include <juce_cryptography/juce_cryptography.h>
#include "TestFixtures.h"
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <ui/InsertSlotListComponent.h>

using namespace MusiqueBox;
namespace {
/** Observes only the transport actually delivered inside the engine callback. */
class TransportObserver final : public juce::AudioPluginInstance {
public:
    TransportObserver() : AudioPluginInstance(BusesProperties().withOutput("Out", juce::AudioChannelSet::stereo(), true)) {}
    juce::Optional<juce::AudioPlayHead::PositionInfo> observed;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {
        observed = getPlayHead() ? getPlayHead()->getPosition() : juce::Optional<juce::AudioPlayHead::PositionInfo>{};
    }
    const juce::String getName() const override { return "Transport observer"; }
    void fillInPluginDescription(juce::PluginDescription&) const override {}
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}
};
}
TEST_CASE("F71: hosted processor receives song transport at its actual processing boundary", "[f71]") {
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(48000, 256);
    ProjectState project; Track track; track.id = "transport";
    InsertEffect insert; insert.id = "observer"; insert.type = EffectType::VstPlugin;
    track.inserts.push_back(insert); project.tracks.push_back(track);
    REQUIRE(syncEngineTracks(project, *engine));
    auto* observer = new TransportObserver;
    AudioEngine::PluginAction add{}; add.type = AudioEngine::PluginAction::Type::Add;
    add.trackMeterIndex = engine->getMeterIndexForTrack("transport"); add.instance = observer;
    std::strcpy(add.pluginId, "observer"); // Match the effect in the saved strip.
    REQUIRE(engine->queuePluginAction(add)); // engine now owns the observer
    TempoMap map; map.events = {{"first", 0, 90}, {"second", 4, 150}};
    engine->setTempoMap(map); engine->setPlayheadBeats(6); engine->setPlaying(true);
    juce::AudioBuffer<float> input(2, 256), output(2, 256); input.clear(); juce::MidiBuffer midi;
    engine->processBlock(input, output, midi);
    REQUIRE(observer->observed.hasValue());
    REQUIRE(observer->observed->getBpm().hasValue());
    REQUIRE(*observer->observed->getBpm() == 150.0);
    REQUIRE(*observer->observed->getPpqPosition() == 6.0);
    REQUIRE(observer->observed->getIsPlaying());
    REQUIRE_FALSE(observer->observed->getIsRecording());
    engine->setPlaying(false); engine->setPlayheadBeats(2);
    engine->processBlock(input, output, midi);
    REQUIRE(observer->observed.hasValue());
    REQUIRE(*observer->observed->getPpqPosition() == 2.0);
    REQUIRE(*observer->observed->getBpm() == 90.0);
    REQUIRE_FALSE(observer->observed->getIsPlaying());
    REQUIRE(observer->getPlayHead() == nullptr);
}
TEST_CASE("F71: duplicate parameter labels retain distinct values on recall", "[f71]") {
    juce::AudioProcessorGraph processor;
    processor.addParameter(new juce::AudioParameterFloat("first", "Shared", 0.0f, 1.0f, 0.2f));
    processor.addParameter(new juce::AudioParameterFloat("second", "Shared", 0.0f, 1.0f, 0.8f));
    processor.addParameter(new juce::AudioParameterFloat("third", "Gain", 0.0f, 1.0f, 0.5f));
    processor.addParameter(new juce::AudioParameterFloat("unnamed", "", 0.0f, 1.0f, 0.3f));
    const auto saved = capturedPluginParameters(processor);
    REQUIRE(saved.size() == 4); REQUIRE(saved.count("Gain") == 1); REQUIRE(saved.count("") == 0);
    for (auto* parameter : processor.getParameters()) parameter->setValue(0.0f);
    applySavedPluginParameters(processor, saved, false);
    REQUIRE(std::abs(processor.getParameters()[0]->getValue() - 0.2f) < 0.001f);
    REQUIRE(std::abs(processor.getParameters()[1]->getValue() - 0.8f) < 0.001f);
    REQUIRE(std::abs(processor.getParameters()[2]->getValue() - 0.5f) < 0.001f);
    REQUIRE(std::abs(processor.getParameters()[3]->getValue() - 0.3f) < 0.001f);
    applySavedPluginParameters(processor, {{"Shared", 0.4f}}, false);
    REQUIRE(std::abs(processor.getParameters()[0]->getValue() - 0.4f) < 0.001f);
    REQUIRE(std::abs(processor.getParameters()[1]->getValue() - 0.8f) < 0.001f);
}
namespace {
struct Files {
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("tocco-f71-" + juce::Uuid().toString());
    Files() { root.createDirectory(); }
    ~Files() { root.deleteRecursively(); }
};
ProjectState withPlugin(const juce::File& path) {
    ProjectState p; Track t; t.id = "track";
    InsertEffect fx; fx.id = "plugin"; fx.type = EffectType::VstPlugin;
    fx.pluginPath = path.getFullPathName().toStdString(); fx.pluginName = "Qualification";
    t.inserts.push_back(fx); p.tracks.push_back(t); return p;
}
}
TEST_CASE("F71: bundle content, relative names and saved parameters invalidate evidence", "[f71]") {
    Files files; auto bundle = files.root.getChildFile("Example.vst3");
    auto binary = bundle.getChildFile("Contents/x86_64-win/Example.vst3");
    REQUIRE(binary.getParentDirectory().createDirectory()); REQUIRE(binary.replaceWithText("original binary"));
    auto p = withPlugin(bundle); std::string error;
    const auto initial = collaborationSourceFingerprint(p, error); INFO(error); REQUIRE_FALSE(initial.empty());
    REQUIRE(binary.replaceWithText("modified binary"));
    REQUIRE(collaborationSourceFingerprint(p, error) != initial);
    REQUIRE(binary.replaceWithText("original binary"));
    REQUIRE(collaborationSourceFingerprint(p, error) == initial);
    REQUIRE(binary.moveFileTo(binary.getSiblingFile("Renamed.vst3")));
    REQUIRE(collaborationSourceFingerprint(p, error) != initial);
    const auto renamed = collaborationSourceFingerprint(p, error);
    p.tracks[0].inserts[0].parameters["Gain"] = 0.23f;
    REQUIRE(collaborationSourceFingerprint(p, error) != renamed);
}
TEST_CASE("F71: unavailable CLAP is not fabricated into a real discovery result", "[f71]") {
    Files files; ClapPluginFormat format; juce::PluginDescription d;
    d.fileOrIdentifier = files.root.getChildFile("missing.clap").getFullPathName();
    REQUIRE_FALSE(format.doesPluginStillExist(d));
    juce::OwnedArray<juce::PluginDescription> found;
    REQUIRE_THROWS(format.findAllTypesForFile(found, d.fileOrIdentifier));
    REQUIRE(found.isEmpty());
    auto bad = files.root.getChildFile("invalid.clap"); REQUIRE(bad.replaceWithText("not a plugin"));
    REQUIRE_THROWS(format.findAllTypesForFile(found, bad.getFullPathName()));
    REQUIRE(found.isEmpty());
}
TEST_CASE("F71: a legacy inner-DLL path still binds the whole VST3 bundle", "[f71]") {
    Files files; auto bundle = files.root.getChildFile("Legacy.vst3");
    auto binary = bundle.getChildFile("Contents/x86_64-win/Legacy.vst3");
    REQUIRE(binary.getParentDirectory().createDirectory()); REQUIRE(binary.replaceWithText("DLL"));
    auto resource = bundle.getChildFile("Contents/preset.data"); REQUIRE(resource.replaceWithText("one"));
    auto p = withPlugin(binary); std::string error;
    const auto identity = collaborationSourceFingerprint(p, error); REQUIRE_FALSE(identity.empty());
    REQUIRE(resource.replaceWithText("two"));
    REQUIRE(collaborationSourceFingerprint(p, error) != identity);
}
TEST_CASE("F71: missing supported plugin restores a named placeholder retaining state", "[f71]") {
    Files files; auto p = withPlugin(files.root.getChildFile("removed.clap"));
    p.sandboxProjectRoot = files.root.getFullPathName().toStdString();
    p.tracks[0].inserts[0].stateBase64 = "c2F2ZWQtc3RhdGU=";
    p.tracks[0].inserts[0].pluginUnavailableReason = "old diagnostic is not executable recovery state";
    auto saved = files.root.getChildFile("song.tocco");
    REQUIRE(saved.replaceWithText(juce::String(serializeProject(p, 0.0, false))));
    auto engine = TestFixtures::makeEngine(); ProjectState loaded;
    loaded.sandboxProjectRoot = files.root.getFullPathName().toStdString();
    LoadProjectCommand load(saved.getFullPathName().toStdString(), engine.get());
    REQUIRE(load.execute(loaded)); REQUIRE(loaded.tracks.size() == 1);
    const auto& fx = loaded.tracks[0].inserts[0];
    REQUIRE(fx.stateBase64 == "c2F2ZWQtc3RhdGU=");
    REQUIRE(fx.pluginPath == p.tracks[0].inserts[0].pluginPath);
    REQUIRE(insertDisplayName(fx) == "Qualification (Missing plugin)");
    REQUIRE_FALSE(loaded.compatibilityWarnings.empty());
    REQUIRE(fx.pluginUnavailableReason != "old diagnostic is not executable recovery state");
}
TEST_CASE("F71: a plugin comparison with no fresh observation cannot Keep", "[f71]") {
    Files files; auto binary = files.root.getChildFile("effect.clap");
    REQUIRE(binary.replaceWithText("identity fixture, not executable"));
    auto p = withPlugin(binary); std::string error;
    auto evidence = juce::var(new juce::DynamicObject());
    evidence.getDynamicObject()->setProperty("source_fingerprint", juce::String(collaborationSourceFingerprint(p, error)));
    REQUIRE_FALSE(validateCollaborationEvidence(p, evidence, error));
    REQUIRE(error.find("fresh rendered comparison") != std::string::npos);
}
TEST_CASE("F71: explicit safe open retains an installed but unscanned plugin without executing it", "[f71]") {
    Files files; auto binary = files.root.getChildFile("unsafe.clap");
    REQUIRE(binary.replaceWithText("must never execute"));
    auto p = withPlugin(binary); p.tracks[0].inserts[0].stateBase64 = "c2F2ZWQ=";
    auto saved = files.root.getChildFile("song.tocco");
    REQUIRE(saved.replaceWithText(juce::String(serializeProject(p, 0.0, false))));
    auto engine = TestFixtures::makeEngine(); ProjectState loaded;
    loaded.sandboxProjectRoot = files.root.getFullPathName().toStdString();
    LoadProjectCommand ordinary(saved.getFullPathName().toStdString(), engine.get());
    REQUIRE_FALSE(ordinary.execute(loaded));
    LoadProjectCommand safe(saved.getFullPathName().toStdString(), engine.get(), false, true);
    REQUIRE(safe.execute(loaded));
    REQUIRE(loaded.tracks[0].inserts[0].stateBase64 == "c2F2ZWQ=");
    REQUIRE(insertDisplayName(loaded.tracks[0].inserts[0]) == "Qualification (Disabled for recovery)");
}
TEST_CASE("F71: deep bundle traversal fails with its named bound", "[f71]") {
    Files files; auto bundle = files.root.getChildFile("Deep.vst3"); auto leaf = bundle;
    for (int i = 0; i < 34; ++i) leaf = leaf.getChildFile("d");
    REQUIRE(leaf.createDirectory()); REQUIRE(leaf.getChildFile("data").replaceWithText("sample"));
    auto p = withPlugin(bundle); std::string error;
    REQUIRE(collaborationSourceFingerprint(p, error).empty());
    REQUIRE(error.find("32 levels") != std::string::npos);
}
TEST_CASE("F71: fresh pinned evidence binds candidate and expires before Keep", "[f71]") {
    Files files; auto binary = files.root.getChildFile("identity.clap");
    REQUIRE(binary.replaceWithText("identity bytes"));
    auto original = withPlugin(binary), candidate = original; std::string error;
    candidate.tracks[0].inserts[0].parameters["Gain"] = 0.25f;
    auto evidence = juce::var(new juce::DynamicObject()); auto* data = evidence.getDynamicObject();
    data->setProperty("uses_plugins", true);
    data->setProperty("rendered_at_ms", juce::Time::getCurrentTime().toMilliseconds());
    data->setProperty("source_fingerprint", juce::String(collaborationSourceFingerprint(original, error)));
    data->setProperty("candidate_fingerprint", juce::String(collaborationSourceFingerprint(candidate, error)));
    for (const auto* side : {"original", "candidate"}) {
        auto file = files.root.getChildFile(juce::String(side) + ".wav"); REQUIRE(file.replaceWithText(side));
        auto info = juce::var(new juce::DynamicObject());
        juce::FileInputStream stream(file); info.getDynamicObject()->setProperty("sha256", juce::SHA256(stream).toHexString());
        data->setProperty(juce::String(side) + "_file", info);
        data->setProperty(juce::String(side) + "_preview_ref", file.getFullPathName());
    }
    REQUIRE(validateCollaborationEvidence(original, evidence, error, &candidate));
    candidate.tracks[0].inserts[0].parameters["Gain"] = 0.75f;
    REQUIRE_FALSE(validateCollaborationEvidence(original, evidence, error, &candidate));
    REQUIRE(error.find("candidate state or dependencies") != std::string::npos);
    data->setProperty("rendered_at_ms", juce::Time::getCurrentTime().toMilliseconds() - 120001);
    REQUIRE_FALSE(freshCollaborationObservation(original, evidence, error));
    REQUIRE(error.find("fresh rendered comparison") != std::string::npos);
}
TEST_CASE("F71: declared external samples invalidate identity and Undo restores the manifest", "[f71]") {
    Files files; auto binary = files.root.getChildFile("sampler.clap"); auto sample = files.root.getChildFile("sample.wav");
    REQUIRE(binary.replaceWithText("binary")); REQUIRE(sample.replaceWithText("original sample"));
    auto p = withPlugin(binary);
    SetPluginDependenciesCommand command("track", "plugin", {sample.getFullPathName().toStdString()});
    REQUIRE(command.execute(p)); std::string error;
    const auto original = collaborationSourceFingerprint(p, error); REQUIRE_FALSE(original.empty());
    REQUIRE(sample.replaceWithText("changed sample")); REQUIRE(collaborationSourceFingerprint(p, error) != original);
    REQUIRE(command.undo(p)); REQUIRE(p.tracks[0].inserts[0].pluginAssetPaths.empty());
    REQUIRE(sample.deleteFile());
    SetPluginDependenciesCommand missing("track", "plugin", {sample.getFullPathName().toStdString()});
    REQUIRE_FALSE(missing.execute(p));
}

TEST_CASE("F71: project loading bounds external plugin dependencies before accepting them", "[f71]") {
    Files files; auto project = withPlugin(files.root.getChildFile("sampler.clap"));
    auto& assets = project.tracks[0].inserts[0].pluginAssetPaths;
    for (int i = 0; i < 128; ++i) assets.push_back(files.root.getChildFile(juce::String(i) + ".wav").getFullPathName().toStdString());
    ProjectState loaded; std::string error;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), loaded, &error));
    REQUIRE(loaded.tracks[0].inserts[0].pluginAssetPaths.size() == 128);
    assets.push_back(files.root.getChildFile("overflow.wav").getFullPathName().toStdString());
    REQUIRE_FALSE(deserializeProject(serializeProject(project, 0.0, false), loaded, &error));
    REQUIRE(error.find("Plugin dependency manifest exceeds 128 files") != std::string::npos);
}

TEST_CASE("F71: native plugin settings capture has a real Undo and Redo state", "[f71]") {
    auto engine = TestFixtures::makeEngine(); ProjectState project; Track track; track.id = "capture";
    std::string refusal;
    REQUIRE_FALSE(engine->validatePlugin("Mock CLAP Synth", "wrong-binary.clap", refusal));
    REQUIRE_FALSE(refusal.empty());
    for (const auto& descriptor : engine->getKnownPluginList().getTypes()) if (descriptor.name == "Mock CLAP Synth") {
        InsertEffect fx; fx.id = "native"; fx.type = EffectType::VstPlugin; fx.isInstrument = true;
        fx.pluginName = descriptor.name.toStdString(); fx.pluginPath = descriptor.fileOrIdentifier.toStdString();
        track.inserts.push_back(fx); break;
    }
    REQUIRE(track.inserts.size() == 1); project.tracks.push_back(track);
    REQUIRE(syncEngineTracks(project, *engine));
    auto* instance = engine->getPluginInstance("capture", "native"); REQUIRE(instance != nullptr);
    const float original = instance->getParameters()[0]->getValue();
    CapturePluginStateCommand baseline(*engine, "capture", "native"); REQUIRE(baseline.execute(project));
    REQUIRE_FALSE(project.tracks[0].inserts[0].stateBase64.empty());
    instance->getParameters()[0]->setValueNotifyingHost(0.77f);
    UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<CapturePluginStateCommand>(*engine, "capture", "native"), project));
    REQUIRE(history.undo(project)); REQUIRE(syncEngineTracks(project, *engine));
    instance = engine->getPluginInstance("capture", "native"); REQUIRE(instance != nullptr);
    REQUIRE(std::abs(instance->getParameters()[0]->getValue() - original) < 0.001f);
    REQUIRE(history.redo(project)); REQUIRE(syncEngineTracks(project, *engine));
    instance = engine->getPluginInstance("capture", "native"); REQUIRE(instance != nullptr);
    REQUIRE(std::abs(instance->getParameters()[0]->getValue() - 0.77f) < 0.001f);
}

TEST_CASE("F71: a multi-plugin library selects the named component and refuses ambiguity", "[f71]") {
    auto engine = TestFixtures::makeEngine(); juce::PluginDescription first;
    for (const auto& d : engine->getKnownPluginList().getTypes()) if (d.name == "Mock EQ") first = d;
    REQUIRE(first.name == "Mock EQ");
    auto second = first; second.name = "Mock Second Component"; second.uniqueId ^= 0x10000;
    second.deprecatedUid = second.uniqueId;
    // Test-only catalogue injection; the engine itself is mutable. Production
    // callers retain the read-only view and populate this through scanning.
    const_cast<juce::KnownPluginList&>(engine->getKnownPluginList()).addType(second);
    const auto path = first.fileOrIdentifier.toStdString(); std::string error;
    REQUIRE_FALSE(engine->validatePlugin("", path, error));
    REQUIRE_FALSE(engine->validatePlugin("Wrong component", path, error));
    REQUIRE(engine->validatePlugin(second.name.toStdString(), path, error));
    ProjectState project; Track track; track.id = "multi_track";
    InsertEffect effect; effect.id = "multi"; effect.type = EffectType::VstPlugin;
    effect.pluginPath = path; effect.pluginName = second.name.toStdString();
    track.inserts.push_back(effect); project.tracks.push_back(track); project.masterInserts.push_back(effect);
    REQUIRE(syncEngineTracks(project, *engine)); REQUIRE(syncInsertChain(project, *engine, "master"));
    for (const auto* owner : {"multi_track", "master"}) {
        auto* instance = engine->getPluginInstance(owner, "multi"); REQUIRE(instance != nullptr);
        REQUIRE(instance->getName() == "Mock Second Component");
    }
    project.tracks[0].inserts[0].pluginName = "Mock EQ";
    REQUIRE(syncEngineTracks(project, *engine));
    auto* selected = engine->getPluginInstance("multi_track", "multi"); REQUIRE(selected != nullptr);
    REQUIRE(selected->getName() == "Mock EQ");
}
