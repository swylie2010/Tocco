#include "engine/LoopPackVerifier.h"

#include <algorithm>
#include <map>

namespace MusiqueBox {

namespace {

/** loops_index.json, as filename -> `placeholder`. Absent file gives an empty map,
    which makes every loop "not listed" rather than silently "not a placeholder". */
std::map<std::string, bool> readIndexPlaceholders(const juce::File& indexFile)
{
    std::map<std::string, bool> flags;
    if (!indexFile.existsAsFile())
        return flags;

    const juce::var parsed = juce::JSON::parse(indexFile);
    auto* loops = parsed["loops"].getArray();
    if (loops == nullptr)
        return flags;

    for (const juce::var& row : *loops) {
        const juce::String name = row["filename"].toString();
        if (name.isNotEmpty())
            flags[name.toStdString()] = static_cast<bool>(row["placeholder"]);
    }
    return flags;
}

/** A one-sentence reading of the measurement, so a refusal can be disputed. */
std::string describeMetrics(const LoopContentMetrics& metrics)
{
    if (!metrics.classified)
        return metrics.unclassifiedReason;
    juce::String sentence;
    sentence << "prominence " << juce::String(metrics.harmonicProminenceDb, 1) << " dB, "
             << "inharmonicity " << juce::String(metrics.inharmonicityCents, 2) << " cents, "
             << "attack " << juce::String(metrics.attackMs, 2) << " ms, "
             << "roll-off " << juce::String(metrics.highBandRolloffDb, 1) << " dB";
    return sentence.toStdString();
}

/**
 * The one place the three sources are compared. Returns the disagreement, or "".
 *
 * The asymmetry is deliberate. A file the pack calls a placeholder is allowed to
 * measure either way -- a placeholder makes no claim about its audio, so there is
 * nothing for the audio to contradict. A file the pack does NOT call a placeholder
 * is a file the pack presents as real, and that claim has to survive both the
 * record and the measurement.
 */
std::string findContradiction(const LoopPackFileVerdict& file)
{
    if (!file.listedInIndex)
        return "the pack ships it but loops_index.json does not list it";
    if (file.generator.empty())
        return "no entry in assets/PROVENANCE.json, so nobody has said what made it";
    if (file.verdict == LoopVerdict::Unclassifiable)
        return "the detector could not classify it: " + file.metrics.unclassifiedReason;

    if (file.markedPlaceholder) {
        if (file.generator == "human")
            return "labelled a placeholder, but its provenance credits a person with "
                   "performing it -- one of the two is wrong";
        return {};
    }

    // F52: a tool-authored arrangement of named, licensed recorded samples is
    // neither a new human performance nor a diagnostic oscillator fixture. The
    // asset gate verifies its per-source hashes; this report preserves the class
    // instead of contradicting it based on a timbre heuristic.
    if (file.contentClass == "sample_based_arrangement")
        return {};

    if (file.generator != "human")
        return "the pack presents it as real audio, but its provenance says a " +
               file.generator + " made it";
    if (file.verdict == LoopVerdict::Synthesised)
        return "the pack presents it as real audio and credits a person, but it "
               "measures as synthesised";
    return {};
}

} // namespace

juce::File LoopPackVerifier::defaultLoopsFolder()
{
    return LoopContentDetector::assetsDirectory().getChildFile("loops");
}

LoopPackReport LoopPackVerifier::verify()
{
    return verify(defaultLoopsFolder());
}

LoopPackReport LoopPackVerifier::verify(const juce::File& loopsFolder)
{
    LoopPackReport report;
    report.loopsFolder = loopsFolder.getFullPathName().toStdString();

    if (!loopsFolder.isDirectory()) {
        report.failureReason = "there is no loop folder at " + report.loopsFolder;
        return report;
    }

    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds();
    if (!thresholds.loaded) {
        report.failureReason = thresholds.failureReason;
        return report;
    }

    const std::map<std::string, bool> indexFlags =
        readIndexPlaceholders(loopsFolder.getChildFile("loops_index.json"));

    const juce::var provenance =
        juce::JSON::parse(LoopContentDetector::assetsDirectory().getChildFile("PROVENANCE.json"));
    auto* provenanceLoops = provenance["loops"].getDynamicObject();

    juce::Array<juce::File> wavs;
    loopsFolder.findChildFiles(wavs, juce::File::findFiles, false, "*.wav");
    wavs.sort();

    if (wavs.isEmpty()) {
        report.failureReason = "the loop folder holds no .wav files: " + report.loopsFolder;
        return report;
    }

    for (const juce::File& wav : wavs) {
        LoopPackFileVerdict file;
        file.filename = wav.getFileName().toStdString();

        const auto flag = indexFlags.find(file.filename);
        file.listedInIndex = flag != indexFlags.end();
        file.markedPlaceholder = file.listedInIndex && flag->second;

        if (provenanceLoops != nullptr) {
            const juce::var entry = provenanceLoops->getProperty(juce::Identifier{wav.getFileName()});
            file.generator = entry["generator"].toString().toStdString();
            file.contentClass = entry["content_class"].toString().toStdString();
            file.licence = entry["license"].toString().toStdString();
            file.source = entry["source"].toString().toStdString();
        }

        const LoopContentVerdict measured = LoopContentDetector::inspect(wav, thresholds);
        file.verdict = measured.verdict;
        file.metrics = measured.metrics;
        file.measurement = describeMetrics(measured.metrics);
        file.contradiction = findContradiction(file);

        switch (file.verdict) {
            case LoopVerdict::Played: ++report.played; break;
            case LoopVerdict::Synthesised: ++report.synthesised; break;
            case LoopVerdict::Unclassifiable: ++report.unclassifiable; break;
        }
        if (file.markedPlaceholder)
            ++report.markedPlaceholder;
        if (file.contradicted())
            report.contradictions.push_back(file.filename + ": " + file.contradiction);

        report.files.push_back(std::move(file));
    }

    report.total = static_cast<int>(report.files.size());
    report.ran = true;
    return report;
}

std::string LoopPackReport::summary() const
{
    if (!ran)
        return "The loop pack could not be verified: " + failureReason;

    juce::String line;
    line << total << " loop" << (total == 1 ? "" : "s") << " checked. "
         << markedPlaceholder << " labelled placeholder, "
         << (total - markedPlaceholder) << " presented as real audio. "
         << "Measured: " << played << " played, " << synthesised << " synthesised";
    if (unclassifiable > 0)
        line << ", " << unclassifiable << " the detector could not classify";
    line << ". ";
    line << (contradictions.empty()
                 ? juce::String("Nothing in the pack claims to be something it is not.")
                 : juce::String(static_cast<int>(contradictions.size()))
                       + " file(s) claim to be something the record or the audio disagrees with.");
    return line.toStdString();
}

std::string LoopPackReport::reportString() const
{
    juce::String text;
    text << summary() << "\n";
    if (!ran)
        return text.toStdString();

    text << "\nFolder: " << juce::String(loopsFolder) << "\n";

    if (!contradictions.empty()) {
        text << "\nContradictions\n--------------\n";
        for (const std::string& line : contradictions)
            text << "  " << juce::String(line) << "\n";
    }

    if (markedPlaceholder == total && total > 0) {
        text << "\nEvery loop in this pack is labelled a placeholder. They are synthesised\n"
                "tones, not recordings of instruments, and the loop browser says so on each\n"
                "row. A loop stops being a placeholder when real audio replaces it and its\n"
                "provenance names who made it.\n";
    }

    text << "\nPer file\n--------\n";
    for (const LoopPackFileVerdict& file : files) {
        text << "  " << juce::String(file.filename) << " -- "
             << (file.markedPlaceholder ? "placeholder" : "presented as real") << ", measures "
             << juce::String(toString(file.verdict));
        if (!file.generator.empty())
            text << ", made by " << juce::String(file.generator);
        if (!file.licence.empty())
            text << ", " << juce::String(file.licence);
        text << "\n";
    }
    return text.toStdString();
}

juce::var LoopPackReport::toVar() const
{
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("ran", ran);
    root->setProperty("summary", juce::String(summary()));
    root->setProperty("loops_folder", juce::String(loopsFolder));
    if (!ran) {
        root->setProperty("failure_reason", juce::String(failureReason));
        return juce::var(root.get());
    }

    root->setProperty("total", total);
    root->setProperty("played", played);
    root->setProperty("synthesised", synthesised);
    root->setProperty("unclassifiable", unclassifiable);
    root->setProperty("marked_placeholder", markedPlaceholder);

    juce::Array<juce::var> contradictionList;
    for (const std::string& line : contradictions)
        contradictionList.add(juce::var(juce::String(line)));
    root->setProperty("contradictions", contradictionList);

    juce::Array<juce::var> fileList;
    for (const LoopPackFileVerdict& file : files) {
        juce::DynamicObject::Ptr entry = new juce::DynamicObject();
        entry->setProperty("filename", juce::String(file.filename));
        entry->setProperty("placeholder", file.markedPlaceholder);
        entry->setProperty("listed_in_index", file.listedInIndex);
        entry->setProperty("verdict", juce::String(toString(file.verdict)));
        entry->setProperty("generator", juce::String(file.generator));
        entry->setProperty("license", juce::String(file.licence));
        entry->setProperty("source", juce::String(file.source));
        entry->setProperty("measurement", juce::String(file.measurement));
        entry->setProperty("contradiction", juce::String(file.contradiction));
        if (file.metrics.classified) {
            entry->setProperty("harmonic_prominence_db", file.metrics.harmonicProminenceDb);
            entry->setProperty("inharmonicity_cents", file.metrics.inharmonicityCents);
            entry->setProperty("spectral_flatness", file.metrics.spectralFlatness);
            entry->setProperty("attack_ms", file.metrics.attackMs);
            entry->setProperty("high_band_rolloff_db", file.metrics.highBandRolloffDb);
        }
        fileList.add(juce::var(entry.get()));
    }
    root->setProperty("files", fileList);
    return juce::var(root.get());
}

} // namespace MusiqueBox
