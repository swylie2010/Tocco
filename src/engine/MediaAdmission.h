#pragma once
/* ---------------------------------------------------------------------------
   F53 stage 3 -- Admit before you allocate.

   WHY THIS EXISTS. Before this, every job that needed a whole recording in memory
   (timing analysis, the frequency split, song analysis, audition checks, the pitch
   editor, import) did the same three lines:

       juce::AudioBuffer<float> buf(reader->numChannels, (int) reader->lengthInSamples);

   and trusted the file's header. A header that claims 3 billion frames turns into
   a negative int and a crash; one that claims 200 channels asks for gigabytes; a
   WAV whose download stopped half way still claims its full length, and JUCE
   quietly pads the missing half with silence -- so an analysis "succeeds" on audio
   that is not there. And nothing asked whether the machine had room.

   So there is ONE door. It reads only the header and the file's size, does the
   arithmetic in 64 bits, and either admits the file or returns a CODE (for the
   agent and for tests) and a SENTENCE (for Sowily) naming what is wrong with it.
   Nothing here allocates the audio; callers allocate only after it says yes.

   RULES IT KEEPS.
   - A memory figure Windows would not give is UNKNOWN, and unknown never refuses
     (a failed query is not "0 free").
   - The sentence names the file and says what the person can do about it.
   --------------------------------------------------------------------------- */

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <juce_audio_formats/juce_audio_formats.h>

namespace MusiqueBox {

/** The door's answer. `code` is empty when the file is admitted. */
struct MediaAdmission {
    std::string code;      // "media_empty", "media_too_long", ... ("" = admitted)
    std::string sentence;  // what a person reads; "" when admitted
    uint64_t neededBytes{0};
    bool admitted() const { return code.empty(); }
};

/** What the door compares against. Tests set every field; production uses
    wholeDecodeLimitsNow(), which measures the machine. */
struct WholeDecodeLimits {
    int maxChannels{64};
    /** juce::AudioBuffer counts frames in an int. */
    int64_t maxFrames{2147483647};
    /** How many float copies of the file the job holds at once (the frequency
        split holds the mix plus four bands plus a remainder = 6). */
    int copiesHeld{1};
    std::optional<uint64_t> commitAvailable; // empty = unknown -> never refuses
    uint64_t commitReserveBytes{0};
};

/** Limits for a real job on this machine right now (asks Windows). */
WholeDecodeLimits wholeDecodeLimitsNow(int copiesHeld = 1);

/* F53 s3, sitting 2 -- a job WAITS for room instead of failing.
   Spec: "The UI must remain interactive while a queued job waits for memory, and
   the agent must see the same reason." Before this, a job short of memory failed
   at once, so there was nothing to wait. Now, when the ONLY objection is memory
   and the caller is running inside a job, the door holds the job (on its worker
   thread -- the window never waits), writes what it is waiting for into the job
   (the Jobs drawer and the agent read that same field), looks again every `poll`,
   and goes on as soon as there is room. Cancel is seen within one `poll`. After
   `giveUpAfter` it refuses with the door's own sentence, saying it waited.
   A broken file never waits: waiting cannot mend it. Off a job worker (the audio
   engine loading a song, a test calling directly) it refuses at once, as before. */
struct MemoryWaitTimes {
    std::chrono::milliseconds poll{250};          // MY default, 2026-09-29
    std::chrono::milliseconds giveUpAfter{120000}; // MY default: two minutes
};

/** The door for work that runs as a job. See the block above. */
MediaAdmission admitWholeDecodeOrWait(const juce::AudioFormatReader* reader,
                                      const juce::File& file,
                                      const std::string& forWhat,
                                      int copiesHeld = 1);

/** TEST SEAMS. A fake "free memory" figure for wholeDecodeLimitsNow (an empty
    function = ask Windows), and shorter waits. Each test restores both. */
void setCommitProbeForTests(std::function<std::optional<uint64_t>()> probe);
void setMemoryWaitTimesForTests(MemoryWaitTimes times);

/** May `reader`'s whole contents be decoded into memory? `file` supplies the name
    and the on-disk size used to spot a cut-short WAV/AIFF. `forWhat` finishes the
    sentence "... so Tocco cannot <forWhat>" (e.g. "analyse its timing"). */
MediaAdmission admitWholeDecode(const juce::AudioFormatReader* reader,
                                const juce::File& file,
                                const std::string& forWhat,
                                const WholeDecodeLimits& limits);

/** True when an uncompressed file is shorter on disk than its header's audio
    alone would need -- the tell of an interrupted copy or download. Compressed
    formats return false: their size says nothing about their length. */
bool looksTruncated(const juce::AudioFormatReader& reader, int64_t fileBytes);

/** Room on the destination disk for a file of `bytes`, keeping `spare` free.
    Empty = there is room (or the disk would not say -- unknown never refuses);
    otherwise the sentence. */
std::string storageRefusal(const juce::File& destination, uint64_t bytes, uint64_t spare);

/** Free space Tocco keeps on a disk it writes to. MY default, 2026-09-28. */
constexpr uint64_t kStorageSpareBytes = 256ull * 1024ull * 1024ull;

} // namespace MusiqueBox
