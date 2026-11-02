/*
 * SongCard.cpp
 * ==============================================================================
 * Purpose: Implementation of SongCard generation, JSON serialization, and Markdown output.
 * ==============================================================================
 */

#include "state/SongCard.h"
#include "state/PathUtils.h"
#include "state/ProjectArchive.h"

#include <iomanip>
#include <sstream>

namespace MusiqueBox {

namespace {

/// One decimal place, so a card reads "-14.3" rather than "-14.300000".
std::string formatDb(float value) {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(1) << value;
    return ss.str();
}

} // namespace

/**
 * F72: one sentence per kind of sound the song is made of, saying whose it is as far as Tocco
 * KNOWS: Tocco's bundled sounds point at their recorded licences, the person's own files are
 * theirs to describe, plugins are their makers'. Nothing is guessed beyond that.
 */
static std::vector<std::string> soundsAndRightsOf(const ProjectState& project) {
    std::vector<std::string> lines;
    int own = 0, bundled = 0;
    forEachAssetRef(project, [&](const std::string& ref, const AssetRefSite&) {
        if (ref.empty()) return;
        if (juce::String(ref).replaceCharacter('\\', '/').startsWithIgnoreCase("assets/")) ++bundled; else ++own;
    });
    if (own > 0) lines.push_back(std::to_string(own) + " sound file(s) are the musician's own (recordings, imports or Tocco renders); their rights are the musician's to state.");
    if (bundled > 0) lines.push_back(std::to_string(bundled) + " sound file(s) come from Tocco's bundled library; each one's source and licence is recorded in Tocco's assets/PROVENANCE.json and THIRD-PARTY-NOTICES.txt.");
    for (const auto& line : pluginDependencySentences(project))
        lines.push_back(line + " -- a third-party plugin's sound is covered by its maker's licence.");
    if (lines.empty()) lines.push_back("The song uses only Tocco's built-in synthesis; it names no outside sound files.");
    return lines;
}

SongCard SongCard::createFromProject(const ProjectState& project, const AudioMeasurements& measurements,
                                     const std::string& projectTitle, int renderedSampleRate) {
    SongCard card;
    card.soundsAndRights = soundsAndRightsOf(project);
    card.hasSongNotes = !project.songNotes.empty();
    card.title = projectTitle.empty() ? "Untitled Song" : projectTitle;
    card.bpm = project.bpm;
    card.timeSignature = std::to_string(project.timeSignatureNumerator) + "/" + std::to_string(project.timeSignatureDenominator);
    card.keyRoot = project.keyRoot;
    card.keyScale = project.keyScale;
    card.durationSeconds = measurements.durationSeconds;
    card.durationBeats = measurements.durationBeats;
    card.sampleRate = renderedSampleRate;
    card.tempoMinBpm = project.bpm;
    card.tempoMaxBpm = project.bpm;
    for (const auto& event : project.tempoMap.events) {
        card.tempoMinBpm = std::min(card.tempoMinBpm, event.bpm);
        card.tempoMaxBpm = std::max(card.tempoMaxBpm, event.bpm);
    }
    card.tempoChangeCount = std::max(0, static_cast<int>(project.tempoMap.events.size()) - 1);
    if (project.tempoMap.events.size() > 1) {
        card.tempoSummary = std::to_string(static_cast<int>(card.tempoMinBpm)) + "–"
                          + std::to_string(static_cast<int>(card.tempoMaxBpm)) + " BPM, "
                          + std::to_string(card.tempoChangeCount) + " change(s)";
    } else {
        card.tempoSummary = std::to_string(static_cast<int>(project.bpm)) + " BPM";
    }
    card.peakDbFS = measurements.peakDbFS;
    card.rmsDbFS = measurements.rmsDbFS;
    
    // R23 sitting 1: loudness advice comes from a real BS.1770-4 integrated
    // measurement or it is not given at all. Until this milestone the line
    // above computed `rmsDbFS + 0.5f` and called it LUFS, then recommended
    // specific dB attenuation from it. K-weighting is a filter, not an offset,
    // so that figure was never a measurement — and mastering advice derived
    // from a number nobody measured is the exact failure this milestone exists
    // to end. Sowily cannot tell a fabricated number from a real one by looking.
    card.loudnessMeasured = measurements.loudnessMeasured;
    if (card.loudnessMeasured) {
        card.integratedLufs = measurements.integratedLufs;
        card.loudnessAdvice = "Integrated " + formatDb(card.integratedLufs) + " LUFS ("
                            + std::string(LoudnessMeter::integratedMethodLabel()) + "); ";
        if (card.integratedLufs > -10.0f) {
            const float overBy = card.integratedLufs - (-14.0f);
            card.loudnessAdvice += "streaming standard target is -14.0 LUFS ("
                                 + formatDb(-overBy) + " dB attenuation recommended).";
        } else if (card.integratedLufs < -22.0f) {
            card.loudnessAdvice += "master is quiet relative to streaming targets (-14.0 LUFS).";
        } else {
            card.loudnessAdvice += "within standard streaming target range (-14.0 LUFS).";
        }
    } else {
        card.integratedLufs = 0.0f;
        card.loudnessAdvice = "Integrated loudness was not measured"
                            + (measurements.loudnessUnmeasuredReason.empty()
                                   ? std::string(".")
                                   : (" (" + measurements.loudnessUnmeasuredReason + ")."))
                            + " No loudness advice is given, because there is no measurement to base it on.";
    }

    card.truePeakMeasured = measurements.truePeakMeasured;
    card.truePeakDbTP = measurements.truePeakDbTP;

    card.trackCount = static_cast<int>(project.tracks.size());
    card.createdAtIso = juce::Time::getCurrentTime().toISO8601(true).toStdString();
    card.derivedFromSource = project.derivedFromSource;
    card.derivationType = project.derivationType;
    card.derivationTimestamp = project.derivationTimestamp;

    for (const auto& trk : project.tracks) {
        card.trackNames.push_back(trk.name);
        for (const auto& reg : trk.regions) {
            bool isSung = (!reg.voiceId.empty() || reg.serviceId == "singing_voice" || reg.capabilityName == "singing");
            bool isGen = reg.isGenerated || !reg.serviceId.empty() || isSung;
            if (isGen) {
                GeneratedPartInfo part;
                part.trackId = trk.id;
                part.trackName = trk.name;
                part.regionId = reg.id;
                part.regionName = reg.name;
                part.isSung = isSung;
                part.isGenerated = true;
                part.voiceId = reg.voiceId;
                part.serviceId = reg.serviceId;
                part.capabilityName = reg.capabilityName;
                part.separationMethod = reg.separationMethod;
                part.separationLabel = reg.separationLabel;
                part.separationModel = reg.separationModel;
                part.separationQualityBasis = reg.separationQualityBasis;
                part.separationQualityAvailable = reg.separationQualityAvailable;
                part.separationQuality = reg.separationQuality;
                card.generatedParts.push_back(part);
            }
        }
    }
    return card;
}

juce::var SongCard::toVar() const {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("title", juce::String(title));
    obj->setProperty("bpm", bpm);
    obj->setProperty("time_signature", juce::String(timeSignature));
    obj->setProperty("key_root", juce::String(keyRoot));
    obj->setProperty("key_scale", juce::String(keyScale));
    obj->setProperty("duration_seconds", durationSeconds);
    obj->setProperty("duration_beats", durationBeats);
    obj->setProperty("sample_rate", sampleRate);
    obj->setProperty("tempo_summary", juce::String(tempoSummary));
    obj->setProperty("tempo_min_bpm", tempoMinBpm);
    obj->setProperty("tempo_max_bpm", tempoMaxBpm);
    obj->setProperty("tempo_change_count", tempoChangeCount);

    obj->setProperty("peak_dbfs", peakDbFS);
    obj->setProperty("rms_dbfs", rmsDbFS);
    // Absent, not defaulted, when nothing was measured (R23 sitting 1 rule 7).
    obj->setProperty("loudness_measured", loudnessMeasured);
    if (loudnessMeasured) {
        obj->setProperty("integrated_lufs", integratedLufs);
        obj->setProperty("integrated_lufs_unit", "LUFS");
        obj->setProperty("integrated_lufs_method", LoudnessMeter::integratedMethodLabel());
    }
    obj->setProperty("true_peak_measured", truePeakMeasured);
    if (truePeakMeasured) {
        obj->setProperty("true_peak_dbtp", truePeakDbTP);
        obj->setProperty("true_peak_unit", "dBTP");
        obj->setProperty("true_peak_method", LoudnessMeter::truePeakMethodLabel());
    }
    obj->setProperty("loudness_advice", juce::String(loudnessAdvice));

    obj->setProperty("track_count", trackCount);
    obj->setProperty("created_at_iso", juce::String(createdAtIso));
    obj->setProperty("source_revision", juce::String(sourceRevision));
    obj->setProperty("source_version_id", juce::String(sourceVersionId));
    obj->setProperty("range_start_beat", rangeStartBeat);
    obj->setProperty("range_end_beat", rangeEndBeat);
    obj->setProperty("tail_mode", juce::String(tailMode));
    obj->setProperty("derived_from_source", juce::String(derivedFromSource));
    obj->setProperty("derivation_type", juce::String(derivationType));
    obj->setProperty("derivation_timestamp", juce::String(derivationTimestamp));

    juce::Array<juce::var> partsArray;
    for (const auto& part : generatedParts) {
        juce::DynamicObject::Ptr pObj = new juce::DynamicObject();
        pObj->setProperty("track_id", juce::String(part.trackId));
        pObj->setProperty("track_name", juce::String(part.trackName));
        pObj->setProperty("region_id", juce::String(part.regionId));
        pObj->setProperty("region_name", juce::String(part.regionName));
        pObj->setProperty("is_sung", part.isSung);
        pObj->setProperty("is_generated", part.isGenerated);
        pObj->setProperty("voice_id", juce::String(part.voiceId));
        pObj->setProperty("service_id", juce::String(part.serviceId));
        pObj->setProperty("capability_name", juce::String(part.capabilityName));
        pObj->setProperty("separation_method", juce::String(part.separationMethod));
        pObj->setProperty("separation_label", juce::String(part.separationLabel));
        pObj->setProperty("separation_model", juce::String(part.separationModel));
        pObj->setProperty("separation_quality_basis", juce::String(part.separationQualityBasis));
        pObj->setProperty("separation_quality_available", part.separationQualityAvailable);
        if (part.separationQualityAvailable)
            pObj->setProperty("separation_quality", part.separationQuality);
        partsArray.add(juce::var(pObj.get()));
    }
    obj->setProperty("generated_parts", partsArray);
    juce::Array<juce::var> files, rights;
    for (const auto& name : deliveredFiles) files.add(juce::String(name));
    for (const auto& line : soundsAndRights) rights.add(juce::String(line));
    obj->setProperty("delivered_files", files);
    obj->setProperty("sounds_and_rights", rights);
    obj->setProperty("song_notes_file", hasSongNotes ? juce::var("NOTES.txt") : juce::var());
    return juce::var(obj.get());
}

std::string SongCard::toJsonString() const {
    return juce::JSON::toString(toVar()).toStdString();
}

std::string SongCard::toMarkdownString() const {
    std::string md = "# Song Provenance Card: " + title + "\n\n";
    md += "**Created:** " + createdAtIso + "\n";
    if (!sourceRevision.empty()) md += "**Source revision:** " + sourceRevision + "\n";
    if (!sourceVersionId.empty()) md += "**Named version:** " + sourceVersionId + "\n";
    md += "**Range:** beat " + std::to_string(rangeStartBeat) + " to " + std::to_string(rangeEndBeat)
        + ", tail " + tailMode + "\n";
    if (!derivedFromSource.empty()) {
        md += "**Derived From:** " + derivedFromSource + " (" + derivationType + " @ " + derivationTimestamp + ")\n";
    }
    md += "**Tempo / Key:** " + tempoSummary + " (" + timeSignature + "), " + keyRoot + " " + keyScale + "\n";
    md += "**Duration:** " + std::to_string(durationSeconds) + " s (" + std::to_string(durationBeats) + " beats)\n";
    md += "**Loudness:** ";
    md += loudnessMeasured ? ("Integrated " + formatDb(integratedLufs) + " LUFS")
                           : std::string("Integrated loudness not measured");
    if (truePeakMeasured) {
        md += ", True Peak " + formatDb(truePeakDbTP) + " dBTP";
    }
    md += ", Sample Peak " + formatDb(peakDbFS) + " dBFS\n";
    md += "**Advice:** " + loudnessAdvice + "\n\n";

    md += "## Tracks (" + std::to_string(trackCount) + ")\n";
    for (const auto& name : trackNames) {
        md += "- " + name + "\n";
    }
    md += "\n## Provenance & Generated Parts (" + std::to_string(generatedParts.size()) + ")\n";
    if (generatedParts.empty()) {
        md += "_No AI-generated or sung voice regions detected._\n";
    } else {
        for (const auto& part : generatedParts) {
            md += "- **Track " + part.trackName + "** / Region `" + part.regionName + "`: ";
            if (part.isSung) md += "Sung Voice (`" + part.voiceId + "`)";
            else md += "Generated Part";
            if (!part.serviceId.empty()) md += " via service `" + part.serviceId + "`";
            if (!part.separationLabel.empty()) {
                md += " — " + part.separationLabel;
                if (!part.separationModel.empty()) md += " (`" + part.separationModel + "`)";
                md += part.separationQualityAvailable
                    ? " — fixture quality " + std::to_string(part.separationQuality)
                    : " — quality not claimed: " + part.separationQualityBasis;
            }
            md += "\n";
        }
    }
    md += "\n## Files delivered\n";
    for (const auto& name : deliveredFiles) md += "- " + name + "\n";
    if (hasSongNotes) md += "\nThe musician's song notes are in NOTES.txt: their words, nothing added (plain UTF-8 text).\n";
    md += "\n## Sounds, plugins and rights\n";
    for (const auto& line : soundsAndRights) md += "- " + line + "\n";
    md += "\nNothing was uploaded, emailed or published. These files are only in this folder.\n";
    return md;
}

bool SongCard::writeFiles(const std::string& destDirectory, const std::string& baseName) const {
    juce::File destDir(destDirectory);
    if (!destDir.exists()) destDir.createDirectory();

    juce::File jsonFile = destDir.getChildFile(baseName + ".json");
    juce::File mdFile = destDir.getChildFile(baseName == "song_card" ? "SONG_CARD.md" : baseName + ".md");

    const auto json = toJsonString();
    const auto markdown = toMarkdownString();
    bool jsonOk = writeJobFileAtomically(jsonFile.getFullPathName().toStdString(), [&json](const std::string& temp) {
        return juce::File(temp).replaceWithText(json);
    });
    bool mdOk = writeJobFileAtomically(mdFile.getFullPathName().toStdString(), [&markdown](const std::string& temp) {
        return juce::File(temp).replaceWithText(markdown);
    });
    return jsonOk && mdOk;
}

} // namespace MusiqueBox
