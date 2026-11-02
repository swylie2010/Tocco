#pragma once
/** Offline, read-only help shared by the visible Help window and agent queries.
 * No files, network, song mutations or audio-thread work. Search is bounded by
 * this small catalogue and matches all whitespace-separated words, ignoring case.
 */
#include <juce_core/juce_core.h>
#include <vector>

namespace MusiqueBox {
struct HelpTopic {
    const char* title;
    const char* text;
};

/** User routes, including a recovery step when a first action cannot succeed. */
inline const std::vector<HelpTopic>& helpTopics() {
    static const std::vector<HelpTopic> topics{
        {"Metronome and count-in", "Playback > Metronome or K toggles the click when Musical Typing is off. Shift+K toggles count-in. The Count-In toolbar button toggles it too; Shift-click chooses 1, 2 or 4 bars. Count-in precedes recording, not ordinary playback."},
        {"Plugins and effects", "Options > Plugin Manager & Scan finds installed VST3 and CLAP plugins. Use the track's instrument and insert controls to choose a sound or effect. Missing plugins are reported when opening a song; File > Open Without Plugins opens a recovery copy without loading them. Save a separate copy to preserve the original."},
        {"Movie and video soundtrack", "File > Import Movie adds a reference movie. File > Movie Window shows the video; use its offset to align picture and music. File > Finish Song: Soundtrack / Movie exports a soundtrack or movie copy. The original movie is not overwritten. If a movie cannot be decoded, keep the source and use a supported format."},
        {"Lessons and practice", "View > Learn / Practice opens the piano and guitar lessons. Choose a lesson to read its instructions and practice the demonstrated passage. Feedback reports note and timing matches; it does not judge musical taste. Guitar audio feedback needs isolated single notes rather than strummed chords."},
        {"Start a song", "File > New from Template (Ctrl+Shift+N): Acoustic Song for songwriting, Electronic Groove for beats, or Band Arrangement for a small ensemble. Play auditions a template; Open makes an unsaved copy. Space plays/stops. File > New Project (Ctrl+N) starts empty. Save your copy in Documents, not the installed folder."},
        {"No sound / audio device", "Open Options > Audio Settings and choose your output device. Check speakers, master and track levels, mute and solo. An empty project has no sound: open a playable template or import a part. If the device is unavailable, close another app using it and select an available device. The status bar reports the device error."},
        {"Record a vocal or instrument", "Save the project with Ctrl+S. Add an audio track, select its input, arm it, then open Playback > Recording Setup & Tuner (Ctrl+U). Check the input meter; enable monitoring only when needed (headphones prevent feedback). R starts/stops recording; Space stops and commits the take. If input is silent, check the chosen input and Windows microphone access yourself. Import a file instead if no microphone is available."},
        {"Import a part", "File > Import Audio/MIDI File (Ctrl+I), or drag a supported audio/MIDI file into the arrangement. Use a file you have permission to use. If import fails, read the error and try a local WAV or MIDI file. Keep your source recording; saving the project owns its media."},
        {"Find loops and instruments", "Open Loops, search, and press Enter to preview; drag a loop into your song. If it says Finding available loops, wait for the list or use Cancel and Rescan. Packs manages optional packs; bundled loops work offline. Click a track's sound name, preview a patch, then choose Use on track. Reset restores preview level; preview does not change your mix."},
        {"Edit a phrase", "Select a region; Ctrl+T or backslash splits it at the playhead. Left/Right nudges the selection. Delete removes the selection; Ctrl+Z undoes and Ctrl+Y redoes. Double-click a MIDI region or use Edit to open Piano Roll; Escape returns. Select a track with Up/Down. Typing inside a text field does not trigger transport shortcuts."},
        {"Mix and automation", "Open Mixer and adjust track volume/pan. M mutes and S solos the selected track when musical typing is off. If a part disappears, check mute and solo. Automation opens volume/pan curves; Sound Controls exposes supported instrument parameters. When regions cross an edge affected by a section edit, choose Split at section edges, Keep each with its start, or Cancel. Splitting cuts crossing regions at the affected boundaries; keeping them moves each whole region with the section containing its start."},
        {"Save and reopen", "Ctrl+S saves; Ctrl+Shift+S saves a new copy; Ctrl+O reopens it. Save into a writable personal folder. A template opens unsaved so Save cannot overwrite the installed original. If saving fails, keep the song open and use Save As in a writable folder; read the error before quitting. File > Versions opens named versions."},
        {"Export and finish a song", "Ctrl+E opens Export Audio. Choose the beat range, format and destination, then export. File > Finish Song creates a sharing folder in WAV, MP3 or AIFF; it does not offer AAC. Export Audio can write AAC when its Windows encoder is available. WAV works offline without optional encoders; if a compressed encoder is unavailable, select WAV. Wait for the job to finish and check the output file. Ctrl+Shift+M exports MIDI; Ctrl+Shift+X exports MusicXML."},
        {"Keyboard and focus", "Tab / Shift+Tab move focus; Space activates a focused button. Escape closes Help or an editor. F1 opens Help. In the arrangement: Space plays/stops, R records, C toggles cycle, Enter/Backspace returns to the start. Ctrl+K toggles musical typing; Z/X change its octave. Ctrl+plus/minus zooms. Text fields keep their normal editing keys."},
        {"Panels and a small window", "View opens panels; at narrow widths use Panels or the toolbar overflow menu. Close Piano Roll or Score View with Escape to return to the arrangement. View > Score View shows notation. If a control appears unavailable, close a modal dialog first. Options > Check My Controls runs checks in a separate test copy when installed."},
        {"Remote and companion handoff", "View > Remote & Companion opens paired phone or tablet control and portable handoff. Remote control starts disabled; enable it and create a single-use invitation, then accept the pending device on the desktop. Stop or Revoke All immediately releases held remote notes and incomplete gestures without stopping desktop playback. Scratch audio ideas and portable archives land in a quarantine inbox where you can preview the target track and bar/beat, audition without importing, import in one Undo step, or reconcile conflicting archives with Keep Both."},
        {"Your first short song", "Choose a bundled starting song. Add one imported or recorded part. Change one phrase and adjust the mix. Save, close and reopen your copy, then export a WAV. Use this Help search when stuck. You do not need an AI provider, plugin download or source code for this exercise."}
    };
    return topics;
}

/** Return matching topics without changing session state. An empty query lists all. */
inline std::vector<HelpTopic> searchHelpTopics(const juce::String& query) {
    auto words = juce::StringArray::fromTokens(query.substring(0, 256).toLowerCase(), false);
    words.removeEmptyStrings();
    std::vector<HelpTopic> matches;
    for (const auto& topic : helpTopics()) {
        const auto haystack = (juce::String(topic.title) + " " + topic.text).toLowerCase();
        bool match = true;
        for (const auto& word : words) if (!haystack.contains(word)) { match = false; break; }
        if (match) matches.push_back(topic);
    }
    return matches;
}

/** Accessible plain text, also used as the agent's exact help answer. */
inline juce::String helpText(const juce::String& query) {
    juce::String text;
    for (const auto& topic : searchHelpTopics(query))
        text += juce::String(topic.title) + "\n" + topic.text + "\n\n";
    return text.isEmpty() ? "No matching help. Try fewer words, such as sound, save, import or export." : text;
}
} // namespace MusiqueBox
