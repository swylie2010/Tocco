/**
 * FitChecks.h -- Hearing H5d: measured checks of a part against the vocal and the What I Heard sheet.
 *
 * WHY: the first real song's backing was "not at all related to the vocals". The plan's H5 step 4: "Tocco measures
 * the AI's part against the vocal (busier where she pushes, room where she is busy, a change at the turn the sheet
 * names), so the AI can fail a check, see why, and fix it." Coding got good from checks that can fail; these are
 * that, for fitting a vocal. Plan rule 1 still holds: Tocco never scores a song. Each check is one plain question,
 * what was measured, and whether that question holds -- never a total, never a grade of the music.
 *
 * How the parts fit: the job (PitchTakeJobs.cpp, "fit_check") reads the vocal's notes and phrases (H1, H4), places
 * them and the part's notes on the song's beats, and gathers the sheet's "turn" points on that recording. `fitChecks`
 * answers the four questions; `fitCheckText` writes them as plain lines with bars and beats. Pure: no files, no state.
 */
#pragma once

#include <string>
#include <vector>

namespace MusiqueBox {

/** A note on the song's beats: sung (from the vocal) or played (the part). */
struct FitNote { double start = 0, end = 0; int pitch = 60; float velocity = 0.8f; };
/** A sung phrase on the song's beats, with its level against the take's typical phrase (H4). */
struct FitPhrase { double start = 0, end = 0, againstTypicalDb = 0; };
/** A "turn" point from the What I Heard sheet, on the song's beats. */
struct FitTurn { std::string id, text; double beat = 0, seconds = 0; };

struct FitInput {
    std::vector<FitNote> sung, part;
    std::vector<FitPhrase> phrases;
    std::vector<FitTurn> turns;
    int beatsPerBar = 4;
    std::string partName, vocalName;   // e.g. "\"Keys\" (region m1)"
    // R39, the fifth check (Sowily's "after check, in case it gets it wrong"): filled by the caller from SongFeel.h.
    bool partIsDrums = false;
    std::string songFeel, songFeelFrom, songFeelWhy;   // the feel Tocco goes by, leaving this part out ("" = not known)
    std::string partFeel, partFeelWhy;                 // how this drum part itself walks ("" = not known)
};

enum class FitVerdict { Holds, DoesNotHold, NotMeasured };

/** One question, what was measured for it, and whether it holds. */
struct FitCheck { std::string question; FitVerdict verdict = FitVerdict::NotMeasured; std::string measured; };

/** The five checks, in order: room, pushes, turns, clashes, and (R39) whether a drum part walks the way the song does. */
std::vector<FitCheck> fitChecks(const FitInput& in);

/** The checks as plain text, with which notes the part leans on, for an AI or the person to read. */
std::string fitCheckText(const FitInput& in);

} // namespace MusiqueBox
