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

/** The menu's tick, effects half: true when the track's patch-owned effects came with
 *  `presetName`, or when the track has none and the preset brings none. The menu also
 *  compares the sound itself; this only stops variants that share one recording
 *  (Grand Piano / Bright Grand / Felt Piano) from all claiming to be current. */
bool patchEffectsMatch(const std::string& presetName, bool presetBringsEffects, const Track& track);

/** Why a preview cannot play this track's instrument, or "" when it can. */
std::string auditionRefusal(const Track& track);

/** Every row of a paged catalogue, asking page after page until "total" is reached.
 *  `pager(offset, limit)` returns {total, items}; instrumentAuditionCatalog is one. */
juce::Array<juce::var> collectAllCatalogRows(const std::function<juce::var(int, int)>& pager);

/** Small catalog query; stable preset IDs and availability, no song mutation.
 *  F64: query/family narrow it first (searchInstrumentRows), then it is paged. */
juce::var instrumentAuditionCatalog(int offset, int limit, const juce::String& query = {},
                                    const juce::String& family = {});

/** F64 stage 2: the rows a person or agent asked for, in their original order.
 *  query: any words; EVERY word must appear (any case) in the row's name, menu group,
 *  family (in plain words) or one of its tags. family: a family id ("piano",
 *  "bowed_strings"...), "other" for rows with no family, or "" for all. One function
 *  for the Find Instrument window and the agent, so the two always agree. */
juce::Array<juce::var> searchInstrumentRows(const juce::Array<juce::var>& rows, const juce::String& query,
                                            const juce::String& family);

/** The twelve shelf families, in the order the Find window lists them. */
const juce::StringArray& shelfFamilies();

/** Plain words for a family id: "bowed_strings" -> "Bowed strings"; "" -> "Other sounds". */
juce::String familyLabel(const juce::String& family);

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
