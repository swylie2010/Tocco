/*
 * ConnectorChannel.cpp -- see ConnectorChannel.h for how the connector, the window and the
 * per-connection folder fit together.
 */
#include "ConnectorChannel.h"

#include <common/InstanceLock.h>

#include <thread>
#include <chrono>

namespace MusiqueBox {
namespace {
constexpr double kHeartbeatFreshSeconds = 5.0;  // the window rewrites it every ~1 s
constexpr int kPollMs = 10;                      // short sleeps keep a reply's wait small
constexpr int kSlotWaitMs = 5000;                // the window collects a request within ~100 ms
}

juce::String makeConnectionId() {
    static const char* kAlphabet = "abcdefghijklmnopqrstuvwxyz0123456789";
    juce::Random random;  // seeded from the clock and process: two connectors never share one
    juce::String id;
    for (int i = 0; i < 24; ++i) id += juce::String::charToString(kAlphabet[random.nextInt(36)]);
    return id;
}

ConnectorChannel::ConnectorChannel(juce::File ipcDir) : mIpcDir(std::move(ipcDir)) {
    // The folder may be made before any window exists; the window finds it when it starts.
    mFolder = mIpcDir.getChildFile("conn").getChildFile(makeConnectionId());
    mFolder.createDirectory();
}

ConnectorChannel::~ConnectorChannel() {
    // Only our own two files, then our own (now empty) folder: never a recursive delete,
    // so a mistake in a path can never take anything else with it.
    mFolder.getChildFile("request.json").deleteFile();
    mFolder.getChildFile("request.json.tmp").deleteFile();
    mFolder.getChildFile("response.json").deleteFile();
    mFolder.deleteFile();
}

juce::String ConnectorChannel::readToken() const {
    return mIpcDir.getChildFile("token").loadFileAsString().trim();
}

bool ConnectorChannel::windowAlive(std::string& why) const {
    const juce::File beat = mIpcDir.getChildFile("gui_alive.json");
    const juce::var parsed = juce::JSON::parse(beat.loadFileAsString());
    const double stamped = static_cast<double>(parsed["timestamp_unix"]);
    const double age = juce::Time::getCurrentTime().toMilliseconds() / 1000.0 - stamped;
    const bool beatFresh = beat.existsAsFile() && stamped > 0.0 && age <= kHeartbeatFreshSeconds;
    // R33 #1: the operating system's answer comes first. A Tocco busy with a long job holds
    // its lock however late its heartbeat is, and must never be mistaken for a closed one.
    if (!instanceLockHeld(mIpcDir) && !beatFresh) {
        why = "Tocco is not open.";
        return false;
    }
    if (readToken().isEmpty()) {
        why = "Tocco is still starting up.";
        return false;
    }
    return true;
}

bool ConnectorChannel::waitForEmptySlot() const {
    // One request file at a time: if the window has not picked up the last message yet
    // (it looks every 100 ms), wait for it rather than overwrite it.
    const juce::File req = mFolder.getChildFile("request.json");
    for (int waited = 0; req.existsAsFile() && waited < kSlotWaitMs; waited += kPollMs)
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
    return !req.existsAsFile();
}

bool ConnectorChannel::writeRequest(const juce::var& message, std::string& error) {
    if (!waitForEmptySlot()) {
        error = "Tocco has not picked up the previous message after "
              + std::to_string(kSlotWaitMs / 1000) + " seconds.";
        return false;
    }
    juce::var stamped = message.clone();
    if (auto* obj = stamped.getDynamicObject()) obj->setProperty("token", readToken());
    const juce::File tmp = mFolder.getChildFile("request.json.tmp");
    const juce::File req = mFolder.getChildFile("request.json");
    // Write aside, then move into place in one step, so the window never reads half a file.
    if (!mFolder.createDirectory() || !tmp.replaceWithText(juce::JSON::toString(stamped, true))
        || !tmp.moveFileTo(req)) {
        error = "Could not write to Tocco's connection folder " + mFolder.getFullPathName().toStdString() + ".";
        return false;
    }
    return true;
}

juce::var ConnectorChannel::awaitResponse(const juce::var& id, int timeoutMs, std::string& error) {
    const juce::File resp = mFolder.getChildFile("response.json");
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
    while (juce::Time::getMillisecondCounter() < deadline) {
        if (resp.existsAsFile()) {
            const juce::var reply = juce::JSON::parse(resp.loadFileAsString());
            // A file still being written parses as void: wait for the whole of it.
            if (reply.isObject() && reply["id"] == id) {
                resp.deleteFile();
                return reply;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
    }
    error = "Tocco did not answer within " + std::to_string(timeoutMs / 1000) + " seconds.";
    return {};
}

juce::var ConnectorChannel::relay(const juce::var& request, int timeoutMs, std::string& error) {
    mFolder.getChildFile("response.json").deleteFile();  // a reply left by an abandoned wait
    if (!writeRequest(request, error)) return {};
    juce::var reply = awaitResponse(request["id"], timeoutMs, error);
    if (reply.isVoid()) mFolder.getChildFile("request.json").deleteFile();  // never answer it late
    return reply;
}

void ConnectorChannel::post(const juce::var& notification) {
    std::string ignored;  // a notification has no reply; a lost one is harmless
    writeRequest(notification, ignored);
}

} // namespace MusiqueBox
