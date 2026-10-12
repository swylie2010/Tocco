/* ---------------------------------------------------------------------------
   F53 s4 -- DiskRender: one tempo stretch kept as a file this process owns.
   Why it exists and who deletes the file: see DiskRender.h.
   --------------------------------------------------------------------------- */

#include <engine/DiskRender.h>

#include <juce_audio_formats/juce_audio_formats.h>

#include <mutex>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace MusiqueBox {

namespace {

std::atomic<int64_t> gLive{0};
std::atomic<int64_t> gFreeSpaceForTesting{-1};

std::mutex& stateLock() {
    static std::mutex m;
    return m;
}
juce::File& testRoot() { // guarded by stateLock()
    static juce::File f;
    return f;
}
std::vector<juce::File>& undeleted() { // guarded by stateLock(): files Windows would not let go of yet
    static std::vector<juce::File> v;
    return v;
}

uint32_t thisProcessId() {
#if JUCE_WINDOWS
    return static_cast<uint32_t>(GetCurrentProcessId());
#else
    return 0;
#endif
}

/** Is the process with this id still running? When it cannot be told, the answer is
    YES: sweeping a live Tocco's folder would silence its song, while keeping a dead
    one's costs only disk space until a later sweep. */
bool processIsRunning(uint32_t pid) {
#if JUCE_WINDOWS
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) return GetLastError() == ERROR_ACCESS_DENIED; // exists, but not ours to open
    DWORD code = 0;
    const bool running = GetExitCodeProcess(h, &code) == 0 || code == STILL_ACTIVE;
    CloseHandle(h);
    return running;
#else
    juce::ignoreUnused(pid);
    return true;
#endif
}

int64_t freeBytesOn(const juce::File& folder) {
    const int64_t pretend = gFreeSpaceForTesting.load(std::memory_order_relaxed);
    return pretend >= 0 ? pretend : folder.getBytesFreeOnVolume();
}

/** Write `audio` to `file` as 32-bit float (read back bit-for-bit). "" on success. */
std::string writeWav(const juce::File& file, const juce::AudioBuffer<float>& audio, double sampleRate) {
    auto stream = std::make_unique<juce::FileOutputStream>(file);
    if (!stream->openedOk()) return "Tocco could not create " + file.getFullPathName().toStdString() + ".";
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
        stream.get(), sampleRate, static_cast<unsigned int>(audio.getNumChannels()), 32, {}, 0));
    if (writer == nullptr) return "Tocco could not start writing " + file.getFileName().toStdString() + ".";
    stream.release(); // the writer owns the stream now
    if (!writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()))
        return "Writing " + file.getFileName().toStdString() + " stopped part way; the drive may be full.";
    writer.reset(); // flushes and closes: the header's sizes are written here
    return {};
}

} // namespace

juce::File DiskRender::root() {
    std::lock_guard<std::mutex> lock(stateLock());
    if (testRoot() != juce::File()) return testRoot();
    return juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Tocco").getChildFile("renders");
}

juce::File DiskRender::folder() {
    return root().getChildFile(juce::String(static_cast<int64_t>(thisProcessId())));
}

void DiskRender::setRootForTesting(const juce::File& rootFolder) {
    std::lock_guard<std::mutex> lock(stateLock());
    testRoot() = rootFolder;
}

void DiskRender::setFreeSpaceForTesting(int64_t bytes) {
    gFreeSpaceForTesting.store(bytes, std::memory_order_relaxed);
}

int64_t DiskRender::liveCount() noexcept { return gLive.load(std::memory_order_relaxed); }

std::shared_ptr<DiskRender> DiskRender::keepOnDisk(const juce::AudioBuffer<float>& audio, double sampleRate,
                                              std::string& whyNot) {
    if (audio.getNumChannels() < 1 || audio.getNumSamples() < 1 || !(sampleRate > 0.0)) {
        whyNot = "There was no audio to keep on disk.";
        return nullptr;
    }
    const juce::File dir = folder();
    if (!dir.createDirectory()) {
        whyNot = "Tocco could not make its folder for tempo-fitted copies (" + dir.getFullPathName().toStdString() + ").";
        return nullptr;
    }
    const uint64_t bytes = static_cast<uint64_t>(audio.getNumChannels()) * static_cast<uint64_t>(audio.getNumSamples())
        * sizeof(float);
    const int64_t free = freeBytesOn(dir);
    if (free >= 0 && static_cast<uint64_t>(free) < bytes + kFreeSpaceReserveBytes) {
        whyNot = "The drive has too little free space to keep a tempo-fitted copy on disk, so it is kept in memory.";
        return nullptr;
    }
    // A new name for every generation: a file some window is reading is never rewritten.
    const juce::File file = dir.getChildFile("stretch_" + juce::Uuid().toString() + ".wav");
    if (auto why = writeWav(file, audio, sampleRate); !why.empty()) {
        file.deleteFile(); // never leave a half-written file behind
        whyNot = why;
        return nullptr;
    }
    std::shared_ptr<DiskRender> render(new DiskRender());
    render->mFile = file;
    render->mSampleRate = sampleRate;
    render->mLength = audio.getNumSamples();
    render->mChannels = audio.getNumChannels();
    render->mBytes = static_cast<uint64_t>(std::max<int64_t>(0, file.getSize()));
    gLive.fetch_add(1, std::memory_order_relaxed);
    return render;
}

DiskRender::~DiskRender() {
    if (mFile == juce::File()) return;
    gLive.fetch_sub(1, std::memory_order_relaxed);
    if (!mFile.exists() || mFile.deleteFile()) return;
    std::lock_guard<std::mutex> lock(stateLock());
    undeleted().push_back(mFile); // another program has it open: try again at the next sweep
}

int DiskRender::sweepLeftovers() {
    int deleted = 0;
    std::vector<juce::File> retry;
    {
        std::lock_guard<std::mutex> lock(stateLock());
        retry.swap(undeleted());
    }
    for (const auto& f : retry) {
        if (!f.exists() || f.deleteFile()) { ++deleted; continue; }
        std::lock_guard<std::mutex> lock(stateLock());
        undeleted().push_back(f);
    }
    const uint32_t self = thisProcessId();
    for (const auto& dir : root().findChildFiles(juce::File::findDirectories, false)) {
        const auto name = dir.getFileName();
        // Only folders this code makes (a process id) are ever touched.
        if (name.isEmpty() || !name.containsOnly("0123456789")) continue;
        const auto pid = static_cast<uint32_t>(name.getLargeIntValue());
        if (pid == self || processIsRunning(pid)) continue;
        for (const auto& f : dir.findChildFiles(juce::File::findFiles, false, "stretch_*.wav"))
            if (f.deleteFile()) ++deleted;
        dir.deleteFile(); // only succeeds once it is empty; anything else in it is left alone
    }
    return deleted;
}

} // namespace MusiqueBox
