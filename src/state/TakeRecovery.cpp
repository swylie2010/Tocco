/**
 * TakeRecovery -- see TakeRecovery.h for why this exists and how it fits.
 *
 * The WAV work below reads the file's chunks one by one instead of asking JUCE's
 * reader, because JUCE's reader believes the header -- and the header is exactly
 * the part that is wrong in a take that never finished.
 */
#include "TakeRecovery.h"
#include <algorithm>
#include <cstring>

namespace MusiqueBox {
namespace {

constexpr const char* kMarkerSuffix = ".recording.json";
constexpr int kMaxPassFiles = 16;   // AudioEngine::kMaxRecordPasses: a take never has more

/** Four ASCII letters as the little-endian number a RIFF chunk id is stored as. */
int fourCC(const char* id) {
    return static_cast<int>(static_cast<uint32_t>(static_cast<unsigned char>(id[0]))
         | (static_cast<uint32_t>(static_cast<unsigned char>(id[1])) << 8)
         | (static_cast<uint32_t>(static_cast<unsigned char>(id[2])) << 16)
         | (static_cast<uint32_t>(static_cast<unsigned char>(id[3])) << 24));
}

WavLayout refusedLayout(const std::string& why) {
    WavLayout l;
    l.problem = why;
    return l;
}

/** Reads the "fmt " chunk body at the stream's position into `l`. */
void readFormat(juce::InputStream& in, WavLayout& l) {
    in.readShort();                                   // format tag (PCM / extensible)
    l.channels = static_cast<int>(in.readShort());
    l.sampleRate = static_cast<double>(in.readInt());
    in.readInt();                                     // bytes per second
    l.blockAlign = static_cast<int>(in.readShort());
    l.bitsPerSample = static_cast<int>(in.readShort());
}

/** Walks the chunks after "RIFF....WAVE" until it finds "data". */
void walkChunks(juce::FileInputStream& in, int64_t fileSize, WavLayout& l) {
    int64_t pos = 12;
    bool haveFormat = false;
    while (pos + 8 <= fileSize) {
        in.setPosition(pos);
        const int id = in.readInt();
        const int64_t size = static_cast<int64_t>(static_cast<uint32_t>(in.readInt()));
        if (id == fourCC("fmt ")) { readFormat(in, l); haveFormat = true; }
        if (id == fourCC("data")) {
            if (!haveFormat) { l.problem = "the file's sound starts before its format is described"; return; }
            l.dataOffset = pos + 8;
            l.headerDataBytes = size;
            l.ok = true;
            return;
        }
        pos += 8 + size + (size & 1);   // chunks are padded to an even length
    }
    l.problem = "the file has no sound section (no 'data' chunk)";
}

/** The header bytes of `layout`'s file, with both size fields set for `dataBytes`. */
juce::MemoryBlock headerFor(const juce::File& file, const WavLayout& layout, int64_t dataBytes) {
    juce::MemoryBlock header;
    juce::FileInputStream in(file);
    if (!in.openedOk()) return header;
    in.readIntoMemoryBlock(header, static_cast<juce::pointer_sized_int>(layout.dataOffset));
    if (static_cast<int64_t>(header.getSize()) != layout.dataOffset) return {};
    const auto riffSize = static_cast<uint32_t>(layout.dataOffset - 8 + dataBytes + (dataBytes & 1));
    const auto dataSize = static_cast<uint32_t>(dataBytes);
    header.copyFrom(&riffSize, 4, 4);                                       // little-endian host (Windows)
    header.copyFrom(&dataSize, static_cast<int>(layout.dataOffset - 4), 4);
    return header;
}

/** Copies `bytes` bytes from `in` to `out` in 1 MiB pieces. False if either side fails. */
bool copyBytes(juce::InputStream& in, juce::OutputStream& out, int64_t bytes) {
    juce::HeapBlock<char> buffer(1 << 20);
    while (bytes > 0) {
        const int want = static_cast<int>(std::min<int64_t>(bytes, 1 << 20));
        if (in.read(buffer.get(), want) != want) return false;
        if (!out.write(buffer.get(), static_cast<size_t>(want))) return false;
        bytes -= want;
    }
    return true;
}

std::string str(const juce::var& v) { return v.toString().toStdString(); }

/** Reads one marker file. False if it is not a marker Tocco wrote. */
bool readMarker(const juce::File& file, TakeMarker& m) {
    const juce::var json = juce::JSON::parse(file);
    auto* obj = json.getDynamicObject();
    if (obj == nullptr || !obj->hasProperty("track_id")) return false;
    m.songFileName = str(obj->getProperty("song"));
    m.trackId = str(obj->getProperty("track_id"));
    m.trackName = str(obj->getProperty("track_name"));
    m.firstPassStartBeat = static_cast<double>(obj->getProperty("first_pass_start_beat"));
    m.laterPassStartBeat = static_cast<double>(obj->getProperty("later_pass_start_beat"));
    m.latencySeconds = static_cast<double>(obj->getProperty("latency_seconds"));
    m.startedAt = str(obj->getProperty("started_at"));
    return true;
}

/** The take file a marker belongs to: the marker's name without ".recording.json". */
juce::File takeFileOf(const juce::File& markerFile) {
    const juce::String name = markerFile.getFileName();
    return markerFile.getSiblingFile(name.dropLastCharacters(static_cast<int>(std::strlen(kMarkerSuffix))));
}

/** Pass files of a take: the take itself, then `<stem>_pass_2.wav` onwards
    (AudioEngine::makePassWriter's naming). Spare passes built ahead of a cycle
    that never came hold no sound and are skipped. */
std::vector<InterruptedTake::Pass> soundingPasses(const juce::File& takeFile) {
    std::vector<InterruptedTake::Pass> passes;
    for (int n = 1; n <= kMaxPassFiles; ++n) {
        const juce::File f = (n == 1) ? takeFile
            : takeFile.getSiblingFile(takeFile.getFileNameWithoutExtension() + "_pass_" + juce::String(n)
                                      + takeFile.getFileExtension());
        if (!f.existsAsFile()) { if (n == 1) continue; break; }
        const WavLayout l = scanWav(f);
        if (l.ok && l.framesOnDisk > 0) passes.push_back({f, n - 1, l.framesOnDisk, l.sampleRate});
    }
    return passes;
}

} // namespace

WavLayout scanWav(const juce::File& file) {
    juce::FileInputStream in(file);
    if (!in.openedOk()) return refusedLayout("the file could not be opened");
    const int64_t fileSize = in.getTotalLength();
    if (fileSize < 12) return refusedLayout("the file is too short to be a WAV file");
    const int riff = in.readInt();
    in.readInt();
    if (riff == fourCC("RF64")) return refusedLayout("the take is over 4 GB (RF64), which this repair does not handle");
    if (riff != fourCC("RIFF") || in.readInt() != fourCC("WAVE")) return refusedLayout("the file is not a WAV file");
    WavLayout l;
    walkChunks(in, fileSize, l);
    if (l.ok && l.blockAlign <= 0) return refusedLayout("the file's format says a frame is 0 bytes");
    if (l.ok) l.framesOnDisk = std::max<int64_t>(0, fileSize - l.dataOffset) / l.blockAlign;
    return l;
}

std::string writeRepairedCopy(const juce::File& source, const juce::File& dest, int64_t* framesOut) {
    const WavLayout l = scanWav(source);
    if (!l.ok) return "Could not repair " + source.getFileName().toStdString() + ": " + l.problem + ".";
    if (dest.exists()) return "Could not repair: " + dest.getFileName().toStdString() + " already exists (it is never overwritten).";
    const int64_t dataBytes = l.framesOnDisk * l.blockAlign;   // a trailing part-frame is dropped
    const juce::MemoryBlock header = headerFor(source, l, dataBytes);
    juce::FileInputStream in(source);
    bool ok = !header.isEmpty() && in.openedOk() && in.setPosition(l.dataOffset);
    {
        juce::FileOutputStream out(dest);
        ok = ok && out.openedOk() && out.write(header.getData(), header.getSize()) && copyBytes(in, out, dataBytes);
        if (ok && (dataBytes & 1)) ok = out.writeByte(0);
        if (ok) { out.flush(); ok = out.getStatus().wasOk(); }
    }
    if (!ok) {
        dest.deleteFile();   // half a copy is worse than none: the original is still there
        return "Could not write the repaired copy " + dest.getFileName().toStdString() + " (disk full or no permission?). The original take is untouched.";
    }
    if (framesOut) *framesOut = l.framesOnDisk;
    return {};
}

std::string reconcileWavHeaderInPlace(const juce::File& file, int64_t* framesOut) {
    const WavLayout l = scanWav(file);
    if (!l.ok) return "Could not check " + file.getFileName().toStdString() + ": " + l.problem + ".";
    const int64_t frames = std::min(l.headerFrames(), l.framesOnDisk);
    if (framesOut) *framesOut = frames;
    if (frames * l.blockAlign == l.headerDataBytes) return {};
    const juce::MemoryBlock header = headerFor(file, l, frames * l.blockAlign);
    if (header.isEmpty()) return "Could not read the header of " + file.getFileName().toStdString() + ".";
    juce::FileOutputStream out(file);   // opens the existing file without truncating it
    const bool ok = out.openedOk() && out.setPosition(0) && out.write(header.getData(), header.getSize());
    out.flush();
    if (!ok || !out.getStatus().wasOk()) return "Could not correct the length written in " + file.getFileName().toStdString() + ".";
    return {};
}

juce::File markerFileFor(const juce::File& takeFile) {
    return takeFile.getSiblingFile(takeFile.getFileName() + kMarkerSuffix);
}

std::string writeTakeMarker(const juce::File& takeFile, const TakeMarker& m) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("song", juce::String(m.songFileName));
    obj->setProperty("track_id", juce::String(m.trackId));
    obj->setProperty("track_name", juce::String(m.trackName));
    obj->setProperty("take_file", takeFile.getFileName());
    obj->setProperty("first_pass_start_beat", m.firstPassStartBeat);
    obj->setProperty("later_pass_start_beat", m.laterPassStartBeat);
    obj->setProperty("latency_seconds", m.latencySeconds);
    obj->setProperty("started_at", juce::String(m.startedAt));
    if (!markerFileFor(takeFile).replaceWithText(juce::JSON::toString(juce::var(obj.get()))))
        return "Could not write the recovery note for " + takeFile.getFileName().toStdString()
             + "; if Tocco closes during this take it will not be offered back.";
    return {};
}

void removeTakeMarker(const juce::File& takeFile) {
    markerFileFor(takeFile).deleteFile();
}

double InterruptedTake::totalSeconds() const {
    double s = 0.0;
    for (const auto& p : passes) s += p.seconds();
    return s;
}

std::vector<InterruptedTake> findInterruptedTakes(const juce::File& recordedAudioDir, const juce::File& songFile) {
    std::vector<InterruptedTake> found;
    if (!recordedAudioDir.isDirectory()) return found;
    for (const auto& markerFile : recordedAudioDir.findChildFiles(juce::File::findFiles, false, juce::String("*") + kMarkerSuffix)) {
        InterruptedTake take;
        take.markerFile = markerFile;
        if (!readMarker(markerFile, take.marker)) continue;
        if (take.marker.songFileName != songFile.getFileName().toStdString()) continue;   // another song in this folder
        take.passes = soundingPasses(takeFileOf(markerFile));
        if (take.passes.empty()) take.problem = "no sound reached the disk before Tocco closed";
        found.push_back(std::move(take));
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return a.markerFile.getFileName() < b.markerFile.getFileName();
    });
    return found;
}

std::string closeTakeMarker(const juce::File& markerFile, MarkerOutcome outcome) {
    const juce::String base = markerFile.getFileName().dropLastCharacters(5);   // drop ".json"
    const juce::File closed = markerFile.getSiblingFile(base + (outcome == MarkerOutcome::Recovered ? ".recovered.json" : ".left-out.json"));
    closed.deleteFile();
    if (!markerFile.moveFileTo(closed))
        return "Could not record the choice for " + markerFile.getFileName().toStdString() + "; it may be offered again.";
    return {};
}

std::string minutesSeconds(double seconds) {
    const int whole = static_cast<int>(std::max(0.0, seconds));
    const std::string ss = std::to_string(whole % 60);
    return std::to_string(whole / 60) + ":" + (ss.size() < 2 ? "0" + ss : ss);
}

} // namespace MusiqueBox
