#include "engine/SharedMediaShelf.h"
#include "engine/DiskRender.h"

namespace {
/** Version first, so two versions of one path are simply two different entries. */
std::string decodedKey(const std::string& path, const std::string& revision) {
    return revision + "|" + path;
}
constexpr int kPruneEveryOffers = 64; // keeps dead entries from piling up in a long session
} // namespace

SharedMediaShelf& SharedMediaShelf::instance() {
    static SharedMediaShelf shelf;
    return shelf;
}

SharedMediaShelf::Decoded SharedMediaShelf::findDecoded(const std::string& path, const std::string& revision) {
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mDecoded.find(decodedKey(path, revision));
    if (it == mDecoded.end()) return {};
    auto held = it->second.buffer.lock();
    if (!held) { mDecoded.erase(it); return {}; } // its last player let go of it
    ++mHits;
    return {std::move(held), it->second.sampleRate};
}

void SharedMediaShelf::offerDecoded(const std::string& path, const std::string& revision,
                                    const std::shared_ptr<Buffer>& buffer, double sampleRate) {
    if (!buffer || path.empty()) return;
    std::lock_guard<std::mutex> lock(mMutex);
    mDecoded[decodedKey(path, revision)] = {buffer, sampleRate};
    if (++mOffersSincePrune >= kPruneEveryOffers) pruneLocked();
}

std::shared_ptr<SharedMediaShelf::Buffer> SharedMediaShelf::findDerived(const std::string& key,
                                                                        const std::shared_ptr<Buffer>& source) {
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mDerived.find(key);
    if (it == mDerived.end()) return nullptr;
    auto result = it->second.result.lock();
    if (!result) { mDerived.erase(it); return nullptr; }
    // Same key from a DIFFERENT decoded buffer means a different recording: not a match.
    // Either side unknown (a streamed file): the key alone decides -- it names the version.
    if (auto from = it->second.source.lock(); source && from && from != source) return nullptr;
    ++mHits;
    return result;
}

void SharedMediaShelf::offerDerived(const std::string& key, const std::shared_ptr<Buffer>& source,
                                    const std::shared_ptr<Buffer>& result) {
    if (!result || key.empty()) return;
    std::lock_guard<std::mutex> lock(mMutex);
    mDerived[key] = {source, result};
    if (++mOffersSincePrune >= kPruneEveryOffers) pruneLocked();
}

std::shared_ptr<MusiqueBox::DiskRender> SharedMediaShelf::findOnDisk(const std::string& key) {
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mOnDisk.find(key);
    if (it == mOnDisk.end()) return nullptr;
    auto render = it->second.lock();
    if (!render) { mOnDisk.erase(it); return nullptr; }
    ++mHits;
    return render;
}

void SharedMediaShelf::offerOnDisk(const std::string& key, const std::shared_ptr<MusiqueBox::DiskRender>& render) {
    if (!render || key.empty()) return;
    std::lock_guard<std::mutex> lock(mMutex);
    mOnDisk[key] = render;
    if (++mOffersSincePrune >= kPruneEveryOffers) pruneLocked();
}

void SharedMediaShelf::pruneLocked() {
    mOffersSincePrune = 0;
    for (auto it = mDecoded.begin(); it != mDecoded.end();)
        it = it->second.buffer.expired() ? mDecoded.erase(it) : std::next(it);
    for (auto it = mDerived.begin(); it != mDerived.end();)
        it = it->second.result.expired() ? mDerived.erase(it) : std::next(it);
    for (auto it = mOnDisk.begin(); it != mOnDisk.end();)
        it = it->second.expired() ? mOnDisk.erase(it) : std::next(it);
}

int SharedMediaShelf::hitsForTesting() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mHits;
}

void SharedMediaShelf::resetHitsForTesting() {
    std::lock_guard<std::mutex> lock(mMutex);
    mHits = 0;
}
