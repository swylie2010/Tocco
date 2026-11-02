# Reporting a problem

A precise report is the most useful thing anyone outside the project can give Tocco. The
template `.github/ISSUE_TEMPLATE/bug_report.md` asks for the same things as this page.

## What makes a report useful

1. **What you did**, as steps someone else can repeat: "New from Template > Acoustic
   Song, select the Keys region, Region menu > Explore musical options > Turn the tune,
   Find options". The smallest song that shows it is better than the real one.
2. **What you expected, and what happened instead**, in your own words. If a message
   appeared, copy its exact text. Tocco's refusals are written to name the cause.
3. **Which Tocco.** From a package: the `identity.json` beside it, or the ZIP's name.
   From source: `git rev-parse HEAD`.
4. **Your machine:** Windows version, audio interface and driver (Options > Audio
   Settings shows the device, sample rate and buffer size), and any plugins involved, by
   name and version.
5. **Logs.** The app log is `%APPDATA%\Tocco\logs\tocco_app.log`; error lines start with
   `ERROR:`. For a build or test problem, attach the newest `logs\*-run.log` from your
   checkout (it holds the full command, its output and its exit code) and the
   `[preflight]` lines above it.
6. **After a crash:** say whether Crash Recovery offered your work back on reopening.

## Before you attach anything

A song file can contain your own recordings and imported audio. Attach a song only if
you are happy for it to be public. A small song made only to show the problem is
better.

## Kinds of report

| Kind | Include |
|---|---|
| sound is wrong (pitch, timing, level, clicks) | the passage, what you heard, and an exported WAV of it if you can share one |
| something is unreachable or unreadable on screen | a screenshot, the window size and the display scaling |
| a build or test fails on a clean checkout | the run log, your CMake/Visual Studio/Python versions, and whether `tools/prove_clean_checkout.ps1` fails at the same step |
| an agent (MCP) call behaves differently from the window | the JSON request and response, and what the window did with the same choice |
| a style pack is refused | the checker's full list of problems (Options > Style Packs > Check without installing) |

Where to send it: the issue tracker of the repository you got Tocco from. As of
2026-10-29 the original repository (github.com/swylie2010/Tocco) is private; opening it
to the public is the owner's decision.
