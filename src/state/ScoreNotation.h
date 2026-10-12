/** Immutable, bounded MusicXML projection. Display rounding never edits the song.
 * The implementation allocates on message/worker threads, never the audio callback.
 */
#pragma once
#include <string>

namespace MusiqueBox {
struct ProjectState;
namespace ScoreNotation {
/** Return MusicXML or an empty string and an explicit refusal in error. */
std::string generate(const ProjectState& song, const std::string& trackId, std::string& error);
}
}
