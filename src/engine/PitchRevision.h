/** F62 per-take analysis revision. Main-thread registry; workers read only atomic tokens.
 * Changing one analysis invalidates only jobs pinned to that take. Song switches
 * release the registry; outstanding jobs own their old token until they finish.
 */
#pragma once
#include <state/StateModels.h>
#include <agent/SongSwitch.h>
#include <atomic>
#include <map>
#include <memory>
#include <tuple>
namespace MusiqueBox {
/** Acquire the current analysis token. Called only by GUI/command submission. */
inline std::shared_ptr<std::atomic<uint64_t>> pitchRevision(const ProjectState& song,
        const std::string& region, const std::string& take) {
    using Key = std::tuple<std::string, std::string, std::string, std::string>;
    static uint64_t session = 0;
    static std::map<Key, std::shared_ptr<std::atomic<uint64_t>>> revisions;
    if (session != currentSongSession()) { revisions.clear(); session = currentSongSession(); }
    auto& token = revisions[{song.projectId, song.projectFilePath, region, take}];
    if (!token) token = std::make_shared<std::atomic<uint64_t>>(0);
    return token;
}
}
