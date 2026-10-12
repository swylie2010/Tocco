#pragma once
/*
==============================================================================
    SfzDocument -- reads the TEXT of an .sfz instrument file into a flat list
    of regions, each carrying every setting it inherits (F64 stage 1).

    HOW IT FITS
    -----------
    An .sfz file is a small outline. Settings written under <control>,
    <global>, <master> and <group> headers apply to every <region> beneath
    them, and a region's own settings win. Before F64 the reader only knew
    <group> and <region>, and only six settings, so e.g. the release time
    almost every FreePats instrument writes under <global> was thrown away.

    This file does no audio and touches no disk: it turns text into
    "region N has these settings". AudioEngine (validateAndParseSFZ) then
    loads each region's sample and converts the settings into numbers with
    SfzRegionSettings. Keeping the text step pure means a test can feed it a
    string and read the answer -- no engine, no files.

    WHAT IT DOES NOT DO
    -------------------
    It does not judge settings. Every setting it sees is passed on; the
    caller decides which ones the player honours and reports the rest, so a
    skipped setting is visible instead of silently ignored.
==============================================================================
*/
#include <map>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One <region> with every setting it inherits already merged in. */
struct SfzRegionSpec {
    std::map<std::string, std::string> opcodes;  ///< setting name -> value text
    int lineNumber{0};                           ///< 1-based line of its <region> header
};

/** The whole file, read. `warnings` are plain sentences a person can act on. */
struct SfzDocument {
    std::vector<SfzRegionSpec> regions;
    std::string defaultPath;                ///< from <control> default_path, '/' separated
    std::vector<std::string> warnings;
};

/** Read SFZ text into regions.
 *  Input: the file's full text. Output: the document. Side effects: none;
 *  allocates, so it must never run on the audio thread. */
SfzDocument parseSfzText(const std::string& text);

} // namespace MusiqueBox
