// test_r27_sitting3_door_fixtures.cpp -- two cases that BREAK ON PURPOSE, so the
// thing that counts the suite can be watched failing.
//
// COST (Rule 28): constructs nothing, opens nothing, renders nothing. Both cases are
// HIDDEN (the "." tag prefix), so they never run in a normal suite and add 0.000 s to
// it. They exist only to be selected by name from tests/door/test_run_suite.ps1.
//
// WHY THEY EXIST. RUNWAY's fourteenth question: "show me the gate FAILING." A gate you
// have only ever seen say yes is indistinguishable from exit(0), and the gate here --
// tools/run_suite.ps1's "SUITE: executed N of M registered" line -- is the one instrument
// that stands between this project and another two days of a suite that runs 286 of 595
// and prints a clean-looking summary. So the door fixture needs a case that really kills
// its process and a case that really never returns, and it has to see the count line say
// so, with the shard named.
//
// These are NOT a description of a crash. A test that pretended -- setting a flag, or
// throwing -- would prove only that PowerShell can read a flag. The suite's real failure
// mode is a process that stops early, and the only way to prove the counter survives it
// is to stop early.
//
// EACH BREAKING CASE IS FOLLOWED BY CASES THAT WOULD HAVE PASSED, and that is the whole
// point of the fixture. Measured while building this: a lone crashing case proves
// nothing, because Catch2's fatal-condition handler CATCHES the SIGSEGV, marks that case
// failed, prints a complete-looking summary, and only then lets the process die with
// 0xC0000005. The count line read "executed 1 of 1 registered; 0 did not run" over a
// process that had been killed -- the exact sentence R27 exists to make impossible. The
// followers are the 309 cases of 2026-09-02, in miniature: they are registered, they
// would pass, and the crash means they never run.
//
//   pwsh -File tools\run_suite.ps1 -TestSpec "[r27_door_crash]" -ShardCount 1
//   pwsh -File tests\door\test_run_suite.ps1
//
// DO NOT REMOVE THE "." FROM EITHER TAG. Without it these run in every suite, and the
// suite stops being able to finish -- which is the exact defect R27 exists to repair.

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <thread>

// Dies with an access violation (0xC0000005) partway through its process, exactly as
// the MainComponent destructor fault did on 2026-09-03: no Catch2 summary is printed,
// so anything counting cases from the summary counts nothing at all.
TEST_CASE("R27 s3 DOOR FIXTURE: this case kills its own process on purpose", "[.r27_door_crash]")
{
    // Volatile through a volatile pointer so no compiler in any configuration is
    // entitled to fold this away, and so /O2 cannot decide the store is dead.
    volatile int* nowhere = nullptr;
    *nowhere = 1;

    FAIL("unreachable: the store above must have killed the process");
}

// Three cases that would pass, declared AFTER the crash so `--order decl` puts them
// behind it. If the counter is working they are reported as never run; if it is not,
// they vanish silently, which is the defect.
TEST_CASE("R27 s3 DOOR FIXTURE: behind the crash, 1 of 3", "[.r27_door_crash]") { SUCCEED(); }
TEST_CASE("R27 s3 DOOR FIXTURE: behind the crash, 2 of 3", "[.r27_door_crash]") { SUCCEED(); }
TEST_CASE("R27 s3 DOOR FIXTURE: behind the crash, 3 of 3", "[.r27_door_crash]") { SUCCEED(); }

// Never returns inside the door's patience. The door fixture runs the suite with a
// shard timeout of a few seconds, so this is a hang from run_suite.ps1's point of view
// without costing anyone half a minute.
TEST_CASE("R27 s3 DOOR FIXTURE: this case never returns on purpose", "[.r27_door_hang]")
{
    std::this_thread::sleep_for(std::chrono::seconds(30));

    FAIL("unreachable within the door's timeout: the sleep above must have outlasted it");
}

TEST_CASE("R27 s3 DOOR FIXTURE: behind the hang, 1 of 3", "[.r27_door_hang]") { SUCCEED(); }
TEST_CASE("R27 s3 DOOR FIXTURE: behind the hang, 2 of 3", "[.r27_door_hang]") { SUCCEED(); }
TEST_CASE("R27 s3 DOOR FIXTURE: behind the hang, 3 of 3", "[.r27_door_hang]") { SUCCEED(); }
