/** F71 real-binary qualification, linked to the production-disabled mock seam.
 * Invoked once per binary by a bounded external runner. No AudioEngine/device or
 * user project is constructed. Costs: DLL load, three seconds audio, state and
 * generic editor lifecycle; JSON results include actual vendor/version. */
#include <engine/ClapPluginFormat.h>
#include <engine/ClapHost.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>
#include <iostream>
#include <stdexcept>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace {
void require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
/** Native messages are pumped only until this absolute deadline. */
void pump(int milliseconds) {
    const auto until = juce::Time::getMillisecondCounterHiRes() + milliseconds;
    while (juce::Time::getMillisecondCounterHiRes() < until) {
#if JUCE_WINDOWS
        MSG message{};
        while (juce::Time::getMillisecondCounterHiRes() < until && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message); DispatchMessageW(&message);
        }
#endif
        juce::Thread::sleep(1);
    }
}
/** Exercise deletion from a queued callback and allow later callbacks to arrive. */
void editorLifecycle(juce::AudioPluginInstance& instance) {
    auto editor = std::make_shared<std::unique_ptr<juce::AudioProcessorEditor>>(instance.createEditorIfNeeded());
    require(*editor != nullptr, "Plugin editor could not open.");
    pump(30); auto destroyed = std::make_shared<bool>(false);
    auto close = [editor, destroyed] {
        if (*editor) { (*editor)->processor.editorBeingDeleted(editor->get()); editor->reset(); }
        *destroyed = true;
    };
    // This JUCE version moves from its argument even when passed an lvalue.
    juce::MessageManager::callAsync([close] { close(); });
    pump(100); const bool delivered = *destroyed; close();
    require(delivered, "Editor destruction callback did not run within 100ms.");
    pump(30);
}
/** Note/sine stimulus is independent of plugin implementation. */
double render(juce::AudioPluginInstance& instance, bool instrument, double rate) {
    instance.prepareToPlay(rate, 256);
    // Sample engines may load their bank asynchronously after activation.
    pump(2000);
    juce::AudioBuffer<float> buffer(std::max(2, std::max(instance.getTotalNumInputChannels(), instance.getTotalNumOutputChannels())), 256);
    double energy = 0;
    for (int block = 0; block < 190; ++block) {
        buffer.clear(); juce::MidiBuffer midi;
        if (instrument && block == 0) midi.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0);
        if (instrument && block == 150) midi.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
        if (!instrument) for (int c = 0; c < buffer.getNumChannels(); ++c)
            for (int s = 0; s < 256; ++s) buffer.setSample(c, s, 0.15f * std::sin(static_cast<float>(2 * juce::MathConstants<double>::pi * 440 * (block * 256 + s) / rate)));
        instance.processBlock(buffer, midi);
        require(!MusiqueBox::clapProcessingFailed(&instance), "CLAP reported a processing failure.");
        for (int c = 0; c < buffer.getNumChannels(); ++c) for (int s = 0; s < 256; ++s) {
            auto v = buffer.getSample(c, s); require(std::isfinite(v), "Plugin produced nonfinite audio."); energy += v * v;
        }
    }
    instance.releaseResources(); return energy;
}
std::unique_ptr<juce::AudioPluginInstance> create(juce::AudioPluginFormat& format, const juce::PluginDescription& desc) {
    juce::String error;
    auto instance = format.createInstanceFromDescription(desc, 48000, 256, error);
    if (!instance) throw std::runtime_error("Instantiation: " + error.toStdString());
    instance->disableNonMainBuses(); pump(200); return instance;
}
/** Select a continuous control, avoiding binary host enable/bypass switches. */
int continuousParameter(juce::AudioPluginInstance& instance) {
    auto& parameters = instance.getParameters(); require(!parameters.isEmpty(), "Plugin exposes no parameters.");
    int index = 0;
    while (index < parameters.size() && (!parameters[index]->isAutomatable()
        || parameters[index]->isDiscrete() || parameters[index]->getNumSteps() <= 2 || parameters[index] == instance.getBypassParameter()
        || parameters[index]->getName(128).equalsIgnoreCase("Bypass")
        || parameters[index]->getName(128).equalsIgnoreCase("Enabled"))) ++index;
    require(index < parameters.size(), "Plugin has no automatable parameter.");
    return index;
}
/** Save real vendor state and verify the edited value in a separate instance. */
std::unique_ptr<juce::AudioPluginInstance> reopenState(juce::AudioPluginInstance& instance,
    juce::AudioPluginFormat& format, const juce::PluginDescription& desc, juce::DynamicObject* row,
    juce::MemoryBlock& state) {
    const int index = continuousParameter(instance);
    auto& parameters = instance.getParameters();
    const auto baseline = parameters[index]->getValue();
    const float requested = baseline < 0.5f ? 0.73f : 0.23f;
    parameters[index]->setValueNotifyingHost(requested);
    // VST3 parameter queues are consumed at process(), just as in the live engine.
    render(instance, desc.isInstrument, 48000);
    instance.getStateInformation(state);
    require(state.getSize() > 0, "Plugin returned empty state.");
    const auto expected = parameters[index]->getValue();
    require(std::abs(expected - baseline) > 0.1f, "Requested parameter edit did not change the baseline.");
    require(std::abs(expected - requested) < 0.01f, "Requested parameter value did not survive processing.");
    auto reopened = create(format, desc); reopened->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    require(index < reopened->getParameters().size(), "Parameter disappeared on reopen.");
    if (std::abs(reopened->getParameters()[index]->getValue() - expected) >= 0.01f)
        throw std::runtime_error("Saved parameter did not survive reopen: " + parameters[index]->getName(128).toStdString()
            + " saved=" + std::to_string(expected) + " restored=" + std::to_string(reopened->getParameters()[index]->getValue()));
    row->setProperty("parameter", parameters[index]->getName(128)); row->setProperty("saved_value", expected);
    row->setProperty("baseline_value", baseline); row->setProperty("requested_value", requested);
    row->setProperty("restored_value", reopened->getParameters()[index]->getValue());
    row->setProperty("state_sha256", juce::SHA256(state).toHexString());
    return reopened;
}
/** Adversarial fixture assertions are separate from the real-binary matrix. */
void corruptFixture(juce::AudioPluginInstance& instance, juce::AudioPluginInstance& reopened,
    const juce::PluginDescription& desc, const juce::MemoryBlock& state, juce::DynamicObject* row) {
    if (desc.name == "F71 Fault Fixture") {
        require(instance.getLatencySamples() == 8192, "Unusual latency was not retained.");
        require(std::abs(instance.getTailLengthSeconds() - 2.0) < 0.001, "Tail duration was not retained.");
        bool refused = false;
        try { const char broken[] = "broken-state"; reopened.setStateInformation(broken, sizeof(broken)); }
        catch (const std::exception&) { refused = true; }
        require(refused, "Corrupt CLAP state was silently accepted.");
        reopened.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        row->setProperty("corrupt_state_refused", true);
    }
}
/** Record vendor identity and independent audio measurements. */
juce::var measure(juce::AudioPluginInstance& instance, const juce::PluginDescription& desc) {
    auto report = juce::var(new juce::DynamicObject()); auto* row = report.getDynamicObject();
    row->setProperty("name", desc.name); row->setProperty("vendor", desc.manufacturerName);
    row->setProperty("version", desc.version); row->setProperty("format", desc.pluginFormatName);
    row->setProperty("path", desc.fileOrIdentifier); row->setProperty("instrument", desc.isInstrument);
    row->setProperty("architecture", "x86_64");
    std::cerr << "Qualifying " << desc.name << " " << desc.version << "; program="
        << instance.getCurrentProgram() << "/" << instance.getNumPrograms() << " "
        << instance.getProgramName(instance.getCurrentProgram()) << std::endl;
    const auto energy = render(instance, desc.isInstrument, 48000);
    require(energy > 1e-8, "Real plugin produced no audible signal on the qualification stimulus.");
    row->setProperty("energy_48000", energy);
    row->setProperty("latency_samples", instance.getLatencySamples());
    row->setProperty("tail_seconds", instance.getTailLengthSeconds());
    return report;
}
/** Run audible, persistence, rate-change and editor-lifetime qualification. */
juce::var qualify(juce::AudioPluginFormat& format, const juce::PluginDescription& desc) {
    auto instance = create(format, desc);
    juce::MemoryBlock seed;
    const auto seedPath = juce::SystemStats::getEnvironmentVariable("TOCCO_F71_INITIAL_STATE", "");
    if (seedPath.isNotEmpty()) {
        const juce::File file(seedPath);
        require(file.getSize() > 0 && file.getSize() <= 16 * 1024 * 1024,
            "Initial state must be nonempty and at most 16 MiB.");
        require(file.loadFileAsData(seed), "Cannot read initial state fixture.");
        instance->setStateInformation(seed.getData(), static_cast<int>(seed.getSize()));
    }
    auto report = measure(*instance, desc); auto* row = report.getDynamicObject();
    if (seed.getSize()) row->setProperty("initial_state_sha256", juce::SHA256(seed).toHexString());
    juce::MemoryBlock state;
    auto reopened = reopenState(*instance, format, desc, row, state);
    corruptFixture(*instance, *reopened, desc, state, row);
    reopened->setNonRealtime(true);
    const auto reopenedEnergy = render(*reopened, desc.isInstrument, 44100);
    require(reopenedEnergy > 1e-8, "Reopened plugin produced no audible signal at 44.1 kHz.");
    row->setProperty("energy_44100", reopenedEnergy);
    editorLifecycle(*reopened);
    row->setProperty("editor_created_destroyed", true); row->setProperty("ok", true); return report;
}
}
int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI juce;
    try {
        require(argc == 2, "Usage: f71_plugin_probe <absolute plugin path>");
        const juce::String path(argv[1]);
        std::unique_ptr<juce::AudioPluginFormat> format;
        if (path.endsWithIgnoreCase(".clap")) format = std::make_unique<MusiqueBox::ClapPluginFormat>();
        else format = std::make_unique<juce::VST3PluginFormat>();
        juce::OwnedArray<juce::PluginDescription> found; format->findAllTypesForFile(found, path);
        require(!found.isEmpty(), "No actual descriptors discovered.");
        juce::Array<juce::var> reports;
        const auto component = juce::SystemStats::getEnvironmentVariable("TOCCO_F71_COMPONENT", "");
        for (auto* desc : found) {
            if (component.isNotEmpty() && desc->name != component) continue;
            auto result = qualify(*format, *desc);
            std::cerr << "F71_DESCRIPTOR_RESULT " << juce::JSON::toString(result, true).toStdString() << std::endl;
            reports.add(result);
        }
        require(!reports.isEmpty(), "Requested plugin component was not discovered.");
        std::cout << juce::JSON::toString(juce::var(reports)).toStdString() << std::endl; return 0;
    } catch (const std::exception& error) { std::cerr << "F71 REAL PLUGIN FAILURE: " << error.what() << std::endl; return 1; }
}
