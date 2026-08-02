/**
 * ShadowStateBuffer provides thread-safe, race-free double-buffered
 * transport of the Shadow State JSON from Main to the AI Thread.
 */
#pragma once
#include <string>
#include <memory>
#include <mutex>

namespace MusiqueBox {

class ShadowStateBuffer {
public:
    ShadowStateBuffer() : mCurrentState(std::make_shared<std::string>("{}")) {}
    ~ShadowStateBuffer() = default;

    void updateState(std::string newState) {
        std::lock_guard<std::mutex> lock(mMutex);
        mCurrentState = std::make_shared<std::string>(std::move(newState));
    }

    std::shared_ptr<const std::string> readState() const {
        std::lock_guard<std::mutex> lock(mMutex);
        return mCurrentState;
    }

private:
    mutable std::mutex mMutex;
    std::shared_ptr<std::string> mCurrentState;
};

} // namespace MusiqueBox
