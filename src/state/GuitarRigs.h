/**
 * GuitarRigs -- F70: plug in a guitar or bass, choose a rig, change it, save your own.
 * ===================================================================================
 * WHAT A RIG IS HERE. An ordinary chain of Tocco's built-in effects -- noise gate, drive or
 * fuzz pedal, compressor, amp (with its cabinet), modulation, delay, reverb -- in an order,
 * each stage on or off. Every stage is a normal insert marked with the rig's name
 * (InsertEffect::ownerRig) and a stable stage name (InsertEffect::rigStage), so the F69
 * commands that move, switch and edit any effect are the ones that edit a rig. There is no
 * second effects engine to drift from the first.
 *
 * WHERE RIGS LIVE. The ten that ship are in assets/rigs/ (six guitar, four bass); a musician's
 * own are in <Tocco app data>/rigs/ and are named "user:<file stem>" -- never in the installed
 * assets, which an update would overwrite. Both are "tocco.rig/1" documents and are read by the
 * ONE catalogue below, for the rig window and the agent alike.
 *
 * WHAT CHOOSING ONE DOES. ApplyRigCommand removes the stages the old rig brought (only those --
 * an EQ the musician added by hand stays) and puts the new rig's stages first on the track,
 * in one Undo. "No rig" leaves the clean direct (DI) sound. The track's rig on/off switch
 * (SetRigBypassCommand) is the compare button.
 *
 * SAVING writes a file, which Undo cannot take back -- the same as saving a patch. It is
 * refused, writing nothing, for an empty or over-long name, a shipped rig's name, an existing
 * rig of yours unless Replace was chosen, or a track with no rig on it.
 *
 * Thread use: message thread only (files, project state).
 */
#pragma once
#include <state/CommandVocabulary.h>
#include <state/Command.h>
#include <state/StateModels.h>

#include <juce_core/juce_core.h>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class AudioEngine;

/** Rig keys that name a rig of your own start with this ("user:my_lead"). */
inline constexpr const char* kUserRigPrefix = "user:";
/** The key (and the words) for "no rig: the clean direct sound". */
inline constexpr const char* kNoRigKey = "none";

/** One stage of a rig as the file says it: which stage, which effect, on or off, its settings. */
struct RigStageDoc {
    std::string stage;          ///< gate, drive, comp, amp, mod, delay or reverb
    InsertEffect effect;        ///< type + parameters (stable parameter ids from EffectMetadata.h)
    bool enabled{true};
};

/** One rig the catalogue can offer. */
struct RigDoc {
    std::string key;            ///< file stem for a shipped rig, "user:<stem>" for yours
    std::string name;           ///< what a person sees: "Clean Sparkle"
    std::string family;         ///< "guitar" or "bass"
    std::string pathFamily;     ///< guitar_clean, guitar_edge, guitar_high_gain, bass_clean, bass_warm, bass_driven
    std::string description;    ///< one sentence: what it is for
    bool isUser{false};
    juce::File file;
    std::vector<RigStageDoc> stages;
};

/** The stage names a rig may use, in the order a rig normally runs them. */
const std::vector<std::string>& rigStageNames();

/** assets/rigs beside the song or the program. */
juce::File shippedRigFolder(const ProjectState& project);
/** <Tocco app data>/rigs. Not created here. */
juce::File userRigFolder();
/** "My Lead Rig!" -> "my_lead_rig"; "" when no letter or digit remains. */
std::string userRigStem(const std::string& name);

/** Reads and checks one rig file. On false, `error` says what is wrong with which file. */
bool readRigFile(const juce::File& file, RigDoc& out, std::string& error);

/** Every readable rig: shipped first (guitar, then bass), then yours. Unreadable files are
 *  left out and named in `problems` (when given), never silently. */
std::vector<RigDoc> rigCatalogue(const ProjectState& project, std::vector<std::string>* problems = nullptr);

/** The rig `nameOrKey` names (key, or display name ignoring case), or nullptr. */
const RigDoc* findRig(const std::vector<RigDoc>& catalogue, const std::string& nameOrKey);

/** The track's rig stages in chain order (pointers into track.inserts). */
std::vector<const InsertEffect*> rigStagesOf(const Track& track);

/** True when the track's rig no longer matches the file it was chosen from (a stage moved,
 *  switched or turned); false when it matches or the rig's file cannot be found. */
bool rigIsEdited(const Track& track, const std::vector<RigDoc>& catalogue);

/** How long a note takes from the guitar to the speakers while monitoring this track. */
struct RigMonitoringDelay {
    bool deviceKnown{false};     ///< false: no audio device has reported its delay
    int deviceSamples{0};        ///< sound card input + output
    int rigSamples{0};           ///< added by the track's effects (built-in rig stages add none)
    double sampleRate{0.0};
    double totalMs{0.0};
    std::string sentence;        ///< the one wording the window and the agent both show
};
RigMonitoringDelay rigMonitoringDelay(const AudioEngine& engine, const std::string& trackId);

/** The track's rig for the agent: name, edited?, on/off, stages in order, delay. */
std::string rigToJson(const Track& track, const std::vector<RigDoc>& catalogue, const AudioEngine& engine);
/** The catalogue for the agent. */
std::string rigCatalogueToJson(const std::vector<RigDoc>& catalogue);

struct SavedRig {
    bool ok{false};
    std::string error;
    std::string message;
    std::string key;
    juce::File file;
};
/** Writes the track's rig stages as rig `name` in userRigFolder(). See the file header for
 *  the refusals. Not Undo-able: a file was written. */
SavedRig saveTrackRig(const Track& track, const ProjectState& project, const std::string& name, bool overwrite);

/**
 * Puts rig `rigKey` on an audio track (or "none" for the clean DI sound): removes the old rig's
 * stages, adds the new ones first, names the rig, turns the rig switch on. One Undo. Refuses a
 * missing or non-audio or frozen track, an unknown rig, and a chain that would pass 8 effects.
 */
class ApplyRigCommand : public DescriptiveCommand {
public:
    ApplyRigCommand(AudioEngine& engine, std::string trackId, std::string rigKey)
        : mEngine(engine), mTrackId(std::move(trackId)), mRigKey(std::move(rigKey)) {}
    bool execute(ProjectState& project) override;
    bool undo(ProjectState& project) override;
    std::string getName() const override { return "Choose Rig"; }
    bool affectsMidiNotes() const override { return false; }
    /** What happened, for the status line and the agent. */
    std::string summary() const { return mSummary; }
    std::string getResultMessage() const override { return mSummary; }

private:
    bool buildStages(ProjectState& project, const RigDoc& rig, std::vector<InsertEffect>& out);
    AudioEngine& mEngine;
    std::string mTrackId, mRigKey, mSummary;
    std::vector<InsertEffect> mOldInserts;
    std::string mOldRigName;
    bool mOldBypassed{false};
};

/** The rig's on/off switch (compare with the clean DI). One Undo. */
class SetRigBypassCommand : public DescriptiveCommand {
public:
    SetRigBypassCommand(AudioEngine& engine, std::string trackId, bool bypassed)
        : mEngine(engine), mTrackId(std::move(trackId)), mBypassed(bypassed) {}
    bool execute(ProjectState& project) override;
    bool undo(ProjectState& project) override;
    std::string getName() const override { return mBypassed ? "Rig Off" : "Rig On"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    bool mBypassed;
    bool mOld{false};
};

/** After saving, the track's rig is called by its new name (so the window says what it is).
 *  Renames the label and every stage's owner. One Undo; the saved file stays. */
class RenameRigCommand : public DescriptiveCommand {
public:
    RenameRigCommand(AudioEngine& engine, std::string trackId, std::string newName)
        : mEngine(engine), mTrackId(std::move(trackId)), mNewName(std::move(newName)) {}
    bool execute(ProjectState& project) override;
    bool undo(ProjectState& project) override;
    std::string getName() const override { return "Name Rig"; }
    bool affectsMidiNotes() const override { return false; }

private:
    bool relabel(ProjectState& project, const std::string& from, const std::string& to);
    AudioEngine& mEngine;
    std::string mTrackId, mNewName, mOldName;
};

/**
 * Track > Add Guitar or Bass Track: a new audio track, heard while armed (input monitoring on),
 * already wearing `rigKey`, as ONE Undo -- plugging in and hearing an amp is one step, not three.
 * The new track's id is in createdTrackId() afterwards.
 */
class AddGuitarBassTrackCommand : public DescriptiveCommand {
public:
    AddGuitarBassTrackCommand(AudioEngine& engine, std::string name, std::string rigKey)
        : mEngine(engine), mName(std::move(name)), mRigKey(std::move(rigKey)) {}
    bool execute(ProjectState& project) override;
    bool undo(ProjectState& project) override;
    std::string getName() const override { return "Add Guitar or Bass Track"; }
    std::string createdTrackId() const { return mTrackId; }
    std::string getCreatedId() const override { return mTrackId; }
    std::string getResultMessage() const override { return mSummary; }
    std::string summary() const { return mSummary; }

private:
    AudioEngine& mEngine;
    std::string mName, mRigKey, mTrackId, mSummary;
    std::unique_ptr<Command> mAdd;
    std::unique_ptr<ApplyRigCommand> mRig;
};

/** The id of the track's rig stage `stage`, or "" -- for "turn the delay off" by stage name. */
std::string rigStageEffectId(const Track& track, const std::string& stage);

} // namespace MusiqueBox
