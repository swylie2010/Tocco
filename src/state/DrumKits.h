/**
 * DrumKits.h
 * F65: the drum kits a Drummer track can play, and which key on each kit answers
 * for which drum.
 *
 * A drummer's grooves are written in PIECES ("kick", "closed hat", "low conga"),
 * never in MIDI note numbers, because the same note number means different drums
 * on different kits: on the recorded acoustic kit key 39 is a dry snare, on the
 * Circuit Kit it is a hand clap. Until F65 the drummer wrote raw numbers and then
 * shifted them per "kit" -- which turned the jazz drummer's hi-hat into toms.
 *
 * Each kit is an ordinary SFZ instrument played by the normal sampler. A piece a
 * kit does not have maps to -1: the generator leaves it out and names it, rather
 * than playing some other drum in its place.
 *
 * Thread use: message thread only. Pure data + lookups; no allocation on the
 * audio thread because the audio thread never sees this file.
 */
#pragma once
#include <array>
#include <initializer_list>
#include <utility>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One drum (or one way of playing a drum) that a groove can ask for. */
enum class DrumPiece {
    Kick, Snare, Ghost, Rim, Clap,
    ClosedHat, OpenHat, Ride, RideBell, Crash,
    TomHigh, TomMid, TomLow,
    Shaker, Tambourine, Cowbell, Clave,
    CongaHigh, CongaMute, CongaLow, BongoHigh, BongoLow,
    Count
};

/** The switches a person sees: whole families of the kit, on or off. */
enum class DrumGroup { Kick, Snare, HiHat, Cymbals, Toms, Percussion, Count };

inline constexpr int kDrumPieceCount = static_cast<int>(DrumPiece::Count);
inline constexpr int kDrumGroupCount = static_cast<int>(DrumGroup::Count);
/** Every family switched on -- the default for a new drummer. */
inline constexpr unsigned kAllDrumGroups = (1u << kDrumGroupCount) - 1u;

struct DrumPieceInfo {
    DrumPiece piece;
    const char* id;        ///< the word a groove file uses, e.g. "closed_hat"
    const char* label;     ///< what a person reads, e.g. "Closed hi-hat"
    DrumGroup group;
};

/** The one table of piece names. Grooves, the UI and the agent all read this. */
inline const std::array<DrumPieceInfo, kDrumPieceCount>& drumPieceTable() {
    static const std::array<DrumPieceInfo, kDrumPieceCount> table{{
        {DrumPiece::Kick, "kick", "Kick", DrumGroup::Kick},
        {DrumPiece::Snare, "snare", "Snare", DrumGroup::Snare},
        {DrumPiece::Ghost, "ghost", "Ghost snare", DrumGroup::Snare},
        {DrumPiece::Rim, "rim", "Rim click", DrumGroup::Snare},
        {DrumPiece::Clap, "clap", "Clap", DrumGroup::Snare},
        {DrumPiece::ClosedHat, "closed_hat", "Closed hi-hat", DrumGroup::HiHat},
        {DrumPiece::OpenHat, "open_hat", "Open hi-hat", DrumGroup::HiHat},
        {DrumPiece::Ride, "ride", "Ride", DrumGroup::Cymbals},
        {DrumPiece::RideBell, "ride_bell", "Ride bell", DrumGroup::Cymbals},
        {DrumPiece::Crash, "crash", "Crash", DrumGroup::Cymbals},
        {DrumPiece::TomHigh, "tom_high", "High tom", DrumGroup::Toms},
        {DrumPiece::TomMid, "tom_mid", "Mid tom", DrumGroup::Toms},
        {DrumPiece::TomLow, "tom_low", "Low tom", DrumGroup::Toms},
        {DrumPiece::Shaker, "shaker", "Shaker", DrumGroup::Percussion},
        {DrumPiece::Tambourine, "tambourine", "Tambourine", DrumGroup::Percussion},
        {DrumPiece::Cowbell, "cowbell", "Cowbell", DrumGroup::Percussion},
        {DrumPiece::Clave, "clave", "Clave", DrumGroup::Percussion},
        {DrumPiece::CongaHigh, "conga_high", "High conga", DrumGroup::Percussion},
        {DrumPiece::CongaMute, "conga_mute", "Muted conga", DrumGroup::Percussion},
        {DrumPiece::CongaLow, "conga_low", "Low conga", DrumGroup::Percussion},
        {DrumPiece::BongoHigh, "bongo_high", "High bongo", DrumGroup::Percussion},
        {DrumPiece::BongoLow, "bongo_low", "Low bongo", DrumGroup::Percussion},
    }};
    return table;
}

inline const DrumPieceInfo& drumPieceInfo(DrumPiece piece) {
    return drumPieceTable()[static_cast<size_t>(piece)];
}

/** The piece a groove word names, or Count when the word is not a piece. */
inline DrumPiece drumPieceFromId(const std::string& id) {
    for (const auto& info : drumPieceTable())
        if (id == info.id) return info.piece;
    return DrumPiece::Count;
}

/** The family switches' labels and ids, in the order the UI shows them. */
inline const char* drumGroupLabel(DrumGroup group) {
    static const char* labels[kDrumGroupCount] = {"Kick", "Snare", "Hi-hat", "Cymbals", "Toms", "Percussion"};
    return labels[static_cast<int>(group)];
}
inline const char* drumGroupId(DrumGroup group) {
    static const char* ids[kDrumGroupCount] = {"kick", "snare", "hihat", "cymbals", "toms", "percussion"};
    return ids[static_cast<int>(group)];
}
inline bool drumGroupEnabled(unsigned groups, DrumGroup group) {
    return (groups >> static_cast<int>(group)) & 1u;
}

/** A playable kit: an SFZ instrument plus the key each piece lives on (-1 = not on this kit). */
struct DrumKit {
    std::string id;
    std::string displayName;
    std::string sfzPath;        ///< relative to the app, like every shipped instrument
    bool synthesized{false};    ///< computed by tools/make_drum_kits.py, not recorded
    float trimDb{0.0f};         ///< F64-style level trim so kits arrive at the same loudness
    std::array<int, kDrumPieceCount> keys{};
    int keyFor(DrumPiece piece) const { return keys[static_cast<size_t>(piece)]; }
};

namespace drumkit_detail {
/** Start from "this kit has nothing", then name the keys it does have. */
inline DrumKit makeKit(std::string id, std::string name, std::string sfz, bool synthesized, float trimDb,
                       std::initializer_list<std::pair<DrumPiece, int>> keys) {
    DrumKit kit{std::move(id), std::move(name), std::move(sfz), synthesized, trimDb, {}};
    kit.keys.fill(-1);
    for (const auto& [piece, key] : keys) kit.keys[static_cast<size_t>(piece)] = key;
    return kit;
}
} // namespace drumkit_detail

/** The three shipped kits. Keys were read from each SFZ's own region list (2026-10-14):
    the acoustic kit has no clap and no pedal hat (its 39 is a dry snare, 44 a side stick). */
inline const std::vector<DrumKit>& shippedDrumKits() {
    using P = DrumPiece;
    using drumkit_detail::makeKit;
    static const std::vector<DrumKit> kits{
        makeKit("acoustic", "Acoustic kit (recorded)", "assets/sounds/drum_kit/ColomboADK FreePats 20200530.sfz", false, 4.5f,
                {{P::Kick, 36}, {P::Snare, 38}, {P::Ghost, 38}, {P::Rim, 37}, {P::ClosedHat, 42}, {P::OpenHat, 46},
                 {P::Ride, 51}, {P::RideBell, 53}, {P::Crash, 49}, {P::TomHigh, 48}, {P::TomMid, 45}, {P::TomLow, 41}}),
        makeKit("circuit", "Circuit kit (made in Tocco)", "assets/sounds/drum_kit_circuit/Tocco Circuit Kit.sfz", true, 0.0f,
                {{P::Kick, 36}, {P::Snare, 38}, {P::Ghost, 38}, {P::Rim, 37}, {P::Clap, 39}, {P::ClosedHat, 42},
                 {P::OpenHat, 46}, {P::Ride, 51}, {P::Crash, 49}, {P::TomHigh, 48}, {P::TomMid, 45}, {P::TomLow, 41}}),
        makeKit("hand", "Hand percussion (made in Tocco)", "assets/sounds/hand_percussion/Tocco Hand Percussion.sfz", true, 0.0f,
                {{P::Tambourine, 54}, {P::Cowbell, 56}, {P::BongoHigh, 60}, {P::BongoLow, 61}, {P::CongaMute, 62},
                 {P::CongaHigh, 63}, {P::CongaLow, 64}, {P::Shaker, 70}, {P::Clave, 75}}),
    };
    return kits;
}

/** The kit with this id, or nullptr -- never a stand-in kit. */
inline const DrumKit* findDrumKit(const std::string& id) {
    for (const auto& kit : shippedDrumKits())
        if (kit.id == id) return &kit;
    return nullptr;
}

} // namespace MusiqueBox
