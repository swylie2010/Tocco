#pragma once
/* F77: worker-only Windows Media Foundation movie decoding and delivery.
   Never call these synchronous operations from the audio or message thread. */
#include "MovieModel.h"
#include <juce_graphics/juce_graphics.h>
#include <functional>
#include <memory>
namespace MusiqueBox {
struct MovieResult { bool success{false}; std::string error; };
struct MovieFrame { juce::Image image; double timestampSeconds{0}; double durationSeconds{0}; };
class MovieDecoder {
public:
    MovieDecoder();
    ~MovieDecoder();
    MovieResult open(const MovieReference& movie);
    MovieResult frameAt(double movieSeconds, MovieFrame& frame);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
class MovieService {
public:
    static MovieResult probe(const std::string& path, MovieReference& result);
    static bool sourceMatches(const MovieReference& movie);
    static double movieTime(double transportSeconds, double offsetSeconds);
    // Rendered WAV begins at project time zero; movie offset crops/pads it.
    static MovieResult exportSoundtrack(const MovieReference& movie,
        const std::string& renderedWav, const std::string& destination,
        bool mixOriginal, bool movieOutput, const std::function<bool()>& cancelled = {});
    static MovieResult extractAudio(const MovieReference& movie, const std::string& destination,
        const std::function<bool()>& cancelled = {});
};
}
