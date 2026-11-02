#pragma once
/**
 * DeleteAtExit.h -- a test's own temporary folders, removed when the test program exits.
 *
 * WHY: tests that make a fresh folder in %TEMP% per case never removed it; on 2026-10-18 hundreds
 * of them had piled up (21 MB per suite run from one test alone). Deleting at exit, not at the end
 * of each case, because a background job started by a case may still be finishing when the case
 * returns; by exit every job is gone.
 */
#include <juce_core/juce_core.h>
#include <vector>

namespace TestTempDirs {

struct Registry {
    std::vector<juce::File> dirs;
    ~Registry() { for (auto& dir : dirs) dir.deleteRecursively(); }
};

inline Registry& registry() { static Registry made; return made; }

/** Remember `dir` for deletion at exit; returns it unchanged so it can wrap a creation. */
inline juce::File deleteAtExit(const juce::File& dir) { registry().dirs.push_back(dir); return dir; }

} // namespace TestTempDirs
