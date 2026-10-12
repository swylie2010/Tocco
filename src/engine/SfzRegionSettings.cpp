/*
==============================================================================
    SfzRegionSettings.cpp -- see SfzRegionSettings.h for how this fits.
    Every reader below follows one rule: a value that is out of range is
    clamped and REPORTED; a value that is not a number at all is ignored and
    REPORTED; only a keyboard position that cannot be read refuses the
    region, because a recording on the wrong keys is worse than none.
==============================================================================
*/
#include "engine/SfzRegionSettings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>

namespace MusiqueBox {
namespace {

using Opcodes = std::map<std::string, std::string>;

/** The settings the player obeys. Anything else lands in `notUsed`. */
const std::set<std::string>& honouredOpcodes() {
    static const std::set<std::string> names = {
        "sample", "key", "lokey", "hikey", "pitch_keycenter", "lovel", "hivel",
        "tune", "transpose", "volume", "loop_mode", "loopmode", "loop_start",
        "loop_end", "loopstart", "loopend", "offset", "trigger", "lorand",
        "hirand", "seq_length", "seq_position"};
    return names;
}

/** A number, only if the WHOLE text is one ("12abc" is not twelve). */
std::optional<double> parseNumber(const std::string& text) {
    try {
        size_t used = 0;
        const double v = std::stod(text, &used);
        if (used != text.size() || !std::isfinite(v)) return std::nullopt;
        return v;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

const std::string* find(const Opcodes& o, const char* a, const char* b = nullptr) {
    auto it = o.find(a);
    if (it == o.end() && b != nullptr) it = o.find(b);
    return it == o.end() ? nullptr : &it->second;
}

/** Reads a number setting, clamped to the range the SFZ standard allows. */
template <typename T>
void readNumber(const Opcodes& o, const char* name, double lo, double hi, T& value,
                std::vector<std::string>& warnings, const char* alias = nullptr) {
    const std::string* text = find(o, name, alias);
    if (text == nullptr) return;
    const auto v = parseNumber(*text);
    if (!v) { warnings.push_back(std::string(name) + "='" + *text + "' is not a number; ignored"); return; }
    if (*v < lo || *v > hi)
        warnings.push_back(std::string(name) + "=" + *text + " is outside " + std::to_string(lo)
                           + ".." + std::to_string(hi) + "; clamped");
    value = static_cast<T>(std::clamp(*v, lo, hi));
}

/** lokey/hikey/pitch_keycenter/key. A bad one refuses the region. */
bool readKey(const Opcodes& o, const char* name, int& value, std::string& error) {
    const std::string* text = find(o, name);
    if (text == nullptr) return true;
    const int k = parseSfzKey(*text);
    if (k < 0) { error = std::string("Malformed note value: ") + name + "='" + *text + "'"; return false; }
    value = std::min(127, k);
    return true;
}

bool readKeys(const Opcodes& o, SfzRegionSettings& s, std::string& error) {
    int key = -1;
    if (!readKey(o, "key", key, error)) return false;
    if (key >= 0) s.loKey = s.hiKey = s.rootKey = key;   // key= sets all three...
    return readKey(o, "lokey", s.loKey, error)              // ...and explicit ones win
        && readKey(o, "hikey", s.hiKey, error)
        && readKey(o, "pitch_keycenter", s.rootKey, error);
}

SfzLoopMode loopModeFrom(const std::string& text, bool hasLoopPoints, std::vector<std::string>& warnings) {
    if (text == "no_loop") return SfzLoopMode::NoLoop;
    if (text == "one_shot") return SfzLoopMode::OneShot;
    if (text == "loop_continuous") return SfzLoopMode::LoopContinuous;
    if (text == "loop_sustain") return SfzLoopMode::LoopSustain;
    if (!text.empty()) warnings.push_back("loop_mode='" + text + "' is unknown; no_loop used");
    // No loop_mode but loop points written out: the author meant it to loop.
    return text.empty() && hasLoopPoints ? SfzLoopMode::LoopContinuous : SfzLoopMode::NoLoop;
}

void readLoop(const Opcodes& o, SfzRegionSettings& s, std::vector<std::string>& warnings) {
    readNumber(o, "loop_start", 0.0, 4.0e9, s.loopStart, warnings, "loopstart");
    readNumber(o, "loop_end", 0.0, 4.0e9, s.loopEnd, warnings, "loopend");
    const std::string* mode = find(o, "loop_mode", "loopmode");
    const bool points = s.loopStart >= 0 && s.loopEnd > s.loopStart;
    s.loopMode = loopModeFrom(mode ? *mode : std::string{}, points, warnings);
    const bool loops = s.loopMode == SfzLoopMode::LoopContinuous || s.loopMode == SfzLoopMode::LoopSustain;
    if (loops && !points) {
        warnings.push_back("a loop was asked for without usable loop_start/loop_end; it plays once");
        s.loopMode = SfzLoopMode::NoLoop;
    }
}

void readTrigger(const Opcodes& o, SfzRegionSettings& s, std::vector<std::string>& warnings) {
    const std::string* t = find(o, "trigger");
    if (t == nullptr || *t == "attack") return;
    if (*t == "release" || *t == "release_key") { s.releaseTrigger = true; return; }
    warnings.push_back("trigger=" + *t + " is played as an ordinary key press");
}

void readLevelAndPitch(const Opcodes& o, SfzRegionSettings& s, std::vector<std::string>& w) {
    double tune = 0.0, transpose = 0.0, volumeDb = 0.0;
    readNumber(o, "tune", -9600.0, 9600.0, tune, w);
    readNumber(o, "transpose", -127.0, 127.0, transpose, w);
    // +48 dB, not the first SFZ standard's +6: current players accept it and the
    // VSCO 2 orchestra writes volume=20 on its quiet recordings.
    readNumber(o, "volume", -144.0, 48.0, volumeDb, w);
    s.tuneCents = tune + transpose * 100.0;
    s.gain = static_cast<float>(std::pow(10.0, volumeDb / 20.0));
}

void readChoices(const Opcodes& o, SfzRegionSettings& s, std::vector<std::string>& w) {
    readNumber(o, "lovel", 0.0, 127.0, s.loVel, w);
    readNumber(o, "hivel", 0.0, 127.0, s.hiVel, w);
    readNumber(o, "lorand", 0.0, 1.0, s.loRand, w);
    readNumber(o, "hirand", 0.0, 1.0, s.hiRand, w);
    readNumber(o, "seq_length", 1.0, 100.0, s.seqLength, w);
    readNumber(o, "seq_position", 1.0, 100.0, s.seqPosition, w);
    readNumber(o, "offset", 0.0, 4.0e9, s.offset, w);
    readNumber(o, "ampeg_release", 0.0, 100.0, s.ampegRelease, w);
}

void collectNotUsed(const Opcodes& o, std::set<std::string>& notUsed) {
    for (const auto& entry : o)
        if (honouredOpcodes().count(entry.first) == 0) notUsed.insert(entry.first);
}

} // namespace

int parseSfzKey(const std::string& text) {
    if (text.empty()) return -1;
    // A number off the keyboard is pulled onto it (key=-5 plays as 0), as the
    // reader always has; only text that is no key at all is refused.
    if (const auto v = parseNumber(text)) return static_cast<int>(std::clamp(*v, 0.0, 127.0));
    static const int semis[7] = {9, 11, 0, 2, 4, 5, 7};   // a b c d e f g
    const char letter = static_cast<char>(std::tolower(static_cast<unsigned char>(text[0])));
    if (letter < 'a' || letter > 'g') return -1;
    size_t i = 1;
    int note = semis[letter - 'a'];
    if (i < text.size() && text[i] == '#') { ++note; ++i; }
    else if (i < text.size() && text[i] == 'b') { --note; ++i; }
    const auto octave = parseNumber(text.substr(i));
    if (!octave || *octave != std::floor(*octave)) return -1;
    const int midi = (static_cast<int>(*octave) + 1) * 12 + note;   // c4 = 60
    return (midi >= 0 && midi <= 127) ? midi : -1;
}

bool readSfzRegionSettings(const Opcodes& opcodes, const std::string& defaultPath,
                           SfzRegionSettings& out, std::set<std::string>& notUsed,
                           std::vector<std::string>& warnings, std::string& error) {
    out = SfzRegionSettings{};
    const std::string* sample = find(opcodes, "sample");
    if (sample == nullptr || sample->empty()) { error = "A region names no sample."; return false; }
    out.sample = defaultPath + *sample;
    for (auto& c : out.sample) if (c == '\\') c = '/';   // Windows-authored files
    if (!readKeys(opcodes, out, error)) return false;
    readLevelAndPitch(opcodes, out, warnings);
    readLoop(opcodes, out, warnings);
    readTrigger(opcodes, out, warnings);
    readChoices(opcodes, out, warnings);
    collectNotUsed(opcodes, notUsed);
    return true;
}

} // namespace MusiqueBox
