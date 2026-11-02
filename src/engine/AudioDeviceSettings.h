#pragma once
/* ---------------------------------------------------------------------------
   F73 stage 2 -- the sound device's rate and block size: read, choose, keep.

   WHY THIS EXISTS. Three gaps found 2026-10-24:
     1. An agent could not read or choose the device's sample rate or block size,
        so the spec's 44.1/48 kHz x 128/256/512 matrix could only be run by hand.
     2. A person's choice in Options > Audio Settings was never saved: Tocco opened
        the device with no saved state, so a low-latency setting chosen for
        recording was gone at the next launch.
     3. Nothing said which driver settings the device actually offers, so an
        unsupported one could not be told apart from an untested one.

   WHAT KIND OF THING THIS IS. A SETTING of this computer, not an edit of the
   song: no Undo, the song is not marked changed, it applies at once (the device
   restarts), and it is saved in Tocco's own app-data folder so the next launch
   opens the device the same way. A rate or block size the driver does not offer
   is REFUSED BY NAME with the ones it does offer -- never rounded to a neighbour.

   LATENCY. The figures here are what the driver REPORTS (input + output + one
   block). Nothing measures sound going out and coming back in; that needs a
   loopback cable and is not claimed.

   Message thread only.
   --------------------------------------------------------------------------- */

#include <memory>
#include <string>
#include <vector>
#include <juce_audio_devices/juce_audio_devices.h>

namespace MusiqueBox {

struct AudioDeviceDescription {
    bool open{false};
    std::string whyNotOpen;              // "" when open
    std::string typeName, deviceName;
    double sampleRate{0.0};
    int blockSize{0};
    std::vector<double> availableSampleRates;
    std::vector<int> availableBlockSizes;
    int inputLatencySamples{0}, outputLatencySamples{0};
    int activeInputChannels{0}, activeOutputChannels{0};
    /** What the device's own dropout count counts, in words (it differs by driver). */
    std::string dropoutCountMeans;
};

/** What the device is doing now, and what it offers. */
AudioDeviceDescription describeAudioDevice(juce::AudioDeviceManager* manager);

/** Choose a rate and/or block size (0 = leave as is). Returns "" on success, else a
    sentence naming what was refused and what the device offers. Side effects: the
    device restarts with the new settings, and they are saved (saveAudioDeviceState). */
std::string applyAudioDeviceSettings(juce::AudioDeviceManager* manager, double sampleRate, int blockSize);

/** The app-data file the device's chosen settings live in. */
juce::File audioDeviceStateFile();

/** Save the manager's chosen settings there. Returns "" or why it could not. */
std::string saveAudioDeviceState(juce::AudioDeviceManager& manager);

/** The saved settings, or null when there are none or the file cannot be read
    (a damaged file is renamed aside so it is not read again, and logged). */
std::unique_ptr<juce::XmlElement> loadAudioDeviceState();

/** As JSON for the agent. */
juce::var audioDeviceDescriptionToVar(const AudioDeviceDescription& d);

} // namespace MusiqueBox
