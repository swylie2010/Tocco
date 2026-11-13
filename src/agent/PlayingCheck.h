/**
 * PlayingCheck.h -- what Tocco can play by itself, part by part, so an AI writes only the skeleton.
 *
 * WHY (R38 N43, Claude2's 0.1.6 test): the connection instructions said "add_notes with every note
 * in one call", so an AI typed out whole songs. Claude2 nearly sent about 2,000 hand-made notes
 * before finding that Tocco plays drums, patterns and comping itself; with 300+ tools a client sees
 * only names, so none of it can be found by browsing. Sowily: "it should look like an instrument you
 * can play", and "there must be a way to tell an ai that connects to it what it can do."
 * `what_can_you_play` is that: the partner of what_can_you_hear, a fixed table (no AI call, about
 * 2 KB) of which tool plays each part, what the AI must write, and what Tocco cannot play yet,
 * with a line about this song (sections, drummer track) so the first step is clear.
 *
 * Every tool and operation it names is real; tests/unit/test_r38_playing.cpp checks each name
 * against tools/list and the musical-operation catalogue, so this can never point at nothing.
 */
#pragma once

#include <state/StateModels.h>

#include <array>
#include <sstream>
#include <string>
#include <string_view>

namespace MusiqueBox {
namespace playing {

/** Tool names promised below (checked against tools/list by the test). */
inline constexpr std::array<std::string_view, 17> kTools{
    "drummer_for_sections", "generate_drummer_pattern", "list_drummer_styles", "add_section", "set_drummer_character",
    "set_arpeggiator", "capture_arpeggio", "request_musical_options", "list_style_packs",
    "add_notes", "generate_variation", "list_instrument_presets", "set_track_instrument",
    "check_part_fit", "save_project", "read_song_feel", "set_song_feel"};
/** Musical operations promised below (checked against the operation catalogue). */
inline constexpr std::array<std::string_view, 4> kOperations{
    "apply_style_pack", "propose_voicings", "propose_rhythm_variants", "propose_melody_turns"};

/** One line about this song, so the AI knows the first step: sections, drummer, saved. */
inline std::string songLine(const ProjectState& song) {
    int drummers = 0, midi = 0;
    for (const auto& t : song.tracks) {
        if (t.type == TrackType::Drummer) ++drummers;
        if (t.type == TrackType::Midi) ++midi;
    }
    std::ostringstream out;
    out << "This song: " << song.sections.size() << " section(s), " << drummers << " drummer track(s), "
        << midi << " MIDI track(s), " << (song.projectFilePath.empty() ? "not saved yet" : "saved") << ".";
    if (song.sections.empty()) out << " Mark sections first (add_section): the drummer plays per section.";
    if (song.projectFilePath.empty()) out << " Style packs need a saved song (save_project).";
    return out.str();
}

} // namespace playing

/** Input: the song. Output: the table as plain text. Side effects: none. */
inline std::string playingCheck(const ProjectState& song) {
    std::ostringstream out;
    out << "What Tocco can play for you. Write the skeleton (sections, a chord chart, bass roots, a hook); let Tocco "
           "play the rest. Nothing here changes the song.\n"
        << playing::songLine(song) << "\n\n"
        << "- Drums: Tocco plays them. drummer_for_sections lays a drummer region on every section (louder chorus, "
           "fill at the end) and checks each join; generate_drummer_pattern makes one region; list_drummer_styles "
           "says what each style plays. A new drummer starts in the song's feel (read_song_feel; when it is not known, ask the "
           "person, then set_song_feel). You write: nothing, or the sections.\n"
        << "- Chords, keys, comping: you write the chord chart, one held chord per change, in a MIDI region. Tocco "
           "plays it: set_arpeggiator (held chords become a pattern on the grid; capture_arpeggio turns it into notes), "
           "or request_musical_options operation=apply_style_pack (stabs or comping; list_style_packs; the song must be "
           "saved first: save_project). "
           "operation=propose_voicings checks and re-voices chords.\n"
        << "- Bass: you write the roots, one note per chord. operation=propose_rhythm_variants repeats them on a "
           "pulse. A line that moves (fifths, walks, approach notes) you write yourself: Tocco cannot yet.\n"
        << "- Melody, hook, riff: you write every note (add_notes, all in one call). operation=propose_melody_turns "
           "offers turns on a line you wrote.\n"
        << "- Whole-song changes: generate_variation (feel, density, instruments) side by side, never in place.\n"
        << "- Sounds: list_instrument_presets (query or family), then set_track_instrument.\n"
        << "\nFor a slow soul, R&B or ballad feel, the half_time style puts the backbeat on beat 3 "
           "(set_drummer_character character_id=half_time).\n"
        << "Cannot play yet: a moving bass line, a chord chart typed as text.\n"
        << "After writing a part for a recorded vocal, check_part_fit measures it against the voice. A check that "
           "does not hold is a question for the person: fix the part or ask them; do not explain it away.\n";
    return out.str();
}

} // namespace MusiqueBox
