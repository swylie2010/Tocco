/*
 * InstanceLock.cpp -- see InstanceLock.h for why a mutex and not a heartbeat age.
 */
#include "InstanceLock.h"

#if JUCE_WINDOWS
#include <windows.h>
#endif

namespace MusiqueBox {

juce::String instanceLockName(const juce::File& ipcDir) {
    // Windows paths are case-insensitive: "C:\Users" and "c:\users" are one folder, one lock.
    const juce::String key = ipcDir.getFullPathName().toLowerCase();
    return "Local\\Tocco-ipc-" + juce::String::toHexString(key.hashCode64());
}

bool instanceLockHeld(const juce::File& ipcDir) {
#if JUCE_WINDOWS
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, instanceLockName(ipcDir).toWideCharPointer());
    if (h == nullptr) return false;  // nobody created it, or its owner has exited
    CloseHandle(h);
    return true;
#else
    juce::ignoreUnused(ipcDir);
    return false;
#endif
}

InstanceLock::InstanceLock(const juce::File& ipcDir) {
#if JUCE_WINDOWS
    HANDLE h = CreateMutexW(nullptr, FALSE, instanceLockName(ipcDir).toWideCharPointer());
    const DWORD err = GetLastError();
    if (h == nullptr) return;  // could not even ask: behave as "not ours", never as "ours"
    if (err == ERROR_ALREADY_EXISTS) {  // another live process made it first
        CloseHandle(h);
        return;
    }
    mHandle = h;
    mOwns = true;
#else
    juce::ignoreUnused(ipcDir);
    mOwns = true;
#endif
}

InstanceLock::~InstanceLock() {
#if JUCE_WINDOWS
    if (mHandle != nullptr) CloseHandle(static_cast<HANDLE>(mHandle));
#endif
}

} // namespace MusiqueBox
