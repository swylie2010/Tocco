/*
 * test_r25s1_the_detector_sees_the_rule.cpp
 * =============================================================================
 * R25 sitting 1 — the Rule 25 proof.
 *
 * WHERE THE EXPECTED VALUES COME FROM. Not from the implementation. From the
 * rule, as R25 states it and as CONVENTIONS §1 states it:
 *
 *     On the audio thread, do not allocate, do not take a lock, and do not
 *     touch the filesystem.
 *
 * That is three forbidden things. So a scope that deliberately does all three
 * must report THREE violations, one per class, each naming its class and the
 * function it happened in. The number three, the three class names, and the
 * requirement that a record names a function are all read off the sentence
 * above before any of this was built.
 *
 * ITS OWN FORGERY (Rule 27). Three tests here exist to make sure the detector
 * cannot pass by being permanently loud or permanently deaf:
 *   - an unarmed thread doing all three forbidden things must report NOTHING,
 *     so a detector that simply always fires cannot pass;
 *   - two allocations in one armed scope must report TWO violations;
 *   - all three classes in ONE scope must report THREE, which is the assertion
 *     that actually catches the cleared-flag defect this sitting repaired. That
 *     was MEASURED, not assumed: reintroducing the clear turns the three-class
 *     count into 2 and leaves the two-allocation count at 2, because the
 *     allocation seam's own RAII restore masks the defect for allocations. A
 *     test suite that had only the allocation case would have passed the bug.
 *   - the build must refuse to configure with the tripwire switched off, which
 *     is the assertion that goes red if the default drifts back to OFF, the
 *     defect round 28 found.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include "RtViolationCapture.h"

#include <common/RealTimeTripwire.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

/** The capture lives in `RtViolationCapture.h`, shared with sitting 2 rather
    than copied: two copies of a measuring instrument drift, and then two tests
    disagree about what happened. It is preallocated because the handler runs on
    the offending thread and may not allocate, and it must exist at all because a
    TOCCO_TESTING build aborts on a violation nobody is listening for. */
using ToccoTest::RtCapture;

/** The three forbidden things, in one armed scope, in one named function.
 *
 *  Returns the allocation so the caller can free it OUTSIDE the scope: freeing
 *  it here would be a fourth violation and would make the count of three a
 *  count of four for a reason that has nothing to do with the rule.
 *
 *  Nothing in here asserts. Catch2's REQUIRE allocates, and an assertion inside
 *  an armed scope would be measuring the test harness. */
char* oneArmedScopeDoingAllThreeForbiddenThings(juce::SpinLock& lock) {
    ScopedRealTimeTripwire armed;
    char* allocated = new char[32];        // 1. allocate
    RtCheckedLock<juce::SpinLock> held(lock, "juce::SpinLock");  // 2. lock
    RtFileOperation touched("file open");  // 3. touch the filesystem
    return allocated;
}

/** Two allocations, one scope. If the tripwire cleared its armed flag on the
    first violation instead of restoring it, the second would be invisible. */
void twoAllocationsInOneArmedScope(char** first, char** second) {
    ScopedRealTimeTripwire armed;
    *first = new char[16];
    *second = new char[16];
}

/** The same three things with nothing armed. A detector that reports these is
    not a detector. */
char* theSameThreeThingsUnarmed(juce::SpinLock& lock) {
    char* allocated = new char[32];
    RtCheckedLock<juce::SpinLock> held(lock, "juce::SpinLock");
    RtFileOperation touched("file open");
    return allocated;
}

/** Really reads the disk, behind the seam, so the file class is proved against a
    genuine filesystem call and not only against an announcement. */
bool announcedFileTouchThatReallyReadsTheDisk() {
    RtFileOperation touched("file exists check");
    return juce::File::getSpecialLocation(juce::File::currentApplicationFile).existsAsFile();
}

/** Every captured record of one class. Built after the armed scope has closed,
    where allocating is allowed again. */
std::vector<RtViolationRecord> recordsOfKind(const RtCapture& capture, const std::string& kind) {
    std::vector<RtViolationRecord> found;
    for (const auto& record : capture.records()) {
        if (record.kind != nullptr && kind == record.kind) found.push_back(record);
    }
    return found;
}

std::string siteOf(const RtViolationRecord& record) {
    return (record.site != nullptr) ? record.site : std::string{};
}

juce::File repoRoot() { return juce::File::getCurrentWorkingDirectory(); }

} // namespace

#if TOCCO_RT_VERIFY_AVAILABLE

TEST_CASE("R25 s1: the three things forbidden on the audio thread each report their own class",
          "[r25][r25_sitting1][rt]") {
    juce::SpinLock lock;
    char* allocated = nullptr;

    RtCapture capture;
    allocated = oneArmedScopeDoingAllThreeForbiddenThings(lock);
    delete[] allocated;  // outside the armed scope on purpose; see the helper

    // Three forbidden things were done, so three violations were committed.
    // The number comes from the rule, not from what the detector happens to emit.
    REQUIRE(capture.count() == 3);

    const auto allocations = recordsOfKind(capture, RtViolationKind::kAllocation);
    const auto locks = recordsOfKind(capture, RtViolationKind::kLock);
    const auto files = recordsOfKind(capture, RtViolationKind::kFileIo);

    REQUIRE(allocations.size() == 1);
    REQUIRE(locks.size() == 1);
    REQUIRE(files.size() == 1);

    // Each names the function it happened in. A report that says only "something
    // allocated" is the report this milestone replaced.
    const std::string expectedFunction = "oneArmedScopeDoingAllThreeForbiddenThings";
    REQUIRE(siteOf(allocations[0]).find(expectedFunction) != std::string::npos);
    REQUIRE(siteOf(locks[0]).find(expectedFunction) != std::string::npos);
    REQUIRE(siteOf(files[0]).find(expectedFunction) != std::string::npos);

    // And the allocation says how big it was, because "it allocated" and "it
    // allocated 32 bytes" are different amounts of help.
    REQUIRE(allocations[0].bytes >= 32);
}

TEST_CASE("R25 s1: the second allocation in a scope is seen, so the armed flag is restored",
          "[r25][r25_sitting1][rt]") {
    char* first = nullptr;
    char* second = nullptr;

    RtCapture capture;
    twoAllocationsInOneArmedScope(&first, &second);
    delete[] first;
    delete[] second;

    // Two allocations were committed, so two were seen.
    //
    // NOTE, measured: this case does NOT by itself catch a return to clearing the
    // armed flag. `AllocationReport` restores the flag in its own destructor, so
    // the second allocation is reported either way. The three-class case above is
    // what goes red (3 -> 2). Kept because it is the direct statement of "every
    // violation in a block is seen", and because it would catch a regression in
    // the allocation seam's own restore.
    // `countOfKind`, not the number of records: the two allocations are the same
    // fault at the same site, so the capture folds them into one entry with a
    // count of two. Asking for the record count here would assert 1 and pass for
    // the wrong reason.
    REQUIRE(capture.count() == 2);
    REQUIRE(capture.countOfKind(RtViolationKind::kAllocation) == 2);
}

TEST_CASE("R25 s1: an unarmed thread doing the same three things reports nothing",
          "[r25][r25_sitting1][rt]") {
    juce::SpinLock lock;

    RtCapture capture;
    char* allocated = theSameThreeThingsUnarmed(lock);
    delete[] allocated;

    REQUIRE(capture.count() == 0);
}

TEST_CASE("R25 s1: a real filesystem call behind the seam is reported as file I/O",
          "[r25][r25_sitting1][rt]") {
    RtCapture capture;
    {
        ScopedRealTimeTripwire armed;
        (void)announcedFileTouchThatReallyReadsTheDisk();
    }

    const auto files = recordsOfKind(capture, RtViolationKind::kFileIo);
    REQUIRE(files.size() >= 1);
    REQUIRE(siteOf(files[0]).find("announcedFileTouchThatReallyReadsTheDisk") != std::string::npos);
}

TEST_CASE("R25 s1: violations reach a consumer through the ring, not through a log file",
          "[r25][r25_sitting1][rt]") {
    juce::SpinLock lock;

    rtResetViolations();
    const std::uint64_t before = rtViolationCount();

    RtCapture capture;
    char* allocated = oneArmedScopeDoingAllThreeForbiddenThings(lock);
    delete[] allocated;

    REQUIRE(rtViolationCount() == before + 3);

    // The same three records are drainable by a consumer that never touched the
    // handler, which is how the reporter thread reads them off the audio thread.
    int drained = 0;
    RtViolationRecord record;
    while (rtDrainViolation(record)) ++drained;
    REQUIRE(drained >= 3);
}

#endif // TOCCO_RT_VERIFY_AVAILABLE

TEST_CASE("R25 s1: the build defaults to having the tripwire, and refuses to hide it",
          "[r25][r25_sitting1]") {
    juce::File cmake = repoRoot().getChildFile("CMakeLists.txt");
    REQUIRE(cmake.existsAsFile());
    const juce::String text = cmake.loadFileAsString();

    // Round 28's finding was one word: the option defaulted OFF, so the shipped
    // build had no tripwire at all while every document said it did.
    REQUIRE(text.contains("option(TOCCO_RT_VERIFY \"Enable Real-Time Tripwire verification in Release builds\" ON)"));

    // And a build directory configured before that change keeps the old OFF in
    // its cache and says nothing, which would reproduce the same silence. It has
    // to become a message.
    REQUIRE(text.contains("TOCCO_ALLOW_RT_VERIFY_OFF"));
    REQUIRE(text.contains("FATAL_ERROR"));
}
