#include "GuestServiceClient.h"
#include <state/PathUtils.h>
#include <juce_events/juce_events.h>
#include <iostream>

#if JUCE_WINDOWS
#include <windows.h>
#else
#include <unistd.h>
#include <signal.h>
#endif

namespace MusiqueBox {

static GuestServiceClient* activeInstance = nullptr;

GuestServiceClient* GuestServiceClient::getActiveInstance()
{
    return activeInstance;
}

GuestServiceClient::GuestServiceClient(ProjectState& project)
    : Thread("GuestServiceClient"), mProject(project)
{
    activeInstance = this;
    mHeartbeatChecker = std::make_unique<HeartbeatChecker>(*this);
}

GuestServiceClient::~GuestServiceClient()
{
    stopGuest();
    if (activeInstance == this) {
        activeInstance = nullptr;
    }
}

void GuestServiceClient::addListener(GuestServiceClientListener* listener)
{
    mListeners.add(listener);
}

void GuestServiceClient::removeListener(GuestServiceClientListener* listener)
{
    mListeners.remove(listener);
}

bool GuestServiceClient::isGuestAlive() const
{
    return mGuestIsAlive;
}

bool GuestServiceClient::startGuest()
{
    stopGuest();

    mGuestIsAlive = false;
    mActiveJobId.clear();

#if JUCE_WINDOWS
    HANDLE hChildStd_IN_Rd = NULL;
    HANDLE hChildStd_IN_Wr = NULL;
    HANDLE hChildStd_OUT_Rd = NULL;
    HANDLE hChildStd_OUT_Wr = NULL;

    SECURITY_ATTRIBUTES saAttr;
    saAttr.nLength = sizeof(SECURITY_ATTRIBUTES);
    saAttr.bInheritHandle = TRUE;
    saAttr.lpSecurityDescriptor = NULL;

    // Create stdout pipe
    if (!CreatePipe(&hChildStd_OUT_Rd, &hChildStd_OUT_Wr, &saAttr, 0))
        return false;
    if (!SetHandleInformation(hChildStd_OUT_Rd, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr);
        return false;
    }

    // Create stdin pipe
    if (!CreatePipe(&hChildStd_IN_Rd, &hChildStd_IN_Wr, &saAttr, 0)) {
        CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr);
        return false;
    }
    if (!SetHandleInformation(hChildStd_IN_Wr, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr);
        CloseHandle(hChildStd_IN_Rd); CloseHandle(hChildStd_IN_Wr);
        return false;
    }

    // Spawn process
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.hStdError = hChildStd_OUT_Wr;
    si.hStdOutput = hChildStd_OUT_Wr;
    si.hStdInput = hChildStd_IN_Rd;
    si.dwFlags |= STARTF_USESTDHANDLES;

    ZeroMemory(&pi, sizeof(pi));

    juce::File rootDir;
    if (!mProject.projectFilePath.empty()) {
        rootDir = juce::File(mProject.projectFilePath).getParentDirectory();
    } else if (!mProject.sandboxProjectRoot.empty()) {
        rootDir = juce::File(mProject.sandboxProjectRoot);
    } else {
        rootDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Tocco");
    }

    juce::File scriptFile = rootDir.getChildFile("guest").getChildFile("stub_guest.py");
    juce::File genDir = rootDir.getChildFile(".generated");
    if (!genDir.exists()) genDir.createDirectory();

    juce::String cmdLine = "python -u \"" + scriptFile.getFullPathName() + "\"";
    std::vector<wchar_t> cmdLineW(cmdLine.toWideCharPointer(), cmdLine.toWideCharPointer() + cmdLine.length() + 1);

    BOOL success = CreateProcessW(
        NULL,
        cmdLineW.data(),
        NULL,
        NULL,
        TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
        NULL,
        NULL,
        &si,
        &pi
    );

    if (!success) {
        std::cerr << "First spawn attempt failed (GetLastError = " << GetLastError() << "). Retrying with fallback..." << std::endl;
        // Fallback to "py"
        cmdLine = "py -u \"" + scriptFile.getFullPathName() + "\"";
        std::vector<wchar_t> cmdLineW2(cmdLine.toWideCharPointer(), cmdLine.toWideCharPointer() + cmdLine.length() + 1);
        success = CreateProcessW(
            NULL,
            cmdLineW2.data(),
            NULL,
            NULL,
            TRUE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
            NULL,
            NULL,
            &si,
            &pi
        );
    }

    CloseHandle(hChildStd_IN_Rd);
    CloseHandle(hChildStd_OUT_Wr);

    if (!success) {
        std::cerr << "Spawning guest process failed. GetLastError = " << GetLastError() << std::endl;
        CloseHandle(hChildStd_IN_Wr);
        CloseHandle(hChildStd_OUT_Rd);
        return false;
    }



    mChildStd_IN_Wr = hChildStd_IN_Wr;
    mChildStd_OUT_Rd = hChildStd_OUT_Rd;
    mProcessHandle = pi.hProcess;
    mThreadHandle = pi.hThread;
#else
    return false;
#endif

    startThread();
    mHeartbeatChecker->startTimer(1000);

    // Send hello handshake
    auto* caps = new juce::Array<juce::var>();
    caps->add(juce::var(juce::String("sine_test")));

    auto* params = new juce::DynamicObject();
    params->setProperty("protocol_version", "1.0");
    params->setProperty("capabilities", juce::var(*caps));
    params->setProperty("model_name", "tocco_host");

    auto* req = new juce::DynamicObject();
    req->setProperty("jsonrpc", "2.0");
    req->setProperty("id", 1);
    req->setProperty("method", "hello");
    req->setProperty("params", juce::var(params));

    writeToGuest(juce::var(req));
    mLastHeartbeatTime = juce::Time::getApproximateMillisecondCounter();

    return true;
}

void GuestServiceClient::stopGuest()
{
    mHeartbeatChecker->stopTimer();
    signalThreadShouldExit();

#if JUCE_WINDOWS
    if (mProcessHandle != nullptr) {
        TerminateProcess(mProcessHandle, 0);
        CloseHandle(mProcessHandle);
        mProcessHandle = nullptr;
    }
    if (mThreadHandle != nullptr) {
        CloseHandle(mThreadHandle);
        mThreadHandle = nullptr;
    }
    if (mChildStd_IN_Wr != nullptr) {
        CloseHandle(mChildStd_IN_Wr);
        mChildStd_IN_Wr = nullptr;
    }
    if (mChildStd_OUT_Rd != nullptr) {
        CloseHandle(mChildStd_OUT_Rd);
        mChildStd_OUT_Rd = nullptr;
    }
#else
    if (mChildPid > 0) {
        kill(mChildPid, SIGKILL);
        mChildPid = -1;
    }
    if (mChildStd_IN_Wr >= 0) {
        close(mChildStd_IN_Wr);
        mChildStd_IN_Wr = -1;
    }
    if (mChildStd_OUT_Rd >= 0) {
        close(mChildStd_OUT_Rd);
        mChildStd_OUT_Rd = -1;
    }
#endif

    mGuestIsAlive = false;
    waitForThreadToExit(2000);
}

std::string GuestServiceClient::submitJob(const std::string& trackId, double startBeat, double lengthBeats, int pitch)
{
    if (!isGuestAlive()) return "";

    std::string jobId = "job_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()).toStdString();

    juce::File rootDir;
    if (!mProject.projectFilePath.empty()) {
        rootDir = juce::File(mProject.projectFilePath).getParentDirectory();
    } else if (!mProject.sandboxProjectRoot.empty()) {
        rootDir = juce::File(mProject.sandboxProjectRoot);
    } else {
        rootDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Tocco");
    }

    juce::File genDir = rootDir.getChildFile(".generated");
    if (!genDir.exists()) genDir.createDirectory();

    juce::File audioFile = genDir.getChildFile(jobId + ".wav");

    GuestJob job;
    job.jobId = jobId;
    job.type = "sine_test";
    job.trackId = trackId;
    job.startBeat = startBeat;
    job.lengthBeats = lengthBeats;
    job.status = "queued";
    job.audioFile = audioFile.getFullPathName().toStdString();

    {
        const juce::ScopedLock sl(mJobMutex);
        mJobs[jobId] = job;
        mActiveJobId = jobId;
    }

    auto* params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));
    params->setProperty("type", "sine_test");
    params->setProperty("spec_version", "1.0");

    auto* subParams = new juce::DynamicObject();
    subParams->setProperty("pitch", pitch);
    subParams->setProperty("bpm", mProject.bpm);
    subParams->setProperty("beats", lengthBeats);
    subParams->setProperty("filePath", audioFile.getFullPathName());

    params->setProperty("params", juce::var(subParams));

    auto* req = new juce::DynamicObject();
    req->setProperty("jsonrpc", "2.0");
    req->setProperty("id", 2);
    req->setProperty("method", "submit_job");
    req->setProperty("params", juce::var(params));

    writeToGuest(juce::var(req));
    return jobId;
}

bool GuestServiceClient::cancelJob(const std::string& jobId)
{
    {
        const juce::ScopedLock sl(mJobMutex);
        auto it = mJobs.find(jobId);
        if (it == mJobs.end()) return false;

        it->second.status = "cancelled";
        if (mActiveJobId == jobId) {
            mActiveJobId.clear();
        }
    }

    auto* params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));

    auto* req = new juce::DynamicObject();
    req->setProperty("jsonrpc", "2.0");
    req->setProperty("id", 3);
    req->setProperty("method", "cancel_job");
    req->setProperty("params", juce::var(params));

    writeToGuest(juce::var(req));
    return true;
}

std::vector<GuestJob> GuestServiceClient::getJobs() const
{
    const juce::ScopedLock sl(mJobMutex);
    std::vector<GuestJob> result;
    for (const auto& pair : mJobs) {
        result.push_back(pair.second);
    }
    return result;
}

bool GuestServiceClient::hasActiveJob() const
{
    const juce::ScopedLock sl(mJobMutex);
    return !mActiveJobId.empty();
}

std::string GuestServiceClient::getActiveJobId() const
{
    const juce::ScopedLock sl(mJobMutex);
    return mActiveJobId;
}

void GuestServiceClient::run()
{
#if JUCE_WINDOWS
    char buffer[4096];
    std::string lineBuffer;

    while (!threadShouldExit()) {
        DWORD bytesRead = 0;
        BOOL ok = ReadFile(mChildStd_OUT_Rd, buffer, sizeof(buffer) - 1, &bytesRead, NULL);
        if (!ok || bytesRead == 0) {
            break;
        }

        buffer[bytesRead] = '\0';
        for (DWORD i = 0; i < bytesRead; ++i) {
            char c = buffer[i];
            if (c == '\n') {
                if (!lineBuffer.empty() && lineBuffer.back() == '\r') {
                    lineBuffer.pop_back();
                }
                handleIncomingLine(lineBuffer);
                lineBuffer.clear();
            } else {
                lineBuffer.push_back(c);
            }
        }
    }
#endif
    handleProcessExit();
}

void GuestServiceClient::handleHeartbeat()
{
    if (mGuestIsAlive) {
        juce::uint32 now = juce::Time::getApproximateMillisecondCounter();
        if (now - mLastHeartbeatTime > 6000) {
            notifyFailed(mActiveJobId, "helper died");
            stopGuest();
        }
    }
}

void GuestServiceClient::handleIncomingLine(const std::string& line)
{
    juce::var json = juce::JSON::parse(line);
    if (json.isVoid()) return;

    auto* obj = json.getDynamicObject();
    if (!obj) return;

    if (obj->hasProperty("method")) {
        juce::String method = obj->getProperty("method").toString();
        juce::var params = obj->getProperty("params");

        if (method == "alive") {
            mLastHeartbeatTime = juce::Time::getApproximateMillisecondCounter();
            mGuestIsAlive = true;
        }
        else if (method == "job_progress") {
            auto* paramsObj = params.getDynamicObject();
            if (paramsObj) {
                std::string jobId = paramsObj->getProperty("job_id").toString().toStdString();
                float fraction = static_cast<float>(paramsObj->getProperty("fraction"));
                std::string stage = paramsObj->getProperty("stage").toString().toStdString();

                {
                    const juce::ScopedLock sl(mJobMutex);
                    auto it = mJobs.find(jobId);
                    if (it != mJobs.end()) {
                        it->second.progress = fraction;
                        it->second.status = "running";
                    }
                }
                notifyProgress(jobId, fraction, stage);
            }
        }
        else if (method == "job_result") {
            auto* paramsObj = params.getDynamicObject();
            if (paramsObj) {
                std::string jobId = paramsObj->getProperty("job_id").toString().toStdString();
                std::string status = paramsObj->getProperty("status").toString().toStdString();
                std::string audioFile = paramsObj->getProperty("audio_file").toString().toStdString();
                std::string reason = paramsObj->getProperty("reason").toString().toStdString();

                std::string trackId;
                double startBeat = 0.0;
                double lengthBeats = 4.0;

                {
                    const juce::ScopedLock sl(mJobMutex);
                    auto it = mJobs.find(jobId);
                    if (it != mJobs.end()) {
                        it->second.status = status;
                        it->second.audioFile = audioFile;
                        it->second.errorReason = reason;

                        trackId = it->second.trackId;
                        startBeat = it->second.startBeat;
                        lengthBeats = it->second.lengthBeats;

                        if (mActiveJobId == jobId) {
                            mActiveJobId.clear();
                        }
                    }
                }

                if (status == "ok") {
                    notifyFinished(jobId, audioFile, trackId, startBeat, lengthBeats);
                } else {
                    notifyFailed(jobId, reason.empty() ? "Job failed" : reason);
                }
            }
        }
    }
    else if (obj->hasProperty("result") || obj->hasProperty("error")) {
        int id = static_cast<int>(obj->getProperty("id"));
        if (id == 1) { // hello response
            juce::var result = obj->getProperty("result");
            auto* resObj = result.getDynamicObject();
            if (resObj) {
                juce::String version = resObj->getProperty("protocol_version").toString();
                if (!version.startsWith("1.")) {
                    notifyFailed("negotiation", "Protocol version mismatch");
                    stopGuest();
                } else {
                    mGuestIsAlive = true;
                    mLastHeartbeatTime = juce::Time::getApproximateMillisecondCounter();
                    notifyStatusChanged(true);
                }
            }
        }
    }
}

void GuestServiceClient::handleProcessExit()
{
    mGuestIsAlive = false;
    notifyStatusChanged(false);

    std::string failedJobId;
    {
        const juce::ScopedLock sl(mJobMutex);
        if (!mActiveJobId.empty()) {
            failedJobId = mActiveJobId;
            auto it = mJobs.find(mActiveJobId);
            if (it != mJobs.end()) {
                it->second.status = "error";
                it->second.errorReason = "helper exited";
            }
            mActiveJobId.clear();
        }
    }

    if (!failedJobId.empty()) {
        notifyFailed(failedJobId, "helper exited");
    }
}

void GuestServiceClient::writeToGuest(const juce::var& json)
{
    juce::String jsonStr = juce::JSON::toString(json, true);
    std::string stdStr = jsonStr.toStdString() + "\n";
#if JUCE_WINDOWS
    if (mChildStd_IN_Wr != nullptr) {
        DWORD bytesWritten = 0;
        WriteFile(mChildStd_IN_Wr, stdStr.c_str(), (DWORD)stdStr.length(), &bytesWritten, NULL);
    }
#endif
}

void GuestServiceClient::notifyProgress(const std::string& jobId, float fraction, const std::string& stage)
{
    juce::MessageManager::getInstance()->callAsync([this, jobId, fraction, stage]() {
        mListeners.call([jobId, fraction, stage](GuestServiceClientListener& l) {
            l.onJobProgress(jobId, fraction, stage);
        });
    });
}

void GuestServiceClient::notifyFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats)
{
    juce::MessageManager::getInstance()->callAsync([this, jobId, audioFile, trackId, startBeat, lengthBeats]() {
        juce::File resolvedFile;
        bool safe = false;

        juce::File rootDir;
        if (!mProject.projectFilePath.empty()) {
            rootDir = juce::File(mProject.projectFilePath).getParentDirectory();
        } else if (!mProject.sandboxProjectRoot.empty()) {
            rootDir = juce::File(mProject.sandboxProjectRoot);
        }

        if (rootDir.exists()) {
            std::string pathToCheck = audioFile;
            std::string placeholder = "<project-root>";
            size_t pos = pathToCheck.find(placeholder);
            if (pos != std::string::npos) {
                pathToCheck.replace(pos, placeholder.length(), rootDir.getFullPathName().toStdString());
            }

            if (isPathSafe(pathToCheck, mProject, resolvedFile, false)) {
                juce::File genDir = rootDir.getChildFile(".generated");
                if (resolvedFile.isAChildOf(genDir)) {
                    safe = true;
                }
            }
        }

        if (safe) {
            mListeners.call([jobId, resolvedFile, trackId, startBeat, lengthBeats](GuestServiceClientListener& l) {
                l.onJobFinished(jobId, resolvedFile.getFullPathName().toStdString(), trackId, startBeat, lengthBeats);
            });
        } else {
            std::cerr << "SECURITY WARNING: Guest returned file outside .generated sandbox: " << audioFile << std::endl;
            {
                const juce::ScopedLock sl(mJobMutex);
                auto it = mJobs.find(jobId);
                if (it != mJobs.end()) {
                    it->second.status = "error";
                    it->second.errorReason = "sandbox violation";
                }
            }
            mListeners.call([jobId](GuestServiceClientListener& l) {
                l.onJobFailed(jobId, "sandbox violation");
            });
            stopGuest();
        }
    });
}

void GuestServiceClient::notifyFailed(const std::string& jobId, const std::string& reason)
{
    juce::MessageManager::getInstance()->callAsync([this, jobId, reason]() {
        mListeners.call([jobId, reason](GuestServiceClientListener& l) {
            l.onJobFailed(jobId, reason);
        });
    });
}

void GuestServiceClient::notifyStatusChanged(bool isAlive)
{
    juce::MessageManager::getInstance()->callAsync([this, isAlive]() {
        mListeners.call([isAlive](GuestServiceClientListener& l) {
            l.onGuestStatusChanged(isAlive);
        });
    });
}

} // namespace MusiqueBox
