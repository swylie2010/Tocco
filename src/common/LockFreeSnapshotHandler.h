#pragma once
#include <common/LockFreeQueue.h>
#include <atomic>
#include <juce_core/juce_core.h>

namespace MusiqueBox {

template <typename T>
class LockFreeSnapshotHandler {
public:
    LockFreeSnapshotHandler() : mCurrentAudioSnapshot(nullptr), mLatestPublishedSnapshot(nullptr), mNumRetireOverflow(0) {}

    ~LockFreeSnapshotHandler() {
        T* ptr = nullptr;
        while (mIncomingQueue.pop(ptr)) {
            delete ptr;
        }
        while (mRetireQueue.pop(ptr)) {
            delete ptr;
        }
        for (int i = 0; i < mNumRetireOverflow; ++i) {
            if (mRetireOverflow[i] != nullptr) {
                delete mRetireOverflow[i];
            }
        }
        const T* current = mCurrentAudioSnapshot.load(std::memory_order_relaxed);
        if (current != nullptr) {
            delete const_cast<T*>(current);
        }
    }

    // Main/MCP threads: publish a new snapshot safely across multiple threads
    bool publish(T* newSnapshot) {
        if (newSnapshot == nullptr) return false;
        
        const juce::ScopedLock sl(mPublishLock);
        bool success = false;
        if (mIncomingQueue.push(newSnapshot)) {
            mLatestPublishedSnapshot.store(newSnapshot, std::memory_order_release);
            success = true;
        } else {
            delete newSnapshot;
        }
        
        reclaimInternal();
        return success;
    }

    // Main thread: reclaim/delete retired snapshots
    void reclaim() {
        const juce::ScopedLock sl(mPublishLock);
        reclaimInternal();
    }

    // Audio thread: adopt the latest snapshot, returning the current one
    const T* updateAndGet() {
        // Try to push previously overflowed retire pointers
        int remaining = 0;
        for (int i = 0; i < mNumRetireOverflow; ++i) {
            if (mRetireQueue.push(mRetireOverflow[i])) {
                mRetireOverflow[i] = nullptr;
            } else {
                mRetireOverflow[remaining++] = mRetireOverflow[i];
            }
        }
        mNumRetireOverflow = remaining;

        T* next = nullptr;
        T* latest = nullptr;
        int poppedCount = 0;
        while (mIncomingQueue.pop(next)) {
            poppedCount++;
            if (latest != nullptr) {
                if (!mRetireQueue.push(latest)) {
                    if (mNumRetireOverflow < 16) {
                        mRetireOverflow[mNumRetireOverflow++] = latest;
                    } else {
                        mNumLeakedSnapshots.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            latest = next;
        }
        
        if (latest != nullptr) {
            const T* current = mCurrentAudioSnapshot.load(std::memory_order_relaxed);
            if (current != nullptr) {
                T* currentPtr = const_cast<T*>(current);
                if (!mRetireQueue.push(currentPtr)) {
                    if (mNumRetireOverflow < 16) {
                        mRetireOverflow[mNumRetireOverflow++] = currentPtr;
                    } else {
                        mNumLeakedSnapshots.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            mCurrentAudioSnapshot.store(latest, std::memory_order_release);
        }
        return mCurrentAudioSnapshot.load(std::memory_order_acquire);
    }

    // Audio thread: get the current adopted snapshot
    const T* get() const {
        return mCurrentAudioSnapshot.load(std::memory_order_acquire);
    }

    // Main/MCP thread: get the latest published snapshot
    const T* getLatest() const {
        T* latest = mLatestPublishedSnapshot.load(std::memory_order_acquire);
        return latest != nullptr ? latest : mCurrentAudioSnapshot.load(std::memory_order_acquire);
    }

    size_t getRetireQueueSize() const {
        return mRetireQueue.size();
    }

    int getNumLeakedSnapshots() const {
        return mNumLeakedSnapshots.load(std::memory_order_relaxed);
    }

private:
    void reclaimInternal() {
        T* retired = nullptr;
        while (mRetireQueue.pop(retired)) {
            delete retired;
        }
    }

    LockFreeQueue<T*, 128> mIncomingQueue;
    LockFreeQueue<T*, 128> mRetireQueue;
    std::atomic<const T*> mCurrentAudioSnapshot;
    std::atomic<T*> mLatestPublishedSnapshot;
    
    juce::CriticalSection mPublishLock;
    
    // Audio thread retire overflow buffer
    T* mRetireOverflow[16];
    std::atomic<int> mNumRetireOverflow;
    std::atomic<int> mNumLeakedSnapshots{0};
};

} // namespace MusiqueBox
