/* F73 stage 2 -- the sound device's rate and block size. See AudioDeviceSettings.h. */
#include <engine/AudioDeviceSettings.h>
#include <engine/AudioEngine.h>
#include <common/AppLogger.h>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace MusiqueBox {

namespace {

std::string listRates(const std::vector<double>& rates) {
    std::ostringstream s;
    for (size_t i = 0; i < rates.size(); ++i) s << (i ? ", " : "") << static_cast<int64_t>(std::llround(rates[i]));
    return s.str();
}

std::string listBlocks(const std::vector<int>& blocks) {
    std::ostringstream s;
    for (size_t i = 0; i < blocks.size(); ++i) s << (i ? ", " : "") << blocks[i];
    return s.str();
}

/** Why the WASAPI count is not "dropouts": see CallbackTiming.h. */
std::string dropoutCountMeaning(const juce::AudioIODevice& device) {
    const auto type = device.getTypeName();
    if (type.containsIgnoreCase("Windows Audio"))
        return device.getActiveInputChannels().countNumberOfSetBits() > 0
            ? "breaks in the INPUT stream only (Windows Audio does not count late playback blocks)"
            : "nothing (Windows Audio counts input breaks only, and no input is open)";
    if (type.containsIgnoreCase("ASIO")) return "dropouts the ASIO driver reports";
    return "whatever this driver reports, if anything";
}

bool offers(const std::vector<double>& rates, double rate) {
    return std::any_of(rates.begin(), rates.end(), [rate](double r) { return std::abs(r - rate) < 0.5; });
}

} // namespace

AudioDeviceDescription describeAudioDevice(juce::AudioDeviceManager* manager) {
    AudioDeviceDescription d;
    auto* device = manager != nullptr ? manager->getCurrentAudioDevice() : nullptr;
    if (device == nullptr) {
        d.whyNotOpen = manager == nullptr ? "No sound device manager exists in this Tocco (a headless or test run)."
                                          : "No sound device is open. Choose one in Options > Audio Settings.";
        return d;
    }
    d.open = true;
    d.typeName = device->getTypeName().toStdString();
    d.deviceName = device->getName().toStdString();
    d.sampleRate = device->getCurrentSampleRate();
    d.blockSize = device->getCurrentBufferSizeSamples();
    for (auto r : device->getAvailableSampleRates()) d.availableSampleRates.push_back(r);
    for (auto b : device->getAvailableBufferSizes()) d.availableBlockSizes.push_back(b);
    d.inputLatencySamples = device->getInputLatencyInSamples();
    d.outputLatencySamples = device->getOutputLatencyInSamples();
    d.activeInputChannels = device->getActiveInputChannels().countNumberOfSetBits();
    d.activeOutputChannels = device->getActiveOutputChannels().countNumberOfSetBits();
    d.dropoutCountMeans = dropoutCountMeaning(*device);
    return d;
}

/** "" when the device offers both (0 = not asked), else the sentence naming what it does offer. */
std::string refusalForUnoffered(const AudioDeviceDescription& now, double sampleRate, int blockSize) {
    if (sampleRate > 0.0 && !offers(now.availableSampleRates, sampleRate))
        return "This device (" + now.deviceName + ") does not offer " + std::to_string(std::llround(sampleRate))
             + " Hz; it offers " + listRates(now.availableSampleRates) + ".";
    if (blockSize > 0 && std::find(now.availableBlockSizes.begin(), now.availableBlockSizes.end(), blockSize)
                         == now.availableBlockSizes.end())
        return "This device (" + now.deviceName + ") does not offer a " + std::to_string(blockSize)
             + "-sample block; it offers " + listBlocks(now.availableBlockSizes) + ".";
    return {};
}

std::string applyAudioDeviceSettings(juce::AudioDeviceManager* manager, double sampleRate, int blockSize) {
    const auto now = describeAudioDevice(manager);
    if (!now.open) return now.whyNotOpen;
    if (auto why = refusalForUnoffered(now, sampleRate, blockSize); !why.empty()) return why;
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    manager->getAudioDeviceSetup(setup);
    if (sampleRate > 0.0) setup.sampleRate = sampleRate;
    if (blockSize > 0) setup.bufferSize = blockSize;
    if (const auto error = manager->setAudioDeviceSetup(setup, true); error.isNotEmpty())
        return "The device refused the settings: " + error.toStdString();
    const auto after = describeAudioDevice(manager);
    // A driver can accept a request and open at something else; that is not success.
    if ((sampleRate > 0.0 && std::abs(after.sampleRate - sampleRate) >= 0.5) || (blockSize > 0 && after.blockSize != blockSize))
        return "The device opened at " + std::to_string(std::llround(after.sampleRate)) + " Hz with "
             + std::to_string(after.blockSize) + "-sample blocks, not what was asked.";
    if (auto why = saveAudioDeviceState(*manager); !why.empty()) writeGlobalAppLog("AudioDevice", why);
    return {};
}

juce::File audioDeviceStateFile() {
    return AudioEngine::getAppDataDirectory().getChildFile("audio_device.xml");
}

std::string saveAudioDeviceState(juce::AudioDeviceManager& manager) {
    const auto xml = manager.createStateXml();
    if (xml == nullptr) return {}; // nothing chosen yet: the default device, nothing to keep
    const auto file = audioDeviceStateFile();
    if (!file.getParentDirectory().createDirectory()) return "Could not make " + file.getParentDirectory().getFullPathName().toStdString();
    // Written beside, then moved over: a crash mid-write leaves the old settings, not half a file.
    const auto temp = file.getSiblingFile(file.getFileName() + ".tmp");
    if (!xml->writeTo(temp) || !temp.moveFileTo(file))
        return "Could not save the sound device settings to " + file.getFullPathName().toStdString();
    return {};
}

std::unique_ptr<juce::XmlElement> loadAudioDeviceState() {
    const auto file = audioDeviceStateFile();
    if (!file.existsAsFile()) return nullptr;
    auto xml = juce::XmlDocument::parse(file);
    if (xml == nullptr || !xml->hasTagName("DEVICESETUP")) {
        writeGlobalAppLog("AudioDevice", "Saved sound device settings could not be read; set aside as audio_device.xml.bad");
        file.moveFileTo(file.getSiblingFile("audio_device.xml.bad"));
        return nullptr;
    }
    return xml;
}

juce::var audioDeviceDescriptionToVar(const AudioDeviceDescription& d) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("open", d.open);
    if (!d.open) { o->setProperty("why_not_open", juce::String(d.whyNotOpen)); return juce::var(o.get()); }
    o->setProperty("driver", juce::String(d.typeName));
    o->setProperty("device", juce::String(d.deviceName));
    o->setProperty("sample_rate", d.sampleRate);
    o->setProperty("block_size", d.blockSize);
    juce::Array<juce::var> rates, blocks;
    for (auto r : d.availableSampleRates) rates.add(r);
    for (auto b : d.availableBlockSizes) blocks.add(b);
    o->setProperty("available_sample_rates", rates);
    o->setProperty("available_block_sizes", blocks);
    o->setProperty("input_latency_samples", d.inputLatencySamples);
    o->setProperty("output_latency_samples", d.outputLatencySamples);
    const double ms = d.sampleRate > 0.0 ? 1000.0 * (d.inputLatencySamples + d.outputLatencySamples + d.blockSize) / d.sampleRate : 0.0;
    o->setProperty("reported_round_trip_ms", std::round(ms * 10.0) / 10.0);
    o->setProperty("latency_source", "reported by the driver (input + output + one block); not measured by loopback");
    o->setProperty("active_input_channels", d.activeInputChannels);
    o->setProperty("active_output_channels", d.activeOutputChannels);
    o->setProperty("device_dropout_count_means", juce::String(d.dropoutCountMeans));
    return juce::var(o.get());
}

} // namespace MusiqueBox
