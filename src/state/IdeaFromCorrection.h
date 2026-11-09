/**
 * IdeaFromCorrection.h -- Hearing H5c: the person's corrections become musical ideas, on their word.
 *
 * WHY: Sowily, 2026-11-08: the catalogue is "an artificial set of weights ... you can use the same probability
 * capability against it". Corrections are where it learns: when the person changes what an AI heard on the What
 * I Heard sheet ("not sad -- defiant; the line climbs on 'stay'"), that correction is the one piece of knowledge
 * no AI had. An AI may turn it into a catalogue entry; the person accepts it (Checked: I agree) or rejects it
 * (Wrong: leave it out) in File > Musical Ideas. Nothing becomes checked without them.
 *
 * How the parts fit: `proposeIdeaFromCorrection` finds the sheet point in the open song, refuses unless it is the
 * person's (they wrote it, or changed what an AI wrote), writes the line saying where the idea came from itself
 * (an AI only names the point), refuses a second proposal from the same correction, and saves the entry through
 * MusicalIdeas.h as "added by an AI", unchecked. The catalogue then shows it as waiting for the person's word.
 */
#pragma once

#include <state/MusicalIdeas.h>

#include <string>

namespace MusiqueBox {

struct ProjectState;

/** The line Tocco records for an idea proposed from point `pointId`, or "" with `error` set when that point is not
 *  the person's correction in `song`. Dated today. */
std::string correctionLine(const ProjectState& song, const std::string& pointId, std::string& error);

/** Saves `idea` as an AI's proposal from the person's correction at `pointId`. Output: "" when saved (its new id is
 *  written into `idea`), or why not; on a refusal nothing is written. */
std::string proposeIdeaFromCorrection(const ProjectState& song, const std::string& pointId, MusicalIdea& idea);

} // namespace MusiqueBox
