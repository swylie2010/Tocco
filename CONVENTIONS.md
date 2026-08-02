# MusiqueBox Coding Conventions & Standards

This document establishes the strict, non-negotiable coding conventions and architectural principles for MusiqueBox. Every developer and AI agent contributing to this repository must follow these rules.

---

## 1. Threading & Concurrency (Real-Time Audio Safety)

MusiqueBox is built on a **Triple-Thread Architecture**:
1.  **Audio Thread:** Executes the DSP code (JUCE `processBlock`). Real-time critical (< 5ms).
2.  **Main/UI Thread:** Manages authoritative state, GUI rendering, and Command dispatching.
3.  **MCP/AI Thread:** Embeds the Model Context Protocol JSON-RPC standard.

### Audio Thread Rules
The Audio Thread must be completely deterministic. Violations will result in priority inversion or audio drops (glitches).
*   **NO LOCKS:** Never use `std::mutex`, `std::shared_mutex`, `std::unique_lock`, or any standard blocking primitive in code executed by the Audio Thread.
*   **NO HEAP ALLOCATIONS:** Never call `new`, `delete`, `malloc`, `free`, or perform operations that resize STL containers (e.g., `std::vector::push_back`, `std::string` concatenation) in the Audio callback.
*   **NO I/O or SYSTEM CALLS:** Never read/write files, write to sockets, or perform console logging (e.g., `std::cout`, `DBG` macros) on the Audio Thread.
*   **Lock-Free Communication:** Communicate across thread boundaries *only* using lock-free Single-Producer Single-Consumer (SPSC) ring buffers (`common/LockFreeQueue.h`) or atomic types (`std::atomic`).
*   **Safe Deallocation (Reclamation Queue):** When the Audio Thread swaps a pointer using double-buffering, it must not delete the old pointer. Instead, it must push the old pointer back to the Main Thread via a reclamation queue to be deleted safely on the soft-real-time thread.

---

## 2. The Command Pattern (Command-First Rule)

*   **No Direct Mutation:** The AI agent and the GUI are strictly prohibited from directly modifying the application's C++ object graph or track variables.
*   **Unified Path:** Every state-altering action must be reified into a `Command` object deriving from the abstract base class `Command` (with `execute()` and `undo()` virtual methods).
*   **GUI & AI Parity:** The user moving a volume fader on screen and the AI calling an MCP tool to set track volume run the *identical* C++ `Command` execution path.
*   **Command-First Development:** Implement the state models, concrete command structs, and their corresponding unit tests *before* writing any GUI panels or exposing them as MCP tools.

---

## 3. General Code Quality Constraints (Banshee Standards)

*   **Max Function Length:** No function or method may exceed **25 lines of code** (excluding comments/whitespace). If a function grows past this, it must be modularized and extracted.
*   **Separation of Concerns:** Keep core DSP logic (`engine/`), data structures/state (`state/`), and presentation/GUI (`ui/`) strictly decoupled.
*   **Step-by-Step Thinking:** Prior to writing or modifying C++ code, write out the edge cases, thread safety parameters, and security implications in your thinking.
*   **Try/Catch Hardening:** Wrap all external library calls, VST3 scans, and file I/O operations in explicit `try/catch` blocks. Surfaced failures must be informative and return structured `{status, reason, detail}` descriptions rather than failing silently or rendering blank states.
*   **No Fabricated Fallbacks:** Do not inject placeholder data to mask errors. An honest empty state is preferred over plausible fake data.

---

## 4. Documentation & Clarity (The "15-Year-Old" Standard)

*   **Top-of-File Architecture Blocks:** Every major file must begin with a prose comment block describing the class's purpose and how it interacts with other modules.
*   **Standard Docstrings:** Every class and function must carry docstrings defining inputs, outputs, and any side effects (e.g., thread interaction, allocation behavior).
*   **Why-Comments:** Inline comments must be written in simple, logical language that a 15-year-old could follow. Do not comment *what* the code does (the code should be self-documenting); comment **WHY the line exists**.

---

## 5. Testing Standards (E2E Test Stream Draining & Release build Gating)

*   **E2E Subprocess Stream Draining:** When orchestrating E2E integration tests using external runners (e.g. Python subprocesses), never use raw blocking `.stdout.readline()` or `.stderr.readline()` directly. Always stream standard input/output through an asynchronous, non-blocking queue handler (such as a threaded `StreamQueue`) to prevent OS pipe-buffer deadlock hangs.
*   **Release Build Gating:** Keep all mock/testing plugins and testing-only GUI configurations strictly partitioned from the production Release code using compile-time `#ifdef TOCCO_TESTING` gates.
*   **Persistent Cache Memory Scrubbing:** If a production Release build loads a persistent scanned plugin XML or local config cache generated during a Debug test run, the engine must actively scrub and delete all mock/test records from memory immediately at startup to ensure no mock resources leak into the production UI/engine.

---

## 6. Session Run Hygiene (One Door: `run.ps1`)

Added 2026-08-02 because coding sessions were hanging nearly every run — silent freezes with no error. The causes are deterministic (pipe-buffer deadlocks, RAM-exhausted parallel builds, zombie processes locking the .exe, GUI launches that never return), so the fix is mechanical, not mnemonic: it lives in a wrapper script, not in anyone's memory.

*   **Every build, test, or long-running command in this repo is executed through `run.ps1`.** Not `cmake` raw, not `unit_tests.exe` raw, not `run_tests.ps1` raw:
    *   `.\run.ps1 cmake --build build --config Debug`
    *   `.\run.ps1 build\Debug\unit_tests.exe -w NoAssertions`
    *   `.\run.ps1 -TimeoutMinutes 60 powershell -File run_tests.ps1`
    *   `.\run.ps1 -TimeoutMinutes 90 powershell -File run_tests.ps1 -Asan`
*   **What the door does for you, automatically:** runs `preflight.ps1` (kills stale `Tocco.exe`/`unit_tests.exe`/e2e python, verifies no build output is file-locked, checks RAM headroom); redirects ALL output to `logs\<timestamp>-run.log` so pipe deadlock is impossible; caps build parallelism via `CMAKE_BUILD_PARALLEL_LEVEL=4` so the machine cannot swap-spiral; enforces a hard timeout (default 20 min — pass `-TimeoutMinutes` for long jobs like ASan) and kills the whole process tree on expiry, exit code 124.
*   **Never launch the GUI (`Tocco.exe`) from an agent shell and wait on it.** A windowed app never "finishes"; the run hangs by design, not by bug. `run.ps1` refuses this outright. Agent-driven app work uses the headless/MCP mode.
*   **When a run fails or times out, read the log file it names** — the answer is in the last lines of the log, not in rerunning the same command harder.
*   **`logs/` is scratch:** it belongs in `.gitignore` and is never committed.
*   One-time machine setup (human task, done once, big payoff): add a Windows Defender real-time-scan exclusion for this repo folder — freshly built unsigned .exes otherwise get stalled by scanning on every first launch.
