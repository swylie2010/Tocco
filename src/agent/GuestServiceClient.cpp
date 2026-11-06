#include "GuestServiceClient.h"
#include "ServiceRegistry.h"
// F10 Pick Your Voice implementation
#include <state/PathUtils.h>
#include <state/VoiceResolver.h>
#include <common/AppLogger.h>
#include <common/AppPaths.h>
#include <juce_events/juce_events.h>
#include <iostream>

#if JUCE_WINDOWS
#include <windows.h>
#else
#include <unistd.h>
#include <signal.h>
#endif

namespace MusiqueBox {

namespace {
/**
 * The one folder outside the app's own directory a guest interpreter may come from:
 * the per-user Python installs directory. Named once so the launch guard and the
 * fallback that searches it cannot disagree about where it is.
 *
 * NOTE, recorded rather than hidden: this folder is user-writable, so an attacker who
 * can already write there can still place an interpreter Tocco will run. The guard
 * closes the wider hole -- any path at all -- and R21's notes carry the proposal to
 * make the fallback opt-in.
 */
juce::File systemPythonRoot() {
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getParentDirectory().getChildFile("Local").getChildFile("Programs").getChildFile("Python");
}
} // namespace


namespace {
void parseSyllable(const std::string& rawLyric, std::string& syllabic, std::string& cleanText) {
    if (rawLyric.empty()) {
        syllabic = "";
        cleanText = "";
        return;
    }
    bool startsWithHyphen = (rawLyric.front() == '-');
    bool endsWithHyphen = (rawLyric.back() == '-');
    
    if (startsWithHyphen && endsWithHyphen) {
        syllabic = "middle";
        cleanText = (rawLyric.length() > 2) ? rawLyric.substr(1, rawLyric.length() - 2) : "";
    } else if (startsWithHyphen) {
        syllabic = "end";
        cleanText = rawLyric.substr(1);
    } else if (endsWithHyphen) {
        syllabic = "begin";
        cleanText = rawLyric.substr(0, rawLyric.length() - 1);
    } else {
        syllabic = "single";
        cleanText = rawLyric;
    }
}

bool isJsonDepthSafe(const juce::String& text, int maxDepth = 64) {
    int depth = 0;
    bool inString = false;
    bool escaped = false;
    auto charPointer = text.getCharPointer();
    while (!charPointer.isEmpty()) {
        auto c = *charPointer;
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inString = false;
            }
        } else {
            if (c == '"') {
                inString = true;
            } else if (c == '{' || c == '[') {
                depth++;
                if (depth > maxDepth) {
                    return false;
                }
            } else if (c == '}' || c == ']') {
                depth--;
            }
        }
        charPointer++;
    }
    return true;
}
}


static GuestServiceClient* activeInstance = nullptr;

GuestServiceClient* GuestServiceClient::getActiveInstance()
{
    return activeInstance;
}

GuestServiceClient::GuestServiceClient(ProjectState& project,
                                       std::string serviceId,
                                       bool registerAsActiveInstance)
    : Thread("GuestServiceClient"), mProject(project),
      mServiceId(std::move(serviceId)),
      mRegisteredAsActiveInstance(registerAsActiveInstance)
{
    if (mRegisteredAsActiveInstance)
        activeInstance = this;
    mHeartbeatChecker = std::make_unique<HeartbeatChecker>(*this);
    mAliveToken = std::make_shared<std::atomic<bool>>(true);
}

GuestServiceClient::~GuestServiceClient()
{
    if (mAliveToken) {
        mAliveToken->store(false);
    }
    stopThread(5000);
    stopGuest();
    joinSpawnThreadWithDeadline();
    if (mRegisteredAsActiveInstance && activeInstance == this) {
        activeInstance = nullptr;
    }
}

void GuestServiceClient::joinSpawnThreadWithDeadline()
{
    if (!mSpawnThread.joinable() || mSpawnThread.get_id() == std::this_thread::get_id()) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (mSpawnRunning.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!mSpawnRunning.load()) mSpawnThread.join();
    else {
        writeGlobalAppLog("GuestServiceClient", "Spawn thread exceeded its five-second shutdown deadline; detaching.");
        mSpawnThread.detach();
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
    return mGuestIsAlive.load();
}

bool GuestServiceClient::startGuest()
{
    std::lock_guard<std::mutex> spawnLock(mSpawnMutex);
    auto logStep = [](const std::string& step) {
        std::ostringstream oss; oss <<  "[GuestClient] " << step << std::endl; writeGlobalAppLog("App", oss.str());
        juce::File logFile = toccoApplicationDataDirectory().getChildFile("logs").getChildFile("tocco_app.log");
        logFile.appendText(juce::Time::getCurrentTime().toString(true, true) + " [GuestClient] " + step + "\n");
    };
    logStep("startGuest entry, dispatching async background spawn...");
    joinSpawnThreadWithDeadline();
    auto aliveToken = mAliveToken;

    mSpawnRunning = true;
    mSpawnThread = std::thread([this, aliveToken, logStep]() {
        struct RunningGuard { std::atomic<bool>& flag; ~RunningGuard() { flag = false; } } guard{mSpawnRunning};
        if (!aliveToken || !*aliveToken) return;
        stopGuest();
        if (!aliveToken || !*aliveToken) return;
        logStep("stopGuest done, setting generation...");
        mGuestGeneration.fetch_add(1);

        mLastExitCode = -1;
        mGuestIsAlive = false;
        mHandshakeCompleted = false;
        {
            const juce::ScopedLock sl(mJobMutex);
            mActiveJobId.clear();
        }

        juce::File execDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        juce::File scriptFile = execDir.getChildFile("guest").getChildFile("stub_guest.py");
        juce::File scriptAllowedRoot = execDir;
        if (!mServiceId.empty()) {
            const std::string resolveError = ServiceRegistry::getInstance()
                .resolveServiceExecutable(mServiceId, scriptFile);
            if (!resolveError.empty()) {
                logStep("ERROR: " + resolveError);
                notifyStatusChanged(false);
                return;
            }
            ServiceDefinition service;
            if (ServiceRegistry::getInstance().findService(mServiceId, service)
                    && service.sourceFile.existsAsFile()) {
                scriptAllowedRoot = service.sourceFile.getParentDirectory()
                    .getParentDirectory().getParentDirectory();
            }
        }
        
        juce::File rootDir;
        if (!mProject.projectFilePath.empty()) {
            rootDir = juce::File(mProject.projectFilePath).getParentDirectory();
        } else if (!mProject.sandboxProjectRoot.empty()) {
            rootDir = juce::File(mProject.sandboxProjectRoot);
        } else {
            rootDir = juce::File::getCurrentWorkingDirectory();
        }
        juce::File genDir = rootDir.getChildFile(".generated");
        if (!genDir.exists()) genDir.createDirectory();

        juce::File venvPython = execDir.getChildFile(".venv").getChildFile("Scripts").getChildFile("python.exe");
        if (!venvPython.existsAsFile()) {
            juce::File pyPrograms = systemPythonRoot();
            if (pyPrograms.isDirectory()) {
                for (const char* pyVer : { "Python314", "Python313", "Python312", "Python311", "Python310", "Python39", "Python38" }) {
                    juce::File candidate = pyPrograms.getChildFile(pyVer).getChildFile("python.exe");
                    if (candidate.existsAsFile() && candidate.getSize() > 0) {
                        venvPython = candidate;
                        break;
                    }
                }
            }
        }

        if (!scriptFile.existsAsFile() || !venvPython.existsAsFile()) {
            logStep("ERROR: Guest interpreter or script missing from executable directory: script=" + scriptFile.getFullPathName().toStdString() + " python=" + venvPython.getFullPathName().toStdString());
            {
                std::lock_guard<std::mutex> lock(mLifecycleMutex);
                mGuestIsAlive = false;
            }
            if (aliveToken && *aliveToken) {
                notifyStatusChanged(false);
            }
            return;
        }

        // The interpreter is as much a program as the script is, and until R21 it was
        // the only one of the two that was never checked -- while the fallback that
        // finds it scans a USER-WRITABLE folder. Both go through the guard now.
        const bool interpreterAllowed =
            ServiceRegistry::isPathAllowedToLaunch(venvPython, execDir)
            || ServiceRegistry::isPathAllowedToLaunch(venvPython, systemPythonRoot());

        if (!ServiceRegistry::isPathAllowedToLaunch(scriptFile, scriptAllowedRoot) || !interpreterAllowed) {
            logStep("ERROR: Launch refused by ServiceRegistry launch guard. script=" + scriptFile.getFullPathName().toStdString()
                    + " interpreter=" + venvPython.getFullPathName().toStdString());
            {
                std::lock_guard<std::mutex> lock(mLifecycleMutex);
                mGuestIsAlive = false;
            }
            if (aliveToken && *aliveToken) {
                notifyStatusChanged(false);
            }
            return;
        }

#if JUCE_WINDOWS
        HANDLE hChildStd_IN_Rd = NULL;
        HANDLE hChildStd_IN_Wr = NULL;
        HANDLE hChildStd_OUT_Rd = NULL;
        HANDLE hChildStd_OUT_Wr = NULL;

        SECURITY_ATTRIBUTES saAttr;
        saAttr.nLength = sizeof(SECURITY_ATTRIBUTES);
        saAttr.bInheritHandle = TRUE;
        saAttr.lpSecurityDescriptor = NULL;

        if (!CreatePipe(&hChildStd_OUT_Rd, &hChildStd_OUT_Wr, &saAttr, 0)) return;
        if (!SetHandleInformation(hChildStd_OUT_Rd, HANDLE_FLAG_INHERIT, 0)) {
            CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr); return;
        }
        if (!CreatePipe(&hChildStd_IN_Rd, &hChildStd_IN_Wr, &saAttr, 0)) {
            CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr); return;
        }
        if (!SetHandleInformation(hChildStd_IN_Wr, HANDLE_FLAG_INHERIT, 0)) {
            CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr);
            CloseHandle(hChildStd_IN_Rd); CloseHandle(hChildStd_IN_Wr); return;
        }

        PROCESS_INFORMATION pi;
        ZeroMemory(&pi, sizeof(pi));

        juce::String pythonPath = venvPython.getFullPathName();
        juce::String cmdLine = "\"" + pythonPath + "\" -u \"" + scriptFile.getFullPathName() + "\"";
        const wchar_t* wideCmd = cmdLine.toWideCharPointer();
        std::vector<wchar_t> cmdBuf(wcslen(wideCmd) + 1, 0);
        wcscpy_s(cmdBuf.data(), cmdBuf.size(), wideCmd);

        STARTUPINFOW si;
        ZeroMemory(&si, sizeof(si));
        si.cb = sizeof(si);
        si.hStdError = hChildStd_OUT_Wr;
        si.hStdOutput = hChildStd_OUT_Wr;
        si.hStdInput = hChildStd_IN_Rd;
        si.dwFlags |= STARTF_USESTDHANDLES;

        logStep("Attempting CreateProcessW with cmdLine: " + cmdLine.toStdString());
        HANDLE jobObject = CreateJobObjectW(nullptr, nullptr);
        if (jobObject == nullptr) {
            CloseHandle(hChildStd_IN_Rd); CloseHandle(hChildStd_IN_Wr);
            CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr);
            logStep("Spawning guest refused: could not create descendant-owning Job Object.");
            return;
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(jobObject, JobObjectExtendedLimitInformation,
                                     &limits, sizeof(limits))) {
            CloseHandle(jobObject);
            CloseHandle(hChildStd_IN_Rd); CloseHandle(hChildStd_IN_Wr);
            CloseHandle(hChildStd_OUT_Rd); CloseHandle(hChildStd_OUT_Wr);
            logStep("Spawning guest refused: could not configure descendant cleanup.");
            return;
        }
        BOOL success = CreateProcessW(
            NULL,
            cmdBuf.data(),
            NULL,
            NULL,
            TRUE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
            NULL,
            NULL,
            &si,
            &pi
        );

        CloseHandle(hChildStd_IN_Rd);
        CloseHandle(hChildStd_OUT_Wr);

        if (!success) {
            logStep("Spawning guest process failed completely.");
            CloseHandle(hChildStd_IN_Wr);
            CloseHandle(hChildStd_OUT_Rd);
            CloseHandle(jobObject);
            return;
        }
        if (!AssignProcessToJobObject(jobObject, pi.hProcess)) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            CloseHandle(hChildStd_IN_Wr); CloseHandle(hChildStd_OUT_Rd);
            CloseHandle(jobObject);
            logStep("Spawning guest refused: could not attach it to descendant-owning Job Object.");
            return;
        }
        ResumeThread(pi.hThread);
        logStep("Guest process spawned successfully. PID: " + std::to_string(pi.dwProcessId));

        {
            std::lock_guard<std::mutex> lock(mLifecycleMutex);
            mChildStd_IN_Wr = hChildStd_IN_Wr;
            mChildStd_OUT_Rd = hChildStd_OUT_Rd;
            mProcessHandle = pi.hProcess;
            mThreadHandle = pi.hThread;
            mJobObjectHandle = jobObject;
        }
#endif

        logStep("Starting reader thread...");
        startThread();

        // Send hello handshake
        logStep("Preparing hello handshake...");
        juce::Array<juce::var> caps;
        if (mServiceId.empty()) {
            caps.add(juce::var(juce::String("sine_test")));
        } else {
            ServiceDefinition service;
            if (ServiceRegistry::getInstance().findService(mServiceId, service)) {
                for (const auto& capability : service.capabilities)
                    caps.add(juce::var(juce::String(capability)));
            }
        }

        juce::DynamicObject::Ptr params = new juce::DynamicObject();
        params->setProperty("protocol_version", "1.0");
        params->setProperty("client_name", "ToccoDAW");
        params->setProperty("capabilities", juce::var(caps));

        juce::DynamicObject::Ptr req = new juce::DynamicObject();
        req->setProperty("jsonrpc", "2.0");
        req->setProperty("id", 1);
        req->setProperty("method", "hello");
        req->setProperty("params", juce::var(params.get()));

        logStep("Writing hello handshake to guest...");
        bool handshakeWritten = writeToGuest(juce::var(req.get()));
        logStep("writeToGuest returned: " + std::string(handshakeWritten ? "true" : "false"));
        if (!handshakeWritten) {
            stopGuest();
            return;
        }
        mLastHeartbeatTime = juce::Time::getApproximateMillisecondCounter();
        logStep("startGuest finished successfully.");
    });

    return true;
}

void GuestServiceClient::stopGuest()
{
    joinSpawnThreadWithDeadline();
    auto aliveToken = mAliveToken;
    int currentGen = mGuestGeneration.load();
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (mm->isThisTheMessageThread()) {
            mHeartbeatChecker->stopTimer();
        } else {
            mm->callAsync([this, aliveToken, currentGen]() {
                if (aliveToken && aliveToken->load() && mGuestGeneration.load() == currentGen) {
                    mHeartbeatChecker->stopTimer();
                }
            });
        }
    }

    signalThreadShouldExit();

    {
        std::lock_guard<std::mutex> lock(mLifecycleMutex);

#if JUCE_WINDOWS
        HANDLE jobObject = mJobObjectHandle;
        mJobObjectHandle = nullptr;
        HANDLE proc = mProcessHandle;
        mProcessHandle = nullptr;
        if (proc != nullptr) {
            DWORD exitCode = 0;
            if (GetExitCodeProcess(proc, &exitCode) && exitCode != STILL_ACTIVE) {
                mLastExitCode.store(static_cast<int>(exitCode));
            } else {
                if (jobObject != nullptr) TerminateJobObject(jobObject, 0);
                else TerminateProcess(proc, 0);
                DWORD waitRes = WaitForSingleObject(proc, 2000);
                if (waitRes == WAIT_OBJECT_0) {
                    if (GetExitCodeProcess(proc, &exitCode)) {
                        mLastExitCode.store(static_cast<int>(exitCode));
                    }
                } else {
                    std::ostringstream oss; oss <<  "GuestServiceClient Warning: TerminateProcess timed out waiting for process exit\n"; writeGlobalAppLog("App", oss.str());
                    mLastExitCode.store(-1);
                }
            }
            CloseHandle(proc);
        }
        if (jobObject != nullptr) CloseHandle(jobObject);

        HANDLE threadH = mThreadHandle;
        mThreadHandle = nullptr;
        if (threadH != nullptr) {
            CloseHandle(threadH);
        }

        HANDLE inWr = mChildStd_IN_Wr;
        mChildStd_IN_Wr = nullptr;
        if (inWr != nullptr) {
            CloseHandle(inWr);
        }

        HANDLE outRd = mChildStd_OUT_Rd;
        mChildStd_OUT_Rd = nullptr;
        if (outRd != nullptr) {
            CloseHandle(outRd);
        }
#else
        int pid = mChildPid;
        mChildPid = -1;
        if (pid > 0) {
            kill(pid, SIGKILL);
        }

        int inWr = mChildStd_IN_Wr;
        mChildStd_IN_Wr = -1;
        if (inWr >= 0) {
            close(inWr);
        }

        int outRd = mChildStd_OUT_Rd;
        mChildStd_OUT_Rd = -1;
        if (outRd >= 0) {
            close(outRd);
        }
#endif

        mGuestIsAlive = false;
        mHandshakeCompleted = false;
    }

    if (juce::Thread::getCurrentThread() == this) {
        signalThreadShouldExit();
    } else {
        bool exitedCleanly = waitForThreadToExit(2000);
        if (!exitedCleanly) {
            std::ostringstream oss; oss <<  "GuestServiceClient Warning: Reader thread timed out after 2000ms in stopGuest(), forcing stopThread(5000)\n"; writeGlobalAppLog("App", oss.str());
            stopThread(5000);
        }
    }
}

bool GuestServiceClient::waitForHandshake(int maxTimeoutMs)
{
    if (isGuestAlive() && isHandshakeCompleted()) return true;

    auto startTime = juce::Time::getMillisecondCounter();
    auto mm = juce::MessageManager::getInstanceWithoutCreating();
    bool isMsgThread = mm && mm->isThisTheMessageThread();

    while (!isGuestAlive() || !isHandshakeCompleted()) {
        auto elapsed = juce::Time::getMillisecondCounter() - startTime;
        if (elapsed >= static_cast<juce::uint32>(maxTimeoutMs)) break;

        if (isMsgThread) {
#if JUCE_MODAL_LOOPS_PERMITTED
            juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
#endif
        }
    }
    return isGuestAlive() && isHandshakeCompleted();
}

std::string GuestServiceClient::submitJob(const std::string& trackId, double startBeat, double lengthBeats, int pitch, const std::string& voice, const std::string& sourceMidiTrackId, const std::string& sourceMidiRegionId, const ProjectJobContext& context)
{
    if (!isGuestAlive() || !isHandshakeCompleted()) {
        if (!startGuest()) {
            return "";
        }
        if (!waitForHandshake(5000)) {
            return "";
        }
    }

    std::string jobId = "gjob_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()).toStdString();

    // INVARIANT: At most one job claim can be active across threads. Clear mActiveJobId on any subsequent error.
    {
        const juce::ScopedLock sl(mJobMutex);
        if (!mActiveJobId.empty()) {
            auto it = mJobs.find(mActiveJobId);
            if (it != mJobs.end() && it->second.status != "cancelled") {
                std::ostringstream oss; oss <<  "GuestServiceClient: Job submission rejected because an active job (" << mActiveJobId << ") is already running.\n"; writeGlobalAppLog("App", oss.str());
                return "";
            }
        }
        mActiveJobId = jobId;
    }

    auto clearClaimAndNotifyError = [this, &jobId](const std::string& reason) {
        {
            const juce::ScopedLock sl(mJobMutex);
            auto it = mJobs.find(jobId);
            if (it != mJobs.end()) {
                it->second.status = "error";
                it->second.errorReason = reason;
            }
            if (mActiveJobId == jobId) {
                mActiveJobId.clear();
            }
        }
        notifyFailed(jobId, reason);
    };

    juce::File rootDir;
    if (!mProject.projectFilePath.empty()) {
        rootDir = juce::File(mProject.projectFilePath).getParentDirectory();
    } else if (!mProject.sandboxProjectRoot.empty()) {
        rootDir = juce::File(mProject.sandboxProjectRoot);
    } else {
        rootDir = juce::File::getCurrentWorkingDirectory();
    }

    juce::File genDir = rootDir.getChildFile(".generated");
    if (!genDir.exists()) {
        if (!genDir.createDirectory()) {
            clearClaimAndNotifyError("Failed to create .generated directory");
            return "";
        }
    }

    juce::File audioFile = genDir.getChildFile(jobId + ".wav");

    bool hasMidiTrack = !sourceMidiTrackId.empty() && !sourceMidiRegionId.empty();
    std::string jobType = hasMidiTrack ? "singing_request" : "sine_test";

    GuestJob job;
    job.jobId = jobId;
    job.type = jobType;
    job.trackId = trackId;
    job.startBeat = startBeat;
    job.lengthBeats = lengthBeats;
    job.status = "queued";
    job.audioFile = audioFile.getFullPathName().toStdString();
    const std::string effectiveVoice = resolveEffectiveVoice(
        mProject, trackId, sourceMidiRegionId, voice, getAvailableVoices());
    job.voice = effectiveVoice;
    job.modelVersion = getModelVersion();
    job.sourceMidiTrackId = sourceMidiTrackId;
    job.sourceMidiRegionId = sourceMidiRegionId;
    job.requestBpm = mProject.bpm;
    job.projectId = context.projectId;
    job.sessionGeneration = context.sessionGeneration;
    job.sourceRevision = context.sourceRevision;
    job.affectedIds = context.affectedIds;
    job.outputGeneration = context.outputGeneration;

    int rpcId = mNextJsonRpcId++;
    {
        const juce::ScopedLock sl(mJobMutex);
        mJobs[jobId] = job;
        mActiveJobId = jobId;
        mPendingRpcRequests[rpcId] = {jobId, "submit_job"};
    }

    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));
    params->setProperty("type", juce::String(jobType));
    params->setProperty("spec_version", "1.1");
    if (!effectiveVoice.empty()) {
        params->setProperty("voice", juce::String(effectiveVoice));
    }

    if (hasMidiTrack) {
        juce::var singingPayload = createSingingPayload(mProject, sourceMidiTrackId, sourceMidiRegionId, startBeat, lengthBeats, audioFile, 44100);
        if (auto* payloadObj = singingPayload.getDynamicObject()) {
            payloadObj->setProperty("pitch", pitch);
        }
        params->setProperty("params", singingPayload);
    } else {
        juce::DynamicObject::Ptr subParams = new juce::DynamicObject();
        subParams->setProperty("pitch", pitch);
        subParams->setProperty("bpm", mProject.bpm);
        subParams->setProperty("beats", lengthBeats);
        subParams->setProperty("filePath", audioFile.getFullPathName());
        params->setProperty("params", juce::var(subParams.get()));
    }

    if (hasMidiTrack) {
        const juce::ScopedLock sl(mJobMutex);
        mJobs[jobId].singingRequestPayload = juce::JSON::toString(params->getProperty("params")).toStdString();
    }

    juce::DynamicObject::Ptr req = new juce::DynamicObject();
    req->setProperty("jsonrpc", "2.0");
    req->setProperty("id", rpcId);
    req->setProperty("method", "submit_job");
    req->setProperty("params", juce::var(params.get()));

    if (!writeToGuest(juce::var(req.get()))) {
        clearClaimAndNotifyError("Write to guest helper failed");
        return "";
    }
    return jobId;
}

std::string GuestServiceClient::submitRegenerateJob(const std::string& regenerateRegionId, const std::string& trackId, double startBeat, double lengthBeats, const std::string& voice, const std::string& payloadJson, const ProjectJobContext& context)
{
    if (!isGuestAlive()) return "";

    std::string jobId = "gjob_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()).toStdString();

    // INVARIANT: At most one job claim can be active across threads. Clear mActiveJobId on any subsequent error.
    {
        const juce::ScopedLock sl(mJobMutex);
        if (!mActiveJobId.empty()) {
            auto it = mJobs.find(mActiveJobId);
            if (it != mJobs.end() && it->second.status != "cancelled") {
                std::ostringstream oss; oss <<  "GuestServiceClient: Job submission rejected because an active job (" << mActiveJobId << ") is already running.\n"; writeGlobalAppLog("App", oss.str());
                return "";
            }
        }
        mActiveJobId = jobId;
    }

    auto clearClaimAndNotifyError = [this, &jobId](const std::string& reason) {
        {
            const juce::ScopedLock sl(mJobMutex);
            auto it = mJobs.find(jobId);
            if (it != mJobs.end()) {
                it->second.status = "error";
                it->second.errorReason = reason;
            }
            if (mActiveJobId == jobId) {
                mActiveJobId.clear();
            }
        }
        notifyFailed(jobId, reason);
    };

    juce::File rootDir;
    if (!mProject.projectFilePath.empty()) {
        rootDir = juce::File(mProject.projectFilePath).getParentDirectory();
    } else if (!mProject.sandboxProjectRoot.empty()) {
        rootDir = juce::File(mProject.sandboxProjectRoot);
    } else {
        rootDir = juce::File::getCurrentWorkingDirectory();
    }

    juce::File genDir = rootDir.getChildFile(".generated");
    if (!genDir.exists()) {
        if (!genDir.createDirectory()) {
            clearClaimAndNotifyError("Failed to create .generated directory");
            return "";
        }
    }

    juce::File audioFile = genDir.getChildFile(jobId + ".wav");

    GuestJob job;
    job.jobId = jobId;
    job.type = "singing_request";
    job.trackId = trackId;
    job.startBeat = startBeat;
    job.lengthBeats = lengthBeats;
    job.status = "queued";
    job.audioFile = audioFile.getFullPathName().toStdString();
    job.voice = voice;
    job.modelVersion = getModelVersion();
    job.singingRequestPayload = payloadJson;
    job.regenerateRegionId = regenerateRegionId;
    job.requestBpm = mProject.bpm;
    job.projectId = context.projectId;
    job.sessionGeneration = context.sessionGeneration;
    job.sourceRevision = context.sourceRevision;
    job.affectedIds = context.affectedIds;
    job.outputGeneration = context.outputGeneration;

    int rpcId = mNextJsonRpcId++;
    {
        const juce::ScopedLock sl(mJobMutex);
        mJobs[jobId] = job;
        mActiveJobId = jobId;
        mPendingRpcRequests[rpcId] = {jobId, "submit_job"};
    }

    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));
    params->setProperty("type", "singing_request");
    params->setProperty("spec_version", "1.1");
    if (!voice.empty()) {
        params->setProperty("voice", juce::String(voice));
    }

    juce::var parsedParams = juce::JSON::parse(payloadJson);
    if (auto* parsedObj = parsedParams.getDynamicObject()) {
        parsedObj->setProperty("filePath", audioFile.getFullPathName());
    }
    params->setProperty("params", parsedParams);

    juce::DynamicObject::Ptr req = new juce::DynamicObject();
    req->setProperty("jsonrpc", "2.0");
    req->setProperty("id", rpcId);
    req->setProperty("method", "submit_job");
    req->setProperty("params", juce::var(params.get()));

    if (!writeToGuest(juce::var(req.get()))) {
        clearClaimAndNotifyError("Write to guest helper failed");
        return "";
    }
    return jobId;
}

bool GuestServiceClient::cancelJob(const std::string& jobId)
{
    int rpcId = mNextJsonRpcId++;
    {
        const juce::ScopedLock sl(mJobMutex);
        auto it = mJobs.find(jobId);
        if (it == mJobs.end()) return false;

        it->second.status = "cancelled";
        if (mActiveJobId == jobId) {
            mActiveJobId.clear();
        }
        mPendingRpcRequests[rpcId] = {jobId, "cancel_job"};
    }

    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));

    juce::DynamicObject::Ptr req = new juce::DynamicObject();
    req->setProperty("jsonrpc", "2.0");
    req->setProperty("id", rpcId);
    req->setProperty("method", "cancel_job");
    req->setProperty("params", juce::var(params.get()));

    std::ostringstream oss; oss <<  "[guest_client] Sending cancel_job request for job: " << jobId << "\n"; writeGlobalAppLog("App", oss.str());
    return writeToGuest(juce::var(req.get()));
}

bool GuestServiceClient::markJobImported(const std::string& jobId)
{
    const juce::ScopedLock sl(mJobMutex);
    auto it = mJobs.find(jobId);
    if (it != mJobs.end()) {
        if (it->second.imported) return false;
        it->second.imported = true;
        return true;
    }
    return false;
}

bool GuestServiceClient::claimJobImport(const std::string& jobId,
                                        const ProjectJobContext& current,
                                        std::string& outReason)
{
    const juce::ScopedLock sl(mJobMutex);
    auto it = mJobs.find(jobId);
    if (it == mJobs.end()) { outReason = "guest job is no longer observable"; return false; }
    auto& job = it->second;
    if (job.imported) { outReason = "guest result was already committed"; return false; }
    if (job.status != "ok") { outReason = "guest job is not successfully complete"; return false; }
    if (job.projectId.empty() || job.projectId != current.projectId
        || job.sessionGeneration != current.sessionGeneration
        || job.sourceRevision != current.sourceRevision
        || job.affectedIds != current.affectedIds) {
        job.status = "stale";
        job.errorReason = "Result retained but not applied: song, session, revision, or affected objects changed";
        outReason = job.errorReason;
        return false;
    }
    job.imported = true;
    outReason.clear();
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
    if (mActiveJobId.empty()) return false;
    auto it = mJobs.find(mActiveJobId);
    if (it != mJobs.end() && it->second.status == "cancelled") return false;
    return true;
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
                if (lineBuffer.size() > 10 * 1024 * 1024) { // 10MB limit
                    std::ostringstream oss; oss <<  "Abuse Violation: Guest stdout line exceeds 10 MB limit. Killing guest.\n"; writeGlobalAppLog("App", oss.str());
                    std::string jobIdToNotify;
                    {
                        const juce::ScopedLock lock(mJobMutex);
                        jobIdToNotify = mActiveJobId;
                    }
                    if (!jobIdToNotify.empty()) {
                        notifyFailed(jobIdToNotify, "helper exceeded memory limit");
                    }
                    stopGuest();
                    break;
                }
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
            std::string jobIdToNotify;
            {
                const juce::ScopedLock lock(mJobMutex);
                jobIdToNotify = mActiveJobId;
            }
            if (!jobIdToNotify.empty()) {
                notifyFailed(jobIdToNotify, "helper died");
            }
            stopGuest();
        }
    }
}

void GuestServiceClient::handleIncomingLine(const std::string& line)
{
    if (!isJsonDepthSafe(juce::String(line))) {
        std::ostringstream oss; oss <<  "Error: Guest stdout JSON nesting limit exceeded.\n"; writeGlobalAppLog("App", oss.str());
        std::string jobIdToNotify;
        {
            const juce::ScopedLock lock(mJobMutex);
            jobIdToNotify = mActiveJobId;
        }
        if (!jobIdToNotify.empty()) {
            notifyFailed(jobIdToNotify, "helper sent malformed JSON");
        }
        stopGuest();
        return;
    }
    juce::var json = juce::JSON::parse(line);
    if (json.isVoid()) return;

    auto* obj = json.getDynamicObject();
    if (!obj) return;

    if (mHandshakeCompleted) {
        mLastHeartbeatTime = juce::Time::getApproximateMillisecondCounter();
        mGuestIsAlive = true;
    }

    if (obj->hasProperty("method")) {
        juce::String method = obj->getProperty("method").toString();
        juce::var params = obj->getProperty("params");

        if (method == "alive") {
            // Liveness refreshed above on all messages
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
                {
                    // R29 §2: WHICH RESULTS THIS CLIENT IS STILL LISTENING FOR.
                    //
                    // The guard used to be `jobId != mActiveJobId` alone, and it
                    // silently ate every cancellation. `cancelJob` clears
                    // mActiveJobId the moment it sends the request -- it has to,
                    // or a guest that dies mid-cancel would block every later job
                    // with "an active job is already running" forever -- so by the
                    // time the guest answered "cancelled", the answer belonged to
                    // no active job and was dropped. `notifyCancelled` was never
                    // reached, no listener was ever told, and the acknowledgement
                    // the E2E suite has been asking for since 2026-09-07 could not
                    // arrive however long it waited.
                    //
                    // A job we cancelled is still a job we own and whose ending we
                    // want. A job we never launched, or one already torn down, is
                    // still ignored, so A29-11's teardown is untouched.
                    const juce::ScopedLock sl(mJobMutex);
                    auto known = mJobs.find(jobId);
                    if (known == mJobs.end()) {
                        return;
                    }
                    if (jobId != mActiveJobId && known->second.status != "cancelled") {
                        return;
                    }
                }
                std::string status = paramsObj->getProperty("status").toString().toStdString();
                std::string audioFile = paramsObj->getProperty("audio_file").toString().toStdString();
                std::string reason = paramsObj->getProperty("reason").toString().toStdString();

                std::string trackId;
                double startBeat = 0.0;
                double lengthBeats = 4.0;
                bool isCancelled = false;

                {
                    const juce::ScopedLock sl(mJobMutex);
                    auto it = mJobs.find(jobId);
                    if (it != mJobs.end()) {
                        if (it->second.status == "cancelled" || status == "cancelled") {
                            isCancelled = true;
                        }
                        it->second.status = isCancelled ? "cancelled" : status;
                        it->second.audioFile = audioFile;
                        it->second.errorReason = reason;

                        double latencySec = 0.0;
                        if (paramsObj->hasProperty("latency_seconds")) {
                            latencySec = static_cast<double>(paramsObj->getProperty("latency_seconds"));
                        }
                        it->second.latencySeconds = latencySec;

                        trackId = it->second.trackId;
                        startBeat = it->second.startBeat;
                        lengthBeats = it->second.lengthBeats;

                        if (mActiveJobId == jobId) {
                            mActiveJobId.clear();
                        }
                    }
                }

                if (isCancelled || status == "cancelled") {
                    notifyCancelled(jobId);
                } else if (status == "ok") {
                    juce::File resolvedFile;
                    if (!audioFile.empty() && !isPathSafe(audioFile, mProject, resolvedFile, false)) {
                        writeGlobalAppLog("GuestServiceClient", "Security Violation: Guest result audio_file outside sandbox: " + audioFile + ". Killing guest.");
                        notifyFailed(jobId, "Security violation: Guest result audio_file outside sandbox: " + audioFile);
                        stopGuest();
                    } else {
                        notifyFinished(jobId, audioFile, trackId, startBeat, lengthBeats);
                    }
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
                    const juce::ScopedLock sl(mJobMutex);
                    if (resObj->hasProperty("voices")) {
                        mAvailableVoices.clear();
                        mVoicesWithMetadata.clear();
                        if (auto* arr = resObj->getProperty("voices").getArray()) {
                            for (int i = 0; i < arr->size(); ++i) {
                                auto item = arr->getReference(i);
                                GuestVoice v;
                                if (item.isObject()) {
                                    auto* vObj = item.getDynamicObject();
                                    if (vObj) {
                                        v.id = vObj->getProperty("id").toString().toStdString();
                                        v.displayName = vObj->hasProperty("displayName") ? vObj->getProperty("displayName").toString().toStdString() : v.id;
                                        if (vObj->hasProperty("tags") && vObj->getProperty("tags").isArray()) {
                                            if (auto* tagArr = vObj->getProperty("tags").getArray()) {
                                                for (int t = 0; t < tagArr->size(); ++t) {
                                                    v.tags.push_back(tagArr->getReference(t).toString().toStdString());
                                                }
                                            }
                                        }
                                        v.licenseName = vObj->hasProperty("license") ? vObj->getProperty("license").toString().toStdString() : (vObj->hasProperty("licenseName") ? vObj->getProperty("licenseName").toString().toStdString() : "");
                                        v.provenance = vObj->hasProperty("provenance") ? vObj->getProperty("provenance").toString().toStdString() : "";
                                        if (!v.licenseName.empty() && !v.provenance.empty()) {
                                            v.isVerified = true;
                                        } else {
                                            v.isVerified = false;
                                            v.rejectionReason = "Unverifiable: missing required license or provenance fields";
                                        }
                                    }
                                } else {
                                    std::string nameStr = item.toString().toStdString();
                                    v.id = nameStr;
                                    v.displayName = nameStr;
                                    v.licenseName = "";
                                    v.provenance = "";
                                    v.isVerified = false;
                                    v.rejectionReason = "guest did not supply license metadata";
                                }
                                mVoicesWithMetadata.push_back(v);
                                if (v.isVerified) {
                                    mAvailableVoices.push_back(v.id);
                                }
                            }
                        }
                    }
                    if (resObj->hasProperty("model_name")) {
                        mModelVersion = resObj->getProperty("model_name").toString().toStdString();
                    } else {
                        mModelVersion = "tocco_svs";
                    }
                    if (resObj->hasProperty("capabilities")) {
                        mGuestCapabilities.clear();
                        if (auto* capsArr = resObj->getProperty("capabilities").getArray()) {
                            for (int c = 0; c < capsArr->size(); ++c) {
                                mGuestCapabilities.push_back(capsArr->getReference(c).toString().toStdString());
                            }
                        }
                    }
                    bool wasAlive = mGuestIsAlive.exchange(true);
                    mHandshakeCompleted = true;
                    mLastHeartbeatTime = juce::Time::getApproximateMillisecondCounter();
                    if (!wasAlive) {
                        notifyStatusChanged(true);
                    }
                }
            }
        } else {
            std::string jobId;
            std::string method;
            bool found = false;
            {
                const juce::ScopedLock sl(mJobMutex);
                auto it = mPendingRpcRequests.find(id);
                if (it != mPendingRpcRequests.end()) {
                    jobId = it->second.first;
                    method = it->second.second;
                    mPendingRpcRequests.erase(it);
                    found = true;
                }
            }
            if (found) {
                if (obj->hasProperty("error")) {
                    juce::var error = obj->getProperty("error");
                    std::string errMsg = "RPC error";
                    if (error.isObject()) {
                        if (auto* errObj = error.getDynamicObject()) {
                            errMsg = errObj->getProperty("message").toString().toStdString();
                            if (errObj->hasProperty("data")) {
                                errMsg += ": " + errObj->getProperty("data").toString().toStdString();
                            }
                        }
                    }
                    juce::Logger::writeToLog("GuestServiceClient: RPC request " + juce::String(id) + " (" + method + ") failed: " + errMsg);
                    if (method == "submit_job") {
                        notifyFailed(jobId, errMsg);
                    }
                } else {
                    juce::Logger::writeToLog("GuestServiceClient: RPC request " + juce::String(id) + " (" + method + ") succeeded.");
                }
            }
        }
    }
}

void GuestServiceClient::handleProcessExit()
{
    mGuestIsAlive = false;
    mHandshakeCompleted = false;
#if JUCE_WINDOWS
    // The protocol parent is gone. Close its containment immediately so a
    // Demucs child cannot outlive a crash and keep writing after terminal state.
    {
        std::lock_guard<std::mutex> lock(mLifecycleMutex);
        HANDLE jobObject = mJobObjectHandle;
        mJobObjectHandle = nullptr;
        if (jobObject != nullptr) {
            TerminateJobObject(jobObject, 1);
            CloseHandle(jobObject);
        }
    }
#endif
    notifyStatusChanged(false);

    std::string exitMsg = "helper exited";
    int lastCode = mLastExitCode.load();
    if (lastCode != -1) {
        exitMsg = "helper exited (exit code " + std::to_string(lastCode) + ")";
    } else {
#if JUCE_WINDOWS
        std::lock_guard<std::mutex> lock(mLifecycleMutex);
        if (mProcessHandle != nullptr) {
            DWORD exitCode = 0;
            if (GetExitCodeProcess(mProcessHandle, &exitCode) && exitCode != STILL_ACTIVE) {
                exitMsg = "helper exited (exit code " + std::to_string(exitCode) + ")";
            }
        }
#endif
    }

    std::string failedJobId;
    std::vector<std::pair<std::string, std::string>> orphanedRpcs;
    {
        const juce::ScopedLock sl(mJobMutex);
        if (!mActiveJobId.empty()) {
            failedJobId = mActiveJobId;
            auto it = mJobs.find(mActiveJobId);
            if (it != mJobs.end()) {
                it->second.status = "error";
                it->second.errorReason = exitMsg;
            }
            mActiveJobId.clear();
        }
        for (const auto& [rpcId, pair] : mPendingRpcRequests) {
            orphanedRpcs.push_back(pair);
        }
        mPendingRpcRequests.clear();
    }

    if (!failedJobId.empty()) {
        if (!mServiceId.empty())
            quarantineService(mServiceId, exitMsg);
        notifyFailed(failedJobId, exitMsg);
    }
    for (const auto& rpc : orphanedRpcs) {
        if (rpc.first != failedJobId) {
            notifyFailed(rpc.first, exitMsg);
        }
    }
}

bool GuestServiceClient::writeToGuest(const juce::var& json)
{
    juce::String jsonStr = juce::JSON::toString(json, true);
    std::string stdStr = jsonStr.toStdString() + "\n";
#if JUCE_WINDOWS
    std::lock_guard<std::mutex> lock(mLifecycleMutex);
    if (mChildStd_IN_Wr == nullptr) {
        // In mock unit test environments, process handle isn't spawned but guest state is simulated
        return mGuestIsAlive.load();
    }
    DWORD bytesWritten = 0;
    BOOL ok = WriteFile(mChildStd_IN_Wr, stdStr.c_str(), (DWORD)stdStr.length(), &bytesWritten, NULL);
    return (ok && bytesWritten == (DWORD)stdStr.length());
#else
    return false;
#endif
}

void GuestServiceClient::notifyProgress(const std::string& jobId, float fraction, const std::string& stage)
{
    auto aliveToken = mAliveToken;
    juce::MessageManager::getInstance()->callAsync([this, aliveToken, jobId, fraction, stage]() {
        if (!*aliveToken) return;
        mListeners.call([jobId, fraction, stage](GuestServiceClientListener& l) {
            l.onJobProgress(jobId, fraction, stage);
        });
    });
}

void GuestServiceClient::notifyFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats)
{
    auto aliveToken = mAliveToken;
    juce::MessageManager::getInstance()->callAsync([this, aliveToken, jobId, audioFile, trackId, startBeat, lengthBeats]() {
        if (!*aliveToken) return;
        juce::File resolvedFile;
        bool safe = false;

        juce::File rootDir;
        if (!mProject.projectFilePath.empty()) {
            rootDir = juce::File(mProject.projectFilePath).getParentDirectory();
        } else if (!mProject.sandboxProjectRoot.empty()) {
            rootDir = juce::File(mProject.sandboxProjectRoot);
        } else {
            rootDir = juce::File::getCurrentWorkingDirectory();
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

        double latencySec = 0.0;
        double requestBpm = 120.0;
        {
            const juce::ScopedLock sl(mJobMutex);
            auto it = mJobs.find(jobId);
            if (it != mJobs.end()) {
                latencySec = it->second.latencySeconds;
                requestBpm = it->second.requestBpm;
            }
        }

        double adjustedStartBeat = startBeat;
        if (latencySec > 0.0) {
            // F32c s1: the guest's audio arrived a number of SECONDS late, and how
            // many beats that is depends on the tempo where it lands. requestBpm
            // is the song's tempo at the moment the job was sent, which is the
            // right answer only for a song that has one; the map answers it for
            // the beat this take is actually being placed at.
            double latencyBeats = startBeat - mProject.tempoMap.advanceSeconds(startBeat, -latencySec, requestBpm);
            adjustedStartBeat -= latencyBeats;
            if (adjustedStartBeat < 0.0) {
                juce::Logger::writeToLog("Warning: Latency subtraction excess clamped at beat 0. Latency offset was " + juce::String(latencyBeats) + " beats.");
                adjustedStartBeat = 0.0;
            }
        }

        if (safe) {
            mListeners.call([jobId, resolvedFile, trackId, adjustedStartBeat, lengthBeats](GuestServiceClientListener& l) {
                l.onJobFinished(jobId, resolvedFile.getFullPathName().toStdString(), trackId, adjustedStartBeat, lengthBeats);
            });
        } else {
            std::ostringstream oss; oss <<  "SECURITY WARNING: Guest returned file outside .generated sandbox: " << audioFile << std::endl; writeGlobalAppLog("App", oss.str());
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

GuestServiceClient::QuietFailures::QuietFailures(GuestServiceClient& client) : mClient(client) {
    const juce::ScopedLock lock(mClient.mQuietLock);
    mClient.mQuietThread = juce::Thread::getCurrentThreadId();
    mClient.mQuietReason.clear();
}

GuestServiceClient::QuietFailures::~QuietFailures() {
    const juce::ScopedLock lock(mClient.mQuietLock);
    mClient.mQuietThread = nullptr;
}

std::string GuestServiceClient::QuietFailures::reason() const {
    const juce::ScopedLock lock(mClient.mQuietLock);
    return mClient.mQuietReason;
}

void GuestServiceClient::markAgentJob(const std::string& jobId) {
    const juce::ScopedLock lock(mQuietLock);
    mAgentJobs.insert(jobId);
}

bool GuestServiceClient::isAgentJob(const std::string& jobId) const {
    const juce::ScopedLock lock(mQuietLock);
    return mAgentJobs.count(jobId) > 0;
}

void GuestServiceClient::notifyFailed(const std::string& jobId, const std::string& reason)
{
    {
        // Only this thread's failures are the waiting caller's; a job dying on the reader
        // thread at the same moment is someone else's news and must still be delivered.
        const juce::ScopedLock lock(mQuietLock);
        if (mQuietThread != nullptr && mQuietThread == juce::Thread::getCurrentThreadId()) {
            mQuietReason = reason;
            return;
        }
    }
    auto aliveToken = mAliveToken;
    juce::MessageManager::getInstance()->callAsync([this, aliveToken, jobId, reason]() {
        if (!*aliveToken) return;
        mListeners.call([jobId, reason](GuestServiceClientListener& l) {
            l.onJobFailed(jobId, reason);
        });
    });
}

void GuestServiceClient::notifyCancelled(const std::string& jobId)
{
    std::ostringstream oss; oss <<  "[guest_client] notifyCancelled: " << jobId << "\n"; writeGlobalAppLog("App", oss.str());
    auto aliveToken = mAliveToken;
    juce::MessageManager::getInstance()->callAsync([this, aliveToken, jobId]() {
        if (!*aliveToken) return;
        mListeners.call([jobId](GuestServiceClientListener& l) {
            l.onJobCancelled(jobId);
        });
    });
}

void GuestServiceClient::notifyStatusChanged(bool isAlive)
{
    auto aliveToken = mAliveToken;
    juce::MessageManager::getInstance()->callAsync([this, aliveToken, isAlive]() {
        if (!*aliveToken) return;
        mListeners.call([isAlive](GuestServiceClientListener& l) {
            l.onGuestStatusChanged(isAlive);
        });
    });
}

juce::var GuestServiceClient::createSingingPayload(const ProjectState& project, const std::string& trackId, const std::string& regionId, double startBeat, double lengthBeats, const juce::File& audioFile, int sampleRate)
{
    // Force recompile: Generate Singing Request JSON payload for SVS guest helper
    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("filePath", audioFile.getFullPathName());
    params->setProperty("sample_rate", sampleRate);
    params->setProperty("project_key", juce::String(project.keyRoot));
    params->setProperty("project_scale", juce::String(project.keyScale));
    params->setProperty("bpm", project.bpm);
    params->setProperty("beats", lengthBeats);
    params->setProperty("start_beat", startBeat);

    juce::Array<juce::var> tempoMap;
    juce::DynamicObject::Ptr tempoPoint = new juce::DynamicObject();
    tempoPoint->setProperty("beat", 0.0);
    tempoPoint->setProperty("bpm", project.bpm);
    tempoMap.add(juce::var(tempoPoint.get()));
    params->setProperty("tempo_map", juce::var(tempoMap));

    juce::Array<juce::var> notesArr;

    const Track* targetTrack = nullptr;
    for (const auto& track : project.tracks) {
        if (track.id == trackId) {
            targetTrack = &track;
            break;
        }
    }

    if (targetTrack) {
        struct NoteWithAbsTime {
            const MidiNote* note;
            double absStartBeat;
            double lengthBeats;
        };
        std::vector<NoteWithAbsTime> rangeNotes;
        for (const auto& region : targetTrack->regions) {
            if (region.type != RegionType::Midi) continue;
            if (!regionId.empty() && region.id != regionId) continue;
            
            for (const auto& note : region.midiNotes) {
                if (note.startBeat < 0.0 || note.startBeat >= region.lengthBeats) {
                    continue;
                }
                double absStart = region.startBeat + note.startBeat;
                if (absStart >= startBeat && absStart < startBeat + lengthBeats) {
                    double actualLength = note.lengthBeats;
                    if (note.startBeat + actualLength > region.lengthBeats) {
                        actualLength = region.lengthBeats - note.startBeat;
                    }
                    if (absStart + actualLength > startBeat + lengthBeats) {
                        actualLength = (startBeat + lengthBeats) - absStart;
                    }
                    rangeNotes.push_back({&note, absStart, actualLength});
                }
            }
        }
        
        std::sort(rangeNotes.begin(), rangeNotes.end(), [](const NoteWithAbsTime& a, const NoteWithAbsTime& b) {
            return a.absStartBeat < b.absStartBeat;
        });

        for (const auto& wrapper : rangeNotes) {
            const auto& note = *(wrapper.note);
            juce::DynamicObject::Ptr noteObj = new juce::DynamicObject();
            noteObj->setProperty("pitch", note.pitch);
            noteObj->setProperty("start_beat", wrapper.absStartBeat);
            noteObj->setProperty("length_beats", wrapper.lengthBeats);
            noteObj->setProperty("velocity", note.velocity);
            noteObj->setProperty("pitch_offset_cents", note.pitchOffsetCents);
            std::string syllabic, cleanText;
            parseSyllable(note.lyric, syllabic, cleanText);
            noteObj->setProperty("lyric", juce::String(note.lyric));
            noteObj->setProperty("is_melisma", note.isMelisma);
            noteObj->setProperty("syllabic", juce::String(syllabic));

            notesArr.add(juce::var(noteObj.get()));
        }
    }

    params->setProperty("notes", juce::var(notesArr));
    return juce::var(params.get());
}

std::pair<int, int> GuestServiceClient::countTruncatedNotes(const Region& midiRegion, double startBeat, double lengthBeats)
{
    int excluded = 0;
    int clipped = 0;
    for (const auto& note : midiRegion.midiNotes) {
        if (note.startBeat < 0.0 || note.startBeat >= midiRegion.lengthBeats) {
            excluded++;
            continue;
        }
        double absStart = midiRegion.startBeat + note.startBeat;
        if (absStart < startBeat || absStart >= startBeat + lengthBeats) {
            excluded++;
        } else {
            bool clippedByRegion = (note.startBeat + note.lengthBeats > midiRegion.lengthBeats);
            bool clippedByWindow = (absStart + note.lengthBeats > startBeat + lengthBeats);
            if (clippedByRegion || clippedByWindow) {
                clipped++;
            }
        }
    }
    return {excluded, clipped};
}

std::vector<std::string> GuestServiceClient::getAvailableVoices() const
{
    const juce::ScopedLock sl(mJobMutex);
    return mAvailableVoices;
}

std::vector<GuestVoice> GuestServiceClient::getVoicesWithMetadata() const
{
    const juce::ScopedLock sl(mJobMutex);
    return mVoicesWithMetadata;
}

void GuestServiceClient::setVoicesWithMetadata(const std::vector<GuestVoice>& voices)
{
    const juce::ScopedLock sl(mJobMutex);
    mVoicesWithMetadata = voices;
    mAvailableVoices.clear();
    for (const auto& v : mVoicesWithMetadata) {
        if (v.isVerified) {
            mAvailableVoices.push_back(v.id);
        }
    }
}

std::string GuestServiceClient::getModelVersion() const
{
    const juce::ScopedLock sl(mJobMutex);
    return mModelVersion;
}

std::vector<std::string> GuestServiceClient::getGuestCapabilities() const
{
    const juce::ScopedLock sl(mJobMutex);
    return mGuestCapabilities;
}

bool GuestServiceClient::isServiceQuarantined(const std::string& serviceId)
{
    const juce::ScopedLock sl(mJobMutex);
    const auto it = mQuarantinedServices.find(serviceId);
    if (it != mQuarantinedServices.end() && it->second) {
        auto tsIt = mQuarantineTimestamps.find(serviceId);
        if (tsIt != mQuarantineTimestamps.end()) {
            juce::int64 now = juce::Time::currentTimeMillis();
            if (now - tsIt->second >= 60000) { // 60s cooldown
                mQuarantinedServices[serviceId] = false;
                mQuarantineReasons.erase(serviceId);
                mQuarantineTimestamps.erase(serviceId);
                return false;
            }
        }
        return true;
    }
    return false;
}

void GuestServiceClient::quarantineService(const std::string& serviceId, const std::string& reason)
{
    const juce::ScopedLock sl(mJobMutex);
    mQuarantinedServices[serviceId] = true;
    mQuarantineReasons[serviceId] = reason;
    mQuarantineTimestamps[serviceId] = juce::Time::currentTimeMillis();
}

void GuestServiceClient::unquarantineService(const std::string& serviceId)
{
    const juce::ScopedLock sl(mJobMutex);
    mQuarantinedServices[serviceId] = false;
    mQuarantineReasons.erase(serviceId);
    mQuarantineTimestamps.erase(serviceId);
}

std::string GuestServiceClient::getQuarantineReason(const std::string& serviceId) const
{
    const juce::ScopedLock sl(mJobMutex);
    const auto it = mQuarantineReasons.find(serviceId);
    if (it != mQuarantineReasons.end()) {
        return it->second;
    }
    return "";
}

std::string GuestServiceClient::submitCapabilityJob(const std::string& serviceId, const std::string& capabilityName, const std::string& trackId, double startBeat, double lengthBeats, const juce::var& payload)
{
    if (isServiceQuarantined(serviceId)) {
        std::string reason = "Service '" + serviceId + "' is quarantined: " + getQuarantineReason(serviceId);
        std::ostringstream oss; oss <<  "GuestServiceClient: " << reason << "\n"; writeGlobalAppLog("App", oss.str());
        notifyFailed("capability_job", reason);
        return "";
    }

    std::string valErr = ServiceRegistry::getInstance().validateCapabilityRequest(serviceId, capabilityName, "1.0");
    if (!valErr.empty()) {
        std::ostringstream oss; oss <<  "GuestServiceClient: " << valErr << "\n"; writeGlobalAppLog("App", oss.str());
        notifyFailed("capability_job", valErr);
        return "";
    }

    {
        const juce::ScopedLock sl(mJobMutex);
        int submittedJobCount = static_cast<int>(mJobs.size());
        if (mProject.serviceBudget > 0 && submittedJobCount >= mProject.serviceBudget) {
            std::string reason = "Service budget limit reached (" + std::to_string(submittedJobCount) + "/" + std::to_string(mProject.serviceBudget) + ")";
            std::ostringstream oss; oss <<  "GuestServiceClient: " << reason << "\n"; writeGlobalAppLog("App", oss.str());
            notifyFailed("capability_job", reason);
            return "";
        }
    }

    if (!isGuestAlive() || !isHandshakeCompleted()) {
        if (!startGuest() || !waitForHandshake(5000)) return "";
    }

    {
        const juce::ScopedLock sl(mJobMutex);
        if (std::find(mGuestCapabilities.begin(), mGuestCapabilities.end(), capabilityName)
                == mGuestCapabilities.end()) {
            const std::string reason = "Capability refusal: guest service '" + serviceId
                + "' did not advertise capability '" + capabilityName + "' during handshake";
            notifyFailed("capability_job", reason);
            return "";
        }
    }

    std::string jobId = "gjob_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()).toStdString();
    {
        const juce::ScopedLock sl(mJobMutex);
        if (!mActiveJobId.empty()) {
            auto it = mJobs.find(mActiveJobId);
            if (it != mJobs.end() && it->second.status != "cancelled") return "";
        }
        mActiveJobId = jobId;
    }

    juce::File rootDir = (!mProject.projectFilePath.empty()) ? juce::File(mProject.projectFilePath).getParentDirectory() :
        ((!mProject.sandboxProjectRoot.empty()) ? juce::File(mProject.sandboxProjectRoot) : juce::File::getCurrentWorkingDirectory());
    juce::File genDir = rootDir.getChildFile(".generated");
    if (!genDir.exists()) genDir.createDirectory();
    juce::File audioFile = genDir.getChildFile(jobId + ".wav");

    GuestJob job;
    job.jobId = jobId;
    job.type = capabilityName;
    job.trackId = trackId;
    job.startBeat = startBeat;
    job.lengthBeats = lengthBeats;
    job.status = "queued";
    job.audioFile = audioFile.getFullPathName().toStdString();
    job.requestBpm = mProject.bpm;

    int rpcId = mNextJsonRpcId++;
    {
        const juce::ScopedLock sl(mJobMutex);
        mJobs[jobId] = job;
        mActiveJobId = jobId;
        mPendingRpcRequests[rpcId] = {jobId, "submit_job"};
    }

    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));
    params->setProperty("service", juce::String(serviceId));
    params->setProperty("capability", juce::String(capabilityName));
    params->setProperty("protocol_version", "1.0");
    params->setProperty("params", payload);

    juce::DynamicObject::Ptr req = new juce::DynamicObject();
    req->setProperty("jsonrpc", "2.0");
    req->setProperty("id", rpcId);
    req->setProperty("method", "submit_job");
    req->setProperty("params", juce::var(params.get()));

    if (!writeToGuest(juce::var(req.get()))) {
        {
            const juce::ScopedLock sl(mJobMutex);
            if (mActiveJobId == jobId) mActiveJobId.clear();
        }
        notifyFailed(jobId, "Write to guest helper failed");
        return "";
    }
    return jobId;
}

} // namespace MusiqueBox
