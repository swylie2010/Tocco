/**
 * InstanceLock -- "is a Tocco already using this IPC folder?" answered by the operating
 * system instead of by the age of a file.
 *
 * WHY (R33 #1/#2, the 0.1.1 stress test): the connector used to decide "Tocco is not open"
 * when gui_alive.json was more than 5 s old. A Tocco busy rendering for a minute let the file
 * go stale, so the connector started a SECOND Tocco, which then rewrote the IPC token and
 * took the AI's calls away from the real window. A named mutex is held for exactly as long
 * as the owning process is alive -- busy or not -- and Windows releases it when the process
 * dies, so a crash never leaves Tocco locked out.
 *
 * One lock per IPC folder (the name is a hash of its full path), so test copies that use
 * their own TOCCO_APP_DATA_ROOT never collide with each other or with Sowily's Tocco.
 */
#pragma once

#include <juce_core/juce_core.h>

namespace MusiqueBox {

/** The operating-system name of the lock for one IPC folder. Pure; no side effects. */
juce::String instanceLockName(const juce::File& ipcDir);

/** True while some live process holds the lock for `ipcDir`. Side effects: none. */
bool instanceLockHeld(const juce::File& ipcDir);

/** Owns the lock for one IPC folder for as long as the object lives. */
class InstanceLock {
public:
    /** Tries to take the lock. Check owns() afterwards; never blocks. */
    explicit InstanceLock(const juce::File& ipcDir);
    ~InstanceLock();
    InstanceLock(const InstanceLock&) = delete;
    InstanceLock& operator=(const InstanceLock&) = delete;

    /** True when THIS process holds the lock (no other Tocco had it). */
    bool owns() const { return mOwns; }

private:
    void* mHandle{nullptr};
    bool mOwns{false};
};

} // namespace MusiqueBox
