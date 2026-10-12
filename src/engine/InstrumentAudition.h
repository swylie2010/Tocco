/** F52: render an installed patch without putting it in the musician's song.
 * The worker uses the normal instrument command and offline renderer. The
 * measured sequence supplies preview-only level metadata and register/release
 * evidence; a number never grades timbre. All file work runs off the audio/UI
 * threads. Callers keep audition out of the song's Undo history.
 */
#pragma once
#include <state/Command.h>
#include <engine/JobQueue.h>
#include <engine/PreviewOwner.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <functional>
#include <memory>

namespace MusiqueBox {
struct InstrumentAuditionResult {
    bool ok{false};
    std::string error, name;
    juce::var metadata;
    std::shared_ptr<juce::AudioBuffer<float>> audio;
    int sampleRate{44100};
};
/** Worker only. Renders low/middle/high mapped notes at three velocities,
 * followed by release silence. Uses one constant gain for the whole phrase. */
InstrumentAuditionResult renderInstrumentAudition(const std::string& preset, int sampleRate,
    bool bypass, const std::function<bool()>& cancelled = {});

/** Small catalog query; stable preset IDs and availability, no song mutation. */
juce::var instrumentAuditionCatalog(int offset, int limit);

/** An explicit preview job. The delivery receives owned audio, never a Track*. */
class AuditionInstrumentCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&, std::shared_ptr<const InstrumentAuditionResult>)>;
    AuditionInstrumentCommand(std::string preset, int rate, bool bypass, Delivery delivery = {}, PreviewOwner* preview = nullptr)
        : mPreset(std::move(preset)), mRate(rate), mBypass(bypass), mDelivery(std::move(delivery)), mPreview(preview) {}
    bool execute(ProjectState&) override;
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Audition Instrument"; }
    std::string getCreatedId() const override { return mJob; }
    std::string getResultMessage() const override { return "Preparing instrument preview (" + mJob + ")."; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
private:
    std::string mPreset, mJob;
    int mRate;
    bool mBypass;
    Delivery mDelivery;
    PreviewOwner* mPreview; // used only during execute, never captured by a worker
};
}
