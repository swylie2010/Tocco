/**
 * Tuner -- "which note is this, and how far off?" for one input (F57 s1, C04).
 *
 * HOW IT FITS: the audio thread copies the chosen input into TunerTap, a
 * lock-free ring (AudioEngine owns one). Whoever wants a reading -- the
 * Recording Setup window's timer or the agent's `get_tuner_reading` -- copies
 * the newest kTunerWindow samples out and calls readTuner(). readTuner is the
 * ONE place a reading is computed, so the window and the agent cannot disagree.
 *
 * The detector is single-frame YIN (de Cheveigne & Kawahara 2002): the
 * cumulative-mean-normalised difference function, the first dip under a
 * threshold, then a parabola through that dip for a sub-sample period. That
 * interpolation is what makes a few cents measurable at all: at 44.1 kHz an
 * A4 period is ~100 samples, so one whole sample is ~17 cents.
 *
 * PitchAnalyzer (F18) also runs YIN, frame after frame over a recorded take,
 * without interpolation. It is left alone here: its results are accepted
 * behaviour, and changing it is not this milestone's business.
 *
 * Settling: a reading needs one full window, kTunerWindow samples (about
 * 85-93 ms at 48/44.1 kHz), of the new note before it describes that note.
 */
#pragma once
#include <array>
#include <atomic>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

namespace MusiqueBox {

constexpr int kTunerWindow = 4096;          // samples analysed per reading
constexpr double kTunerMinHz = 30.0;        // below a 5-string bass's low B (30.9 Hz)
constexpr double kTunerMaxHz = 1500.0;      // above a soprano's top and a guitar's 24th fret
constexpr double kTunerMinReferenceHz = 400.0;
constexpr double kTunerMaxReferenceHz = 480.0;
constexpr double kTunerInTuneCents = 3.0;   // within this, the tuner says "in tune"

struct TunerReading {
    enum class State { NoSignal, NoPitch, Pitch };
    State state{State::NoSignal};
    double hz{0.0};             // 0 unless state == Pitch
    int midiNote{-1};           // nearest note; -1 unless Pitch
    std::string noteName;       // "A4", "C#3"; empty unless Pitch
    double cents{0.0};          // + sharp / - flat of noteName
    float confidence{0.0f};     // 0..1: how periodic the window is
    float level{0.0f};          // peak of the window, 0..1
    double referenceHz{440.0};  // the A4 this reading was named against
};

/** One reading of `count` samples at `sampleRate`, naming notes against
    `referenceHz` for A4 (clamped to 400-480). Silence -> NoSignal; sound with
    no clear period (noise, a chord's mush) -> NoPitch. Pure; allocates. */
TunerReading readTuner(const float* samples, int count, double sampleRate, double referenceHz);

/** Plain words for the window and the agent: "A4, 2.1 cents sharp", "In tune:
    E2", "No clear pitch", "No signal". */
std::string describeTunerReading(const TunerReading& reading);

/** Sharp-spelled note name: 69 -> "A4", 61 -> "C#4". */
std::string tunerNoteName(int midiNote);

/**
 * A single-producer, single-consumer ring the audio thread writes and any one
 * other thread reads. The writer never waits and never allocates; it overwrites
 * the oldest samples. The reader copies the newest window and checks the writer
 * did not lap it while copying, so a torn copy is discarded, never analysed.
 */
class TunerTap {
public:
    static constexpr int kCapacity = 16384;   // 4 windows of slack

    /** AUDIO THREAD. Appends `count` samples. */
    void write(const float* samples, int count) noexcept;
    /** ANY ONE READER. Copies the newest kTunerWindow samples into `out`.
        Returns false when fewer than kTunerWindow have been written since
        `sinceTotal`, or when the copy was torn. */
    bool readNewest(std::vector<float>& out, uint64_t sinceTotal) const;
    /** Samples ever written; a reader notes it to wait for fresh audio. */
    uint64_t totalWritten() const noexcept { return mWritten.load(std::memory_order_acquire); }

private:
    // On the heap, made once here: 64 KiB inline would push AudioEngine past
    // its R27 size budget (it can live on a test's stack). Never resized.
    std::unique_ptr<float[]> mRing{new float[kCapacity]()};
    std::atomic<uint64_t> mWritten{0};
};

} // namespace MusiqueBox
