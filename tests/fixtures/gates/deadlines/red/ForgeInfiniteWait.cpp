// R24 fixture: an unbounded wait, for check_deadlines.py to refuse.
//
// Rule 23 exists because Tocco froze silently dozens of times in its first year,
// and every freeze looked like a new situation. This file is the shape, alone.
// Expected: REFUSED, "infinite-wait".

void forgeWaitForever(void* handle)
{
    WaitForSingleObject(handle, INFINITE);
}
