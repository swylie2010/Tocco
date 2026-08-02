#pragma once
#include <atomic>

namespace MusiqueBox {

template <typename T, size_t Size = 256>
class LockFreeQueue {
public:
    LockFreeQueue() : mWriteIndex(0), mReadIndex(0) {}

    bool push(const T& item) {
        size_t writeIdx = mWriteIndex.load(std::memory_order_relaxed);
        size_t readIdx = mReadIndex.load(std::memory_order_acquire);

        if ((writeIdx + 1) % Size == readIdx) {
            return false; // Queue full
        }

        mBuffer[writeIdx] = item;
        mWriteIndex.store((writeIdx + 1) % Size, std::memory_order_release);
        return true;
    }

    bool pop(T& item) {
        size_t readIdx = mReadIndex.load(std::memory_order_relaxed);
        size_t writeIdx = mWriteIndex.load(std::memory_order_acquire);

        if (readIdx == writeIdx) {
            return false; // Queue empty
        }

        item = mBuffer[readIdx];
        mReadIndex.store((readIdx + 1) % Size, std::memory_order_release);
        return true;
    }

    bool isEmpty() const {
        return mReadIndex.load(std::memory_order_acquire) == mWriteIndex.load(std::memory_order_acquire);
    }

    size_t size() const {
        size_t w = mWriteIndex.load(std::memory_order_acquire);
        size_t r = mReadIndex.load(std::memory_order_acquire);
        if (w >= r) return w - r;
        return Size - (r - w);
    }

private:
    T mBuffer[Size];
    std::atomic<size_t> mWriteIndex;
    std::atomic<size_t> mReadIndex;
};

} // namespace MusiqueBox
