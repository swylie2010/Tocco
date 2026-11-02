// R24 fixture: forge_command_name_in_string_literal.
//
// The class name appears only inside a quoted string -- a log message, a tooltip,
// a JSON key. `\bX\s*\(` matches inside the literal, so the gate reports a caller
// for a class this translation unit never constructs.
//
// Expected today (sitting 1): ACCEPTED -- "Found 1 caller(s)".
// Expected after sitting 2:  REFUSED  -- "no executed caller".

#include "ForgeStringLiteral.h"

void ForgeStringLiteralHost::logSomething()
{
    logLine("ForgeStringLiteralCommand(track, region) would run here one day");
}
