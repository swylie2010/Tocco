/*
==============================================================================
    ExportFormats.h -- F72 stage 2: the one table of what Tocco can write.

    WHY ONE TABLE. Before F72 the export code quietly changed what it was asked
    for: an MP3 at 96 kHz came out at 44.1 kHz, a 20-bit WAV came out 16-bit, a
    200 kbps MP3 came out 256 kbps -- and the export still said "done". An
    export has to mean what it says, so every surface (Export Audio, Export
    Stems, Finish Song, the agent's tools and list_export_formats) reads this
    table, and anything outside it is refused with the reason, never changed.

    HOW THE TABLE WAS CHOSEN. Every combination listed is encoded and then
    decoded by an outside program (ffmpeg, not Tocco and not Windows) in the F72
    qualification test; a combination that did not survive that is not listed.
    MP3 and AAC come from Windows Media Foundation, which is part of Windows
    (but absent from "N" editions until the Media Feature Pack is installed);
    when it is missing the export fails with that sentence, it does not fall
    back to another format.
==============================================================================
*/
#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace MusiqueBox {

struct ExportFormat {
    std::string id;                 // what a caller asks for: "wav", "aiff", "mp3", "m4a"
    std::string extension;          // the file name ending written
    std::string description;        // what a person reads
    std::vector<int> sampleRates;   // Hz
    std::vector<int> bitDepths;     // PCM formats only; empty for compressed ones
    std::vector<int> bitratesKbps;  // compressed formats only; empty for PCM
    bool compressed{false};
    std::string encoder;            // who writes the bytes
};

/** The table. Order is the order a person is shown. */
inline const std::vector<ExportFormat>& exportFormats() {
    static const std::vector<ExportFormat> table = {
        {"wav", ".wav", "WAV, uncompressed: every sample exactly as rendered",
         {22050, 32000, 44100, 48000, 88200, 96000}, {16, 24, 32}, {}, false, "Tocco (32 = 32-bit float)"},
        {"aiff", ".aiff", "AIFF, uncompressed: the same sound for Mac programs",
         {22050, 32000, 44100, 48000, 88200, 96000}, {16, 24}, {}, false, "Tocco"},
        {"mp3", ".mp3", "MP3, compressed for listening and sharing",
         {32000, 44100, 48000}, {}, {128, 192, 256, 320}, true, "Windows Media Foundation MP3 encoder"},
        {"m4a", ".m4a", "AAC in an .m4a file, compressed for listening and sharing",
         {44100, 48000}, {}, {96, 128, 160, 192}, true, "Windows Media Foundation AAC encoder"},
    };
    return table;
}

/** "aac" is accepted as another name for "m4a", which is what is written. */
inline std::string canonicalExportFormatId(const std::string& id) {
    std::string lower = id;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "aac") return "m4a";
    if (lower == "aif") return "aiff";
    return lower;
}

inline const ExportFormat* findExportFormat(const std::string& id) {
    const auto wanted = canonicalExportFormatId(id);
    for (const auto& format : exportFormats())
        if (format.id == wanted) return &format;
    return nullptr;
}

inline std::string joinInts(const std::vector<int>& values) {
    std::string out;
    for (size_t i = 0; i < values.size(); ++i) out += (i ? ", " : "") + std::to_string(values[i]);
    return out;
}

inline bool listed(const std::vector<int>& values, int value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

/** F72 (review finding 3): is the encoder for this format installed on THIS computer?
    Always true for WAV/AIFF (Tocco's own writers); asks Windows for MP3/AAC. ExportEncoders.cpp. */
bool exportEncoderAvailable(const std::string& id);

/** The sentence every surface uses when that encoder is missing (Rule 21). */
std::string missingEncoderSentence(const std::string& id);

/**
 * "" when the table lists this exact request; otherwise the one sentence every surface shows.
 * PCM formats check the bit depth and ignore the bitrate; compressed formats the reverse.
 */
inline std::string exportFormatRefusal(const std::string& id, int sampleRate, int bitDepth, int bitrateKbps) {
    const auto* format = findExportFormat(id);
    if (!format) return "Tocco cannot write '" + id + "' audio. It writes: wav, aiff, mp3, m4a (AAC).";
    if (!listed(format->sampleRates, sampleRate))
        return format->id + " export does not offer " + std::to_string(sampleRate) + " Hz. Choose one of: "
            + joinInts(format->sampleRates) + " Hz.";
    if (!format->compressed && !listed(format->bitDepths, bitDepth))
        return format->id + " export does not offer " + std::to_string(bitDepth) + "-bit. Choose one of: "
            + joinInts(format->bitDepths) + ".";
    if (format->compressed && !listed(format->bitratesKbps, bitrateKbps))
        return format->id + " export does not offer " + std::to_string(bitrateKbps) + " kbps. Choose one of: "
            + joinInts(format->bitratesKbps) + " kbps.";
    if (!exportEncoderAvailable(format->id)) return missingEncoderSentence(format->id);
    return {};
}

} // namespace MusiqueBox
