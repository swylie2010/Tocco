/**
 * StylePack — F55 "flava packs": an independently written musical style module
 * that Tocco reads as DATA and plays with its own native operations.
 *
 * WHAT A PACK IS: a folder holding `pack.json` (schema `tocco.style-pack.1`) and,
 * optionally, `.md`, `.txt` and `.json` files it lists by SHA-256. pack.json declares
 * who made it and under what licence, the Tocco operation API it was written for,
 * the meter and tuning it assumes, the track roles it reads and edits, up to six
 * named-choice parameters, 1-3 alternatives (each a small recipe of Tocco
 * operations), checks, limits, a seed, and a demonstration input with its
 * expected output.
 *
 * WHAT A PACK IS NOT: code. No script, plug-in, model or network address is
 * accepted. A recipe can only name operations from Tocco's closed vocabulary
 * (`tocco.pack-ops.1`); an unknown operation refuses the whole pack by name.
 *
 * This header holds the parsed model and the pure validator: bytes in, a pack and
 * a list of problems out. Installing (files, zips, folders) is StylePackStore.
 * Running a recipe is theory/PackRecipe.cpp.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace MusiqueBox {

inline constexpr const char* kStylePackSchema = "tocco.style-pack.1";
inline constexpr const char* kPackOperationVocabulary = "tocco.pack-ops.1";
inline constexpr int kPackOperationApi = 1;          // what this Tocco provides

namespace PackLimits {
inline constexpr int kMaxParameters = 6;
inline constexpr int kMaxChoices = 8;
inline constexpr int kMaxAlternatives = 3;
inline constexpr int kMaxSteps = 12;
inline constexpr int kMaxFanOut = 2;                  // a step may feed at most two others
inline constexpr int kMaxChecks = 8;
inline constexpr int kMaxNotes = 512;
inline constexpr int kMaxOnsetsPerBar = 32;
inline constexpr double kMaxRangeBeats = 128.0;
inline constexpr int kMaxFiles = 64;
inline constexpr juce::int64 kMaxFileBytes = 1024 * 1024;
inline constexpr juce::int64 kMaxTotalBytes = 4 * 1024 * 1024;
inline constexpr juce::int64 kMaxPackJsonBytes = 256 * 1024;
inline constexpr double kMaxCompressionRatio = 200.0;
inline constexpr int kMaxDependencies = 8;
} // namespace PackLimits

/** One named answer to a parameter question, and the value it stands for. */
struct PackChoice {
    std::string id, label;
    juce::var value;
};

/** A musician-facing question. `measures` is the property it promises to change. */
struct PackParameter {
    std::string id, question, help, measures, defaultChoice;
    std::vector<PackChoice> choices;
    const PackChoice* find(const std::string& choiceId) const;
};

/** One step of a recipe: a Tocco operation fed by the passage or by an earlier step. */
struct PackStep {
    std::string id, op, input;
    juce::var args;
};

/** A named option the pack offers, with its own recipe and stated differences. */
struct PackAlternative {
    std::string id, label;
    juce::var differences;            // role, density, register, rhythm, voicing: words
    std::vector<PackStep> steps;
    std::string output;               // the step whose notes are the result
    std::vector<juce::var> checks;
};

/** A part the pack reads or writes, mapped to the song's track roles. */
struct PackRole {
    std::string name;
    std::vector<std::string> songRoles;   // harmony | melody | bass | rhythm
    bool edits{false}, required{false};
};

struct PackDependency {
    std::string id, minVersion, belowVersion;
};

struct StylePack {
    std::string id, version, name, description, creator, license, source;
    int apiMin{1}, apiBelow{2};
    std::string tuningSystem{"12-tet"}, tuningPeriod{"2:1"};
    int meterNumerator{4}, meterDenominator{4};
    std::vector<std::string> soundsFor;   // Tocco sound ids (assets/sounds/<id>)
    std::vector<PackRole> roles;
    std::vector<PackParameter> parameters;
    std::vector<PackAlternative> alternatives;
    std::vector<PackDependency> dependsOn;
    uint32_t seed{0};
    int maxNotes{PackLimits::kMaxNotes}, maxOnsetsPerBar{16};
    double maxRangeBeats{64.0};
    std::string guidanceFile, guidance;   // optional words for a connected AI: data, never commands
    std::string demoInputFile, demoExpectedFile;
    juce::var demoInput, demoExpected;
    juce::var referenceCorpus;            // void, or a complete licensed-corpus record
    std::map<std::string, std::string> fileHashes;   // listed file -> SHA-256 (hex)
    std::string contentSha256;            // pack.json + every listed file, in name order
    juce::String folder;                  // where it lives once installed / shipped
    bool shipped{false};                  // true: ships with Tocco (read-only)

    const PackParameter* findParameter(const std::string& id) const;
    const PackAlternative* findAlternative(const std::string& id) const;
    const PackRole* findRole(const std::string& name) const;
    /** "1.2.0" -> {1,2,0}; empty on a malformed version (the validator refuses those). */
    static std::vector<int> versionParts(const std::string& version);
    static int compareVersions(const std::string& a, const std::string& b);
};

/** Everything the validator found. Problems are whole sentences naming the field. */
struct PackParse {
    StylePack pack;
    std::vector<std::string> problems;
    bool ok() const { return problems.empty(); }
};

/** Pack files already read into memory: name (no folders) -> bytes. */
using PackFiles = std::map<std::string, juce::MemoryBlock>;

/**
 * The validator, part 1 (pure): schema, fields, limits, recipe graph (known
 * operations, arguments, parameter references, cycles, fan-out), file list and
 * hashes, executable payloads. Every problem is reported, not just the first, so
 * an author can fix them in one pass.
 */
PackParse parseStylePack(const PackFiles& files);

/** Lower-case hex SHA-256 of some bytes. */
std::string sha256Hex(const void* data, size_t size);

/** True when these bytes start like a program (MZ, ELF, Mach-O, #!, a zip inside a pack). */
bool looksExecutable(const juce::MemoryBlock& bytes);

/** Plain names of the operations and checks a recipe may use. */
const std::vector<std::string>& packOperationNames();
const std::vector<std::string>& packCheckNames();
const std::vector<std::string>& packMeasureNames();

/** The published contract, compact JSON for MCP and the authoring guide. */
juce::var stylePackSchemaSummary();

} // namespace MusiqueBox
