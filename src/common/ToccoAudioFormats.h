/**
 * ToccoAudioFormats.h -- the audio file types Tocco reads, set up the same way everywhere.
 *
 * WHY (R37 N35): an mp3 begins with its encoder's lead-in -- usually 1,105 samples of nothing
 * (576 from the encoder, 529 from the decoder) -- and ends with padding. JUCE's mp3 reader keeps
 * both, so a vocal imported as mp3 sat 23 ms late against the same vocal as wav, and every analysis
 * of it was 23 ms off. LAME (and FFmpeg, which copies its tag) writes the exact lead-in and padding
 * into the file's first frame. Tocco reads that tag and hands out only the music.
 *
 * How the parts fit: `registerToccoFormats` replaces every `registerBasicFormats` call. It
 * registers the same types, except that mp3 goes through `GaplessMp3Format`, which asks
 * `readMp3Gap` for the tag and wraps JUCE's reader in a subsection that skips the lead-in.
 * An mp3 with no such tag (some encoders write none) is read exactly as before: Tocco does
 * not guess a lead-in it cannot see.
 */
#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <cstdint>
#include <cstring>

namespace MusiqueBox {

/** What an mp3's LAME tag says: samples of lead-in before the music, and padding after it. */
struct Mp3Gap {
    int64_t lead = 0;
    int64_t tail = 0;
    bool known = false;
};

/**
 * Reads the LAME tag from bytes that begin at the first mp3 frame header.
 * Input: the bytes and how many there are. Output: the gap, or `known == false`
 * when the frame carries no LAME-style tag. Side effects: none.
 */
inline Mp3Gap readMp3Gap(const uint8_t* d, size_t n) {
    if (n < 4 || d[0] != 0xFF || (d[1] & 0xE0) != 0xE0) return {};
    const int version = (d[1] >> 3) & 3;               // 3 = MPEG-1, 2 = MPEG-2, 0 = MPEG-2.5
    if (((d[1] >> 1) & 3) != 1 || version == 1) return {};   // Layer III only; 1 is reserved
    const bool mono = ((d[3] >> 6) & 3) == 3;
    const size_t tagAt = 4 + (version == 3 ? (mono ? 17 : 32) : (mono ? 9 : 17));   // after the side info
    if (n < tagAt + 8 || (std::memcmp(d + tagAt, "Xing", 4) != 0 && std::memcmp(d + tagAt, "Info", 4) != 0)) return {};
    const uint32_t flags = (uint32_t(d[tagAt + 4]) << 24) | (uint32_t(d[tagAt + 5]) << 16)
                         | (uint32_t(d[tagAt + 6]) << 8) | d[tagAt + 7];
    // The optional fields before LAME's part: frames, bytes, table of contents, quality.
    const size_t lame = tagAt + 8 + (flags & 1 ? 4 : 0) + (flags & 2 ? 4 : 0) + (flags & 4 ? 100 : 0) + (flags & 8 ? 4 : 0);
    if (n < lame + 24) return {};
    if (std::memcmp(d + lame, "LAME", 4) != 0 && std::memcmp(d + lame, "Lavc", 4) != 0
        && std::memcmp(d + lame, "Lavf", 4) != 0) return {};
    const uint8_t* g = d + lame + 21;                  // 12 bits lead-in, 12 bits padding
    return {(int64_t(g[0]) << 4) | (g[1] >> 4), (int64_t(g[1] & 15) << 8) | g[2], true};
}

/**
 * The same, from a stream positioned at the start of the file; skips an ID3v2 tag first.
 * Side effects: reads the stream, then puts its position back where it was.
 */
inline Mp3Gap readMp3Gap(juce::InputStream& in) {
    const auto start = in.getPosition();
    uint8_t h[10] = {};
    juce::int64 frameAt = start;
    if (in.read(h, 10) == 10 && std::memcmp(h, "ID3", 3) == 0) {
        const juce::int64 size = (juce::int64(h[6] & 0x7f) << 21) | (juce::int64(h[7] & 0x7f) << 14)
                               | (juce::int64(h[8] & 0x7f) << 7) | (h[9] & 0x7f);
        frameAt = start + 10 + size + ((h[5] & 0x10) ? 10 : 0);   // 0x10: a footer follows the tag
    }
    uint8_t buf[512] = {};
    const int got = in.setPosition(frameAt) ? in.read(buf, sizeof(buf)) : 0;
    in.setPosition(start);
    return got > 0 ? readMp3Gap(buf, size_t(got)) : Mp3Gap{};
}

/**
 * R37 N18: the exact number of samples in an mp3 with no frame count of its own (Windows' encoder,
 * which Tocco exports with, writes none). JUCE guesses that length from the file size and the FIRST
 * frame's size; frames alternate a byte longer or shorter, so the guess ran 1,440 samples short on a
 * Tocco export and the fading tail was cut off. Walks the frame headers one by one.
 * Input: a stream at the start of the file. Output: samples, or 0 when the file has a Xing/Info
 * count (JUCE uses that) or no readable frame. Side effects: reads, then restores the position.
 */
inline juce::int64 countMp3Samples(juce::InputStream& in) {
    static const int kKbps[2][16] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0},
                                     {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}};
    static const int kRates[4][3] = {{11025, 12000, 8000}, {0, 0, 0}, {22050, 24000, 16000}, {44100, 48000, 32000}};
    const auto start = in.getPosition();
    uint8_t h[10] = {};
    juce::int64 at = start;
    if (in.read(h, 10) == 10 && std::memcmp(h, "ID3", 3) == 0)
        at = start + 10 + ((juce::int64(h[6] & 0x7f) << 21) | (juce::int64(h[7] & 0x7f) << 14)
                         | (juce::int64(h[8] & 0x7f) << 7) | (h[9] & 0x7f)) + ((h[5] & 0x10) ? 10 : 0);
    juce::int64 samples = 0, frames = 0;
    uint8_t f[40] = {};
    while (in.setPosition(at) && in.read(f, 4) == 4 && f[0] == 0xFF && (f[1] & 0xE0) == 0xE0) {
        const int version = (f[1] >> 3) & 3, rateIndex = (f[2] >> 2) & 3, kbps = kKbps[version == 3 ? 0 : 1][f[2] >> 4];
        if (((f[1] >> 1) & 3) != 1 || version == 1 || rateIndex == 3 || kbps == 0) break;   // Layer III, valid fields
        const int rate = kRates[version][rateIndex], padding = (f[2] >> 1) & 1;
        if (frames++ == 0) {   // a Xing/Info frame carries its own count, which JUCE already reads
            in.read(f + 4, 36);
            const std::string first(reinterpret_cast<const char*>(f), 40);
            if (first.find("Xing") != std::string::npos || first.find("Info") != std::string::npos) { samples = 0; break; }
        }
        samples += version == 3 ? 1152 : 576;
        at += (version == 3 ? 144 : 72) * kbps * 1000 / rate + padding;
    }
    in.setPosition(start);
    return samples;
}

/** JUCE's mp3 reader, with the lead-in and padding taken off when the file says how long they are. */
class GaplessMp3Format : public juce::MP3AudioFormat {
public:
    /** Output: a reader that starts at the music, or JUCE's own reader when the file has no tag. */
    juce::AudioFormatReader* createReaderFor(juce::InputStream* in, bool deleteStreamIfOpeningFails) override {
        if (in == nullptr) return nullptr;
        const Mp3Gap gap = readMp3Gap(*in);
        const juce::int64 counted = countMp3Samples(*in);
        auto* reader = juce::MP3AudioFormat::createReaderFor(in, deleteStreamIfOpeningFails);
        // N18: only ever longer than JUCE's guess -- a damaged file is never cut shorter by this.
        if (reader != nullptr && counted > reader->lengthInSamples) reader->lengthInSamples = counted;
        if (reader == nullptr || !gap.known) return reader;
        constexpr juce::int64 kDecoderDelay = 529;     // every mp3 decoder adds this many samples
        const juce::int64 lead = gap.lead + kDecoderDelay;
        const juce::int64 tail = std::max<juce::int64>(0, gap.tail - kDecoderDelay);
        const juce::int64 length = reader->lengthInSamples - lead - tail;
        if (length <= 0) return reader;                // a tag that does not fit: read it whole
        return new juce::AudioSubsectionReader(reader, lead, length, true);
    }
};

/**
 * Registers what `registerBasicFormats` would (WAV first, so it stays the default), with mp3 gapless.
 * Side effects: adds formats to `formats`.
 */
inline void registerToccoFormats(juce::AudioFormatManager& formats) {
    formats.registerFormat(new juce::WavAudioFormat(), true);
    formats.registerFormat(new juce::AiffAudioFormat(), false);
   #if JUCE_USE_FLAC
    formats.registerFormat(new juce::FlacAudioFormat(), false);
   #endif
   #if JUCE_USE_OGGVORBIS
    formats.registerFormat(new juce::OggVorbisAudioFormat(), false);
   #endif
   #if JUCE_USE_MP3AUDIOFORMAT
    formats.registerFormat(new GaplessMp3Format(), false);
   #endif
   #if JUCE_MAC || JUCE_IOS
    formats.registerFormat(new juce::CoreAudioFormat(), false);
   #endif
   #if JUCE_USE_WINDOWS_MEDIA_FORMAT
    formats.registerFormat(new juce::WindowsMediaAudioFormat(), false);
   #endif
}

} // namespace MusiqueBox
