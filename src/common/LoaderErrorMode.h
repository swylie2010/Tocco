/*
 * LoaderErrorMode.h -- F72 qualification find: no Windows "Bad Image" box, ever.
 *
 * WHY. When Tocco loads a plugin file that is damaged, or is not a program at all, Windows by
 * default stops and shows a system message box ("... is either not designed to run on Windows or
 * it contains an error") and WAITS for someone to click OK. Under a plugin scan, in the headless
 * agent mode, or in the test suite, nobody can see that box, so the whole program froze. F72's
 * Debug suite hung for ten minutes on exactly that (an F71 test hands the CLAP loader a text file
 * called invalid.clap). With this mode set the load simply fails, and Tocco reports it in its own
 * words ("Cannot load CLAP library: ..."), as it already does for every other load failure.
 *
 * WHAT IT DOES NOT CHANGE. Crash reporting (WER dumps) is untouched: only the "critical error"
 * and "cannot open file" boxes are turned off, not the crash dialog.
 *
 * Call once, at the very start of main, in every Tocco executable.
 */
#pragma once

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace MusiqueBox {

inline void suppressLoaderErrorBoxes() {
#if defined(_WIN32)
    SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#endif
}

} // namespace MusiqueBox
