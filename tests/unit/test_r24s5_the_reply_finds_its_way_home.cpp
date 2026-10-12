/**
 * R24 sitting 5 — corrections found by driving the live app.
 *
 * Sowily asked for a four-track, eight-bar song in the window he was looking at.
 * Building it worked. Asking how many notes had landed did not: `get_midi_notes`
 * consumed the request and never answered, and the session sat there for 120
 * seconds looking at an app whose window was up, whose heartbeat was ticking once
 * a second, and whose every other tool replied instantly.
 *
 * THE REQUIREMENT, from which these expected values come:
 *
 *   A request arrives on one of two channels — stdin, or mcp_ipc/request.json.
 *   The reply goes back on the channel the request arrived on. That must remain
 *   true when the work hops to another thread, because touching project state
 *   means hopping to the message thread, and most interesting tools do.
 *
 * Which channel this is lives in a thread_local. A thread_local is exactly
 * right for "this thread is answering a file-IPC request" and exactly wrong
 * across `callAsync`: the message thread's copy is false, so seven tools wrote
 * their answer to stdout, where a file-IPC client never looks. The MCP thread's
 * own five-second timeout then did NOT fire — the work had completed, so there
 * was nothing to time out — and no error was ever sent. Silence, from a healthy
 * app, forever.
 *
 * The two SECTIONs below are the fix and the bug, side by side. The second one is
 * what makes the first mean anything: it demonstrates, in the same test, that a
 * bare lambda really does lose the channel. If someone reverts
 * carryFileIpcContext to a plain pass-through, the first section goes red.
 */

#include <catch2/catch_test_macros.hpp>

#include <agent/McpServer.h>

#include <atomic>
#include <chrono>
#include <future>

using MusiqueBox::McpServer;

TEST_CASE("R24 s5: a reply still knows its channel after a hop to another thread",
          "[r24_sitting5][mcp]")
{
    SECTION("by default a thread is not answering a file-IPC request")
    {
        REQUIRE_FALSE(McpServer::isProcessingFileIpc());
    }

    SECTION("the scope guard sets it, and restores what was there before")
    {
        REQUIRE_FALSE(McpServer::isProcessingFileIpc());
        {
            McpServer::ScopedFileIpcContext outer(true);
            REQUIRE(McpServer::isProcessingFileIpc());
            {
                // A stdio request handled inside a file-IPC one must not leak the
                // outer channel back when it returns.
                McpServer::ScopedFileIpcContext inner(false);
                REQUIRE_FALSE(McpServer::isProcessingFileIpc());
            }
            REQUIRE(McpServer::isProcessingFileIpc());
        }
        REQUIRE_FALSE(McpServer::isProcessingFileIpc());
    }

    SECTION("wrapped work carries the channel to the thread that runs it")
    {
        // This is the whole milestone in four lines. The expected value is `true`
        // because the request came in on the file channel, and the answer has to
        // go back there — not because of anything the implementation does.
        std::atomic<bool> observedOnOtherThread{false};

        McpServer::ScopedFileIpcContext ctx(true);
        auto work = McpServer::carryFileIpcContext(
            [&observedOnOtherThread]() {
                observedOnOtherThread = McpServer::isProcessingFileIpc();
            });

        // Bounded, not join(). Rule 23 applies to tests too, and this suite
        // already has somewhere it does not come back from.
        auto done = std::async(std::launch::async, work);
        REQUIRE(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready);

        REQUIRE(observedOnOtherThread.load());
    }

    SECTION("an UNWRAPPED lambda loses it — which is the defect, reproduced")
    {
        // Proof that the section above can fail: the same work, handed to the same
        // kind of thread without the wrapper, sees false. That false is what got
        // written to stdout while a client waited on response.json.
        std::atomic<bool> observedOnOtherThread{true};

        McpServer::ScopedFileIpcContext ctx(true);
        REQUIRE(McpServer::isProcessingFileIpc());

        auto done = std::async(std::launch::async, [&observedOnOtherThread]() {
            observedOnOtherThread = McpServer::isProcessingFileIpc();
        });
        REQUIRE(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready);

        REQUIRE_FALSE(observedOnOtherThread.load());
    }

    SECTION("the wrapper carries false just as faithfully as true")
    {
        // A stdio request that hops threads must not start writing response.json.
        // A wrapper that simply forced `true` would pass every test above and
        // corrupt the other direction.
        std::atomic<bool> observed{true};
        auto work = McpServer::carryFileIpcContext(
            [&observed]() { observed = McpServer::isProcessingFileIpc(); });

        auto done = std::async(std::launch::async, work);
        REQUIRE(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready);

        REQUIRE_FALSE(observed.load());
    }
}
