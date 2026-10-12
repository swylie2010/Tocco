#pragma once
/* ---------------------------------------------------------------------------
   F53 s4 (Q4) -- Room for the Song: an export does not load the song twice.

   WHY THIS EXISTS. An export (and freeze, and every other offline render) builds
   its own AudioEngine. That engine used to decode every file and redo every tempo
   stretch the song already had in memory, because it had no way to know the live
   engine was holding them. The qualification run measured it: on the ten-file
   workload, export added 1.15 GB in nine seconds and was still climbing when the
   machine ran short. The F53 spec (s3) says it plainly: share immutable input data.

   HOW IT WORKS. One process-wide shelf. Whenever an engine decodes a file or makes
   a stretch/timing render, it OFFERS the result here. Before an engine decodes or
   stretches, it LOOKS here first. The shelf only keeps weak references: it never
   keeps a buffer alive by itself, so it cannot add a byte to what Tocco holds.
   When nobody plays a buffer any more, it simply disappears from the shelf.

   WHY SHARING IS SAFE.
   - Decoded and rendered buffers are never written after they are made (every
     reader takes them as input; the stretcher makes new buffers).
   - A decoded file is found only by its path AND its version on disk (size +
     modified time), so an edited file is never mistaken for the old one.
   - A render's key carries the file's version (size + modified time, F53 s4 Q6),
     and when both sides name the decoded buffer it was made from, that must match
     too -- so it can never be paired with a different recording of the same path.
     A STREAMED file has no decoded buffer: its engine passes null and the key decides.
   --------------------------------------------------------------------------- */

#include <juce_audio_basics/juce_audio_basics.h>

#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace MusiqueBox { class DiskRender; }

class SharedMediaShelf {
public:
    using Buffer = juce::AudioBuffer<float>;

    /** The one shelf every engine in this process uses. */
    static SharedMediaShelf& instance();

    struct Decoded {
        std::shared_ptr<Buffer> buffer; ///< null when nobody holds this version
        double sampleRate{0.0};
    };
    /** A decoded copy of `path` at `revision` that some engine still holds, or an
        empty result. Side effects: none (expired entries are dropped). Thread-safe. */
    Decoded findDecoded(const std::string& path, const std::string& revision);
    /** Tell the shelf about a freshly decoded file. Holds it weakly only. Thread-safe. */
    void offerDecoded(const std::string& path, const std::string& revision,
                      const std::shared_ptr<Buffer>& buffer, double sampleRate);

    /** A render made under `key`, if some engine still holds it; null otherwise. When
        `source` and the offer's source are both known they must be the same buffer.
        Pass null for a streamed file (nothing decoded to compare). Thread-safe. */
    std::shared_ptr<Buffer> findDerived(const std::string& key, const std::shared_ptr<Buffer>& source);
    /** Tell the shelf about a render of `source` (null: a streamed file). Holds both weakly. Thread-safe. */
    void offerDerived(const std::string& key, const std::shared_ptr<Buffer>& source,
                      const std::shared_ptr<Buffer>& result);

    /** A render kept on disk under `key` (F53 s4), if some engine still holds it; null
        otherwise. Its key names the file's version, so no source check is needed. Thread-safe. */
    std::shared_ptr<MusiqueBox::DiskRender> findOnDisk(const std::string& key);
    /** Tell the shelf about a render kept on disk. Held weakly: the shelf never keeps a
        file on the drive by itself. Thread-safe. */
    void offerOnDisk(const std::string& key, const std::shared_ptr<MusiqueBox::DiskRender>& render);

    /** Tests only: how many times a find returned a buffer since the last reset. */
    int hitsForTesting() const;
    void resetHitsForTesting();

private:
    struct DecodedEntry { std::weak_ptr<Buffer> buffer; double sampleRate{0.0}; };
    struct DerivedEntry { std::weak_ptr<Buffer> source; std::weak_ptr<Buffer> result; };
    void pruneLocked();

    mutable std::mutex mMutex;
    std::map<std::string, DecodedEntry> mDecoded; // "revision|path" -> entry
    std::map<std::string, DerivedEntry> mDerived; // render key -> entry
    std::map<std::string, std::weak_ptr<MusiqueBox::DiskRender>> mOnDisk; // render key -> render on disk
    int mHits{0};
    int mOffersSincePrune{0};
};
