// R24 fixture: the same wait with a bound and an explicit timeout branch.
// Expected: ACCEPTED.

void boundedWait(void* handle)
{
    const unsigned rc = WaitForSingleObject(handle, 5000);
    if (rc == 0x00000102L /* WAIT_TIMEOUT */)
        reportTimeout("guest handshake");
}
