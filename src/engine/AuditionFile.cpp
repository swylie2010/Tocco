/**
 * AuditionFile.cpp -- see AuditionFile.h for the contract and the fault it replaces.
 * Worker-thread code: it does file I/O and reads whole files, so it never runs on the audio or message thread.
 */
#include <engine/AuditionFile.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <engine/MediaAdmission.h>

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace MusiqueBox {

namespace {

/** Writes `buffer` as integer PCM (16 or 24 bit) to a temp name, then renames it over `file`. */
bool writePcm(const juce::File& file, const juce::AudioBuffer<float>& buffer, int sampleRate, int bitsPerSample,
              std::string& error) {
    file.getParentDirectory().createDirectory();
    const auto temp = file.getSiblingFile(file.getFileName() + ".tmp-" + juce::Uuid().toString());
    bool ok = false;
    {
        auto stream = std::make_unique<juce::FileOutputStream>(temp);
        if (stream->openedOk()) {
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
                stream.get(), static_cast<double>(sampleRate), static_cast<unsigned int>(buffer.getNumChannels()),
                bitsPerSample, {}, 0));
            if (writer) {
                stream.release();            // the writer owns the stream from here
                ok = writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
            }
        }
    }
    if (ok) ok = temp.moveFileTo(file);
    if (!ok) {
        temp.deleteFile();
        error = "Could not write the audition file '" + file.getFullPathName().toStdString() + "'.";
    }
    return ok;
}

} // namespace

double auditionBufferPeak(const juce::AudioBuffer<float>& buffer) {
    double peak = 0.0;
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel) {
        const float* samples = buffer.getReadPointer(channel);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            peak = std::max(peak, std::abs(static_cast<double>(samples[i])));
    }
    return peak;
}

bool writeAuditionFile(const juce::File& file, juce::AudioBuffer<float>& buffer, int sampleRate, int bitsPerSample,
                       double gain, AuditionFileMeasure& info, std::string& error) {
    if (bitsPerSample != 16 && bitsPerSample != 24) {
        error = "An audition is written as 16-bit or 24-bit PCM; " + std::to_string(bitsPerSample) + " is not supported.";
        return false;
    }
    if (gain != 1.0) buffer.applyGain(static_cast<float>(gain));   // the buffer that is played is the one written
    if (!writePcm(file, buffer, sampleRate, bitsPerSample, error)) return false;
    return measureAuditionFile(file, info, error);
}

namespace {

/** Exact scan of the decoded samples: the sample peak and how many are above full scale. No skipping. */
void scanDecoded(const juce::AudioBuffer<float>& decoded, AuditionFileMeasure& out) {
    for (int channel = 0; channel < decoded.getNumChannels(); ++channel) {
        const float* samples = decoded.getReadPointer(channel);
        for (int i = 0; i < decoded.getNumSamples(); ++i) {
            const double magnitude = std::abs(static_cast<double>(samples[i]));
            out.peakLinear = std::max(out.peakLinear, magnitude);
            if (magnitude > 1.0) ++out.overRangeSamples;
        }
    }
    out.sourceOverload = out.overRangeSamples > 0;
}

} // namespace

bool measureAuditionFile(const juce::File& file, AuditionFileMeasure& out, std::string& error) {
    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader || reader->lengthInSamples <= 0 || reader->numChannels == 0) {
        error = "The audition file '" + file.getFullPathName().toStdString() + "' could not be read back.";
        return false;
    }
    // F53 s3: a header is a claim. Check it (and the machine's room) before allocating the whole file.
    if (const auto door = admitWholeDecodeOrWait(reader.get(), file, "measure it");
        !door.admitted()) {
        error = door.sentence;
        return false;
    }
    juce::AudioBuffer<float> decoded(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    if (!reader->read(&decoded, 0, decoded.getNumSamples(), 0, true, true)) {
        error = "The audition file '" + file.getFullPathName().toStdString() + "' could not be decoded.";
        return false;
    }
    out = {};
    out.sha256 = juce::SHA256(file).toHexString().toStdString();
    out.sampleRate = static_cast<int>(reader->sampleRate);
    out.frames = reader->lengthInSamples;
    out.channels = static_cast<int>(reader->numChannels);
    out.bitsPerSample = static_cast<int>(reader->bitsPerSample);
    out.floatingPoint = reader->usesFloatingPointData;
    scanDecoded(decoded, out);
    // maxSamplesToProcess = 0 means "every sample": the default skips samples on a long file and can miss the peak.
    out.measured = AudioMeasurementCalculator::compute(decoded, reader->sampleRate, 0.0, "equal_temperament",
        nullptr, 0, MeasurementStages::Level | MeasurementStages::Loudness);
    return true;
}

double commonAuditionGain(double peakA, double peakB) {
    const double loudest = std::max(peakA, peakB);
    if (loudest <= 1.0) return 1.0;                 // nothing to protect: leave the sound exactly as it is
    return kAuditionCeiling / loudest;
}

juce::var AuditionFileMeasure::toVar() const {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("sha256", juce::String(sha256));
    o->setProperty("sample_rate_hz", sampleRate);
    o->setProperty("frames", static_cast<juce::int64>(frames));
    o->setProperty("channels", channels);
    o->setProperty("bits_per_sample", bitsPerSample);
    o->setProperty("floating_point", floatingPoint);
    o->setProperty("peak_linear", peakLinear);
    o->setProperty("peak_dbfs", peakLinear > 1e-9 ? 20.0 * std::log10(peakLinear) : -180.0);
    o->setProperty("over_range_samples", static_cast<juce::int64>(overRangeSamples));
    o->setProperty("source_overload", sourceOverload);
    o->setProperty("measurements", measured.toVar());
    return juce::var(o.get());
}

} // namespace MusiqueBox
