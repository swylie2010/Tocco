/**
 * IdeaSpotting.h -- Hearing H5b: Tocco names the musical ideas it can see in a vocal's notes, by moment.
 *
 * WHY: Sowily, 2026-11-08: the first real song showed an AI "can't understand the context of an existing
 * idea". The catalogue (H5a, MusicalIdeas.h) gives an AI the ideas; this gives it the place in THIS vocal
 * where one of them is sung: "a sigh, F4 to E4, ending the phrase at 0:05.2". It is a measured note shape,
 * never a meaning: whether the sigh at 0:05.2 is grief depends on the word sung there and the song, and
 * that stays with the AI and the person.
 *
 * How the parts fit: the pitch job (PitchTakeJobs.cpp, "ideas_spot") reads a take's notes. `spotIdeas`
 * tidies them (drops blips, joins a held note split in two), cuts them into phrases at quiet gaps, and
 * matches four shapes, each tied to one catalogue entry by id (`spottingRules`). `spottedIdeasText` writes
 * them as plain lines, naming each idea as the catalogue now has it, and leaves out any idea the person
 * marked wrong (saying so). The catalogue's own entry text says what Tocco listens for (`spottingRuleFor`).
 */
#pragma once

#include <engine/DeliveryReading.h>
#include <engine/PitchAnalyzer.h>

#include <string>
#include <vector>

namespace MusiqueBox {

struct MusicalIdea;

/** One shape Tocco listens for, tied to the catalogue entry it is an instance of. */
struct SpottingRule {
    std::string ideaId;   // the catalogue entry, e.g. "sigh"
    std::string shape;    // what Tocco listens for, in plain words
};

/** One place in the take where a shape was found. */
struct SpottedIdea {
    std::string ideaId;
    double sec = 0;       // seconds into the take, where the shape starts
    std::string what;     // what was measured, in words, e.g. "falls a half step, F4 to E4, to end the phrase"
};

/** The four shapes Tocco listens for, in the order a reading names them. */
const std::vector<SpottingRule>& spottingRules();

/** What Tocco listens for in a vocal for this idea, or "" when it does not listen for it. */
std::string spottingRuleFor(const std::string& ideaId);

/** The notes loud enough to be singing. A note whose level (the average of `levelsDb`, one per frame, over the
 *  note) is far below the take's typical note is breath or sound bleeding into the recording, not singing; the
 *  first real run (2026-11-08) found shapes in the quiet end of an intro. `setAside` counts the ones left out.
 *  With no levels (or levels that do not match the frames) every note is kept. */
std::vector<PitchNoteEvent> audibleNotes(const std::vector<PitchNoteEvent>& notes, const std::vector<PitchFrame>& frames,
                                         const std::vector<float>& levelsDb, size_t& setAside);

/** Every listened-for shape in `notes`, in time order. Pure: no files, no state. */
std::vector<SpottedIdea> spotIdeas(const std::vector<PitchNoteEvent>& notes);

/** The reading as plain text: each spotted idea at its time (and bar and beat when `clock` knows them), named as
 *  in `catalogue`. An idea the person marked wrong is left out and named as left out. `noteCount` is how many
 *  notes were read; `setAside` how many of them were too quiet to be singing. */
std::string spottedIdeasText(const std::vector<SpottedIdea>& spotted, const std::vector<MusicalIdea>& catalogue,
                             const DeliveryClock& clock, size_t noteCount, size_t setAside = 0);

} // namespace MusiqueBox
