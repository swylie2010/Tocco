/** F66: export one selected region as an owned, annotated user-loop folder.
 * Snapshot rendering/file writes run on JobQueue. A completed folder is renamed
 * into place once; song state and Undo are untouched. No destination overwrite.
 */
#pragma once
#include <state/Command.h>
#include <engine/JobQueue.h>
#include <juce_core/juce_core.h>

namespace MusiqueBox {
juce::var createLoopFromRegion(const ProjectState&, const std::string& region,
    const juce::File& destination, const juce::String& author, bool midi,
    const std::function<bool()>& cancelled = {});

class CreateLoopCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&)>;
    CreateLoopCommand(std::string region, juce::File destination, juce::String author,
                      bool midi = false, Delivery delivery = {})
        : mRegion(std::move(region)), mDestination(destination), mAuthor(author),
          mMidi(midi), mDelivery(std::move(delivery)) {}
    bool execute(ProjectState&) override;
    bool undo(ProjectState&) override { return false; }
    std::string getName() const override { return "Create Loop from Selection"; }
    std::string getCreatedId() const override { return mJob; }
    std::string getResultMessage() const override { return "Creating owned loop (" + mJob + "). Song Undo is unchanged."; }
    bool affectsTracks() const override { return false; }
    bool affectsMidiNotes() const override { return false; }
private:
    std::string mRegion, mJob;
    juce::File mDestination;
    juce::String mAuthor;
    bool mMidi;
    Delivery mDelivery;
};
}
