#pragma once
/*
 * McpHandshake.h -- what Tocco says to an AI in the first message of a connection.
 *
 * R32 ("Install It Like Anything Else", 2026-11-04). On a real install (Sowily's second
 * computer, 2026-11-03) a fresh Claude session connected to Tocco could not even tell it
 * was connected, let alone find the cheap ways to read a song: the handshake said nothing.
 * MCP's `initialize` result has an `instructions` field that clients hand to the model the
 * moment it connects. This file holds that text and the protocol-version choice, and
 * nothing else, so a test can check both without starting a server.
 *
 * The text below was drafted and tested on that computer: two fresh sessions given it
 * answered four "how do I use Tocco" questions correctly; without it they could not.
 * Every tool name in it must exist in tools/list -- tests/unit/test_r32_mcp_conformance.cpp
 * fails if one is renamed or removed, so the introduction can never point at nothing.
 */

#include <array>
#include <string>
#include <string_view>

namespace mcp_handshake {

/** MCP protocol versions Tocco answers in, newest first. Tocco uses none of the optional
    features a newer version adds, so speaking any of these is honest over stdio. */
inline constexpr std::array<std::string_view, 4> kSupportedProtocolVersions{
    "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

/**
 * Pick the protocol version to answer with.
 * Input: the version the client asked for (may be empty or unknown).
 * Output: the same version when Tocco speaks it, else Tocco's newest -- the MCP rule, which
 * lets the client decide whether it can continue. No side effects.
 */
inline std::string negotiateProtocolVersion(const std::string& requested) {
    for (auto supported : kSupportedProtocolVersions)
        if (requested == supported) return std::string(supported);
    return std::string(kSupportedProtocolVersions.front());
}

/** Sent as `instructions` in every initialize result (about 450 tokens). Remove the
    "cannot yet" sentence when audio chord detection lands (R32 Stage 3 item 9). */
inline constexpr const char* kInstructions = R"TOCCO(Tocco is a DAW where you create music with a person, or alone when asked. Each change is one Undo step in their open window.

Read cheaply:
- Start with get_selected_musical_context (8 KB max: tempo, meter, tracks, recent edits, the person's past Keep/Reject choices). Select regions first with set_selection, or pass start_beat/end_beat.
- Then use get_state_delta(since_version) instead of re-reading. Use get_shadow_state only when it reports full_state_required (summary=true gives a compact view).
- search_help answers "how do I..." from the offline manual.

Let Tocco play:
- Call what_can_you_play first. Write the skeleton (sections, a chord chart, bass roots, a hook) and let Tocco play drums, patterns and comping. Write every note only for hooks and melodies.
- add_track (type "midi") -> create_midi_region -> add_notes with every note in one call. Beats are quarter notes; a note's start_beat is relative to its region.
- Find sounds with list_instrument_presets (query or family), then set_track_instrument. Style packs need a saved song (save_project).
- Long answers come short: get_job gives a pitch reading's key and counts first; it says how to page for more.

Music theory (built in, offline):
- Reference data: tocco://theory/scales, /chords, /rhythms, /tunings (exact ratios and cents).
- request_musical_options runs computed operations: propose_voicings, propose_rhythm_variants, propose_melody_turns, map_tuning_degrees, apply_style_pack. It never changes the song. Each option comes with measured checks: voice movement, parallel fifths/octaves, register, harmony kept. Use it to check your own parts, not only to generate them. list_musical_operations gives the constraints.
- To offer an option: submit_musical_option -> render_musical_proposal -> the person hears Original vs Option -> accept_musical_proposal, with approved_by_user only after their explicit Keep.

Listening:
- listen renders a range and measures loudness (LUFS), true peak, clipping and brightness. It cannot yet name chords or key in polyphonic audio; for harmony, read the notes.
- Before writing for a recorded vocal, call what_can_you_hear: it says what Tocco can and cannot hear in this song. Then read_song_card: one short card of its tempo, key, rests and big moments.
- check_part_fit measures a part against a vocal. A check that does not hold is a question for the person: fix the part or ask; never explain it away.

If calls wait or time out, a pop-up may be open in the window: list_dialogs shows it, answer_dialog presses one of its buttons.

With a person: say what you intend before large changes, treat their notes as source material, and offer 2-3 options rather than overwriting.)TOCCO";

/** Tool names the instructions promise, so the conformance test can check each one is
    really in tools/list. Operation names (propose_voicings, ...) are checked separately
    against the musical-operation catalogue. */
inline constexpr std::array<std::string_view, 24> kToolsNamedInInstructions{
    "get_selected_musical_context", "set_selection", "get_state_delta", "get_shadow_state",
    "search_help", "add_track", "create_midi_region", "add_notes",
    "list_instrument_presets", "set_track_instrument", "request_musical_options",
    "list_musical_operations", "submit_musical_option", "render_musical_proposal",
    "accept_musical_proposal", "listen", "list_dialogs", "answer_dialog", "what_can_you_hear",
    "what_can_you_play", "save_project", "get_job", "check_part_fit", "read_song_card"};

} // namespace mcp_handshake
