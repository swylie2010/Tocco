/**
 * HearingCheck.h -- the sound check: what an AI can hear in this song, right now.
 *
 * WHY (Hearing H1): on the first real song an AI scored a vocal it could not hear, and nobody
 * knew until Sowily listened: *"just matching up mathematically"*. Sowily decided Tocco is where
 * hearing lives (*"If you can't hear and another can't hear, you should be able to through
 * tocco"*) and compared it to checking the connection before a live meeting. This is that check.
 * Before writing a note, an AI asks `what_can_you_hear` and is told, for each recording, which
 * layers Tocco can give (notes, key, loudness, delivery, and words once a speech reader is
 * installed) and which it cannot, and that meaning is never measured. A missing layer is named
 * BEFORE work starts, so nobody scores a song half deaf without knowing it.
 *
 * How the parts fit: `hearingCheck` walks the song's audio regions (`recordingLine` for each),
 * counts any lyrics already typed in (`lyricsState`), says whether words can be read
 * (`wordsReaderState`), and writes plain text. It is read-only and reads only file headers and
 * model sizes. The layers it promises are real tools: analyze_pitch, hear_delivery, hear_words, listen.
 */
#pragma once

#include <common/ToccoAudioFormats.h>
#include <engine/PitchInputLimits.h>
#include <state/PathUtils.h>
#include <state/StateModels.h>
#include <state/WordsReading.h>

#include <memory>
#include <sstream>
#include <string>

namespace MusiqueBox {
namespace hearing {

/** "4:21" for seconds. */
inline std::string clock(double seconds) {
    const int s = static_cast<int>(seconds + 0.5);
    std::ostringstream out;
    out << s / 60 << ":" << (s % 60 < 10 ? "0" : "") << s % 60;
    return out.str();
}

/** One recording: where it is, how long, and whether its notes can be read. Side effects: reads a file header. */
inline std::string recordingLine(const ProjectState& song, const Track& track, const Region& region,
                                 juce::AudioFormatManager& formats) {
    std::string takeId = region.activeTakeId, ref = region.fileReference;
    for (const auto& take : region.takes) if (take.takeId == region.activeTakeId) ref = take.fileReference;
    std::ostringstream out;
    out << "- \"" << track.name << "\" (track " << track.id << "), region " << region.id;
    if (!takeId.empty()) out << ", take " << takeId;
    const auto file = resolveAssetPath(ref, song);
    std::unique_ptr<juce::AudioFormatReader> reader(file.existsAsFile() ? formats.createReaderFor(file) : nullptr);
    if (!reader) { out << ": its audio file is missing or unreadable, so Tocco cannot hear it.\n"; return out.str(); }
    out << ": " << clock(static_cast<double>(reader->lengthInSamples) / reader->sampleRate) << " long.\n";
    const auto refusal = pitchAnalysisRefusal(reader.get());
    if (refusal.empty())
        out << "  Song card: read_song_card region_id=" << region.id << " gives its tempo, key, range, rests and big "
            << "moments on one short card; start there.\n"
            << "  Notes and key: yes. analyze_pitch region_id=" << region.id << " reads every note to the end, with "
            << "confidence, and key_reading names the key and scale of these notes.\n"
            << "  Delivery: yes. hear_delivery region_id=" << region.id << " gives each phrase's level, breaks, long "
            << "notes and entries against the beat.\n"
            << "  Musical ideas: yes. spot_musical_ideas region_id=" << region.id << " names each sigh, leap, lament "
            << "line and repeated figure in these notes, at its time.\n";
    else
        out << "  Notes, key and delivery: no. " << refusal << "\n";
    return out.str();
}

/** One recording's words line: which region, how many words, and where they came from (H2 part 2). */
inline std::string recordingWordsLine(const Track& track, const Region& region) {
    std::istringstream words(region.lyrics);
    int count = 0;
    for (std::string w; words >> w;) ++count;
    std::ostringstream out;
    out << "\n  - \"" << track.name << "\", region " << region.id << ": " << count << " word(s). "
        << (region.lyricsSource.empty() ? std::string("Where they came from was not recorded (put in before Tocco kept that).")
                                        : "Source: " + region.lyricsSource);
    return out.str();
}

/** What lyrics the song already holds, and where each recording's words came from. */
inline std::string lyricsState(const ProjectState& song) {
    int syllables = 0;
    std::string recordings;
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions) {
            if (region.type == RegionType::Audio && !region.lyrics.empty()) recordings += recordingWordsLine(track, region);
            for (const auto& note : region.midiNotes) if (!note.lyric.empty()) ++syllables;
        }
    if (recordings.empty() && syllables == 0)
        return "no lyrics are in the song. Ask the person for the words, or for them to be typed in "
               "(Distribute Lyrics, or Words... on a recording). Do not guess them.";
    std::ostringstream out;
    out << "the song holds lyrics; treat them as the words the person agreed to.";
    if (!recordings.empty()) out << " On recordings:" << recordings;
    if (syllables > 0) out << (recordings.empty() ? " " : "\n  - ") << syllables << " sung syllable(s) on notes.";
    return out.str();
}

/** Hearing H2: whether Tocco can read a recording's words right now, and how to make it able to. */
inline std::string wordsReaderState() {
    if (const auto* model = installedSpeechModel())
        return "hear_words region_id=... reads a recording's words (speech reader " + model->name + " is installed). "
               "It is a machine reading: it can mishear, and over music it can invent words. Confirm the words marked "
               "(?) with the person, and never treat its words as the lyrics until they agree.";
    return "Tocco cannot read the words yet: no speech reader is installed. The person can install one from Help > "
           "Install Speech Reader (78 MB to 1.5 GB, their choice); ask_to_install_speech_reader asks them in Tocco's window.";
}

} // namespace hearing

/** Input: the song. Output: the sound check as plain text. Side effects: reads audio file headers only. */
inline std::string hearingCheck(const ProjectState& song) {
    juce::AudioFormatManager formats; registerToccoFormats(formats);
    std::ostringstream out;
    out << "What Tocco can hear in this song right now. Nothing here changes the song.\n\nRecordings:\n";
    int recordings = 0;
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions)
            if (region.type == RegionType::Audio) { ++recordings; out << hearing::recordingLine(song, track, region, formats); }
    if (recordings == 0) out << "- none. The song has no recorded audio, so there is no vocal to hear yet.\n";
    out << "\nLayers:\n"
        << "- Notes and key (one voice at a time): analyze_pitch, per recording above. A slide or a very fast run may "
           "not split exactly where a person hears the notes change; check it against their ear.\n"
        << "- Loudness and brightness of any range: listen.\n"
        << "- Words: " << hearing::lyricsState(song) << " " << hearing::wordsReaderState() << "\n"
        << "- Delivery (where the singer pushes, holds back, breaks, how long notes are held, where phrases come in): "
           "hear_delivery, per recording above. It measures level, pitch and timing; tone of voice (rasp, breath, "
           "warmth) is only partly seen, as breaks. Say what was measured, not more.\n"
        << "- Meaning (what the song is about, its mood, where it turns): Tocco never measures this. Reason from the "
           "layers above, write what you think you heard on the What I Heard sheet (add_heard_points, each point at a "
           "moment of a recording), and let the person correct it there; read_heard_sheet shows what they changed. "
           << (song.heardSheet.empty() ? std::string("The sheet is empty now.")
                                       : "The sheet holds " + std::to_string(song.heardSheet.size()) + " point(s).") << "\n"
        << "\nBefore writing a part for a recording: read its notes, and tie each choice to a moment in it. A part that "
           "would fit any other vocal just as well is not yet related to this one. find_musical_ideas looks up the "
           "ingredients music has used for a meaning (\"release after holding back\"), so you can look past your first idea; "
           "spot_musical_ideas finds where some of them are already sung in this vocal. After writing a part, "
           "check_part_fit measures it against the vocal and the sheet's turns; fix what does not hold, or say why.\n";
    return out.str();
}

} // namespace MusiqueBox
