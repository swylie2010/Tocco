/**
 * UserPatches -- F64 stage 2: save a track's sound as your own patch.
 *
 * WHAT A PATCH IS HERE: the track's instrument (a sampled .sfz, the built-in
 * synth with its envelope, or a plugin instrument with its saved state), every
 * built-in effect on the track in order, and the level trim it carries. It is
 * written as the same "tocco.patch/1" document the shipped shelf uses, so the
 * one command that applies a shelf patch (SetTrackInstrumentCommand) applies a
 * saved one too: its effects arrive marked as the patch's own, one Undo.
 *
 * WHERE: <Tocco app data>/patches/<name>.json -- the musician's own folder, never
 * the installed assets (an update would overwrite them, and a program folder may
 * not be writable). Menus and the agent name them "user:<file stem>".
 *
 * DEPENDENCIES AND MISSING FILES: the document lists every file the sound needs
 * (the .sfz and each recording it names). A patch whose files are missing at SAVE
 * time is refused with the missing file named -- a saved patch that cannot play
 * would be a placeholder. A patch whose files go missing LATER shows as
 * unavailable in the catalogue, naming the file (the same dependency reader every
 * instrument uses); a song that already uses it lists the file in the song's own
 * missing-files report, where it can be relinked.
 *
 * NOT SAVED (refused, by name): external plugin EFFECTS -- a patch carries only
 * Tocco's built-in effects, because an absent plugin cannot be stood in for.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <string>

namespace MusiqueBox {

/** Preset keys that name a saved patch start with this ("user:my_bright_keys"). */
inline constexpr const char* kUserPatchPrefix = "user:";

/** <Tocco app data>/patches. Not created here. */
juce::File userPatchFolder();

/** "My Bright Keys!" -> "my_bright_keys"; "" when no letter or digit remains. */
std::string userPatchStem(const std::string& name);

/** The saved patch a "user:<stem>" key names, or {} when the key is not one or
 *  would leave the patch folder. */
juce::File userPatchFileForKey(const std::string& presetKey);

/** Every saved patch file, sorted by name. */
juce::Array<juce::File> userPatchFiles();

struct SavedPatch {
    bool ok{false};
    std::string error;       ///< why nothing was written, in a sentence that says what to do
    std::string message;     ///< what was saved, for the status line / the agent
    std::string presetKey;   ///< "user:<stem>", to put it on another track
    juce::File file;
};

/** Writes `track`'s sound as patch `name`. Refuses (writing nothing) an empty or
 *  over-long name, a name a shipped instrument already uses, an existing saved
 *  patch unless `overwrite`, an audio or bus track, an external plugin effect,
 *  or a sound whose files are missing. Side effect: one file in userPatchFolder(),
 *  written beside and swapped in. */
SavedPatch saveTrackAsPatch(const Track& track, const ProjectState& project, const std::string& name,
                            bool overwrite);

} // namespace MusiqueBox
