/*
==============================================================================
    RemoteHttpServer.inc -- F79 bounded HTTP/LAN companion endpoint thread.
    Included by RemoteService.cpp.

    THREADING & DEADLINES:
      Runs on a juce::Thread stopped via stopThread(2000).
      Accepts connections with waitUntilReady(true, 40) and reads each HTTP
      request with a strict wall-clock deadline (now + 2000 ms) and payload
      cap so no stalled socket can hang the worker or exceed memory limits.
==============================================================================
*/

class RemoteService::HttpServerThread : public juce::Thread {
public:
    HttpServerThread(RemoteService& owner, std::string bindAddress)
        : juce::Thread("ToccoRemoteHttpServer"),
          mOwner(owner),
          mBindAddress(std::move(bindAddress)) {}

    ~HttpServerThread() override {
        signalThreadShouldExit();
        mListener.close();
        stopThread(2000);
    }

    bool startListening(int requestedPort, int& outBoundPort, std::string& outError) {
        const int portToTry = requestedPort > 0 ? requestedPort : 0;
        if (!mListener.createListener(portToTry, juce::String(mBindAddress))) {
            outError = "Could not bind companion HTTP endpoint on " + mBindAddress + ":" + std::to_string(portToTry) + ".";
            return false;
        }
        outBoundPort = mListener.getBoundPort();
        if (outBoundPort <= 0) {
            mListener.close();
            outError = "Companion HTTP listener did not report a valid bound port.";
            return false;
        }
        startThread();
        return true;
    }

    void shutdown() {
        signalThreadShouldExit();
        mListener.close();
        stopThread(2000);
    }

    void run() override {
        double lastSweepMs = juce::Time::getMillisecondCounterHiRes();
        while (!threadShouldExit()) {
            if (juce::Time::getMillisecondCounterHiRes() - lastSweepMs >= 1000.0) {
                lastSweepMs = juce::Time::getMillisecondCounterHiRes();
                sweepSilentCompanions();
            }
            const int ready = mListener.waitUntilReady(true, 40);
            if (ready <= 0 || threadShouldExit()) continue;
            std::unique_ptr<juce::StreamingSocket> client(mListener.waitForNextConnection());
            if (client != nullptr && !threadShouldExit()) {
                handleClientConnection(*client);
                client->close();
            }
        }
    }

private:
    /** A phone that drops off Wi-Fi with a key held never sends its note-off;
     *  once a session has been silent past the heartbeat timeout, release its
     *  notes and gestures (on the thread that owns the song). */
    void sweepSilentCompanions() {
        runOnOwnerThread([this]() {
            ProjectState* proj = nullptr;
            AudioEngine* eng = nullptr;
            {
                std::lock_guard<std::mutex> lock(mOwner.mMutex);
                proj = mOwner.mBoundProject;
                eng = mOwner.mBoundEngine;
            }
            if (proj != nullptr && eng != nullptr) mOwner.sweepExpiredSessions(*proj, *eng);
        });
    }

    void handleClientConnection(juce::StreamingSocket& client) {
        const double deadlineMs = juce::Time::getMillisecondCounterHiRes() + 2500.0;
        std::string rawRequest;
        rawRequest.reserve(4096);
        size_t headerEndPos = std::string::npos;
        size_t contentLength = 0;
        constexpr size_t kMaxHttpBytes = 34 * 1024 * 1024; // allows base64 24 MiB WAV upload

        char buf[8192];
        while (!threadShouldExit() && juce::Time::getMillisecondCounterHiRes() < deadlineMs) {
            if (headerEndPos != std::string::npos &&
                rawRequest.size() >= headerEndPos + 4 + contentLength) {
                break;
            }
            const int ready = client.waitUntilReady(true, 25);
            if (ready < 0) break;
            if (ready == 0) continue;
            const int n = client.read(buf, sizeof(buf), false);
            if (n <= 0) break;
            rawRequest.append(buf, static_cast<size_t>(n));
            if (rawRequest.size() > kMaxHttpBytes) {
                sendJsonResponse(client, 413, makeStatusObject("refused", "payload_too_large",
                    "Refusal: HTTP request body exceeds maximum allowed size."));
                return;
            }
            if (headerEndPos == std::string::npos) {
                headerEndPos = rawRequest.find("\r\n\r\n");
                if (headerEndPos != std::string::npos) {
                    const std::string headers = rawRequest.substr(0, headerEndPos);
                    const juce::String headersStr = juce::String(headers).toLowerCase();
                    const int clIdx = headersStr.indexOf("content-length:");
                    if (clIdx >= 0) {
                        const juce::String rest = headersStr.substring(clIdx + 15).upToFirstOccurrenceOf("\r", false, false).trim();
                        const int64_t parsedLen = rest.getLargeIntValue();
                        if (parsedLen > 0 && static_cast<size_t>(parsedLen) <= kMaxHttpBytes)
                            contentLength = static_cast<size_t>(parsedLen);
                    }
                }
            }
        }

        if (headerEndPos == std::string::npos) return;
        const std::string requestLine = rawRequest.substr(0, rawRequest.find("\r\n"));
        std::istringstream lineStream(requestLine);
        std::string method, path;
        lineStream >> method >> path;
        const size_t qPos = path.find('?');
        if (qPos != std::string::npos) path = path.substr(0, qPos);

        const std::string body = (headerEndPos + 4 <= rawRequest.size())
            ? rawRequest.substr(headerEndPos + 4, contentLength)
            : std::string();

        if (method == "OPTIONS") {
            sendRawResponse(client, 204, "text/plain", "");
            return;
        }

        if (method == "GET") {
            handleGetRequest(client, path);
            return;
        }

        if (method == "POST") {
            handlePostRequest(client, path, body);
            return;
        }

        sendJsonResponse(client, 405, makeStatusObject("refused", "method_not_allowed", "Method not allowed."));
    }

    void handleGetRequest(juce::StreamingSocket& client, const std::string& path) {
        if (path == "/api/v1/health") {
            juce::DynamicObject::Ptr o = new juce::DynamicObject();
            o->setProperty("status", "ok");
            o->setProperty("enabled", mOwner.isEnabled());
            o->setProperty("server_time_ms", static_cast<juce::int64>(mOwner.nowMs()));
            sendJsonResponse(client, 200, juce::var(o.get()));
            return;
        }
        const juce::File remoteAssets = LoopContentDetector::assetsDirectory().getChildFile("remote");
        std::string relName = (path == "/" || path.empty()) ? "index.html" : path.substr(1);
        if (relName.find("..") != std::string::npos || relName.find('\\') != std::string::npos ||
            relName.find('/') != std::string::npos) {
            sendJsonResponse(client, 403, makeStatusObject("refused", "forbidden_path", "Refusal: Invalid asset path."));
            return;
        }
        const juce::File assetFile = remoteAssets.getChildFile(juce::String(relName));
        if (!assetFile.existsAsFile()) {
            sendJsonResponse(client, 404, makeStatusObject("refused", "not_found", "Companion asset not found."));
            return;
        }
        std::string mime = "text/plain; charset=utf-8";
        if (relName.ends_with(".html")) mime = "text/html; charset=utf-8";
        else if (relName.ends_with(".js")) mime = "application/javascript; charset=utf-8";
        else if (relName.ends_with(".css")) mime = "text/css; charset=utf-8";
        else if (relName.ends_with(".json")) mime = "application/json; charset=utf-8";
        sendRawResponse(client, 200, mime, assetFile.loadFileAsString().toStdString());
    }

    void handlePostRequest(juce::StreamingSocket& client, const std::string& path, const std::string& body) {
        juce::var parsed;
        if (juce::JSON::parse(juce::String::fromUTF8(body.c_str(), static_cast<int>(body.size())), parsed).failed()
            || !parsed.isObject()) {
            sendJsonResponse(client, 400, makeStatusObject("refused", "malformed_json", "Invalid JSON body."));
            return;
        }
        if (path == "/api/v1/pair/request") {
            const juce::var res = mOwner.requestPairing(
                parsed["invitation_id"].toString().toStdString(),
                parsed["pairing_code"].toString().toStdString(),
                parsed["invitation_secret"].toString().toStdString(),
                parsed["client_label"].toString().toStdString(),
                parsed["platform"].toString().toStdString());
            sendJsonResponse(client, 200, res);
            return;
        }
        if (path == "/api/v1/pair/poll") {
            // Touches only RemoteService's own state under its lock, like pair/request.
            const juce::var res = mOwner.pollPairing(parsed["session_id"].toString().toStdString(),
                                                     parsed["poll_secret"].toString().toStdString());
            sendJsonResponse(client, 200, res);
            return;
        }
        if (path == "/api/v1/disconnect") {
            juce::var res;
            if (!runOnOwnerThread([&]() {
                    res = mOwner.disconnectSession(
                        parsed["session_token"].toString().toStdString(),
                        parsed["reason"].toString().toStdString());
                })) {
                sendJsonResponse(client, 503, makeStatusObject("refused", "message_thread_busy",
                    "Refusal: Desktop message thread did not respond in time."));
                return;
            }
            sendJsonResponse(client, 200, res);
            return;
        }
        if (path == "/api/v1/command") {
            juce::var res;
            bool notBound = false;
            if (!runOnOwnerThread([&]() {
                    ProjectState* proj = nullptr;
                    AudioEngine* eng = nullptr;
                    UndoStack* stack = nullptr;
                    {
                        std::lock_guard<std::mutex> lock(mOwner.mMutex);
                        proj = mOwner.mBoundProject;
                        eng = mOwner.mBoundEngine;
                        stack = mOwner.mBoundUndoStack;
                    }
                    if (proj == nullptr || eng == nullptr || stack == nullptr) {
                        notBound = true;
                        return;
                    }
                    res = mOwner.handleRemoteRequest(parsed, *proj, *eng, *stack);
                })) {
                sendJsonResponse(client, 503, makeStatusObject("refused", "message_thread_busy",
                    "Refusal: Desktop message thread did not respond in time."));
                return;
            }
            if (notBound) {
                sendJsonResponse(client, 503, makeStatusObject("refused", "desktop_not_bound",
                    "Refusal: Desktop song context is not bound to the remote endpoint."));
                return;
            }
            sendJsonResponse(client, 200, res);
            return;
        }
        sendJsonResponse(client, 404, makeStatusObject("refused", "unknown_endpoint", "Unknown API endpoint."));
    }

    /**
     * F80/F79 Stage 3: When running inside the Tocco application (where the JUCE
     * message loop owns ProjectState and UndoStack), marshal mutations onto the
     * message thread. Work that has not started within 5 s is abandoned (503);
     * work that has started is always waited for. HTTP companion requests never race GUI
     * or MCP commands. In unit_tests.exe (where JUCEApplicationBase::getInstance()
     * is null and the test thread blocks in synchronous HTTP calls), execute inline.
     */
    bool runOnOwnerThread(std::function<void()> work) {
        if (juce::JUCEApplicationBase::getInstance() != nullptr) {
            if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
                if (!mm->isThisTheMessageThread()) {
                    struct AsyncCtx {
                        std::function<void()> fn;
                        juce::WaitableEvent done{false};
                        std::atomic<int> state{0}; // 0=queued, 1=started, 2=abandoned
                    };
                    auto ctx = std::make_shared<AsyncCtx>();
                    ctx->fn = std::move(work);
                    mm->callAsync([ctx]() {
                        int expected = 0;
                        if (!ctx->state.compare_exchange_strong(expected, 1)) {
                            ctx->done.signal();
                            return;
                        }
                        try {
                            ctx->fn();
                        } catch (...) {
                        }
                        ctx->done.signal();
                    });
                    const int64_t deadline = juce::Time::currentTimeMillis() + 5000;
                    while (!threadShouldExit() && juce::Time::currentTimeMillis() < deadline) {
                        if (ctx->done.wait(40)) return true;
                    }
                    int expected = 0;
                    if (ctx->state.compare_exchange_strong(expected, 2)) {
                        return false;
                    }
                    // Already started on the message thread. The work writes into
                    // this caller's stack (the request and its reply), so it must
                    // finish before this frame unwinds: wait for it however long it
                    // takes. It cannot deadlock -- the message thread is running it.
                    ctx->done.wait(-1);
                    return true;
                }
            }
        }
        work();
        return true;
    }

    static void sendJsonResponse(juce::StreamingSocket& client, int statusCode, const juce::var& payload) {
        sendRawResponse(client, statusCode, "application/json; charset=utf-8",
                        juce::JSON::toString(payload, false).toStdString());
    }

    static void sendRawResponse(juce::StreamingSocket& client, int statusCode,
                                const std::string& contentType, const std::string& body) {
        const char* statusText = (statusCode == 200) ? "OK"
                               : (statusCode == 204) ? "No Content"
                               : (statusCode == 400) ? "Bad Request"
                               : (statusCode == 403) ? "Forbidden"
                               : (statusCode == 404) ? "Not Found"
                               : (statusCode == 413) ? "Payload Too Large"
                               : "Service Unavailable";
        std::ostringstream header;
        header << "HTTP/1.1 " << statusCode << " " << statusText << "\r\n"
               << "Content-Type: " << contentType << "\r\n"
               << "Content-Length: " << body.size() << "\r\n"
               << "Cache-Control: no-store\r\n"
               << "X-Content-Type-Options: nosniff\r\n"
               << "Connection: close\r\n\r\n";
        const std::string full = header.str() + body;
        size_t sent = 0;
        const double deadlineMs = juce::Time::getMillisecondCounterHiRes() + 1500.0;
        while (sent < full.size() && juce::Time::getMillisecondCounterHiRes() < deadlineMs) {
            if (client.waitUntilReady(false, 25) <= 0) continue;
            const int n = client.write(full.data() + sent, static_cast<int>(full.size() - sent));
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
    }

    RemoteService& mOwner;
    std::string mBindAddress;
    juce::StreamingSocket mListener;
};

void RemoteService::bindContext(ProjectState* project, AudioEngine* engine, UndoStack* undoStack) {
    std::lock_guard<std::mutex> lock(mMutex);
    mBoundProject = project;
    mBoundEngine = engine;
    mBoundUndoStack = undoStack;
}

bool RemoteService::startEndpoint(int port, const std::string& bindAddress, std::string* outError) {
    stopEndpoint();
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mEnabled) {
        if (outError) *outError = "Refusal: Enable Remote Control before starting the companion network endpoint.";
        return false;
    }
    auto server = std::make_unique<HttpServerThread>(*this, bindAddress.empty() ? "127.0.0.1" : bindAddress);
    int boundPort = 0;
    std::string err;
    if (!server->startListening(port, boundPort, err)) {
        if (outError) *outError = err;
        return false;
    }
    mEndpointPort = boundPort;
    mEndpointBindAddress = bindAddress.empty() ? "127.0.0.1" : bindAddress;
    mHttpServer = std::move(server);
    return true;
}

void RemoteService::stopEndpoint() {
    std::unique_ptr<HttpServerThread> toStop;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        toStop = std::move(mHttpServer);
        mEndpointPort = 0;
    }
    if (toStop != nullptr) {
        toStop->shutdown();
    }
}

bool RemoteService::isEndpointRunning() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mHttpServer != nullptr && mEndpointPort > 0;
}

int RemoteService::endpointPort() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mEndpointPort;
}

std::string RemoteService::endpointBindAddress() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mEndpointBindAddress;
}

std::vector<std::string> RemoteService::endpointUrls() const {
    std::lock_guard<std::mutex> lock(mMutex);
    std::vector<std::string> urls;
    if (mHttpServer != nullptr && mEndpointPort > 0) {
        urls.push_back("http://127.0.0.1:" + std::to_string(mEndpointPort) + "/");
        if (mEndpointBindAddress == "0.0.0.0") {
            // Listening on every network: a phone needs this PC's own address,
            // not 127.0.0.1 (which on the phone means the phone).
            for (const auto& ip : juce::IPAddress::getAllAddresses(false)) {
                if (ip.isNull() || ip == juce::IPAddress::local(false)) continue;
                urls.push_back("http://" + ip.toString().toStdString() + ":" + std::to_string(mEndpointPort) + "/");
            }
        } else if (mEndpointBindAddress != "127.0.0.1") {
            urls.push_back("http://" + mEndpointBindAddress + ":" + std::to_string(mEndpointPort) + "/");
        }
    }
    return urls;
}
