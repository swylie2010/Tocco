/** F58: add an imported/recorded region as another take without copying a source
 * or deleting the donor region. File import remains the existing media-admission
 * workflow. GUI and agent share this adapter to AddTakeCommand.
 */
#pragma once
#include <state/CommandVocabulary.h>
namespace MusiqueBox {
class AddRegionAsTakeCommand : public DescriptiveCommand {
public:
    AddRegionAsTakeCommand(std::string target, std::string source)
        : mTarget(std::move(target)), mSource(std::move(source)) {}
    bool execute(ProjectState& song) override {
        auto [targetTrack, target] = findRegion(song, mTarget);
        if (!mAdd && !prepareImport(song, target)) return false;
        if (!target || target->type != mType) {
            mErrorMsg = "The target region no longer has the imported take's type."; return false;
        }
        mErrorMsg = takeSourceRefusal(song, *target, mSourceTake);
        if (!mErrorMsg.empty()) return false;
        if (!mAdd->execute(song)) { mErrorMsg = mAdd->getErrorMessage(); return false; }
        return true;
    }
    bool undo(ProjectState& song) override { return mAdd && mAdd->undo(song); }
    std::string getName() const override { return "Add Region as Take"; }
    std::string getCreatedId() const override { return mAdd ? mAdd->getCreatedTakeId() : ""; }
private:
    /** Capture the donor once; redo reuses the admitted payload and take identity. */
    bool prepareImport(ProjectState& song, const Region* target) {
        auto [sourceTrack, source] = findRegion(song, mSource);
        if (!target || !source || mTarget == mSource || target->type != source->type) {
            mErrorMsg = "Choose two distinct regions of the same audio/MIDI type."; return false;
        }
        mSourceTake = sourceTake(*source);
        mType = source->type;
        if (mType == RegionType::Midi)
            for (auto& note : mSourceTake.midiNotes)
                note.id = scopedTakeNoteId(mTarget, mSource, note.id);
        mErrorMsg = takeSourceRefusal(song, *source, mSourceTake);
        if (!mErrorMsg.empty()) return false;
        mAdd = std::make_unique<AddTakeCommand>(mTarget, mSourceTake);
        return true;
    }
    /** Copy the admitted donor window, retaining its own source clock and payload. */
    static Take sourceTake(const Region& source) {
        Take take;
        take.label = source.name.empty() ? source.id : source.name;
        take.source = source.isGenerated ? TakeSource::Generated : TakeSource::Recorded;
        take.fileReference = source.fileReference;
        take.sourceOffsetBeat = source.type == RegionType::Audio ? source.clipStartBeat : 0;
        take.capturedLengthBeats = source.lengthBeats;
        take.sourceBpm = source.loopOriginalBpm;
        take.midiNotes = source.midiNotes; take.controllerEvents = source.controllerEvents;
        return take;
    }
    std::string mTarget, mSource;
    Take mSourceTake;
    RegionType mType{RegionType::Midi};
    std::unique_ptr<AddTakeCommand> mAdd;
};
} // namespace MusiqueBox
