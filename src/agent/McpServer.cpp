/**
 * McpServer implementation handling JSON-RPC 2.0 stdio stream processing
 * and routing incoming tool actions to core DAW commands.
 */
#include <agent/McpServer.h>
#include <agent/GuestServiceClient.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <shadow/ShadowState.h>
#include <common/Version.h>
#include <common/AppLogger.h>
#include <iostream>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#include <windows.h>
#include <conio.h>
#else
#include <unistd.h>
#include <poll.h>
#endif

namespace MusiqueBox {

static bool constantTimeCompare(const std::string& a, const std::string& b) {
    if (a.length() != b.length()) return false;
    unsigned char result = 0;
    for (size_t i = 0; i < a.length(); ++i) {
        result |= (static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]));
    }
    return result == 0;
}


namespace {

thread_local bool t_isProcessingFileIpc = false;

struct ScopedFileIpcContext {
    bool prev;
    ScopedFileIpcContext(bool isFileIpc) : prev(t_isProcessingFileIpc) {
        t_isProcessingFileIpc = isFileIpc;
    }
    ~ScopedFileIpcContext() {
        t_isProcessingFileIpc = prev;
    }
};

bool isStdinReady() {
#ifdef _WIN32
    HANDLE hStdin = GetStdHandle(STD_INPUT_HANDLE);
    if (hStdin == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD fileType = GetFileType(hStdin);
    if (fileType == FILE_TYPE_CHAR) {
        return _kbhit() != 0;
    } else if (fileType == FILE_TYPE_PIPE) {
        DWORD bytesAvail = 0;
        if (PeekNamedPipe(hStdin, NULL, 0, NULL, &bytesAvail, NULL)) {
            return bytesAvail > 0;
        }
    }
    DWORD waitResult = WaitForSingleObject(hStdin, 0);
    return (waitResult == WAIT_OBJECT_0);
#else
    struct pollfd pfd;
    pfd.fd = 0;
    pfd.events = POLLIN;
    int ret = poll(&pfd, 1, 0);
    return (ret > 0 && (pfd.revents & POLLIN));
#endif
}

bool readCharFromStdin(char& c) {
#ifdef _WIN32
    return _read(0, &c, 1) > 0;
#else
    return read(0, &c, 1) > 0;
#endif
}

juce::var makeSchema(const std::vector<std::pair<std::string, juce::var>>& properties, const std::vector<std::string>& requiredFields = {}) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("type", "object");
    if (!properties.empty()) {
        auto* propsObj = new juce::DynamicObject();
        for (const auto& p : properties) {
            propsObj->setProperty(juce::Identifier(p.first), p.second);
        }
        obj->setProperty("properties", juce::var(propsObj));
    }
    if (!requiredFields.empty()) {
        juce::Array<juce::var> reqArr;
        for (const auto& r : requiredFields) {
            reqArr.add(juce::var(juce::String(r)));
        }
        obj->setProperty("required", juce::var(reqArr));
    }
    return juce::var(obj);
}

juce::var makeProp(const std::string& type, const std::string& desc) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("type", juce::var(juce::String(type)));
    obj->setProperty("description", juce::var(juce::String(desc)));
    return juce::var(obj);
}

juce::var makeEnumProp(const std::string& type, const std::string& desc, const std::vector<std::string>& enumValues) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("type", juce::var(juce::String(type)));
    obj->setProperty("description", juce::var(juce::String(desc)));
    juce::Array<juce::var> arr;
    for (const auto& val : enumValues) {
        arr.add(juce::var(juce::String(val)));
    }
    obj->setProperty("enum", arr);
    return juce::var(obj);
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

juce::var makeArrayProp(const std::string& itemType, const std::string& desc) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("type", "array");
    obj->setProperty("description", juce::var(juce::String(desc)));
    auto* items = new juce::DynamicObject();
    items->setProperty("type", juce::var(juce::String(itemType)));
    obj->setProperty("items", juce::var(items));
    return juce::var(obj);
}

} // namespace


// ==========================================
// DECOUPLED COMMAND PARSING HELPERS (each <= 25 lines)
// ==========================================

// ==========================================
// DECOUPLED COMMAND PARSING HELPERS (each <= 25 lines)
// ==========================================

inline bool parseAddInsertEffect(const juce::var& args, AudioEngine& eng, ProjectState& proj, UndoStack& stack) {
    auto* obj = args.getDynamicObject();
    if (!obj) return false;
    std::string trackId = obj->getProperty("track_id").toString().toStdString();
    std::string fxId = obj->getProperty("effect_id").toString().toStdString();
    std::string typeStr = obj->hasProperty("effect_type") ? 
        obj->getProperty("effect_type").toString().toStdString() : 
        obj->getProperty("type").toString().toStdString();
    for (auto& c : typeStr) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    EffectType fxType = (typeStr == "eq") ? EffectType::EQ :
                        ((typeStr == "compressor") ? EffectType::Compressor :
                         ((typeStr == "vst_plugin" || typeStr == "vst3") ? EffectType::VstPlugin : EffectType::Reverb));
    InsertEffect fx{ fxId, fxType, {} };
    if (fxType == EffectType::VstPlugin) {
        fx.pluginPath = obj->getProperty("plugin_path").toString().toStdString();
        fx.pluginName = obj->getProperty("plugin_name").toString().toStdString();
        fx.isInstrument = static_cast<bool>(obj->getProperty("is_instrument"));
        fx.stateBase64 = obj->getProperty("state_base64").toString().toStdString();
    }
    if (auto* paramsObj = obj->getProperty("parameters").getDynamicObject()) {
        for (const auto& entry : paramsObj->getProperties()) {
            fx.parameters[entry.name.toString().toStdString()] = static_cast<float>(entry.value);
        }
    }
    return stack.executeCommand(std::make_unique<AddInsertEffectCommand>(eng, trackId, fx), proj);
}

inline bool parseRemoveInsertEffect(const juce::var& args, AudioEngine& eng, ProjectState& proj, UndoStack& stack) {
    auto* obj = args.getDynamicObject();
    if (!obj) return false;
    std::string trackId = obj->getProperty("track_id").toString().toStdString();
    std::string fxId = obj->getProperty("effect_id").toString().toStdString();
    return stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(eng, trackId, fxId), proj);
}

inline bool parseSetInsertEffectParameter(const juce::var& args, AudioEngine& eng, ProjectState& proj, UndoStack& stack) {
    auto* obj = args.getDynamicObject();
    if (!obj) return false;
    std::string trackId = obj->getProperty("track_id").toString().toStdString();
    std::string fxId = obj->getProperty("effect_id").toString().toStdString();
    std::string paramName = obj->getProperty("parameter_name").toString().toStdString();
    float value = obj->hasProperty("parameter_value") ? 
        static_cast<float>(obj->getProperty("parameter_value")) : 
        static_cast<float>(obj->getProperty("value"));
    return stack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(eng, trackId, fxId, paramName, value), proj);
}

// ==========================================
// MCPSERVER CORE CLASS METHODS
// ==========================================

McpServer::McpServer(ProjectState& project, AudioEngine& engine, UndoStack& undoStack, ShadowStateBuffer& shadowBuffer, bool isHeadless, bool enableFileIpcExplicit)
    : juce::Thread("McpServerThread"), mProject(project), mEngine(engine), mUndoStack(undoStack), mShadowBuffer(shadowBuffer), mIsHeadless(isHeadless), mEnableFileIpcExplicit(enableFileIpcExplicit) {
    auto logStep = [](const std::string& step) {
        writeGlobalAppLog("McpServer", step);
    };
    logStep("Constructor entry.");
    mAliveToken = std::make_shared<std::atomic<bool>>(true);
    mSessionToken = juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()).toStdString();
    mStartedAtIso = juce::Time::getCurrentTime().toString(true, true).toStdString();
    
    // --- STDOUT HARDENING FOR HEADLESS MCP ---
    if (mIsHeadless && std::getenv("TOCCO_NO_STDOUT_REDIRECT") == nullptr) {
        std::cout.flush();
        fflush(stdout);

#ifdef _WIN32
        mOriginalStdoutFd = _dup(1);
        if (_dup2(2, 1) != 0) {
            std::cerr << "Warning: Failed to redirect stdout to stderr on Windows.\n";
        }
#else
        mOriginalStdoutFd = dup(1);
        if (dup2(2, 1) != 0) {
            std::cerr << "Warning: Failed to redirect stdout to stderr on POSIX.\n";
        }
#endif

        mPrivateStdoutFd = mOriginalStdoutFd;
        mOldCoutBuffer = std::cout.rdbuf(std::cerr.rdbuf());
    }

    mIpcDir = resolveIpcDir(mProject);
    logStep("Resolved IPC directory: " + mIpcDir.getFullPathName().toStdString());
    sweepIpcLitter();

    logStep("Calling initializeRegistry...");
    initializeRegistry();

    logStep("Adding listener to GuestServiceClient...");
    if (auto* client = GuestServiceClient::getActiveInstance()) {
        client->addListener(this);
    }
    logStep("Constructor finished.");
}

McpServer::~McpServer() {
    if (mAliveToken) {
        *mAliveToken = false;
    }
    stopServer();

    if (auto* client = GuestServiceClient::getActiveInstance()) {
        client->removeListener(this);
    }

    if (mOldCoutBuffer != nullptr) {
        std::cout.rdbuf(mOldCoutBuffer);
    }
    
    if (mOriginalStdoutFd != -1) {
        std::cout.flush();
        fflush(stdout);
#ifdef _WIN32
        _dup2(mOriginalStdoutFd, 1);
        _close(mOriginalStdoutFd);
#else
        dup2(mOriginalStdoutFd, 1);
        close(mOriginalStdoutFd);
#endif
    }
}

void McpServer::stopServer() {
    if (isThreadRunning()) {
        signalThreadShouldExit();
        stopThread(1000);
    }
}

juce::File McpServer::getAssetsDir() const {
    juce::File assetDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets");
    if (!assetDir.exists() || !assetDir.isDirectory()) {
        assetDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                       .getParentDirectory()
                       .getChildFile("assets");
    }
    return assetDir;
}

bool McpServer::waitForMessageThread(juce::WaitableEvent& done, int timeoutMs, const char* whatFor) {
    const auto startTime = juce::Time::getMillisecondCounterHiRes();
    const double deadline = startTime + static_cast<double>(timeoutMs);
    while (!threadShouldExit()) {
        if (done.wait(50)) {
            return true;
        }
        if (juce::Time::getMillisecondCounterHiRes() >= deadline) {
            const double elapsed = juce::Time::getMillisecondCounterHiRes() - startTime;
            DBG("McpServer: Timeout waiting for message thread (" << whatFor << ") after " << elapsed << " ms");
            juce::Logger::writeToLog("McpServer: Timeout waiting for message thread (" + juce::String(whatFor) + ") after " + juce::String(elapsed, 1) + " ms");
            return false;
        }
    }
    return false;
}

std::string McpServer::serializeProjectStateSafe(std::string* outProjectPath) {
    uint64_t currentVersion = mUndoStack.getVersion();
    if (currentVersion == mLastSerializedVersion && !mCachedShadowState.empty()) {
        if (outProjectPath != nullptr) {
            *outProjectPath = mProject.projectFilePath;
        }
        return mCachedShadowState;
    }

    std::string currentJson;
    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (messageManager->isThisTheMessageThread()) {
            currentJson = serializeProject(mProject, mEngine.getPlayheadBeats(), mEngine.isPlaying(),
                                           mEngine.isRecording(), mEngine.getManualLatencyOffsetMs(),
                                           mEngine.getInputLatency(), mEngine.getOutputLatency(),
                                           "", "", {}, mEngine.getPluginScanStatus(), mEngine.getScannedPluginsVar(),
                                           mEngine.getMirrorDesyncCount());
            if (outProjectPath != nullptr) {
                *outProjectPath = mProject.projectFilePath;
            }
        } else {
            struct SerializeContext {
                McpServer* server;
                std::string json;
                std::string projectFilePath;
                juce::WaitableEvent finishedEvent { false };
            };
            auto context = std::make_shared<SerializeContext>();
            context->server = this;

            juce::MessageManager::getInstance()->callAsync([context]() {
                context->json = serializeProject(context->server->mProject, 
                                                context->server->mEngine.getPlayheadBeats(), 
                                                context->server->mEngine.isPlaying(),
                                                context->server->mEngine.isRecording(), 
                                                context->server->mEngine.getManualLatencyOffsetMs(),
                                                context->server->mEngine.getInputLatency(), 
                                                context->server->mEngine.getOutputLatency(),
                                                "", "", {}, 
                                                context->server->mEngine.getPluginScanStatus(), 
                                                context->server->mEngine.getScannedPluginsVar(),
                                                context->server->mEngine.getMirrorDesyncCount());
                context->projectFilePath = context->server->mProject.projectFilePath;
                context->finishedEvent.signal();
            });

            if (waitForMessageThread(context->finishedEvent, 5000, "serializeProjectSafe")) {
                currentJson = std::move(context->json);
                if (outProjectPath != nullptr) {
                    *outProjectPath = context->projectFilePath;
                }
            } else {
                currentJson = mCachedShadowState;
            }
        }
    } else {
        currentJson = serializeProject(mProject, mEngine.getPlayheadBeats(), mEngine.isPlaying(),
                                       mEngine.isRecording(), mEngine.getManualLatencyOffsetMs(),
                                       mEngine.getInputLatency(), mEngine.getOutputLatency(),
                                       "", "", {}, mEngine.getPluginScanStatus(), mEngine.getScannedPluginsVar(),
                                       mEngine.getMirrorDesyncCount());
        if (outProjectPath != nullptr) {
            *outProjectPath = mProject.projectFilePath;
        }
    }
    mCachedShadowState = currentJson;
    mLastSerializedVersion = currentVersion;
    return currentJson;
}

void McpServer::initializeRegistry() {
    // Helper schema creation functions have been moved to the anonymous namespace.

    // 1. play
    mRegistry.push_back({
        "play",
        "Start audio playback.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeDirect(std::make_unique<TransportPlayCommand>(eng), proj);
        }
    });

    // 2. stop
    mRegistry.push_back({
        "stop",
        "Stop audio playback.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            bool wasRecording = eng.isRecording();
            bool success = stack.executeDirect(std::make_unique<TransportStopCommand>(eng), proj);
            if (success && wasRecording) {
                std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
                eng.stopAudioRecording(recordedFiles);
                std::vector<RecordedMidiNote> recordedMidi;
                eng.stopMidiRecording(recordedMidi);
                if (!recordedFiles.empty() || !recordedMidi.empty()) {
                    stack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedMidi, recordedFiles, &eng), proj);
                }
            }
            return success;
        }
    });

    // 3. seek
    mRegistry.push_back({
        "seek",
        "Seek the playhead to a specific position in beats.",
        false,
        makeSchema({
            {"position_beats", makeProp("number", "Target position in beats.")}
        }, {"position_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double beats = static_cast<double>(obj->getProperty("position_beats"));
            bool wasRecording = eng.isRecording();
            bool success = stack.executeDirect(std::make_unique<TransportSeekCommand>(eng, beats), proj);
            if (success && wasRecording) {
                std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
                eng.stopAudioRecording(recordedFiles);
                std::vector<RecordedMidiNote> recordedMidi;
                eng.stopMidiRecording(recordedMidi);
                if (!recordedFiles.empty() || !recordedMidi.empty()) {
                    stack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedMidi, recordedFiles, &eng), proj);
                }
            }
            return success;
        }
    });

    // 4. toggle_record
    mRegistry.push_back({
        "toggle_record",
        "Start or stop recording on armed tracks.",
        true,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            bool wasRecording = eng.isRecording();
            if (!wasRecording) {
                bool anyArmed = false;
                for (const auto& track : proj.tracks) {
                    if (track.isArmed) {
                        anyArmed = true;
                        break;
                    }
                }
                if (!anyArmed) {
                    Track* target = nullptr;
                    for (auto& track : proj.tracks) {
                        if (track.type == TrackType::Midi || track.type == TrackType::Drummer) {
                            target = &track;
                            break;
                        }
                    }
                    if (!target && !proj.tracks.empty()) {
                        target = &proj.tracks.front();
                    }
                    if (target) {
                        stack.executeCommand(std::make_unique<ArmTrackCommand>(target->id, true), proj);
                    } else {
                        auto addCmd = std::make_unique<AddTrackCommand>("", "", TrackType::Midi);
                        auto* rawAddCmd = addCmd.get();
                        stack.executeCommand(std::move(addCmd), proj);
                        std::string newTrackId = rawAddCmd->getCreatedId();
                        if (!newTrackId.empty()) {
                            stack.executeCommand(std::make_unique<ArmTrackCommand>(newTrackId, true), proj);
                        }
                    }
                }
            }
            
            bool success = stack.executeDirect(std::make_unique<ToggleRecordingCommand>(eng), proj);
            
            if (success && wasRecording) {
                std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
                eng.stopAudioRecording(recordedFiles);
                std::vector<RecordedMidiNote> recordedMidi;
                eng.stopMidiRecording(recordedMidi);
                if (!recordedFiles.empty() || !recordedMidi.empty()) {
                    stack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedMidi, recordedFiles, &eng), proj);
                }
            }
            return success;
        }
    });

    // 5. set_tempo
    mRegistry.push_back({
        "set_tempo",
        "Set the project tempo.",
        true,
        makeSchema({
            {"bpm", makeProp("number", "Beats per minute.")}
        }, {"bpm"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double bpm = static_cast<double>(obj->getProperty("bpm"));
            return stack.executeCommand(std::make_unique<SetTempoCommand>(eng, bpm), proj);
        }
    });

    // 6. set_time_signature
    mRegistry.push_back({
        "set_time_signature",
        "Set the project time signature.",
        true,
        makeSchema({
            {"numerator", makeProp("integer", "Time signature numerator.")},
            {"denominator", makeProp("integer", "Time signature denominator.")}
        }, {"numerator", "denominator"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& engine, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            int num = static_cast<int>(obj->getProperty("numerator"));
            int den = static_cast<int>(obj->getProperty("denominator"));
            return stack.executeCommand(std::make_unique<SetTimeSignatureCommand>(engine, num, den), proj);
        }
    });


    // 7. set_metronome
    mRegistry.push_back({
        "set_metronome",
        "Enable or disable the metronome audio click.",
        true,
        makeSchema({
            {"enabled", makeProp("boolean", "Metronome status.")}
        }, {"enabled"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool enabled = static_cast<bool>(obj->getProperty("enabled"));
            return stack.executeCommand(std::make_unique<SetMetronomeCommand>(eng, enabled), proj);
        }
    });

    // 8. set_count_in
    mRegistry.push_back({
        "set_count_in",
        "Enable or disable the 1-bar pre-roll count-in.",
        true,
        makeSchema({
            {"enabled", makeProp("boolean", "Count-in status.")}
        }, {"enabled"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool enabled = static_cast<bool>(obj->getProperty("enabled"));
            return stack.executeCommand(std::make_unique<SetCountInCommand>(eng, enabled), proj);
        }
    });

    // 8b. set_cycle_region
    mRegistry.push_back({
        "set_cycle_region",
        "Set transport cycle / loop region start and end beats.",
        true,
        makeSchema({
            {"start_beat", makeProp("number", "Cycle start beat (>= 0).")},
            {"end_beat", makeProp("number", "Cycle end beat (> start_beat).")}
        }, {"start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            return stack.executeCommand(std::make_unique<SetCycleRegionCommand>(startBeat, endBeat, &eng), proj);
        }
    });

    // 8c. set_cycle_enabled
    mRegistry.push_back({
        "set_cycle_enabled",
        "Enable or disable transport cycle / loop playback.",
        true,
        makeSchema({
            {"enabled", makeProp("boolean", "Cycle enabled status.")}
        }, {"enabled"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool enabled = static_cast<bool>(obj->getProperty("enabled"));
            return stack.executeCommand(std::make_unique<SetCycleEnabledCommand>(enabled, &eng), proj);
        }
    });

    // 9. add_track
    mRegistry.push_back({
        "add_track",
        "Add a new track to the project.",
        true,
        makeSchema({
            {"id", makeProp("string", "Unique ID. If empty, a monotonic trk_N ID will be generated.")},
            {"name", makeProp("string", "Friendly name. If empty, a default name will be generated.")},
            {"type", makeEnumProp("string", "Track type.", {"audio", "midi", "drummer", "bus"})}
        }, {"type"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("id").toString().toStdString();
            std::string nameStr = obj->getProperty("name").toString().toStdString();
            std::string typeStr = obj->getProperty("type").toString().toStdString();
            if (typeStr == "bus") {
                return stack.executeCommand(std::make_unique<AddBusTrackCommand>(eng, nameStr.empty() ? "Bus" : nameStr), proj, &outCreatedId);
            }
            TrackType type = (typeStr == "audio") ? TrackType::Audio : 
                             ((typeStr == "midi") ? TrackType::Midi : TrackType::Drummer);
            return stack.executeCommand(std::make_unique<AddTrackCommand>(id, nameStr, type), proj, &outCreatedId);
        }
    });

    // 9b. add_bus_track
    mRegistry.push_back({
        "add_bus_track",
        "Add a submix / aux bus track.",
        true,
        makeSchema({
            {"name", makeProp("string", "Friendly name for the bus track.")}
        }, {"name"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string nameStr = obj->getProperty("name").toString().toStdString();
            return stack.executeCommand(std::make_unique<AddBusTrackCommand>(eng, nameStr), proj, &outCreatedId);
        }
    });

    // 9c. set_track_output
    mRegistry.push_back({
        "set_track_output",
        "Set output routing for a track (to Master or a Bus track ID).",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Source track ID.")},
            {"output_track_id", makeProp("string", "Target bus track ID, or empty/master for Master Output.")}
        }, {"track_id", "output_track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string outTrackId = obj->getProperty("output_track_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetTrackOutputCommand>(eng, trackId, outTrackId), proj);
        }
    });

    // 9d. set_aux_send
    mRegistry.push_back({
        "set_aux_send",
        "Set an aux send level from a track to a bus track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Source track ID.")},
            {"target_track_id", makeProp("string", "Target bus track ID.")},
            {"send_level_db", makeProp("number", "Send level in dB (-100 to +6).")}
        }, {"track_id", "target_track_id", "send_level_db"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string targetTrackId = obj->getProperty("target_track_id").toString().toStdString();
            float sendLevelDb = static_cast<float>(obj->getProperty("send_level_db"));
            return stack.executeCommand(std::make_unique<SetAuxSendCommand>(eng, trackId, targetTrackId, sendLevelDb), proj);
        }
    });

    // 9e. list_takes
    mRegistry.push_back({
        "list_takes",
        "List all take candidates stored on a region's take stack.",
        false,
        makeSchema({
            {"region_id", makeProp("string", "Region ID to inspect.")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            auto [track, region] = findRegion(proj, regId);
            if (!region) return false;

            juce::Array<juce::var> takesArr;
            for (const auto& tk : region->takes) {
                auto* tkObj = new juce::DynamicObject();
                tkObj->setProperty("take_id", juce::String(tk.takeId));
                tkObj->setProperty("label", juce::String(tk.label));
                std::string srcStr = tk.source == TakeSource::Generated ? "generated" :
                                     (tk.source == TakeSource::Edited ? "edited" : "recorded");
                tkObj->setProperty("source", juce::String(srcStr));
                tkObj->setProperty("is_active", tk.takeId == region->activeTakeId);
                takesArr.add(juce::var(tkObj));
            }
            outResult = juce::JSON::toString(takesArr).toStdString();
            return true;
        }
    });

    // 9f. select_take
    mRegistry.push_back({
        "select_take",
        "Select an active take from a region's take stack.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Region ID.")},
            {"take_id", makeProp("string", "Take ID to select as active.")}
        }, {"region_id", "take_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            std::string tkId = obj->getProperty("take_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<SelectTakeCommand>(regId, tkId), proj);
        }
    });

    // 10. delete_track
    mRegistry.push_back({
        "delete_track",
        "Delete an existing track.",
        true,
        makeSchema({
            {"id", makeProp("string", "The ID of the track to delete.")},
            {"confirm", makeProp("boolean", "Confirm deletion of the track.")},
            {"requestState", makeProp("string", "State token from input_required response.")}
        }, {"id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("id").toString().toStdString();
            return stack.executeCommand(std::make_unique<DeleteTrackCommand>(id), proj);
        }
    });

    // 11. rename_track
    mRegistry.push_back({
        "rename_track",
        "Rename a track.",
        true,
        makeSchema({
            {"id", makeProp("string", "The track ID.")},
            {"new_name", makeProp("string", "The new name.")}
        }, {"id", "new_name"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("id").toString().toStdString();
            std::string name = obj->getProperty("new_name").toString().toStdString();
            return stack.executeCommand(std::make_unique<RenameTrackCommand>(id, name), proj);
        }
    });

    // set_track_timebase
    mRegistry.push_back({
        "set_track_timebase",
        "Set the timebase of an audio track (musical vs linear). Only Audio tracks support this.",
        true,
        makeSchema({
            {"id", makeProp("string", "The track ID.")},
            {"timebase", makeEnumProp("string", "The track timebase.", {"musical", "linear"})}
        }, {"id", "timebase"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("id").toString().toStdString();
            std::string tbStr = obj->getProperty("timebase").toString().toStdString();
            bool isMusical = (tbStr == "musical");
            return stack.executeCommand(std::make_unique<SetTrackTimebaseCommand>(id, isMusical), proj);
        }
    });

    // 12. arm_track
    mRegistry.push_back({
        "arm_track",
        "Arm or disarm a track for recording.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "The track ID.")},
            {"arm", makeProp("boolean", "Armed status.")}
        }, {"track_id", "arm"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("track_id").toString().toStdString();
            bool arm = static_cast<bool>(obj->getProperty("arm"));
            return stack.executeCommand(std::make_unique<ArmTrackCommand>(id, arm), proj);
        }
    });

    // 13. import_audio_file
    mRegistry.push_back({
        "import_audio_file",
        "Import an audio file into a track. Supports optional loop_original_bpm for tempo-matching.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"file_path", makeProp("string", "Absolute path to the audio file.")},
            {"start_beat", makeProp("number", "Start position in beats.")},
            {"region_id", makeProp("string", "Optional custom region ID.")},
            {"loop_original_bpm", makeProp("number", "Optional original BPM for tempo-matching resampling. If <= 0 or omitted, auto-detection from filename is performed.")},
            {"loop_bpm_policy", makeProp("string", "Optional: policy when auto-detecting BPM ('apply' or 'ignore').")}
        }, {"track_id", "file_path", "start_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string filePath = obj->getProperty("file_path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(filePath, proj, resolvedFile, false)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + filePath + "'.");
                return false;
            }
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            
            double loopOriginalBpm = obj->hasProperty("loop_original_bpm") ? static_cast<double>(obj->getProperty("loop_original_bpm")) : 0.0;
            std::string loopBpmPolicy = obj->hasProperty("loop_bpm_policy") ? obj->getProperty("loop_bpm_policy").toString().toStdString() : "";
            
            return stack.executeCommand(std::make_unique<ImportAudioFileCommand>(trackId, resolvedFile.getFullPathName().toStdString(), startBeat, regionId, loopOriginalBpm, loopBpmPolicy), proj, &outCreatedId);
        }
    });

    mRegistry.push_back({
        "clear_loop_tempo",
        "Clear loop original BPM and play the audio region at native speed.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "The audio region ID to clear tempo matching for.")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<ClearLoopTempoCommand>(regionId), proj);
        }
    });

    // 14. import_midi_file
    mRegistry.push_back({
        "import_midi_file",
        "Import a Standard MIDI File (.mid) into a MIDI track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"file_path", makeProp("string", "Absolute path to the MIDI file.")},
            {"start_beat", makeProp("number", "Start position in beats.")},
            {"region_id", makeProp("string", "Optional custom region ID.")},
            {"tempo_policy", makeProp("string", "Tempo policy ('adopt' or 'keep') for non-pristine projects.")}
        }, {"track_id", "file_path", "start_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string filePath = obj->getProperty("file_path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(filePath, proj, resolvedFile, false)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + filePath + "'.");
                return false;
            }
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::string tempoPolicy = obj->getProperty("tempo_policy").toString().toStdString();
            return stack.executeCommand(std::make_unique<ImportMidiFileCommand>(trackId, resolvedFile.getFullPathName().toStdString(), startBeat, regionId, &eng, tempoPolicy), proj, &outCreatedId);
        }
    });

    // 15. move_region
    mRegistry.push_back({
        "move_region",
        "Move a region to a new track or start beat.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Region ID.")},
            {"track_id", makeProp("string", "Destination track ID.")},
            {"start_beat", makeProp("number", "Destination start beat.")}
        }, {"region_id", "track_id", "start_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            return stack.executeCommand(std::make_unique<MoveRegionCommand>(regId, trackId, startBeat), proj);
        }
    });

    // 16. delete_region
    mRegistry.push_back({
        "delete_region",
        "Delete a region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "The ID of the region to delete.")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<DeleteRegionCommand>(regId), proj);
        }
    });

    // 17. split_region
    mRegistry.push_back({
        "split_region",
        "Split a region at a specific timeline beat position.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Region ID to split.")},
            {"at_beat", makeProp("number", "Split position in timeline beats.")},
            {"new_region_id", makeProp("string", "Optional ID for the new region created.")}
        }, {"region_id", "at_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            double atBeat = static_cast<double>(obj->getProperty("at_beat"));
            std::string newRegId = obj->getProperty("new_region_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<SplitRegionCommand>(regId, atBeat, newRegId), proj, &outCreatedId);
        }
    });

    // 18. trim_region
    mRegistry.push_back({
        "trim_region",
        "Resize a region by trimming its start and end beats.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Region ID.")},
            {"start_beat", makeProp("number", "New start beat.")},
            {"end_beat", makeProp("number", "New end beat.")}
        }, {"region_id", "start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            return stack.executeCommand(std::make_unique<TrimRegionCommand>(regId, startBeat, endBeat), proj);
        }
    });

    // 19. duplicate_region
    mRegistry.push_back({
        "duplicate_region",
        "Duplicate a region at a specific timeline position.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Region ID to duplicate.")},
            {"new_region_id", makeProp("string", "Optional ID for the duplicate region.")},
            {"start_beat", makeProp("number", "Start position in beats for the duplicate.")}
        }, {"region_id", "start_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            std::string newRegId = obj->getProperty("new_region_id").toString().toStdString();
            double start = static_cast<double>(obj->getProperty("start_beat"));
            return stack.executeCommand(std::make_unique<DuplicateRegionCommand>(regId, newRegId, start), proj, &outCreatedId);
        }
    });

    // 20. add_midi_note
    mRegistry.push_back({
        "add_midi_note",
        "Add a note to a MIDI region. Note: For bulk note insertion, prefer the batch 'add_notes' tool to save tokens and improve sync performance.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Target MIDI region ID.")},
            {"note_id", makeProp("string", "Optional custom note ID.")},
            {"id", makeProp("string", "Optional custom note ID (alias for note_id).")},
            {"pitch", makeProp("integer", "MIDI pitch (0-127).")},
            {"start_beat", makeProp("number", "Start position relative to the region start.")},
            {"length_beats", makeProp("number", "Note length in beats.")},
            {"velocity", makeProp("number", "Optional velocity (0.0-1.0, default 0.8).")},
            {"pitch_offset_cents", makeProp("number", "Optional pitch offset in cents (default 0.0).")},
            {"lyric", makeProp("string", "Optional lyric syllable associated with this note.")}
        }, {"region_id", "pitch", "start_beat", "length_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            MidiNote note;
            note.id = obj->hasProperty("note_id") ? obj->getProperty("note_id").toString().toStdString() : (obj->hasProperty("id") ? obj->getProperty("id").toString().toStdString() : "");
            note.pitch = static_cast<int>(obj->getProperty("pitch"));
            note.startBeat = static_cast<double>(obj->getProperty("start_beat"));
            note.lengthBeats = static_cast<double>(obj->getProperty("length_beats"));
            float rawVel = obj->hasProperty("velocity") ? static_cast<float>(obj->getProperty("velocity")) : 0.8f;
            note.velocity = (rawVel > 1.0f) ? (rawVel / 127.0f) : rawVel;
            note.pitchOffsetCents = obj->hasProperty("pitch_offset_cents") ? static_cast<double>(obj->getProperty("pitch_offset_cents")) : 0.0;
            if (obj->hasProperty("lyric")) {
                note.lyric = obj->getProperty("lyric").toString().toStdString();
            }
            return stack.executeCommand(std::make_unique<AddMidiNoteCommand>(regionId, note), proj, &outCreatedId);
        }
    });

    // 21. update_midi_note
    mRegistry.push_back({
        "update_midi_note",
        "Update properties of a MIDI note.",
        true,
        makeSchema({
            {"note_id", makeProp("string", "Note ID.")},
            {"pitch", makeProp("integer", "New pitch (0-127).")},
            {"start_beat", makeProp("number", "New start position relative to region start.")},
            {"length_beats", makeProp("number", "New length in beats.")},
            {"velocity", makeProp("number", "New velocity (0.0-1.0).")},
            {"pitch_offset_cents", makeProp("number", "Optional new pitch offset in cents.")}
        }, {"note_id", "pitch", "start_beat", "length_beats", "velocity"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string noteId = obj->getProperty("note_id").toString().toStdString();
            int pitch = static_cast<int>(obj->getProperty("pitch"));
            double start = static_cast<double>(obj->getProperty("start_beat"));
            double len = static_cast<double>(obj->getProperty("length_beats"));
            float vel = static_cast<float>(obj->getProperty("velocity"));
            double cents = 0.0;
            if (obj->hasProperty("pitch_offset_cents")) {
                cents = static_cast<double>(obj->getProperty("pitch_offset_cents"));
            } else {
                auto res = findNote(proj, noteId);
                if (res.note) {
                    cents = res.note->pitchOffsetCents;
                }
            }
            return stack.executeCommand(std::make_unique<UpdateMidiNoteCommand>(noteId, pitch, start, len, vel, cents), proj);
        }
    });

    mRegistry.push_back({
        "add_midi_controller_event",
        "Add a MIDI controller event (CC or PitchBend) to a MIDI region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Target MIDI region ID.")},
            {"type", makeProp("integer", "Event type (0: CC, 1: PitchBend).")},
            {"beat", makeProp("number", "Position in beats relative to the region start.")},
            {"num", makeProp("integer", "Optional CC number (e.g. 64 for sustain, default 0).")},
            {"value", makeProp("number", "Value (0-127 for CC; -1.0 to 1.0 for PitchBend).")}
        }, {"region_id", "type", "beat", "value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            MidiControllerEvent evt;
            evt.type = static_cast<int>(obj->getProperty("type"));
            evt.beat = static_cast<double>(obj->getProperty("beat"));
            evt.num = obj->hasProperty("num") ? static_cast<int>(obj->getProperty("num")) : 0;
            evt.value = static_cast<float>(obj->getProperty("value"));
            return stack.executeCommand(std::make_unique<AddMidiControllerEventCommand>(regionId, evt), proj, &outCreatedId);
        }
    });

    mRegistry.push_back({
        "update_midi_controller_event",
        "Update an existing MIDI controller event in a MIDI region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Target MIDI region ID.")},
            {"event_id", makeProp("string", "The ID of the event to update.")},
            {"type", makeProp("integer", "New event type (0: CC, 1: PitchBend).")},
            {"beat", makeProp("number", "New position in beats relative to the region start.")},
            {"num", makeProp("integer", "New CC number.")},
            {"value", makeProp("number", "New value (0-127 for CC; -1.0 to 1.0 for PitchBend).")}
        }, {"region_id", "event_id", "type", "beat", "num", "value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::string eventId = obj->getProperty("event_id").toString().toStdString();
            int type = static_cast<int>(obj->getProperty("type"));
            double beat = static_cast<double>(obj->getProperty("beat"));
            int num = static_cast<int>(obj->getProperty("num"));
            float value = static_cast<float>(obj->getProperty("value"));
            return stack.executeCommand(std::make_unique<UpdateMidiControllerEventCommand>(regionId, eventId, beat, type, num, value), proj);
        }
    });

    mRegistry.push_back({
        "delete_midi_controller_events",
        "Delete one or more controller events from a MIDI region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "MIDI region ID.")},
            {"event_ids", makeArrayProp("string", "Specific event IDs to delete.")}
        }, {"region_id", "event_ids"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::vector<std::string> eventIds;
            if (auto* arr = obj->getProperty("event_ids").getArray()) {
                for (int i = 0; i < arr->size(); ++i) {
                    eventIds.push_back(arr->getReference(i).toString().toStdString());
                }
            }
            return stack.executeCommand(std::make_unique<DeleteMidiControllerEventsCommand>(regionId, eventIds), proj);
        }
    });

    // 22. delete_midi_notes
    mRegistry.push_back({
        "delete_midi_notes",
        "Delete one or more notes from a MIDI region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "MIDI region ID.")},
            {"note_ids", makeArrayProp("string", "Optional specific note IDs to delete.")},
            {"pitch", makeProp("integer", "Optional filter pitch.")},
            {"start_beat", makeProp("number", "Optional range start beat.")},
            {"end_beat", makeProp("number", "Optional range end beat.")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            if (obj->hasProperty("note_ids")) {
                std::vector<std::string> noteIds;
                if (auto* arr = obj->getProperty("note_ids").getArray()) {
                    for (int i = 0; i < arr->size(); ++i) {
                        noteIds.push_back(arr->getReference(i).toString().toStdString());
                    }
                }
                return stack.executeCommand(std::make_unique<DeleteMidiNotesCommand>(regionId, noteIds), proj);
            }
            int pitch = obj->hasProperty("pitch") ? static_cast<int>(obj->getProperty("pitch")) : -1;
            double start = obj->hasProperty("start_beat") ? static_cast<double>(obj->getProperty("start_beat")) : -1.0;
            double end = obj->hasProperty("end_beat") ? static_cast<double>(obj->getProperty("end_beat")) : -1.0;
            return stack.executeCommand(std::make_unique<DeleteMidiNotesCommand>(regionId, pitch, start, end), proj);
        }
    });

    mRegistry.push_back({
        "quantize_midi_region",
        "Quantize all MIDI notes in a region to a grid division.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "MIDI region ID.")},
            {"grid_beats", makeProp("number", "Grid division in beats (e.g., 0.25 for 1/16 note, 1.0 for 1/4 note).")}
        }, {"region_id", "grid_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            double grid = static_cast<double>(obj->getProperty("grid_beats"));
            return stack.executeCommand(std::make_unique<QuantizeMidiRegionCommand>(regionId, grid), proj);
        }
    });

    mRegistry.push_back({
        "transpose_midi_region",
        "Transpose all MIDI notes in a region by a semitone offset.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "MIDI region ID.")},
            {"semitones", makeProp("integer", "Semitone offset (positive or negative integer).")}
        }, {"region_id", "semitones"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            int semitones = static_cast<int>(obj->getProperty("semitones"));
            return stack.executeCommand(std::make_unique<TransposeMidiRegionCommand>(regionId, semitones), proj);
        }
    });

    mRegistry.push_back({
        "set_audio_region_gain",
        "Set the linear gain factor for an audio region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"gain", makeProp("number", "Linear gain multiplier (e.g., 1.0 is unity, 0.5 is half amplitude).")}
        }, {"region_id", "gain"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            float gain = static_cast<float>(obj->getProperty("gain"));
            return stack.executeCommand(std::make_unique<SetAudioRegionGainCommand>(regionId, gain), proj);
        }
    });

    mRegistry.push_back({
        "set_audio_region_fades",
        "Set the fade-in and fade-out durations in beats for an audio region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"fade_in_beats", makeProp("number", "Fade-in duration in beats.")},
            {"fade_out_beats", makeProp("number", "Fade-out duration in beats.")}
        }, {"region_id", "fade_in_beats", "fade_out_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            double fin = static_cast<double>(obj->getProperty("fade_in_beats"));
            double fout = static_cast<double>(obj->getProperty("fade_out_beats"));
            return stack.executeCommand(std::make_unique<SetAudioRegionFadesCommand>(regionId, fin, fout), proj);
        }
    });

    mRegistry.push_back({
        "set_region_loop",
        "Configure looping parameters for a region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Region ID.")},
            {"loop_enabled", makeProp("boolean", "Whether looping is enabled.")},
            {"loop_length_beats", makeProp("number", "Loop cycle duration in beats (0.0 to match region length).")}
        }, {"region_id", "loop_enabled", "loop_length_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            bool loop = static_cast<bool>(obj->getProperty("loop_enabled"));
            double len = static_cast<double>(obj->getProperty("loop_length_beats"));
            return stack.executeCommand(std::make_unique<SetRegionLoopCommand>(regionId, loop, len), proj);
        }
    });

    mRegistry.push_back({
        "set_track_input_channel",
        "Select which physical audio input channel a track records from. Pass -1 for auto (falls back to the track's position in the project).",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"channel", makeProp("integer", "Zero-based input channel index, or -1 for auto.")}
        }, {"track_id", "channel"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            int channel = static_cast<int>(obj->getProperty("channel"));
            return stack.executeCommand(std::make_unique<SetTrackInputChannelCommand>(trackId, channel), proj);
        }
    });

    mRegistry.push_back({
        "set_track_row_height",
        "Set a track's display row height in pixels, clamped to [40, 200].",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"height", makeProp("number", "Row height in pixels (clamped to 40-200).")}
        }, {"track_id", "height"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            float height = static_cast<float>(obj->getProperty("height"));
            return stack.executeCommand(std::make_unique<SetTrackRowHeightCommand>(trackId, height), proj);
        }
    });

    mRegistry.push_back({
        "set_track_color",
        "Set a track's display color as a hex string (e.g. '#ff8844'), or empty to reset to the default palette color.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"color_hex", makeProp("string", "Hex color string ('#rrggbb'), or empty for default.")}
        }, {"track_id", "color_hex"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string colorHex = obj->getProperty("color_hex").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetTrackColorCommand>(trackId, colorHex), proj);
        }
    });

    // 23. set_volume
    mRegistry.push_back({
        "set_volume",
        "Set volume level in dB for a track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"volume_db", makeProp("number", "Volume in dB.")}
        }, {"track_id", "volume_db"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("track_id").toString().toStdString();
            float vol = static_cast<float>(obj->getProperty("volume_db"));
            return stack.executeCommand(std::make_unique<SetVolumeCommand>(id, vol), proj);
        }
    });

    // 24. set_master_volume
    mRegistry.push_back({
        "set_master_volume",
        "Set master volume level in dB.",
        true,
        makeSchema({
            {"volume_db", makeProp("number", "Volume in dB.")}
        }, {"volume_db"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            float vol = static_cast<float>(obj->getProperty("volume_db"));
            return stack.executeCommand(std::make_unique<SetMasterVolumeCommand>(eng, vol), proj);
        }
    });

    // 24.1. set_master_mute
    mRegistry.push_back({
        "set_master_mute",
        "Set master mute state (true/false).",
        true,
        makeSchema({
            {"muted", makeProp("boolean", "True to mute master, false to unmute.")}
        }, {"muted"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool muted = static_cast<bool>(obj->getProperty("muted"));
            return stack.executeCommand(std::make_unique<SetMasterMuteCommand>(eng, muted), proj);
        }
    });

    // 24.2. set_master_dim
    mRegistry.push_back({
        "set_master_dim",
        "Set master dim state (true/false).",
        true,
        makeSchema({
            {"dimmed", makeProp("boolean", "True to dim master (-20 dB), false to un-dim.")}
        }, {"dimmed"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool dimmed = static_cast<bool>(obj->getProperty("dimmed"));
            return stack.executeCommand(std::make_unique<SetMasterDimCommand>(eng, dimmed), proj);
        }
    });

    // 24.3. set_master_output_pair
    mRegistry.push_back({
        "set_master_output_pair",
        "Set master hardware output channel pair index (e.g. 0 for Out 1/2, 1 for Out 3/4).",
        true,
        makeSchema({
            {"pair_index", makeProp("number", "Output pair index (0-based).")}
        }, {"pair_index"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            int pairIndex = static_cast<int>(obj->getProperty("pair_index"));
            return stack.executeCommand(std::make_unique<SetMasterOutputPairCommand>(eng, pairIndex), proj);
        }
    });

    // 25. set_pan
    mRegistry.push_back({
        "set_pan",
        "Set panning value for a track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"pan", makeProp("number", "Panning value (-1.0 to 1.0).")}
        }, {"track_id", "pan"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("track_id").toString().toStdString();
            float pan = static_cast<float>(obj->getProperty("pan"));
            return stack.executeCommand(std::make_unique<SetPanCommand>(id, pan), proj);
        }
    });

    // 25.5. set_track_instrument
    mRegistry.push_back({
        "set_track_instrument",
        "Set the instrument (preset, plugin, or built-in ADSR/waveshape) for a MIDI track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"preset", makeProp("string", "Preset name (e.g. 'Sine Bass', 'Square Lead', 'Mock strings', etc.). Optional if raw parameters or plugin are provided.")},
            {"plugin_name", makeProp("string", "Optional VST3 instrument plugin name (if raw plugin setting wanted).")},
            {"plugin_path", makeProp("string", "Optional VST3 instrument plugin path/identifier.")},
            {"attack", makeProp("number", "Attack time in seconds (0.01 to 2.0). Optional if preset or plugin is provided.")},
            {"decay", makeProp("number", "Decay time in seconds (0.01 to 2.0). Optional if preset or plugin is provided.")},
            {"sustain", makeProp("number", "Sustain level (0.0 to 1.0). Optional if preset or plugin is provided.")},
            {"release", makeProp("number", "Release time in seconds (0.01 to 2.0). Optional if preset or plugin is provided.")},
            {"wave_shape", makeProp("integer", "Waveshape type (0: Sine, 1: Square, 2: Triangle, 3: Sawtooth). Optional if preset or plugin is provided.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& engine, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            if (obj->hasProperty("preset")) {
                std::string preset = obj->getProperty("preset").toString().toStdString();
                return stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(&engine, trackId, preset), proj);
            } else if (obj->hasProperty("plugin_name") && obj->hasProperty("plugin_path")) {
                std::string pluginName = obj->getProperty("plugin_name").toString().toStdString();
                std::string pluginPath = obj->getProperty("plugin_path").toString().toStdString();
                return stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(&engine, trackId, pluginName, pluginPath), proj);
            } else {
                float attack = static_cast<float>(obj->getProperty("attack"));
                float decay = static_cast<float>(obj->getProperty("decay"));
                float sustain = static_cast<float>(obj->getProperty("sustain"));
                float release = static_cast<float>(obj->getProperty("release"));
                int waveShape = static_cast<int>(obj->getProperty("wave_shape"));
                return stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(&engine, trackId, attack, decay, sustain, release, waveShape), proj);
            }
        }
    });

    // 26. toggle_mute
    mRegistry.push_back({
        "toggle_mute",
        "Toggle mute status for a track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("track_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<ToggleMuteCommand>(id), proj);
        }
    });

    // 27. toggle_solo
    mRegistry.push_back({
        "toggle_solo",
        "Toggle solo status for a track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("track_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<ToggleSoloCommand>(id), proj);
        }
    });

    // 28. add_insert_effect
    mRegistry.push_back({
        "add_insert_effect",
        "Add an insert effect (EQ, Compressor, Reverb, vst_plugin) to a track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"effect_id", makeProp("string", "Effect ID.")},
            {"effect_type", makeEnumProp("string", "Effect type.", {"EQ", "Compressor", "Reverb", "vst_plugin"})},
            {"parameters", makeProp("object", "Optional initial parameters.")},
            {"plugin_path", makeProp("string", "Optional VST3 plugin path.")},
            {"plugin_name", makeProp("string", "Optional VST3 plugin name.")},
            {"is_instrument", makeProp("boolean", "Optional VST3 instrument flag.")},
            {"state_base64", makeProp("string", "Optional VST3 base64 state chunk.")}
        }, {"track_id", "effect_id", "effect_type"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return parseAddInsertEffect(args, eng, proj, stack);
        }
    });

    // 29. remove_insert_effect
    mRegistry.push_back({
        "remove_insert_effect",
        "Remove an insert effect from a track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"effect_id", makeProp("string", "Effect ID.")}
        }, {"track_id", "effect_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return parseRemoveInsertEffect(args, eng, proj, stack);
        }
    });

    // 30. set_insert_effect_parameter
    mRegistry.push_back({
        "set_insert_effect_parameter",
        "Set parameter value of an insert effect.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"effect_id", makeProp("string", "Effect ID.")},
            {"parameter_name", makeProp("string", "Parameter name.")},
            {"parameter_value", makeProp("number", "Parameter value.")}
        }, {"track_id", "effect_id", "parameter_name", "parameter_value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return parseSetInsertEffectParameter(args, eng, proj, stack);
        }
    });

    // 31. new_project
    mRegistry.push_back({
        "new_project",
        "Clear current project and create a new project state.",
        true,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            bool success = stack.executeCommand(std::make_unique<NewProjectCommand>(), proj);
            if (success) {
                eng.syncProjectGlobalState(proj);
            }
            return success;
        }
    });

    // 32. save_project
    mRegistry.push_back({
        "save_project",
        "Save project state to file.",
        false,
        makeSchema({
            {"path", makeProp("string", "Target file path.")}
        }, {"path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(path, proj, resolvedFile, false)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            return stack.executeDirect(std::make_unique<SaveProjectCommand>(resolvedFile.getFullPathName().toStdString()), proj);
        }
    });

    // 33. load_project
    mRegistry.push_back({
        "load_project",
        "Load project state from file.",
        true,
        makeSchema({
            {"path", makeProp("string", "Project file path.")}
        }, {"path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(path, proj, resolvedFile, true)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            bool success = stack.executeCommand(std::make_unique<LoadProjectCommand>(resolvedFile.getFullPathName().toStdString(), &eng), proj);
            if (success) {
                eng.syncProjectGlobalState(proj);
                syncEngineTracks(proj, eng);
                syncEngineMidiNotes(proj, eng);
            }
            return success;
        }
    });

    mRegistry.push_back({
        "set_project_tuning",
        "Set the project-level tuning (e.g., 'equal_temperament', 'quarter_tone_24_edo', 'just_intonation_major', 'pythagorean').",
        true,
        makeSchema({
            {"tuning", makeProp("string", "Tuning key name from assets/theory/tunings.json.")}
        }, {"tuning"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string tuning = obj->getProperty("tuning").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetProjectTuningCommand>(tuning), proj);
        }
    });

    // 34. render_to_file
    mRegistry.push_back({
        "render_to_file",
        "Render project audio offline to a WAV file.",
        true,
        makeSchema({
            {"file_path", makeProp("string", "Output WAV file path.")},
            {"start_beat", makeProp("number", "Timeline start beat.")},
            {"end_beat", makeProp("number", "Timeline end beat.")},
            {"sample_rate", makeProp("integer", "Optional sample rate (default 44100).")},
            {"bit_depth", makeProp("integer", "Optional bit depth (default 16).")}
        }, {"file_path", "start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("file_path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(path, proj, resolvedFile, false)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            int sampleRate = static_cast<int>(obj->getProperty("sample_rate"));
            int bitDepth = static_cast<int>(obj->getProperty("bit_depth"));
            if (sampleRate <= 0) sampleRate = 44100;
            if (bitDepth <= 0) bitDepth = 16;
            // Rendering changes no project state, so dispatch it directly:
            // executeDirect does not push an undo entry, clear the redo stack, or
            // flag unsaved changes -- mirroring the GUI export path (defect D1).
            return stack.executeDirect(std::make_unique<RenderToFileCommand>(resolvedFile.getFullPathName().toStdString(), startBeat, endBeat, sampleRate, bitDepth), proj);
        }
    });

    // 35. undo
    mRegistry.push_back({
        "undo",
        "Undo the last executed command.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.undo(proj);
        }
    });

    // 36. redo
    mRegistry.push_back({
        "redo",
        "Redo the last undone command.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.redo(proj);
        }
    });

    // 37. set_plugin_parameter
    mRegistry.push_back({
        "set_plugin_parameter",
        "Set a parameter on a hosted plugin.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"plugin_id", makeProp("string", "Target plugin ID.")},
            {"parameter_name", makeProp("string", "Name of the parameter.")},
            {"value", makeProp("number", "Normalized float value between 0.0 and 1.0.")}
        }, {"track_id", "plugin_id", "parameter_name", "value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string pluginId = obj->getProperty("plugin_id").toString().toStdString();
            std::string paramName = obj->getProperty("parameter_name").toString().toStdString();
            float val = static_cast<float>(obj->getProperty("value"));
            return stack.executeCommand(std::make_unique<SetPluginParameterCommand>(eng, trackId, pluginId, paramName, val), proj);
        }
    });

    // 38. scan_plugins
    mRegistry.push_back({
        "scan_plugins",
        "Scan system folders for installed VST3 plugins.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeDirect(std::make_unique<ScanPluginsCommand>(eng), proj);
        }
    });

    // 39. add_automation_point
    mRegistry.push_back({
        "add_automation_point",
        "Add a new automation point to a track parameter lane.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"parameter_id", makeProp("string", "Target parameter ID (e.g. 'volume', 'pan', or custom effect param).")},
            {"beat", makeProp("number", "Timeline position in beats.")},
            {"value", makeProp("number", "Parameter value at this beat.")},
            {"id", makeProp("string", "Optional explicit point ID. If empty, a monotonic ID (ap_N) is generated.")}
        }, {"track_id", "parameter_id", "beat", "value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string paramId = obj->getProperty("parameter_id").toString().toStdString();
            double beat = static_cast<double>(obj->getProperty("beat"));
            float val = static_cast<float>(obj->getProperty("value"));
            std::string id = obj->getProperty("id").toString().toStdString();
            return stack.executeCommand(std::make_unique<AddAutomationPointCommand>(trackId, paramId, beat, val, id), proj, &outCreatedId);
        }
    });

    // 40. move_automation_point
    mRegistry.push_back({
        "move_automation_point",
        "Move or edit an existing automation point's beat and value.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"parameter_id", makeProp("string", "Target parameter ID.")},
            {"point_id", makeProp("string", "Target automation point ID (e.g. 'ap_1').")},
            {"beat", makeProp("number", "New timeline position in beats.")},
            {"value", makeProp("number", "New parameter value.")}
        }, {"track_id", "parameter_id", "point_id", "beat", "value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string paramId = obj->getProperty("parameter_id").toString().toStdString();
            std::string pointId = obj->getProperty("point_id").toString().toStdString();
            double beat = static_cast<double>(obj->getProperty("beat"));
            float val = static_cast<float>(obj->getProperty("value"));
            return stack.executeCommand(std::make_unique<MoveAutomationPointCommand>(trackId, paramId, pointId, beat, val), proj);
        }
    });

    // 41. delete_automation_point
    mRegistry.push_back({
        "delete_automation_point",
        "Delete an existing automation point.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"parameter_id", makeProp("string", "Target parameter ID.")},
            {"point_id", makeProp("string", "Target automation point ID to delete.")}
        }, {"track_id", "parameter_id", "point_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string paramId = obj->getProperty("parameter_id").toString().toStdString();
            std::string pointId = obj->getProperty("point_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<DeleteAutomationPointCommand>(trackId, paramId, pointId), proj);
        }
    });

    // 41b. set_automation_mode
    mRegistry.push_back({
        "set_automation_mode",
        "Set the automation mode for a track (Read, Touch, Latch, Write).",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"mode", makeEnumProp("string", "Automation mode: Read, Touch, Latch, Write.", {"Read", "Touch", "Latch", "Write"})}
        }, {"track_id", "mode"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string modeStr = obj->getProperty("mode").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetTrackAutomationModeCommand>(trackId, modeStr), proj);
        }
    });

    // 41c. get_automation_mode
    mRegistry.push_back({
        "get_automation_mode",
        "Get the automation mode for a track.",
        false,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            auto* track = findTrack(proj, trackId);
            if (!track) return false;
            outResult = trackAutomationModeToString(track->automationMode);
            return true;
        }
    });

    // 42. set_drummer_params
    mRegistry.push_back({
        "set_drummer_params",
        "Set Drummer track parameters: style, intensity, and complexity.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target Drummer track ID.")},
            {"style", makeEnumProp("string", "Drum style: Rock, Pop, Electronic, Jazz.", {"Rock", "Pop", "Electronic", "Jazz"})},
            {"intensity", makeProp("number", "Drum intensity (0.0 to 1.0).")},
            {"complexity", makeProp("number", "Drum complexity (0.0 to 1.0).")}
        }, {"track_id", "style", "intensity", "complexity"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string style = obj->getProperty("style").toString().toStdString();
            float intensity = static_cast<float>(obj->getProperty("intensity"));
            float complexity = static_cast<float>(obj->getProperty("complexity"));
            return stack.executeCommand(std::make_unique<SetDrummerTrackParamsCommand>(&eng, trackId, style, intensity, complexity), proj);
        }
    });

    // 43. generate_drum_pattern
    mRegistry.push_back({
        "generate_drum_pattern",
        "Generate or regenerate a drum pattern region.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target Drummer track ID.")},
            {"region_id", makeProp("string", "Optional target region ID. If omitted, finds or creates one.")},
            {"start_beat", makeProp("number", "Optional start beat position (default 0.0).")},
            {"length_beats", makeProp("number", "Optional length in beats (default 16.0).")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string regionId = obj->hasProperty("region_id") ? obj->getProperty("region_id").toString().toStdString() : "";
            double startBeat = obj->hasProperty("start_beat") ? static_cast<double>(obj->getProperty("start_beat")) : 0.0;
            double lengthBeats = obj->hasProperty("length_beats") ? static_cast<double>(obj->getProperty("length_beats")) : 16.0;
            return stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(&eng, trackId, regionId, startBeat, lengthBeats), proj, &outCreatedId);
        }
    });

    // 44. set_region_loop_bpm
    mRegistry.push_back({
        "set_region_loop_bpm",
        "Set the original loop BPM for an audio region to enable tempo-matching resampling.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target audio track ID.")},
            {"region_id", makeProp("string", "Target region ID.")},
            {"loop_original_bpm", makeProp("number", "Original loop BPM (e.g. 120.0). Set to 0.0 to disable tempo matching.")}
        }, {"track_id", "region_id", "loop_original_bpm"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            double loopBpm = static_cast<double>(obj->getProperty("loop_original_bpm"));
            return stack.executeCommand(std::make_unique<SetRegionLoopBpmCommand>(trackId, regionId, loopBpm), proj);
        }
    });

    // 45. export_midi_file
    mRegistry.push_back({
        "export_midi_file",
        "Export the project MIDI notes offline to a standard multitrack MIDI file (.mid).",
        true,
        makeSchema({
            {"file_path", makeProp("string", "Output MIDI file path (.mid).")}
        }, {"file_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("file_path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(path, proj, resolvedFile, false)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            return stack.executeDirect(std::make_unique<ExportMidiFileCommand>(resolvedFile.getFullPathName().toStdString()), proj);
        }
    });

    // 46. set_project_key
    mRegistry.push_back({
        "set_project_key",
        "Set the project key signature.",
        true,
        makeSchema({
            {"key", makeProp("string", "Key signature (e.g., 'C', 'Am', 'F# major', 'Eb minor').")}
        }, {"key"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string keyStr = obj->getProperty("key").toString().toStdString();
            std::string root, scale;
            if (!parseKeySignature(keyStr, root, scale)) {
                stack.setLastErrorMsg("Invalid key signature format: '" + keyStr + "'.");
                return false;
            }
            return stack.executeCommand(std::make_unique<SetProjectKeyCommand>(root, scale), proj);
        }
    });

    // 47. export_musicxml
    mRegistry.push_back({
        "export_musicxml",
        "Export MIDI track(s) to a MusicXML sheet music file (.musicxml).",
        true,
        makeSchema({
            {"file_path", makeProp("string", "Output MusicXML file path (.musicxml).")},
            {"track_id", makeProp("string", "Optional track ID to export. If omitted, exports all tracks.")}
        }, {"file_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("file_path").toString().toStdString();
            std::string trackId = obj->hasProperty("track_id") ? obj->getProperty("track_id").toString().toStdString() : "";
            juce::File resolvedFile;
            if (!isPathSafe(path, proj, resolvedFile, false)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            return stack.executeDirect(std::make_unique<ExportMusicXmlCommand>(resolvedFile.getFullPathName().toStdString(), trackId), proj);
        }
    });

    // 47b. set_note_lyrics
    auto* lyricItemProps = new juce::DynamicObject();
    lyricItemProps->setProperty("note_id", makeProp("string", "The ID of the MIDI note to update."));
    lyricItemProps->setProperty("lyric", makeProp("string", "The syllable text."));
    lyricItemProps->setProperty("is_melisma", makeProp("boolean", "Optional: whether this note extends the previous note's lyric."));

    juce::Array<juce::var> lyricItemRequired;
    lyricItemRequired.add("note_id");
    lyricItemRequired.add("lyric");

    auto* lyricItemsObj = new juce::DynamicObject();
    lyricItemsObj->setProperty("type", "object");
    lyricItemsObj->setProperty("properties", juce::var(lyricItemProps));
    lyricItemsObj->setProperty("required", lyricItemRequired);

    auto* lyricArrayProp = new juce::DynamicObject();
    lyricArrayProp->setProperty("type", "array");
    lyricArrayProp->setProperty("description", "Array of note lyrics to set.");
    lyricArrayProp->setProperty("items", juce::var(lyricItemsObj));

    auto* setLyricsSchema = new juce::DynamicObject();
    setLyricsSchema->setProperty("type", "object");
    auto* setLyricsProps = new juce::DynamicObject();
    setLyricsProps->setProperty("notes", juce::var(lyricArrayProp));
    setLyricsSchema->setProperty("properties", juce::var(setLyricsProps));

    juce::Array<juce::var> setLyricsRequired;
    setLyricsRequired.add("notes");
    setLyricsSchema->setProperty("required", setLyricsRequired);

    mRegistry.push_back({
        "set_note_lyrics",
        "Set lyrics and melisma status for multiple MIDI notes.",
        true,
        juce::var(setLyricsSchema),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            
            juce::var notesVar = obj->getProperty("notes");
            auto* notesArray = notesVar.getArray();
            if (!notesArray) {
                stack.setLastErrorMsg("Invalid notes array");
                return false;
            }
            
            std::vector<BatchSetLyricsCommand::LyricUpdate> updates;
            updates.reserve(notesArray->size());
            
            for (int i = 0; i < notesArray->size(); ++i) {
                auto noteVar = notesArray->getReference(i);
                auto* noteObj = noteVar.getDynamicObject();
                if (!noteObj) continue;
                
                std::string noteId = noteObj->getProperty("note_id").toString().toStdString();
                std::string rawLyric = noteObj->getProperty("lyric").toString().toStdString();
                bool isMelisma = noteObj->hasProperty("is_melisma") ? static_cast<bool>(noteObj->getProperty("is_melisma")) : false;
                
                // Clean untrusted input: length-cap it, strip control characters
                std::string cleanLyric;
                for (char c : rawLyric) {
                    if (static_cast<unsigned char>(c) >= 32 || c == '\n' || c == '\r' || c == '\t') {
                        cleanLyric += c;
                    }
                }
                if (cleanLyric.length() > 64) {
                    cleanLyric = cleanLyric.substr(0, 64);
                }
                
                updates.push_back(BatchSetLyricsCommand::LyricUpdate{ noteId, cleanLyric, isMelisma });
            }
            
            return stack.executeCommand(std::make_unique<BatchSetLyricsCommand>(updates), proj);
        }
    });

    // 47c. distribute_lyrics
    auto* distLyricsSchema = new juce::DynamicObject();
    distLyricsSchema->setProperty("type", "object");

    auto* distLyricsProps = new juce::DynamicObject();
    distLyricsProps->setProperty("region_id", makeProp("string", "The ID of the target MIDI region."));
    distLyricsProps->setProperty("syllables", makeProp("string", "Hyphenated string or list of syllables to distribute across region notes in onset order."));
    distLyricsProps->setProperty("allow_partial", makeProp("boolean", "Optional: if true, apply partial mapping when syllable count exceeds note count (default false)."));

    distLyricsSchema->setProperty("properties", juce::var(distLyricsProps));
    juce::Array<juce::var> distLyricsRequired;
    distLyricsRequired.add("region_id");
    distLyricsRequired.add("syllables");
    distLyricsSchema->setProperty("required", distLyricsRequired);

    mRegistry.push_back({
        "distribute_lyrics",
        "Distribute hyphenated lyrics across MIDI notes in onset order.",
        true,
        juce::var(distLyricsSchema),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;

            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            bool allowPartial = obj->hasProperty("allow_partial") ? static_cast<bool>(obj->getProperty("allow_partial")) : false;

            std::vector<std::string> syllables;
            juce::var syllVar = obj->getProperty("syllables");
            if (syllVar.isArray()) {
                auto* arr = syllVar.getArray();
                for (int i = 0; i < arr->size(); ++i) {
                    syllables.push_back(arr->getReference(i).toString().toStdString());
                }
            } else if (syllVar.isString()) {
                syllables = tocco::parseHyphenatedSyllables(syllVar.toString().toStdString());
            } else {
                stack.setLastErrorMsg("Invalid syllables parameter: must be a hyphenated string or array of strings.");
                return false;
            }

            auto cmd = std::make_unique<DistributeLyricsCommand>(regionId, syllables, allowPartial);
            bool ok = stack.executeDirect(std::move(cmd), proj);
            return ok;
        }
    });

    // 48. create_midi_region
    mRegistry.push_back({
        "create_midi_region",
        "Create an empty MIDI region on a MIDI track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "The ID of the track to add the region to.")},
            {"start_beat", makeProp("number", "Start position of the region in beats.")},
            {"length_beats", makeProp("number", "Length of the region in beats.")},
            {"region_id", makeProp("string", "Optional custom region ID.")}
        }, {"track_id", "start_beat", "length_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            double start = static_cast<double>(obj->getProperty("start_beat"));
            double length = static_cast<double>(obj->getProperty("length_beats"));
            std::string regionId = obj->hasProperty("region_id") ? obj->getProperty("region_id").toString().toStdString() : "";
            return stack.executeCommand(std::make_unique<CreateMidiRegionCommand>(trackId, start, length, regionId), proj, &outCreatedId);
        }
    });

    // 49. add_notes
    auto* notesProps = new juce::DynamicObject();
    notesProps->setProperty("note_id", makeProp("string", "Optional custom note ID."));
    notesProps->setProperty("pitch", makeProp("integer", "MIDI pitch (0-127)."));
    notesProps->setProperty("start_beat", makeProp("number", "Start position relative to the region start."));
    notesProps->setProperty("length_beats", makeProp("number", "Note length in beats."));
    notesProps->setProperty("velocity", makeProp("number", "Optional velocity (0.0-1.0, default 0.8)."));
    notesProps->setProperty("pitch_offset_cents", makeProp("number", "Optional pitch offset in cents (default 0.0)."));
    
    juce::Array<juce::var> notesRequired;
    notesRequired.add("pitch");
    notesRequired.add("start_beat");
    notesRequired.add("length_beats");

    auto* itemsObj = new juce::DynamicObject();
    itemsObj->setProperty("type", "object");
    itemsObj->setProperty("properties", juce::var(notesProps));
    itemsObj->setProperty("required", notesRequired);

    auto* notesArrayProp = new juce::DynamicObject();
    notesArrayProp->setProperty("type", "array");
    notesArrayProp->setProperty("description", "Array of MIDI notes to add.");
    notesArrayProp->setProperty("items", juce::var(itemsObj));

    auto* addNotesSchema = new juce::DynamicObject();
    addNotesSchema->setProperty("type", "object");
    auto* addNotesProps = new juce::DynamicObject();
    addNotesProps->setProperty("region_id", makeProp("string", "Target MIDI region ID."));
    addNotesProps->setProperty("notes", juce::var(notesArrayProp));
    addNotesSchema->setProperty("properties", juce::var(addNotesProps));

    juce::Array<juce::var> addNotesRequired;
    addNotesRequired.add("region_id");
    addNotesRequired.add("notes");
    addNotesSchema->setProperty("required", addNotesRequired);

    mRegistry.push_back({
        "add_notes",
        "Batch add an array of notes to a MIDI region.",
        true,
        juce::var(addNotesSchema),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            
            juce::var notesVar = obj->getProperty("notes");
            auto* notesArray = notesVar.getArray();
            if (!notesArray) {
                stack.setLastErrorMsg("Invalid notes array");
                return false;
            }
            
            std::vector<MidiNote> notes;
            notes.reserve(notesArray->size());
            
            for (int i = 0; i < notesArray->size(); ++i) {
                auto noteVar = notesArray->getReference(i);
                auto* noteObj = noteVar.getDynamicObject();
                if (!noteObj) continue;
                
                MidiNote note;
                note.id = noteObj->getProperty("note_id").toString().toStdString();
                note.pitch = static_cast<int>(noteObj->getProperty("pitch"));
                note.startBeat = static_cast<double>(noteObj->getProperty("start_beat"));
                note.lengthBeats = static_cast<double>(noteObj->getProperty("length_beats"));
                note.velocity = noteObj->hasProperty("velocity") ? static_cast<float>(noteObj->getProperty("velocity")) : 0.8f;
                note.pitchOffsetCents = noteObj->hasProperty("pitch_offset_cents") ? static_cast<double>(noteObj->getProperty("pitch_offset_cents")) : 0.0;
                notes.push_back(note);
            }
            return stack.executeCommand(std::make_unique<BatchAddMidiNotesCommand>(regionId, notes), proj);
        }
    });

    // 50. generate_audio_stub (registered for validation schemas)
    mRegistry.push_back({
        "generate_audio_stub",
        "Submit a singing voice synthesis (SVS) generation job.",
        false,
        makeSchema({
            {"track_id", makeProp("string", "The target audio track ID to generate onto.")},
            {"source_region_id", makeProp("string", "The source MIDI region ID containing the notes to sing.")},
            {"start_beat", makeProp("number", "Optional: start beat position.")},
            {"length_beats", makeProp("number", "Optional: length of the window.")},
            {"pitch", makeProp("integer", "Optional: MIDI pitch integer value.")},
            {"allow_truncation", makeProp("boolean", "Optional: allow notes to be truncated.")}
        }, {"track_id", "source_region_id"}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack&, std::string&) { return false; }
    });

    // 51. cancel_job (registered for E2E testing / client control)
    mRegistry.push_back({
        "cancel_job",
        "Cancel a pending or running SVS job.",
        false,
        makeSchema({
            {"job_id", makeProp("string", "The ID of the job to cancel.")}
        }, {"job_id"}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack&, std::string& errorMsg) {
            auto* obj = args.getDynamicObject();
            if (!obj) {
                errorMsg = "Invalid arguments object";
                return false;
            }
            std::string jobId = obj->getProperty("job_id").toString().toStdString();
            if (auto* client = GuestServiceClient::getActiveInstance()) {
                return client->cancelJob(jobId);
            }
            errorMsg = "GuestServiceClient is not active.";
            return false;
        }
    });

    // 52. regenerate_vocal_take (registered for SVS regeneration)
    mRegistry.push_back({
        "regenerate_vocal_take",
        "Regenerate a vocal take audio region.",
        false,
        makeSchema({
            {"region_id", makeProp("string", "The ID of the generated vocal region to regenerate.")},
            {"mode", makeProp("string", "Regeneration mode: 'as_recorded' or 'from_current_notes'.")}
        }, {"region_id", "mode"}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack&, std::string&) { return false; }
    });

    // 53. set_region_singing_payload
    mRegistry.push_back({
        "set_region_singing_payload",
        "Set the recorded singing request payload on a generated audio region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Target audio region ID.")},
            {"payload_json", makeProp("string", "JSON string of the singing request payload.")},
            {"source_midi_track_id", makeProp("string", "Optional source MIDI track ID.")},
            {"source_midi_region_id", makeProp("string", "Optional source MIDI region ID.")}
        }, {"region_id", "payload_json"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::string payloadJson = obj->getProperty("payload_json").toString().toStdString();
            std::string sourceTrackId = obj->hasProperty("source_midi_track_id") ? obj->getProperty("source_midi_track_id").toString().toStdString() : "";
            std::string sourceRegionId = obj->hasProperty("source_midi_region_id") ? obj->getProperty("source_midi_region_id").toString().toStdString() : "";
            return stack.executeCommand(std::make_unique<SetRegionSingingPayloadCommand>(regionId, payloadJson, sourceTrackId, sourceRegionId), proj);
        }
    });

    // 54. list_voices (F10 - Pick Your Voice)
    mRegistry.push_back({
        "list_voices",
        "List all available singing voices with identity tags, license, and verification status.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* client = GuestServiceClient::getActiveInstance();
            auto voices = client ? client->getVoicesWithMetadata() : std::vector<GuestVoice>();
            auto* arr = new juce::Array<juce::var>();
            for (const auto& v : voices) {
                auto* vObj = new juce::DynamicObject();
                vObj->setProperty("id", juce::String(v.id));
                vObj->setProperty("display_name", juce::String(v.displayName));
                auto* tagArr = new juce::Array<juce::var>();
                for (const auto& tag : v.tags) {
                    tagArr->add(juce::String(tag));
                }
                vObj->setProperty("tags", juce::var(*tagArr));
                vObj->setProperty("license", juce::String(v.licenseName));
                vObj->setProperty("provenance", juce::String(v.provenance));
                vObj->setProperty("is_verified", v.isVerified);
                vObj->setProperty("rejection_reason", juce::String(v.rejectionReason));
                arr->add(juce::var(vObj));
            }
            outResult = juce::JSON::toString(juce::var(*arr)).toStdString();
            return true;
        }
    });

    // 55. set_track_voice (F10 - Pick Your Voice)
    mRegistry.push_back({
        "set_track_voice",
        "Set the singing voice ID for a target track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "The target track ID.")},
            {"voice_id", makeProp("string", "The voice ID to set.")}
        }, {"track_id", "voice_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string voiceId = obj->getProperty("voice_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetTrackVoiceCommand>(trackId, voiceId), proj);
        }
    });

    // 56. set_project_default_voice (F10 - Pick Your Voice)
    mRegistry.push_back({
        "set_project_default_voice",
        "Set the project default singing voice ID.",
        true,
        makeSchema({
            {"voice_id", makeProp("string", "The default voice ID to set for the project.")}
        }, {"voice_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string voiceId = obj->getProperty("voice_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetProjectDefaultVoiceCommand>(voiceId), proj);
        }
    });

    // 57. tune_take (F18 - True Pitch)
    mRegistry.push_back({
        "tune_take",
        "Perform non-destructive pitch correction on a take and render to a new take lane.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Target region ID.")},
            {"take_id", makeProp("string", "Optional target take ID (defaults to active take).")},
            {"strength_pct", makeProp("number", "Optional pitch correction strength percentage (0.0 to 100.0, default 80.0).")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::string takeId = obj->hasProperty("take_id") ? obj->getProperty("take_id").toString().toStdString() : "";
            float strengthPct = obj->hasProperty("strength_pct") ? static_cast<float>(obj->getProperty("strength_pct")) : 80.0f;
            return stack.executeCommand(std::make_unique<TuneTakeCommand>(regionId, takeId, strengthPct), proj, &outCreatedId);
        }
    });
}

bool McpServer::validateAndCleanArgs(const CommandInfo& cmd, const juce::var& inputArgs, juce::var& cleanedArgs, std::string& errorReason) {
    auto* schemaObj = cmd.inputSchema.getDynamicObject();
    if (!schemaObj) {
        cleanedArgs = inputArgs;
        return true;
    }

    auto* inputObj = inputArgs.getDynamicObject();
    auto* propsObj = schemaObj->getProperty("properties").getDynamicObject();
    if (!propsObj || propsObj->getProperties().size() == 0) {
        cleanedArgs = new juce::DynamicObject();
        return true;
    }

    if (!inputObj) {
        if (schemaObj->hasProperty("required")) {
            auto* reqArr = schemaObj->getProperty("required").getArray();
            if (reqArr && reqArr->size() > 0) {
                errorReason = "Arguments must be a JSON object, but none was provided.";
                return false;
            }
        }
        cleanedArgs = new juce::DynamicObject();
        return true;
    }

    auto* cleanedObj = new juce::DynamicObject();
    cleanedArgs = juce::var(cleanedObj);

    // 1. Check required fields
    if (schemaObj->hasProperty("required")) {
        auto* reqArr = schemaObj->getProperty("required").getArray();
        if (reqArr) {
            for (int i = 0; i < reqArr->size(); ++i) {
                juce::String reqName = reqArr->getReference(i).toString();
                if (!inputObj->hasProperty(reqName)) {
                    errorReason = "Missing required argument: '" + reqName.toStdString() + "'";
                    return false;
                }
            }
        }
    }

    // 2. Validate and clean each property
    for (const auto& prop : propsObj->getProperties()) {
        juce::String propName = prop.name.toString();
        juce::var propDef = prop.value;
        auto* propDefObj = propDef.getDynamicObject();
        if (!propDefObj) continue;

        juce::String expectedType = propDefObj->getProperty("type").toString();

        if (inputObj->hasProperty(propName)) {
            juce::var val = inputObj->getProperty(propName);

            if (propDefObj->hasProperty("enum")) {
                auto* enumArr = propDefObj->getProperty("enum").getArray();
                if (enumArr) {
                    bool found = false;
                    std::string allowedValues = "";
                    for (int i = 0; i < enumArr->size(); ++i) {
                        if (i > 0) allowedValues += ", ";
                        allowedValues += "'" + enumArr->getReference(i).toString().toStdString() + "'";
                        if (enumArr->getReference(i).toString() == val.toString()) {
                            found = true;
                        }
                    }
                    if (!found) {
                        errorReason = "Argument '" + propName.toStdString() + "' has invalid value '" + val.toString().toStdString() + "'. Allowed values are: " + allowedValues;
                        return false;
                    }
                }
            }

            if (expectedType == "integer") {
                double dVal = static_cast<double>(val);
                if (std::isnan(dVal) || std::isinf(dVal)) {
                    errorReason = "Invalid numeric value for '" + propName.toStdString() + "': NaN or Infinity is not allowed.";
                    return false;
                }
                int intVal = static_cast<int>(val);
                
                if (propName == "pitch") {
                    if (intVal < 0 || intVal > 127) {
                        errorReason = "Pitch must be between 0 and 127, got " + std::to_string(intVal);
                        return false;
                    }
                } else if (propName == "numerator") {
                    if (intVal < 1 || intVal > 32) {
                        errorReason = "Time signature numerator must be between 1 and 32, got " + std::to_string(intVal);
                        return false;
                    }
                } else if (propName == "denominator") {
                    if (intVal != 1 && intVal != 2 && intVal != 4 && intVal != 8 && intVal != 16 && intVal != 32) {
                        errorReason = "Time signature denominator must be a power of 2 between 1 and 32, got " + std::to_string(intVal);
                        return false;
                    }
                }
                cleanedObj->setProperty(propName, intVal);
            }
            else if (expectedType == "number") {
                double dVal = static_cast<double>(val);
                if (std::isnan(dVal) || std::isinf(dVal)) {
                    errorReason = "Invalid numeric value for '" + propName.toStdString() + "': NaN or Infinity is not allowed.";
                    return false;
                }

                if (propName == "bpm") {
                    if (dVal < 10.0 || dVal > 999.0) {
                        dVal = std::clamp(dVal, 10.0, 999.0);
                    }
                } else if (propName == "start_beat" || propName == "end_beat" || propName == "length_beats" || propName == "position_beats" || propName == "at_beat" || propName == "loop_original_bpm") {
                    if (dVal < 0.0) {
                        errorReason = propName.toStdString() + " cannot be negative, got " + std::to_string(dVal);
                        return false;
                    }
                    if (dVal > 100000.0) {
                        errorReason = propName.toStdString() + " exceeds maximum allowed beats (100000), got " + std::to_string(dVal);
                        return false;
                    }
                } else if (propName == "velocity" || propName == "intensity" || propName == "complexity") {
                    dVal = std::clamp(dVal, 0.0, 1.0);
                } else if (propName == "volume_db" || propName == "volume") {
                    dVal = std::clamp(dVal, -100.0, 12.0);
                } else if (propName == "pan") {
                    dVal = std::clamp(dVal, -1.0, 1.0);
                }

                cleanedObj->setProperty(propName, dVal);
            }
            else if (expectedType == "string") {
                std::string strVal = val.toString().toStdString();
                
                if (propName == "state_base64") {
                    if (strVal.length() > 1048576) {
                        errorReason = "Plugin state base64 string exceeds maximum size limit (1 MB).";
                        return false;
                    }
                } else if (propName == "file_path" || propName == "path") {
                    juce::File resolved;
                    bool allowOutside = (cmd.name == "load_project");
                    if (!isPathSafe(strVal, mProject, resolved, allowOutside)) {
                        errorReason = "Security Violation (SEC2): Path is invalid or outside project root: '" + strVal + "'.";
                        return false;
                    }
                    cleanedObj->setProperty(propName, juce::var(resolved.getFullPathName()));
                    continue;
                }
                
                cleanedObj->setProperty(propName, val);
            }
            else if (expectedType == "boolean") {
                cleanedObj->setProperty(propName, static_cast<bool>(val));
            }
            else if (expectedType == "array") {
                if (!val.isArray()) {
                    errorReason = "Argument '" + propName.toStdString() + "' must be an array.";
                    return false;
                }
                auto* valArr = val.getArray();
                int maxItems = 4096;
                if (propName == "track_ids" || propName == "tracks") {
                    maxItems = 128;
                }
                if (valArr && valArr->size() > maxItems) {
                    errorReason = "Array '" + propName.toStdString() + "' exceeds maximum element limit of " + std::to_string(maxItems) + " items.";
                    return false;
                }
                auto* itemsDefObj = propDefObj->getProperty("items").getDynamicObject();
                if (valArr && itemsDefObj) {
                    juce::Array<juce::var> cleanedArr;
                    for (int i = 0; i < valArr->size(); ++i) {
                        juce::var item = valArr->getReference(i);
                        auto* itemObj = item.getDynamicObject();
                        if (itemObj) {
                            if (itemsDefObj->hasProperty("required")) {
                                auto* reqArr = itemsDefObj->getProperty("required").getArray();
                                if (reqArr) {
                                    for (int j = 0; j < reqArr->size(); ++j) {
                                        juce::String reqName = reqArr->getReference(j).toString();
                                        if (!itemObj->hasProperty(reqName)) {
                                            errorReason = "Missing required nested argument: '" + reqName.toStdString() + "' in array item.";
                                            return false;
                                        }
                                    }
                                }
                            }
                            auto* cleanedItemObj = new juce::DynamicObject();
                            auto* itemsPropsObj = itemsDefObj->getProperty("properties").getDynamicObject();
                            if (itemsPropsObj) {
                                for (const auto& itemProp : itemsPropsObj->getProperties()) {
                                    juce::String itemPropName = itemProp.name.toString();
                                    juce::var itemPropDef = itemProp.value;
                                    auto* itemPropDefObj = itemPropDef.getDynamicObject();
                                    if (!itemPropDefObj) continue;
                                    
                                    juce::String itemExpectedType = itemPropDefObj->getProperty("type").toString();
                                    if (itemObj->hasProperty(itemPropName)) {
                                        juce::var itemVal = itemObj->getProperty(itemPropName);
                                        
                                        if (itemExpectedType == "integer") {
                                            double dVal = static_cast<double>(itemVal);
                                            if (std::isnan(dVal) || std::isinf(dVal)) {
                                                errorReason = "Invalid numeric value for nested property '" + itemPropName.toStdString() + "': NaN or Infinity is not allowed.";
                                                return false;
                                            }
                                            int intVal = static_cast<int>(itemVal);
                                            if (itemPropName == "pitch") {
                                                if (intVal < 0 || intVal > 127) {
                                                    errorReason = "Pitch must be between 0 and 127, got " + std::to_string(intVal);
                                                    return false;
                                                }
                                            }
                                            cleanedItemObj->setProperty(itemPropName, intVal);
                                        }
                                        else if (itemExpectedType == "number") {
                                            double dVal = static_cast<double>(itemVal);
                                            if (std::isnan(dVal) || std::isinf(dVal)) {
                                                errorReason = "Invalid numeric value for nested property '" + itemPropName.toStdString() + "': NaN or Infinity is not allowed.";
                                                return false;
                                            }
                                            if (itemPropName == "start_beat" || itemPropName == "end_beat" || itemPropName == "length_beats" || itemPropName == "position_beats" || itemPropName == "at_beat" || itemPropName == "loop_original_bpm" || itemPropName == "pitch_offset_cents") {
                                                if (dVal < 0.0 && itemPropName != "pitch_offset_cents") {
                                                    errorReason = itemPropName.toStdString() + " cannot be negative, got " + std::to_string(dVal);
                                                    return false;
                                                }
                                                if (itemPropName == "pitch_offset_cents") {
                                                    dVal = std::clamp(dVal, -1200.0, 1200.0);
                                                } else if (dVal > 100000.0) {
                                                    errorReason = itemPropName.toStdString() + " exceeds maximum allowed beats (100000), got " + std::to_string(dVal);
                                                    return false;
                                                }
                                            } else if (itemPropName == "velocity") {
                                                dVal = std::clamp(dVal, 0.0, 1.0);
                                            }
                                            cleanedItemObj->setProperty(itemPropName, dVal);
                                        }
                                        else if (itemExpectedType == "string") {
                                            cleanedItemObj->setProperty(itemPropName, itemVal);
                                        }
                                        else if (itemExpectedType == "boolean") {
                                            cleanedItemObj->setProperty(itemPropName, static_cast<bool>(itemVal));
                                        }
                                    }
                                }
                            }
                            cleanedArr.add(juce::var(cleanedItemObj));
                        } else {
                            cleanedArr.add(item);
                        }
                    }
                    cleanedObj->setProperty(propName, cleanedArr);
                } else {
                    cleanedObj->setProperty(propName, val);
                }
            }
            else {
                cleanedObj->setProperty(propName, val);
            }
        }
    }

    return true;
}

void McpServer::run() {
    std::string lineBuffer;
    
    bool allowFileIpc = (!mIsHeadless || mEnableFileIpcExplicit);
    const char* disableEnv = std::getenv("TOCCO_DISABLE_FILE_IPC");
    if (disableEnv != nullptr && std::string(disableEnv) == "1") {
        allowFileIpc = false;
    }

    if (allowFileIpc) {
        if (!mIpcDir.exists()) {
            mIpcDir.createDirectory();
        }
        juce::File tokenFile = mIpcDir.getChildFile("token");
        tokenFile.replaceWithText(mSessionToken);
    }
    
    bool stdinClosed = false;
    juce::uint32 lastReclaimTime = juce::Time::getMillisecondCounter();
    juce::uint32 lastIpcCheckTime = 0;
    juce::uint32 lastSentinelTime = 0;

    while (!threadShouldExit()) {
        auto now = juce::Time::getMillisecondCounter();

        if (!mIsHeadless && (now - lastSentinelTime >= 1000)) {
            lastSentinelTime = now;
            updateGuiSentinel();
        }

        // --- FILE-BASED IPC FALLBACK ---
        if (allowFileIpc && (now - lastIpcCheckTime >= 100)) {
            lastIpcCheckTime = now;
            juce::File reqFile = mIpcDir.getChildFile("request.json");
            if (reqFile.existsAsFile()) {
                if (reqFile.isSymbolicLink()) {
                    std::cerr << "Security Violation: request.json is a symbolic link. Refusing to process.\n";
                    std::error_code ec;
                    for (int i = 0; i < 10; ++i) {
                        if (std::filesystem::remove(reqFile.getFullPathName().toStdString(), ec)) {
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                } else {
                    if (reqFile.getSize() > 10 * 1024 * 1024) {
                        std::cerr << "Abuse Violation: request.json size exceeds 10MB limit. Refusing to process.\n";
                        reqFile.deleteFile();
                    } else {
                        juce::String content = reqFile.loadFileAsString();
                        reqFile.deleteFile(); // Delete immediately to avoid duplicate processing
                        
                        ScopedFileIpcContext fileCtx(true);
                        if (!isJsonDepthSafe(content)) {
                            std::cerr << "Parse error: nesting limit exceeded in request.json.\n";
                            sendErrorResponse(juce::var(), -32700, "Parse error: nesting limit exceeded");
                        } else {
                            auto reqParsed = juce::JSON::parse(content);
                            if (!reqParsed.isVoid() && reqParsed.getDynamicObject()) {
                                auto* reqObj = reqParsed.getDynamicObject();
                                std::string reqToken = reqObj->getProperty("token").toString().toStdString();
                                if (!constantTimeCompare(reqToken, mSessionToken)) {
                                    std::cerr << "Security Violation: File IPC request token mismatch.\n";
                                    juce::var reqId = reqObj->getProperty("id");
                                    sendErrorResponse(reqId, -32000, "Security Violation: File IPC token mismatch");
                                } else {
                                    std::string reqLine = content.trim().toStdString();
                                    if (!reqLine.empty()) {
                                        processLine(reqLine, true);
                                    } else {
                                        sendErrorResponse(juce::var(), -32600, "Invalid Request: empty content");
                                    }
                                }
                            } else {
                                std::cerr << "[McpServer] Parse error: unparseable JSON in request.json: " << content.toStdString() << "\n";
                                sendErrorResponse(juce::var(), -32700, "Parse error: unparseable JSON");
                            }
                        }
                    }
                }
            }
        }

        if (!stdinClosed && isStdinReady()) {
            char buffer[4096];
#ifdef _WIN32
            int bytesRead = _read(0, buffer, sizeof(buffer));
#else
            int bytesRead = read(0, buffer, sizeof(buffer));
#endif
            if (bytesRead > 0) {
                for (int i = 0; i < bytesRead; ++i) {
                    char c = buffer[i];
                    if (c == '\n' || c == '\r') {
                        if (!lineBuffer.empty()) {
                            processLine(lineBuffer, false);
                            lineBuffer.clear();
                        }
                    } else {
                        lineBuffer.push_back(c);
                        // Hard cap at 10 MB to prevent allocation bombs
                        if (lineBuffer.size() > 10 * 1024 * 1024) {
                            std::cerr << "Error: Stdin line exceeds 10 MB limit. Truncating.\n";
                            lineBuffer.clear();
                        }
                    }
                }
            } else {
                stdinClosed = true; // Stdin reached EOF or error, stop checking it
                if (mIsHeadless) {
                    signalThreadShouldExit();
                }
            }
        } else {
            wait(10); // Polling timeout
        }

        if (now - lastReclaimTime >= 100) {
            sweepIpcLitter();
            lastReclaimTime = now;
            mEngine.reclaimSnapshots();
        }
    }
}

void McpServer::sendResponse(const juce::var& responseObj, const std::string& projectFilePath) {
    juce::String responseJson = juce::JSON::toString(responseObj, true);
    std::string responseStr = responseJson.toStdString() + "\n";
    
    if (t_isProcessingFileIpc) {
        if (!mIpcDir.exists()) {
            mIpcDir.createDirectory();
        }
        juce::File respFile = mIpcDir.getChildFile("response.json");
        juce::File tmpRespFile = mIpcDir.getChildFile("response.json.tmp");
        
        if (respFile.isSymbolicLink() || tmpRespFile.isSymbolicLink()) {
            std::cerr << "Security Violation: response.json is a symbolic link. Refusing to write.\n";
            std::error_code ec;
            for (int i = 0; i < 10; ++i) {
                if (std::filesystem::remove(respFile.getFullPathName().toStdString(), ec)) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return;
        }
        
        std::ofstream out(tmpRespFile.getFullPathName().toStdString(), std::ios::trunc | std::ios::out);
        if (out.is_open()) {
            out << responseJson.toStdString();
            out.flush();
            out.close();
            if (tmpRespFile.existsAsFile()) {
                std::error_code ec;
                std::filesystem::rename(tmpRespFile.getFullPathName().toStdString(), respFile.getFullPathName().toStdString(), ec);
                if (ec) {
                    if (respFile.exists()) respFile.deleteFile();
                    tmpRespFile.moveFileTo(respFile);
                }
            }
        }
        return;
    }
    
    std::lock_guard<std::mutex> lock(mResponseMutex);
    if (mPrivateStdoutFd != -1) {
#ifdef _WIN32
        _write(mPrivateStdoutFd, responseStr.c_str(), static_cast<unsigned int>(responseStr.size()));
#else
        write(mPrivateStdoutFd, responseStr.c_str(), responseStr.size());
#endif
    } else {
        std::cerr << "Error: Private stdout FD is not valid.\n";
    }
}

void McpServer::sendNotification(const juce::var& notificationObj) {
    if (t_isProcessingFileIpc) {
        // Decision of record (A21-13 / R11 Spec §4.5): get_job_status polling is the supported outcome channel on file IPC.
        // Notifications are not written to response.json to avoid overwriting pending command responses.
        return;
    }
    juce::String notificationJson = juce::JSON::toString(notificationObj, true);
    std::string notificationStr = notificationJson.toStdString() + "\n";

    std::lock_guard<std::mutex> lock(mResponseMutex);
    if (mPrivateStdoutFd != -1) {
#ifdef _WIN32
        _write(mPrivateStdoutFd, notificationStr.c_str(), static_cast<unsigned int>(notificationStr.size()));
#else
        write(mPrivateStdoutFd, notificationStr.c_str(), notificationStr.size());
#endif
    }
}

void McpServer::sendErrorResponse(const juce::var& reqId, int errorCode, const std::string& message, const std::string& projectFilePath) {
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* error = new juce::DynamicObject();
    error->setProperty("code", errorCode);
    error->setProperty("message", juce::String(message));
    root->setProperty("error", juce::var(error));
    
    sendResponse(juce::var(root), projectFilePath);
}

void McpServer::processLine(const std::string& line, bool isFileIpc) {
    ScopedFileIpcContext ctx(isFileIpc);
    if (!isJsonDepthSafe(juce::String(line))) {
        sendErrorResponse(juce::var(), -32700, "Parse error: nesting limit exceeded");
        return;
    }
    auto parsed = juce::JSON::parse(juce::String(line));
    if (parsed.isVoid() || !parsed.getDynamicObject()) {
        sendErrorResponse(juce::var(), -32700, "Parse error");
        return;
    }
    
    auto* obj = parsed.getDynamicObject();
    juce::var reqId = obj->getProperty("id");
    std::string method = obj->getProperty("method").toString().toStdString();
    juce::var params = obj->getProperty("params");
    
    juce::var metaVar;
    if (obj->hasProperty("_meta")) {
        metaVar = obj->getProperty("_meta");
    } else if (params.getDynamicObject() && params.getDynamicObject()->hasProperty("_meta")) {
        metaVar = params.getDynamicObject()->getProperty("_meta");
    }
    
    if (auto* metaObj = metaVar.getDynamicObject()) {
        if (metaObj->hasProperty("io.modelcontextprotocol/protocolVersion")) {
            std::string ver = metaObj->getProperty("io.modelcontextprotocol/protocolVersion").toString().toStdString();
            std::cerr << "Stateless request protocol version: " << ver << "\n";
        }
    }
    
    if (method == "initialize") {
        handleInitialize(reqId);
    } else if (method == "tools/list") {
        handleToolsList(reqId);
    } else if (method == "tools/call") {
        handleToolsCall(reqId, params);
    } else if (method == "resources/list") {
        handleResourcesList(reqId);
    } else if (method == "resources/read") {
        handleResourcesRead(reqId, params);
    } else {
        sendErrorResponse(reqId, -32601, "Method not found");
    }
}

void McpServer::handleInitialize(const juce::var& reqId) {
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    result->setProperty("protocolVersion", "2024-11-05");
    
    auto* capabilities = new juce::DynamicObject();
    auto* toolsCap = new juce::DynamicObject();
    capabilities->setProperty("tools", juce::var(toolsCap));
    auto* resourcesCap = new juce::DynamicObject();
    capabilities->setProperty("resources", juce::var(resourcesCap));
    result->setProperty("capabilities", juce::var(capabilities));
    
    auto* serverInfo = new juce::DynamicObject();
    serverInfo->setProperty("name", kServerName);
    serverInfo->setProperty("version", juce::String(getVersion()));
    result->setProperty("serverInfo", juce::var(serverInfo));
    
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::handleToolsList(const juce::var& reqId) {
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> tools;
    
    // get_shadow_state
    auto* tool1 = new juce::DynamicObject();
    tool1->setProperty("name", "get_shadow_state");
    tool1->setProperty("description", "Get the complete current project shadow state, including all tracks, regions, and playback parameters.");
    tool1->setProperty("inputSchema", juce::var(new juce::DynamicObject()));
    tools.add(juce::var(tool1));
    
    // get_gui_status
    auto* toolGuiStatus = new juce::DynamicObject();
    toolGuiStatus->setProperty("name", "get_gui_status");
    toolGuiStatus->setProperty("description", "Get live GUI visibility sentinel state, session metadata, window bounds, and IPC directory path.");
    toolGuiStatus->setProperty("inputSchema", juce::var(new juce::DynamicObject()));
    tools.add(juce::var(toolGuiStatus));
    
    // dispatch_command
    auto* tool2 = new juce::DynamicObject();
    tool2->setProperty("name", "dispatch_command");
    tool2->setProperty("description", "Dispatch a command to mutate project state or transport.");
    
    auto* schema = new juce::DynamicObject();
    schema->setProperty("type", "object");
    
    auto* properties = new juce::DynamicObject();
    auto* cmdNameProp = new juce::DynamicObject();
    cmdNameProp->setProperty("type", "string");
    cmdNameProp->setProperty("description", "The name of the command to execute. See the docs/command_reference resource for full list.");
    properties->setProperty("command_name", juce::var(cmdNameProp));
    
    auto* argsProp = new juce::DynamicObject();
    argsProp->setProperty("type", "object");
    argsProp->setProperty("description", "A key-value arguments object for the command.");
    properties->setProperty("arguments", juce::var(argsProp));
    
    schema->setProperty("properties", juce::var(properties));
    juce::Array<juce::var> required;
    required.add("command_name");
    schema->setProperty("required", required);
    
    tool2->setProperty("inputSchema", juce::var(schema));
    tools.add(juce::var(tool2));
    
    // Individual command registry tools!
    for (const auto& cmd : mRegistry) {
        auto* tool = new juce::DynamicObject();
        tool->setProperty("name", juce::var(juce::String(cmd.name)));
        tool->setProperty("description", juce::var(juce::String(cmd.description)));
        tool->setProperty("inputSchema", cmd.inputSchema);
        tools.add(juce::var(tool));
    }
    
    // get_engine_status
    auto* toolEngineStatus = new juce::DynamicObject();
    toolEngineStatus->setProperty("name", "get_engine_status");
    toolEngineStatus->setProperty("description", "Fetch current audio engine status (sample rate, buffer size, latency, active callback status, CPU load).");
    toolEngineStatus->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolEngineStatus));

    // get_midi_notes
    auto* toolMidiNotes = new juce::DynamicObject();
    toolMidiNotes->setProperty("name", "get_midi_notes");
    toolMidiNotes->setProperty("description", "Fetch a paginated list of MIDI notes from a specific track's regions.");
    toolMidiNotes->setProperty("inputSchema", makeSchema({
        {"track_id", makeProp("string", "The ID of the MIDI track to query.")},
        {"start_beat", makeProp("number", "Optional: start of timeline beat range to filter notes.")},
        {"end_beat", makeProp("number", "Optional: end of timeline beat range to filter notes.")},
        {"limit", makeProp("integer", "Optional: maximum number of notes to return (default 100).")},
        {"offset", makeProp("integer", "Optional: number of notes to skip (default 0).")}
    }, {"track_id"}));
    tools.add(juce::var(toolMidiNotes));

    // get_undo_history
    auto* toolUndoHistory = new juce::DynamicObject();
    toolUndoHistory->setProperty("name", "get_undo_history");
    toolUndoHistory->setProperty("description", "Query the size and state of the undo/redo history stacks.");
    toolUndoHistory->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolUndoHistory));

    // analyze_audio_file
    auto* toolAnalyzeAudio = new juce::DynamicObject();
    toolAnalyzeAudio->setProperty("name", "analyze_audio_file");
    toolAnalyzeAudio->setProperty("description", "Analyze a local audio file within the project sandbox and return statistics (duration, sample rate, peak amplitude, RMS).");
    toolAnalyzeAudio->setProperty("inputSchema", makeSchema({
        {"file_path", makeProp("string", "The relative path to the audio file within the project directory.")}
    }, {"file_path"}));
    tools.add(juce::var(toolAnalyzeAudio));

    // generate_audio_stub
    auto* toolGenerateAudio = new juce::DynamicObject();
    toolGenerateAudio->setProperty("name", "generate_audio_stub");
    toolGenerateAudio->setProperty("description", "Submit a singing voice synthesis (SVS) generation job. Spawns guest generator, generates WAV, and returns job details.");
    toolGenerateAudio->setProperty("inputSchema", makeSchema({
        {"track_id", makeProp("string", "The target audio track ID to generate onto (e.g. trk_1)")},
        {"source_region_id", makeProp("string", "The source MIDI region ID containing the notes to sing.")},
        {"start_beat", makeProp("number", "Optional: start beat position of the window (defaults to source region's start beat)")},
        {"length_beats", makeProp("number", "Optional: length of the window in beats (defaults to source region's length)")},
        {"pitch", makeProp("integer", "Optional: MIDI pitch integer value (e.g., 60 for C4, 69 for A4)")},
        {"allow_truncation", makeProp("boolean", "Optional: must be true to allow notes to fall outside the window (defaults to false)")}
    }, {"track_id", "source_region_id"}));
    tools.add(juce::var(toolGenerateAudio));

    // clear_loop_tempo
    auto* toolClearLoopTempo = new juce::DynamicObject();
    toolClearLoopTempo->setProperty("name", "clear_loop_tempo");
    toolClearLoopTempo->setProperty("description", "Clear the loop original BPM of an audio region so it plays at native speed.");
    toolClearLoopTempo->setProperty("inputSchema", makeSchema({
        {"region_id", makeProp("string", "The audio region ID.")}
    }, {"region_id"}));
    tools.add(juce::var(toolClearLoopTempo));

    // get_state_delta
    auto* toolStateDelta = new juce::DynamicObject();
    toolStateDelta->setProperty("name", "get_state_delta");
    toolStateDelta->setProperty("description", "Fetch changes (executed commands and version info) since a specific version token to avoid re-reading the entire project shadow state.");
    toolStateDelta->setProperty("inputSchema", makeSchema({
        {"since_version", makeProp("integer", "Optional: only return changes after this project version. If omitted or older than history limits, returns current version with full_state_required=true.")}
    }));
    tools.add(juce::var(toolStateDelta));

    // distribute_lyrics
    auto* toolDistributeLyrics = new juce::DynamicObject();
    toolDistributeLyrics->setProperty("name", "distribute_lyrics");
    toolDistributeLyrics->setProperty("description", "Distribute hyphenated lyrics across MIDI notes in onset order.");
    toolDistributeLyrics->setProperty("inputSchema", makeSchema({
        {"region_id", makeProp("string", "The ID of the target MIDI region.")},
        {"syllables", makeProp("string", "Hyphenated string or list of syllables to distribute across region notes in onset order.")},
        {"allow_partial", makeProp("boolean", "Optional: if true, apply partial mapping when syllable count exceeds note count (default false).")}
    }, {"region_id", "syllables"}));
    tools.add(juce::var(toolDistributeLyrics));

    // list_jobs
    auto* toolListJobs = new juce::DynamicObject();
    toolListJobs->setProperty("name", "list_jobs");
    toolListJobs->setProperty("description", "List all jobs in the async JobQueue with status, progress, cost estimate, and results.");
    toolListJobs->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolListJobs));

    // get_job
    auto* toolGetJob = new juce::DynamicObject();
    toolGetJob->setProperty("name", "get_job");
    toolGetJob->setProperty("description", "Get details and status of a specific job by jobId.");
    toolGetJob->setProperty("inputSchema", makeSchema({
        {"job_id", makeProp("string", "The jobId to inspect (e.g. 'job_1')")}
    }, {"job_id"}));
    tools.add(juce::var(toolGetJob));

    // cancel_job
    auto* toolCancelJob = new juce::DynamicObject();
    toolCancelJob->setProperty("name", "cancel_job");
    toolCancelJob->setProperty("description", "Cancel a queued or running job by jobId.");
    toolCancelJob->setProperty("inputSchema", makeSchema({
        {"job_id", makeProp("string", "The jobId to cancel")}
    }, {"job_id"}));
    tools.add(juce::var(toolCancelJob));

    // get_job_status (kept for backwards compatibility)
    auto* toolGetJobStatus = new juce::DynamicObject();
    toolGetJobStatus->setProperty("name", "get_job_status");
    toolGetJobStatus->setProperty("description", "Get the status and progress of SVS generation jobs.");
    toolGetJobStatus->setProperty("inputSchema", makeSchema({
        {"job_id", makeProp("string", "Optional: filter by specific job ID")}
    }));
    tools.add(juce::var(toolGetJobStatus));

    result->setProperty("tools", tools);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::handleToolsCall(const juce::var& reqId, const juce::var& params) {
    auto* paramsObj = params.getDynamicObject();
    if (!paramsObj) {
        sendErrorResponse(reqId, -32602, "Invalid params");
        return;
    }
    
    std::string toolName = paramsObj->getProperty("name").toString().toStdString();
    juce::var toolArgs = paramsObj->getProperty("arguments");
    
    if (toolName == "get_shadow_state") {
        executeGetShadowState(reqId);
    } else if (toolName == "list_jobs") {
        executeListJobs(reqId);
    } else if (toolName == "get_job") {
        executeGetJob(reqId, toolArgs);
    } else if (toolName == "cancel_job") {
        executeCancelJob(reqId, toolArgs);
    } else if (toolName == "get_job_status") {
        executeGetJobStatus(reqId, toolArgs);
    } else if (toolName == "get_state_delta") {
        executeGetStateDelta(reqId, toolArgs);
    } else if (toolName == "get_gui_status") {
        executeGetGuiStatus(reqId);
    } else if (toolName == "get_engine_status") {
        executeGetEngineStatus(reqId);
    } else if (toolName == "get_midi_notes") {
        executeGetMidiNotes(reqId, toolArgs);
    } else if (toolName == "get_undo_history") {
        executeGetUndoHistory(reqId);
    } else if (toolName == "analyze_audio_file") {
        executeAnalyzeAudioFile(reqId, toolArgs);
    } else if (toolName == "generate_audio_stub") {
        executeGenerateAudioStub(reqId, toolArgs);
    } else if (toolName == "regenerate_vocal_take") {
        executeRegenerateVocalTake(reqId, toolArgs);
    } else if (toolName == "delete_track") {
        executeDispatchCommand(reqId, "delete_track", toolArgs);
    } else if (toolName == "distribute_lyrics") {
        executeDispatchCommand(reqId, "distribute_lyrics", toolArgs);
    } else if (toolName == "dispatch_command") {
        auto* argsObj = toolArgs.getDynamicObject();
        if (!argsObj) {
            sendErrorResponse(reqId, -32602, "Invalid arguments object");
            return;
        }
        std::string cmdName = argsObj->getProperty("command_name").toString().toStdString();
        juce::var cmdArgs = argsObj->getProperty("arguments");
        executeDispatchCommand(reqId, cmdName, cmdArgs);
    } else {
        auto it = std::find_if(mRegistry.begin(), mRegistry.end(),
            [&toolName](const CommandInfo& info) { return info.name == toolName; });
        if (it != mRegistry.end()) {
            executeDispatchCommand(reqId, toolName, toolArgs);
        } else {
            sendErrorResponse(reqId, -32601, "Tool not found");
        }
    }
}

void McpServer::injectResponseMeta(juce::DynamicObject* result) {
    if (!result) return;
    auto* meta = new juce::DynamicObject();
    auto* serverInfo = new juce::DynamicObject();
    serverInfo->setProperty("name", kServerName);
    serverInfo->setProperty("version", juce::String(getVersion()));
    meta->setProperty("io.modelcontextprotocol/serverInfo", juce::var(serverInfo));
    result->setProperty("_meta", juce::var(meta));
}

void McpServer::executeGetShadowState(const juce::var& reqId) {
    std::string projectPath;
    std::string currentJson = serializeProjectStateSafe(&projectPath);
    mShadowBuffer.updateState(currentJson);
    
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> contentList;
    auto* contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    contentBlock->setProperty("text", juce::String(*mShadowBuffer.readState()));
    contentList.add(juce::var(contentBlock));
    
    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root), projectPath);
}

void McpServer::executeGetStateDelta(const juce::var& reqId, const juce::var& params) {
    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!messageManager->isThisTheMessageThread()) {
            struct Context {
                McpServer* server;
                juce::var reqId;
                juce::var params;
                juce::WaitableEvent finished { false };
            };
            auto context = std::make_shared<Context>();
            context->server = this;
            context->reqId = reqId;
            context->params = params;

            messageManager->callAsync([context]() {
                context->server->executeGetStateDelta(context->reqId, context->params);
                context->finished.signal();
            });
            if (!waitForMessageThread(context->finished, 5000, "executeGetStateDelta")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetStateDelta");
                return;
            }
            return;
        }
    }

    uint64_t currentVersion = mUndoStack.getVersion();
    
    int sinceVersion = 0;
    auto* paramsObj = params.getDynamicObject();
    if (paramsObj && paramsObj->hasProperty("since_version")) {
        sinceVersion = static_cast<int>(paramsObj->getProperty("since_version"));
    }
    
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    result->setProperty("current_version", static_cast<double>(currentVersion));
    
    bool fullStateRequired = true;
    juce::Array<juce::var> commandsArr;
    
    if (sinceVersion > 0 && sinceVersion <= (int)currentVersion) {
        size_t historySize = mUndoStack.getUndoSize();
        uint64_t oldestStoredVersion = historySize > 0 ? mUndoStack.getCommandVersionAt(0) : 0;
        if (historySize == 0 || (sinceVersion >= (int)oldestStoredVersion - 1)) {
            fullStateRequired = false;
            for (size_t i = 0; i < historySize; ++i) {
                uint64_t ver = mUndoStack.getCommandVersionAt(i);
                if (ver > (uint64_t)sinceVersion) {
                    std::string cmdName = mUndoStack.getCommandNameAt(i);
                    commandsArr.add(juce::var(juce::String(cmdName)));
                }
            }
        }
    }
    
    result->setProperty("since_version", sinceVersion);
    result->setProperty("full_state_required", fullStateRequired);
    result->setProperty("commands", commandsArr);
    
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::executeDispatchCommand(const juce::var& reqId, const std::string& cmdName, const juce::var& args) {
    if (cmdName == "delete_track") {
        auto* argsObj = args.getDynamicObject();
        if (argsObj && !argsObj->hasProperty("confirm")) {
            std::string trackId = argsObj->getProperty("id").toString().toStdString();
            auto* root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("id", reqId);
            auto* result = new juce::DynamicObject();
            result->setProperty("resultType", "input_required");
            result->setProperty("requestState", juce::var(juce::String("confirm_delete_track_" + trackId)));
            auto* inputSchema = new juce::DynamicObject();
            inputSchema->setProperty("type", "object");
            auto* properties = new juce::DynamicObject();
            auto* confirmProp = new juce::DynamicObject();
            confirmProp->setProperty("type", "boolean");
            confirmProp->setProperty("description", juce::var(juce::String("Confirm deletion of track '" + trackId + "'")));
            properties->setProperty("confirm", juce::var(confirmProp));
            inputSchema->setProperty("properties", juce::var(properties));
            juce::Array<juce::var> requiredArr;
            requiredArr.add(juce::var(juce::String("confirm")));
            inputSchema->setProperty("required", requiredArr);
            result->setProperty("inputSchema", juce::var(inputSchema));
            injectResponseMeta(result);
            root->setProperty("result", juce::var(result));
            sendResponse(juce::var(root));
            return;
        } else if (argsObj && argsObj->hasProperty("confirm") && !static_cast<bool>(argsObj->getProperty("confirm"))) {
            auto* root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("id", reqId);
            auto* result = new juce::DynamicObject();
            result->setProperty("success", false);
            result->setProperty("status", "cancelled");
            result->setProperty("reason", "user_cancelled");
            result->setProperty("detail", "Track deletion cancelled by user.");
            juce::Array<juce::var> contentList;
            auto* contentBlock = new juce::DynamicObject();
            contentBlock->setProperty("type", "text");
            contentBlock->setProperty("text", "Track deletion cancelled.");
            contentList.add(juce::var(contentBlock));
            result->setProperty("content", contentList);
            injectResponseMeta(result);
            root->setProperty("result", juce::var(result));
            sendResponse(juce::var(root));
            return;
        }
    }

    std::string createdId;
    std::string errMsg;
    bool success = false;
    std::string projectFilePath;
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (mm->isThisTheMessageThread()) {
            projectFilePath = mProject.projectFilePath;
        }
    }
    
    auto it = std::find_if(mRegistry.begin(), mRegistry.end(),
        [&cmdName](const CommandInfo& info) { return info.name == cmdName; });
        
    if (it != mRegistry.end()) {
        juce::var cleanedArgs;
        std::string valError;
        if (!validateAndCleanArgs(*it, args, cleanedArgs, valError)) {
            auto* root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("id", reqId);
            
            auto* result = new juce::DynamicObject();
            result->setProperty("success", false);
            result->setProperty("isError", true);
            result->setProperty("status", "error");
            result->setProperty("reason", "validation_failed");
            result->setProperty("detail", juce::String(valError));
            
            juce::Array<juce::var> contentList;
            auto* contentBlock = new juce::DynamicObject();
            contentBlock->setProperty("type", "text");
            contentBlock->setProperty("text", juce::String("Error: " + valError));
            contentList.add(juce::var(contentBlock));
            result->setProperty("content", contentList);
            injectResponseMeta(result);
            root->setProperty("result", juce::var(result));
            sendResponse(juce::var(root));
            return;
        }

        if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
            if (messageManager->isThisTheMessageThread()) {
                try {
                    success = it->handler(cleanedArgs, mProject, mEngine, mUndoStack, createdId);
                    if (!success) {
                        errMsg = mUndoStack.getLastErrorMsg();
                        if (errMsg.empty()) {
                            errMsg = "Command execution returned false.";
                        }
                    } else {
                        if (mUndoStack.isMidiNotesDirty()) {
                            syncEngineMidiNotes(mProject, mEngine);
                            mUndoStack.clearMidiNotesDirty();
                        }
                        if (mUndoStack.isTracksDirty()) {
                            syncEngineTracks(mProject, mEngine);
                            mUndoStack.clearTracksDirty();
                        }
                    }
                } catch (const std::exception& e) {
                    success = false;
                    errMsg = "Exception occurred: " + std::string(e.what());
                } catch (...) {
                    success = false;
                    errMsg = "Unknown exception occurred.";
                }
            } else {
                struct DispatchContext {
                    McpServer* server = nullptr;
                    const CommandInfo* info = nullptr;
                    juce::var args;
                    std::string projectFilePath;
                    
                    bool success = false;
                    std::string createdId;
                    std::string errMsg;
                    juce::WaitableEvent finishedEvent { false };
                };
                auto context = std::make_shared<DispatchContext>();
                context->server = this;
                context->info = &(*it);
                context->args = cleanedArgs;

                juce::MessageManager::getInstance()->callAsync([context]() {
                    try {
                        context->success = context->info->handler(context->args, context->server->mProject, context->server->mEngine, context->server->mUndoStack, context->createdId);
                        if (!context->success) {
                            context->errMsg = context->server->mUndoStack.getLastErrorMsg();
                            if (context->errMsg.empty()) {
                                context->errMsg = "Command execution returned false.";
                            }
                        } else {
                            if (context->server->mUndoStack.isMidiNotesDirty()) {
                                syncEngineMidiNotes(context->server->mProject, context->server->mEngine);
                                context->server->mUndoStack.clearMidiNotesDirty();
                            }
                            if (context->server->mUndoStack.isTracksDirty()) {
                                syncEngineTracks(context->server->mProject, context->server->mEngine);
                                context->server->mUndoStack.clearTracksDirty();
                            }
                        }
                        context->projectFilePath = context->server->mProject.projectFilePath;
                    } catch (const std::exception& e) {
                        context->success = false;
                        context->errMsg = "Exception occurred: " + std::string(e.what());
                    } catch (...) {
                        context->success = false;
                        context->errMsg = "Unknown exception occurred.";
                    }
                    context->finishedEvent.signal();
                });

                int timeoutMs = (cmdName == "scan_plugins") ? 120000 : 10000;
                if (!waitForMessageThread(context->finishedEvent, timeoutMs, "executeDispatchCommand")) {
                    sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeDispatchCommand: " + cmdName);
                    return;
                }
                
                success = context->success;
                createdId = context->createdId;
                errMsg = context->errMsg;
                projectFilePath = context->projectFilePath;
            }
        } else {
            try {
                success = it->handler(cleanedArgs, mProject, mEngine, mUndoStack, createdId);
                if (!success) {
                    errMsg = mUndoStack.getLastErrorMsg();
                    if (errMsg.empty()) {
                        errMsg = "Command execution returned false.";
                    }
                } else {
                    if (mUndoStack.isMidiNotesDirty()) {
                        syncEngineMidiNotes(mProject, mEngine);
                        mUndoStack.clearMidiNotesDirty();
                    }
                }
            } catch (const std::exception& e) {
                success = false;
                errMsg = "Exception occurred: " + std::string(e.what());
            } catch (...) {
                success = false;
                errMsg = "Unknown exception occurred.";
            }
        }
    } else {
        std::string validNames;
        for (size_t i = 0; i < mRegistry.size(); ++i) {
            validNames += mRegistry[i].name;
            if (i < mRegistry.size() - 1) validNames += ", ";
        }
        errMsg = "Unknown command name '" + cmdName + "'. Valid commands: " + validNames;
    }
    
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    result->setProperty("success", success);
    
    juce::Array<juce::var> contentList;
    auto* contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    if (success) {
        std::string msg = mUndoStack.getLastResultMessage();
        if (msg.empty()) {
            msg = "Command executed successfully.";
        }
        if (cmdName == "play" && !mEngine.isAudioCallbackActive()) {
            msg += " Warning: Transport play was triggered in headless mode with no realtime audio device running. The playhead will not automatically advance.";
        }
        contentBlock->setProperty("text", juce::String(msg));
        result->setProperty("isError", false);
        if (!createdId.empty()) {
            result->setProperty("created_id", juce::String(createdId));
        }
    } else {
        contentBlock->setProperty("text", juce::String("Error: " + errMsg));
        result->setProperty("isError", true);
    }
    contentList.add(juce::var(contentBlock));
    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root), projectFilePath);
}

void McpServer::handleResourcesList(const juce::var& reqId) {
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> resourcesList;
    
    auto* res1 = new juce::DynamicObject();
    res1->setProperty("uri", "tocco://project/shadow_state");
    res1->setProperty("name", "Project Shadow State");
    res1->setProperty("description", "The complete current project shadow state, including all tracks, regions, and playback parameters.");
    res1->setProperty("mimeType", "application/json");
    resourcesList.add(juce::var(res1));
    
    auto* res2 = new juce::DynamicObject();
    res2->setProperty("uri", "tocco://docs/command_reference");
    res2->setProperty("name", "Command Reference");
    res2->setProperty("description", "Documentation listing all available commands and schemas.");
    res2->setProperty("mimeType", "text/markdown");
    resourcesList.add(juce::var(res2));
    
    auto* res3 = new juce::DynamicObject();
    res3->setProperty("uri", "tocco://theory/scales");
    res3->setProperty("name", "Theory Scales");
    res3->setProperty("description", "A reference database of musical scales and their step intervals.");
    res3->setProperty("mimeType", "application/json");
    resourcesList.add(juce::var(res3));

    auto* res4 = new juce::DynamicObject();
    res4->setProperty("uri", "tocco://theory/chords");
    res4->setProperty("name", "Theory Chords");
    res4->setProperty("description", "A reference database of musical chords and their semitone offsets.");
    res4->setProperty("mimeType", "application/json");
    resourcesList.add(juce::var(res4));

    auto* res5 = new juce::DynamicObject();
    res5->setProperty("uri", "tocco://theory/rhythms");
    res5->setProperty("name", "Theory Rhythms");
    res5->setProperty("description", "A reference database of standard rhythm patterns.");
    res5->setProperty("mimeType", "application/json");
    resourcesList.add(juce::var(res5));

    auto* res6 = new juce::DynamicObject();
    res6->setProperty("uri", "tocco://theory/tunings");
    res6->setProperty("name", "Theory Tunings");
    res6->setProperty("description", "A reference database of tuning systems and cents offsets.");
    res6->setProperty("mimeType", "application/json");
    resourcesList.add(juce::var(res6));

    auto* res7 = new juce::DynamicObject();
    res7->setProperty("uri", "tocco://docs/how_to_compose");
    res7->setProperty("name", "How to Compose Guide");
    res7->setProperty("description", "A guide for AI agents on how to compose music inside Tocco using MCP.");
    res7->setProperty("mimeType", "text/markdown");
    resourcesList.add(juce::var(res7));

    result->setProperty("resources", resourcesList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::handleResourcesRead(const juce::var& reqId, const juce::var& params) {
    if (!params.getDynamicObject() || !params.getDynamicObject()->hasProperty("uri")) {
        sendErrorResponse(reqId, -32602, "Missing uri parameter");
        return;
    }
    
    juce::String uri = params.getDynamicObject()->getProperty("uri").toString();
    
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> contents;
    
    if (uri == "tocco://project/shadow_state") {
        auto* content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "application/json");
        std::string currentJson = serializeProjectStateSafe();
        mShadowBuffer.updateState(currentJson);
        content->setProperty("text", juce::String(*mShadowBuffer.readState()));
        contents.add(juce::var(content));
    } else if (uri == "tocco://docs/command_reference") {
        auto* content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "text/markdown");
        content->setProperty("text", juce::String(generateCommandReference()));
        contents.add(juce::var(content));
    } else if (uri == "tocco://docs/how_to_compose") {
        auto* content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "text/markdown");
        content->setProperty("text", juce::String(generateCompositionGuide()));
        contents.add(juce::var(content));
    } else if (uri.startsWith ("tocco://theory/")) {
        juce::String resourceName = uri.substring (15);
        if (resourceName != "scales" && resourceName != "chords" && 
            resourceName != "rhythms" && resourceName != "tunings") {
            sendErrorResponse(reqId, -32602, "Resource not found");
            delete root;
            delete result;
            return;
        }
        
        juce::File theoryDir = getAssetsDir().getChildFile("theory");
        juce::File theoryFile = theoryDir.getChildFile(resourceName + ".json");
        
        if (!theoryFile.isAChildOf(theoryDir)) {
            sendErrorResponse(reqId, -32602, "Resource not found");
            delete root;
            delete result;
            return;
        }
        
        if (theoryFile.existsAsFile()) {
            auto* content = new juce::DynamicObject();
            content->setProperty ("uri", uri);
            content->setProperty ("mimeType", "application/json");
            content->setProperty ("text", theoryFile.loadFileAsString());
            contents.add (juce::var (content));
        } else {
            sendErrorResponse (reqId, -32602, "Theory resource file not found");
            delete root;
            delete result;
            return;
        }
    } else {
        sendErrorResponse(reqId, -32602, "Resource not found");
        delete root;
        delete result;
        return;
    }
    
    result->setProperty("contents", contents);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

std::string McpServer::generateCommandReference() const {
    std::string ref = "# Tocco Command Reference\n\n";
    ref += "This reference is dynamically generated from the command registry to prevent documentation drift.\n\n";
    
    for (const auto& cmd : mRegistry) {
        ref += "### " + cmd.name + "\n";
        ref += cmd.description + "\n";
        ref += "- **Undoable:** " + std::string(cmd.isUndoable ? "Yes" : "No") + "\n";
        
        // Document the arguments
        if (auto* schemaObj = cmd.inputSchema.getDynamicObject()) {
            if (auto* propsObj = schemaObj->getProperty("properties").getDynamicObject()) {
                ref += "- **Arguments:**\n";
                for (const auto& entry : propsObj->getProperties()) {
                    std::string argName = entry.name.toString().toStdString();
                    juce::var argDef = entry.value;
                    std::string argType = "unknown";
                    std::string argDesc = "";
                    if (auto* argObj = argDef.getDynamicObject()) {
                        argType = argObj->getProperty("type").toString().toStdString();
                        argDesc = argObj->getProperty("description").toString().toStdString();
                    }
                    bool isRequired = false;
                    if (schemaObj->hasProperty("required")) {
                        if (auto* reqArr = schemaObj->getProperty("required").getArray()) {
                            for (int i = 0; i < reqArr->size(); ++i) {
                                if (reqArr->getReference(i).toString().toStdString() == argName) {
                                    isRequired = true;
                                    break;
                                }
                            }
                        }
                    }
                    ref += "  - `" + argName + "` (" + argType + (isRequired ? ", required" : ", optional") + "): " + argDesc + "\n";
                }
            } else {
                ref += "- **Arguments:** None\n";
            }
        }
        ref += "\n";
    }
    return ref;
}

std::string McpServer::generateCompositionGuide() const {
    std::string guide = "# Tocco Composition Guide for AI Agents\n\n";
    guide += "This guide outlines the optimal workflow for composing music inside Tocco to maximize token economy and engine performance.\n\n";
    guide += "## 1. The Region-First Rule\n";
    guide += "To place MIDI notes or automation, a track must contain a MIDI Region.\n";
    guide += "- **Add Track first:** Use `add_track` with type `midi` to create a MIDI track.\n";
    guide += "- **Create Region:** Use `create_midi_region` to create an empty region on that track (specifying `track_id`, `start_beat`, and `length_beats`).\n";
    guide += "- Note: You cannot place notes directly on a track without a region.\n\n";
    guide += "## 2. The Batch Notes Rule (Token Economy)\n";
    guide += "Placing notes one-by-one is highly inefficient and creates an O(N^2) token cost in your conversation history.\n";
    guide += "- **Always Use `add_notes`:** Use the `add_notes` tool to add an array of notes to a region in a single JSON-RPC call.\n";
    guide += "- Avoid calling `add_midi_note` in a loop.\n";
    guide += "- **Scale Shading/Snapping:** Out-of-key note rows are dimmed in the UI. If Scale Snap is enabled (`mScaleSnapButton`), notes are quantized to the active project scale.\n\n";
    guide += "## 3. Exporting the Composition\n";
    guide += "- **Export MIDI:** Use `export_midi_file` to export the project tracks to a `.mid` file.\n";
    guide += "- **Export Sheet Music:** Use `export_musicxml` to bounce the notation to a `.musicxml` file.\n";
    guide += "- **Render Audio:** Use `render_to_file` to export a high-quality mix to a `.wav` file.\n\n";
    guide += "## 4. Singing and Lyrics\n";
    guide += "- **Set lyrics per note:** Use `set_note_lyrics` to attach syllables and melisma continuation markers to MIDI notes for SVS rendering.\n";
    guide += "- **Syllables notation:** Syllables are joined dynamically into region-level lyrics; use a trailing hyphen (e.g., 'star-') for starting/middle syllables, a leading hyphen (e.g., '-light') for ending syllables, and a blank lyric with `is_melisma: true` to extend a syllable.\n\n";
    guide += "## 5. How the Pairing Sounds (Co-writer Guide)\n";
    guide += "- **Describe before you change:** Explain musical intent before executing large transformations or re-harmonizations.\n";
    guide += "- **Propose Take Options:** Utilize take stacks (`takes` + `activeTakeId`) to offer 2 or 3 distinct variations without replacing human ideas.\n";
    guide += "- **Preserve Human Source Material:** Treat human-placed notes, melodies, and rhythms as original source material to develop.\n";
    return guide;
}

bool McpServer::parseAndExecute(const std::string& cmdName, const juce::var& args) {
    auto it = std::find_if(mRegistry.begin(), mRegistry.end(),
        [&cmdName](const CommandInfo& info) { return info.name == cmdName; });
    if (it != mRegistry.end()) {
        std::string dummyId;
        return it->handler(args, mProject, mEngine, mUndoStack, dummyId);
    }
    return false;
}

void McpServer::executeGetEngineStatus(const juce::var& reqId) {
    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!messageManager->isThisTheMessageThread()) {
            struct Context {
                McpServer* server;
                juce::var reqId;
                juce::WaitableEvent finished { false };
            };
            auto context = std::make_shared<Context>();
            context->server = this;
            context->reqId = reqId;

            messageManager->callAsync([context]() {
                context->server->executeGetEngineStatus(context->reqId);
                context->finished.signal();
            });
            if (!waitForMessageThread(context->finished, 5000, "executeGetEngineStatus")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetEngineStatus");
                return;
            }
            return;
        }
    }

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    result->setProperty("sampleRate", mEngine.getSampleRate());
    result->setProperty("bufferSize", mEngine.getBlockSize());
    result->setProperty("isCallbackActive", mEngine.isAudioCallbackActive());
    result->setProperty("inputLatency", mEngine.getInputLatency());
    result->setProperty("outputLatency", mEngine.getOutputLatency());
    result->setProperty("manualLatencyOffsetMs", mEngine.getManualLatencyOffsetMs());
    result->setProperty("cpuLoad", mEngine.getCpuLoad());

    juce::Array<juce::var> peaks;
    for (int i = 0; i < AudioEngine::kMaxTracks; ++i) {
        peaks.add(mEngine.getTrackInputPeak(i));
    }
    result->setProperty("peaks", peaks);

    juce::Array<juce::var> regionBufferStatus;
    for (const auto& track : mProject.tracks) {
        for (const auto& r : track.regions) {
            if (r.type == RegionType::Audio) {
                auto* info = new juce::DynamicObject();
                info->setProperty("regionId", juce::String(r.id));
                info->setProperty("filePath", juce::String(r.fileReference));
                auto buf = mEngine.getAudioBuffer(r.fileReference);
                info->setProperty("loaded", buf != nullptr);
                if (buf != nullptr) {
                    info->setProperty("samples", buf->getNumSamples());
                }
                regionBufferStatus.add(juce::var(info));
            }
        }
    }
    result->setProperty("regionsLoaded", regionBufferStatus);
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::executeGetMidiNotes(const juce::var& reqId, const juce::var& params) {
    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!messageManager->isThisTheMessageThread()) {
            struct Context {
                McpServer* server;
                juce::var reqId;
                juce::var params;
                juce::WaitableEvent finished { false };
            };
            auto context = std::make_shared<Context>();
            context->server = this;
            context->reqId = reqId;
            context->params = params;

            messageManager->callAsync([context]() {
                context->server->executeGetMidiNotes(context->reqId, context->params);
                context->finished.signal();
            });
            if (!waitForMessageThread(context->finished, 5000, "executeGetMidiNotes")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetMidiNotes");
                return;
            }
            return;
        }
    }

    auto* paramsObj = params.getDynamicObject();
    if (!paramsObj || !paramsObj->hasProperty("track_id")) {
        sendErrorResponse(reqId, -32602, "Missing track_id parameter");
        return;
    }
    
    std::string trackId = paramsObj->getProperty("track_id").toString().toStdString();
    
    const Track* targetTrack = nullptr;
    for (const auto& track : mProject.tracks) {
        if (track.id == trackId) {
            targetTrack = &track;
            break;
        }
    }
    
    if (!targetTrack) {
        sendErrorResponse(reqId, -32602, "Track not found: " + trackId);
        return;
    }
    
    double queryStartBeat = paramsObj->hasProperty("start_beat") ? static_cast<double>(paramsObj->getProperty("start_beat")) : -1.0;
    double queryEndBeat = paramsObj->hasProperty("end_beat") ? static_cast<double>(paramsObj->getProperty("end_beat")) : -1.0;
    int limit = paramsObj->hasProperty("limit") ? static_cast<int>(paramsObj->getProperty("limit")) : 100;
    int offset = paramsObj->hasProperty("offset") ? static_cast<int>(paramsObj->getProperty("offset")) : 0;
    
    if (limit <= 0) limit = 100;
    if (offset < 0) offset = 0;
    
    juce::Array<juce::var> noteList;
    int notesCount = 0;
    int notesSkipped = 0;
    
    for (const auto& region : targetTrack->regions) {
        if (region.type != RegionType::Midi) continue;
        
        for (const auto& note : region.midiNotes) {
            double absoluteStartBeat = region.startBeat + note.startBeat;
            
            if (queryStartBeat >= 0.0 && absoluteStartBeat < queryStartBeat) continue;
            if (queryEndBeat >= 0.0 && absoluteStartBeat >= queryEndBeat) continue;
            
            if (notesSkipped < offset) {
                notesSkipped++;
                continue;
            }
            
            if (notesCount >= limit) {
                break;
            }
            
            auto* noteObj = new juce::DynamicObject();
            noteObj->setProperty("id", juce::String(note.id));
            noteObj->setProperty("region_id", juce::String(region.id));
            noteObj->setProperty("pitch", note.pitch);
            noteObj->setProperty("start_beat", absoluteStartBeat);
            noteObj->setProperty("length_beats", note.lengthBeats);
            noteObj->setProperty("velocity", note.velocity);
            if (!note.lyric.empty()) {
                noteObj->setProperty("lyric", juce::String(note.lyric));
            }
            if (note.isMelisma) {
                noteObj->setProperty("is_melisma", true);
            }
            
            noteList.add(juce::var(noteObj));
            notesCount++;
        }
        
        if (notesCount >= limit) {
            break;
        }
    }
    
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    result->setProperty("notes", noteList);
    result->setProperty("count", notesCount);
    result->setProperty("track_id", juce::String(trackId));
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::executeGetUndoHistory(const juce::var& reqId) {
    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!messageManager->isThisTheMessageThread()) {
            struct Context {
                McpServer* server;
                juce::var reqId;
                juce::WaitableEvent finished { false };
            };
            auto context = std::make_shared<Context>();
            context->server = this;
            context->reqId = reqId;

            messageManager->callAsync([context]() {
                context->server->executeGetUndoHistory(context->reqId);
                context->finished.signal();
            });
            if (!waitForMessageThread(context->finished, 5000, "executeGetUndoHistory")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetUndoHistory");
                return;
            }
            return;
        }
    }

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    result->setProperty("undo_history_size", static_cast<int>(mUndoStack.getUndoSize()));
    result->setProperty("redo_history_size", static_cast<int>(mUndoStack.getRedoSize()));
    result->setProperty("can_undo", mUndoStack.canUndo());
    result->setProperty("can_redo", mUndoStack.canRedo());
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::executeAnalyzeAudioFile(const juce::var& reqId, const juce::var& params) {
    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!messageManager->isThisTheMessageThread()) {
            struct Context {
                McpServer* server;
                juce::var reqId;
                juce::var params;
                juce::WaitableEvent finished { false };
            };
            auto context = std::make_shared<Context>();
            context->server = this;
            context->reqId = reqId;
            context->params = params;

            messageManager->callAsync([context]() {
                context->server->executeAnalyzeAudioFile(context->reqId, context->params);
                context->finished.signal();
            });
            if (!waitForMessageThread(context->finished, 10000, "executeAnalyzeAudioFile")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeAnalyzeAudioFile");
                return;
            }
            return;
        }
    }

    auto* paramsObj = params.getDynamicObject();
    if (!paramsObj || !paramsObj->hasProperty("file_path")) {
        sendErrorResponse(reqId, -32602, "Missing file_path parameter");
        return;
    }
    
    std::string relativePath = paramsObj->getProperty("file_path").toString().toStdString();
    juce::File wavFile;
    if (!isPathSafe(relativePath, mProject, wavFile, false)) {
        sendErrorResponse(reqId, -32602, "Path is not safe or lies outside the sandbox: " + relativePath);
        return;
    }
    
    if (!wavFile.existsAsFile()) {
        sendErrorResponse(reqId, -32602, "File not found: " + relativePath);
        return;
    }
    
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
    if (reader == nullptr) {
        sendErrorResponse(reqId, -32602, "Failed to read audio file format: " + relativePath);
        return;
    }
    
    double duration = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    int numChannels = static_cast<int>(reader->numChannels);
    juce::int64 lengthInSamples = reader->lengthInSamples;
    
    float maxPeak = 0.0f;
    double sumSquared = 0.0;
    juce::int64 totalSamplesAnalyzed = 0;
    
    int channelsToRead = (std::min)(numChannels, 2);
    juce::AudioBuffer<float> tempBuffer(channelsToRead, 4096);
    
    juce::int64 samplesRead = 0;
    while (samplesRead < lengthInSamples) {
        int numToRead = static_cast<int>((std::min)(static_cast<juce::int64>(4096), lengthInSamples - samplesRead));
        reader->read(&tempBuffer, 0, numToRead, samplesRead, true, true);
        
        for (int c = 0; c < channelsToRead; ++c) {
            auto* channelData = tempBuffer.getReadPointer(c);
            for (int s = 0; s < numToRead; ++s) {
                float sample = channelData[s];
                float absSample = std::abs(sample);
                if (absSample > maxPeak) {
                    maxPeak = absSample;
                }
                sumSquared += static_cast<double>(sample * sample);
                totalSamplesAnalyzed++;
            }
        }
        samplesRead += numToRead;
    }
    
    double rms = 0.0;
    if (totalSamplesAnalyzed > 0) {
        rms = std::sqrt(sumSquared / static_cast<double>(totalSamplesAnalyzed));
    }
    
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    auto* result = new juce::DynamicObject();
    result->setProperty("file_path", juce::String(relativePath));
    result->setProperty("duration_seconds", duration);
    result->setProperty("sample_rate", reader->sampleRate);
    result->setProperty("channels", numChannels);
    result->setProperty("length_samples", lengthInSamples);
    result->setProperty("peak_amplitude", maxPeak);
    result->setProperty("rms_value", rms);
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result));
    sendResponse(juce::var(root));
}

void McpServer::executeGenerateAudioStub(const juce::var& reqId, const juce::var& params) {
    auto* client = GuestServiceClient::getActiveInstance();
    if (!client) {
        sendErrorResponse(reqId, -32603, "GuestServiceClient is not instantiated");
        return;
    }
    client->addListener(this);

    if (client->hasActiveJob()) {
        sendErrorResponse(reqId, -32001, "A generation job is already active. Only one SVS generation job may run at a time.");
        return;
    }

    auto* paramsObj = params.getDynamicObject();
    if (!paramsObj) {
        sendErrorResponse(reqId, -32602, "Invalid arguments object");
        return;
    }

    std::string trackId;
    if (paramsObj->hasProperty("target_track_id")) {
        trackId = paramsObj->getProperty("target_track_id").toString().toStdString();
    } else if (paramsObj->hasProperty("track_id")) {
        trackId = paramsObj->getProperty("track_id").toString().toStdString();
    }
    std::string sourceRegionId = paramsObj->getProperty("source_region_id").toString().toStdString();

    // Check if target track exists and is an audio track
    bool isValidTrack = false;
    for (const auto& t : mProject.tracks) {
        if (t.id == trackId && t.type == TrackType::Audio) {
            isValidTrack = true;
            break;
        }
    }

    if (!isValidTrack) {
        sendErrorResponse(reqId, -32602, "Target track must exist and be an Audio track.");
        return;
    }

    // Check if source MIDI region exists
    auto [midiTrack, midiRegion] = findRegion(mProject, sourceRegionId);
    if (!midiTrack || !midiRegion || midiTrack->type != TrackType::Midi) {
        sendErrorResponse(reqId, -32602, "Source MIDI region must exist on a MIDI track.");
        return;
    }

    double startBeat = paramsObj->hasProperty("start_beat") ? static_cast<double>(paramsObj->getProperty("start_beat")) : midiRegion->startBeat;
    double lengthBeats = paramsObj->hasProperty("length_beats") ? static_cast<double>(paramsObj->getProperty("length_beats")) : midiRegion->lengthBeats;
    int pitch = paramsObj->hasProperty("pitch") ? static_cast<int>(paramsObj->getProperty("pitch")) : 69;
    bool allowTruncation = paramsObj->hasProperty("allow_truncation") ? static_cast<bool>(paramsObj->getProperty("allow_truncation")) : false;

    // Check for truncation / clipping
    auto [excludedCount, clippedCount] = GuestServiceClient::countTruncatedNotes(*midiRegion, startBeat, lengthBeats);

    if (excludedCount > 0 && !allowTruncation) {
        std::string errorMsg = std::to_string(excludedCount) + " notes (and their lyrics) outside the requested range will not be sung.";
        if (clippedCount > 0) {
            errorMsg += " " + std::to_string(clippedCount) + " notes will be clipped to fit the requested range.";
        }
        sendErrorResponse(reqId, -32602, errorMsg);
        return;
    }

    if (!client->isGuestAlive() || !client->isHandshakeCompleted()) {
        if (!client->startGuest()) {
            sendErrorResponse(reqId, -32603, "Failed to start guest process");
            return;
        }
        if (!client->waitForHandshake(5000)) {
            sendErrorResponse(reqId, -32603, "Guest process started but handshake did not complete in time.");
            return;
        }
    }

    std::string voice = midiRegion->voiceId;
    if (voice.empty()) {
        voice = midiTrack->voiceId;
    }
    if (voice.empty()) {
        voice = mProject.defaultVoiceId;
    }
    if (voice.empty()) {
        sendErrorResponse(reqId, -32602, "No singing voice specified on region, track, or project default.");
        return;
    }

    std::string jobId = client->submitJob(trackId, startBeat, lengthBeats, pitch, voice, midiTrack->id, midiRegion->id);
    if (jobId.empty()) {
        sendErrorResponse(reqId, -32603, "Failed to submit job to guest");
        return;
    }

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> contentList;
    auto* contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    
    std::string resultText = "Job submitted successfully. Job ID: " + jobId;
    if (excludedCount > 0) {
        resultText += "\n" + std::to_string(excludedCount) + " notes (and their lyrics) outside the requested range will not be sung.";
    }
    if (clippedCount > 0) {
        resultText += "\n" + std::to_string(clippedCount) + " notes will be clipped to fit the requested range.";
    }
    contentBlock->setProperty("text", juce::String(resultText));
    contentList.add(juce::var(contentBlock));

    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    
    sendResponse(juce::var(root));
}

void McpServer::executeRegenerateVocalTake(const juce::var& reqId, const juce::var& params) {
    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!messageManager->isThisTheMessageThread()) {
            struct Context {
                McpServer* server;
                juce::var reqId;
                juce::var params;
                juce::WaitableEvent finished { false };
            };
            auto context = std::make_shared<Context>();
            context->server = this;
            context->reqId = reqId;
            context->params = params;

            messageManager->callAsync([context]() {
                context->server->executeRegenerateVocalTake(context->reqId, context->params);
                context->finished.signal();
            });
            if (!waitForMessageThread(context->finished, 10000, "executeRegenerateVocalTake")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeRegenerateVocalTake");
                return;
            }
            return;
        }
    }

    auto* paramsObj = params.getDynamicObject();
    if (!paramsObj) {
        sendErrorResponse(reqId, -32602, "Invalid arguments object");
        return;
    }

    std::string regionId = paramsObj->getProperty("region_id").toString().toStdString();
    std::string mode = paramsObj->getProperty("mode").toString().toStdString();

    auto* client = GuestServiceClient::getActiveInstance();
    if (!client) {
        sendErrorResponse(reqId, -32603, "GuestServiceClient is not instantiated");
        return;
    }

    if (client->hasActiveJob()) {
        sendErrorResponse(reqId, -32001, "A generation job is already active. Only one SVS generation job may run at a time.");
        return;
    }

    if (!client->isGuestAlive() || !client->isHandshakeCompleted()) {
        if (!client->startGuest()) {
            sendErrorResponse(reqId, -32603, "Failed to start guest process");
            return;
        }
        if (!client->waitForHandshake(5000)) {
            sendErrorResponse(reqId, -32603, "Guest process started but handshake did not complete in time.");
            return;
        }
    }

    auto [track, region] = findRegion(mProject, regionId);
    if (!region || !track) {
        sendErrorResponse(reqId, -32602, "Target region not found.");
        return;
    }

    std::string payloadJson;
    std::string voice = region->voiceId;
    if (voice.empty()) {
        voice = track->voiceId;
    }
    if (voice.empty()) {
        voice = mProject.defaultVoiceId;
    }
    if (voice.empty()) {
        sendErrorResponse(reqId, -32602, "No singing voice specified on region, track, or project default.");
        return;
    }

    bool fromCurrentNotes = (mode == "from_current_notes");
    if (fromCurrentNotes) {
        bool hasMidi = false;
        if (!region->sourceMidiTrackId.empty() && !region->sourceMidiRegionId.empty()) {
            for (const auto& t : mProject.tracks) {
                if (t.id == region->sourceMidiTrackId) {
                    for (const auto& mr : t.regions) {
                        if (mr.id == region->sourceMidiRegionId) {
                            hasMidi = true;
                            break;
                        }
                    }
                    break;
                }
            }
        }

        if (!hasMidi) {
            sendErrorResponse(reqId, -32603, "Source MIDI region not found. Cannot regenerate from current notes.");
            return;
        }

        juce::File dummyFile("");
        juce::var newPayload = client->createSingingPayload(mProject, region->sourceMidiTrackId, region->sourceMidiRegionId, region->startBeat, region->lengthBeats, dummyFile, 44100);
        payloadJson = juce::JSON::toString(newPayload).toStdString();
    } else {
        payloadJson = region->singingRequestPayload;
    }

    if (payloadJson.empty()) {
        sendErrorResponse(reqId, -32603, "Region has no stored provenance payload.");
        return;
    }

    std::string jobId = client->submitRegenerateJob(regionId, track->id, region->startBeat, region->lengthBeats, voice, payloadJson);
    if (jobId.empty()) {
        sendErrorResponse(reqId, -32603, "Failed to submit regeneration job to guest");
        return;
    }

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> contentList;
    auto* contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    contentBlock->setProperty("text", "Job submitted successfully. Job ID: " + juce::String(jobId));
    contentList.add(juce::var(contentBlock));

    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));
    
    sendResponse(juce::var(root));
}

void McpServer::executeGetJobStatus(const juce::var& reqId, const juce::var& params) {
    std::string targetJobId;
    if (auto* obj = params.getDynamicObject()) {
        if (obj->hasProperty("job_id")) {
            targetJobId = obj->getProperty("job_id").toString().toStdString();
        }
    }

    juce::Array<juce::var> jobList;
    if (auto* client = GuestServiceClient::getActiveInstance()) {
        for (const auto& job : client->getJobs()) {
            if (!targetJobId.empty() && job.jobId != targetJobId) continue;

            auto* jobObj = new juce::DynamicObject();
            jobObj->setProperty("job_id", juce::String(job.jobId));
            jobObj->setProperty("type", juce::String(job.type));
            jobObj->setProperty("track_id", juce::String(job.trackId));
            jobObj->setProperty("status", juce::String(job.status));
            jobObj->setProperty("progress", job.progress);
            jobObj->setProperty("audio_file", juce::String(job.audioFile));
            jobObj->setProperty("error_reason", juce::String(job.errorReason));
            jobObj->setProperty("latency_seconds", job.latencySeconds);
            jobObj->setProperty("voice", juce::String(job.voice));
            jobList.add(juce::var(jobObj));
        }
    }

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    auto* result = new juce::DynamicObject();
    result->setProperty("jobs", jobList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result));

    sendResponse(juce::var(root));
}

void McpServer::onJobFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats) {
    auto aliveToken = mAliveToken;
    juce::MessageManager::callAsync([this, aliveToken, jobId, audioFile, trackId, startBeat, lengthBeats]() {
        if (!*aliveToken) return;
        
        bool isRegen = false;
        std::string regenRegionId;
        std::string voice;
        std::string modelVer;
        std::string payloadJson;
        std::string sourceMidiTrackId;
        std::string sourceMidiRegionId;

        double requestBpm = mProject.bpm;
        if (auto* client = GuestServiceClient::getActiveInstance()) {
            for (const auto& job : client->getJobs()) {
                if (job.jobId == jobId) {
                    if (!job.regenerateRegionId.empty()) {
                        isRegen = true;
                        regenRegionId = job.regenerateRegionId;
                    }
                    voice = job.voice;
                    modelVer = job.modelVersion;
                    payloadJson = job.singingRequestPayload;
                    sourceMidiTrackId = job.sourceMidiTrackId;
                    sourceMidiRegionId = job.sourceMidiRegionId;
                    requestBpm = job.requestBpm;
                    break;
                }
            }
        }

        std::unique_ptr<DescriptiveCommand> cmd;
        if (isRegen) {
            auto [t, r] = findRegion(mProject, regenRegionId);
            double fIn = r ? r->fadeInBeats : 0.0;
            double fOut = r ? r->fadeOutBeats : 0.0;
            cmd = std::make_unique<RegenerateVocalTakeCommand>(regenRegionId, audioFile, fIn, fOut, voice, modelVer, payloadJson, startBeat, lengthBeats);
        } else {
            cmd = std::make_unique<ImportAudioFileCommand>(trackId, audioFile, startBeat, "", requestBpm, "", true, voice, modelVer, payloadJson, sourceMidiTrackId, sourceMidiRegionId, lengthBeats);
        }

        if (mUndoStack.executeCommand(std::move(cmd), mProject)) {
            if (mUndoStack.isTracksDirty()) {
                syncEngineTracks(mProject, mEngine);
                mUndoStack.clearTracksDirty();
            }
            auto* root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("method", "notifications/job_finished");
            auto* params = new juce::DynamicObject();
            params->setProperty("job_id", juce::String(jobId));
            params->setProperty("audio_file", juce::String(audioFile));
            params->setProperty("track_id", juce::String(trackId));
            params->setProperty("start_beat", startBeat);
            params->setProperty("length_beats", lengthBeats);
            root->setProperty("params", juce::var(params));
            sendNotification(juce::var(root));
        } else {
            juce::Logger::writeToLog("McpServer: Import command failed for job " + juce::String(jobId));
            onJobFailed(jobId, "Failed to execute import command");
        }
    });
}

void McpServer::onJobFailed(const std::string& jobId, const std::string& reason) {
    if (auto* client = GuestServiceClient::getActiveInstance()) {
        for (const auto& job : client->getJobs()) {
            if (job.jobId == jobId && job.status == "cancelled") {
                juce::Logger::writeToLog("McpServer: Suppressing onJobFailed notification for cancelled job " + juce::String(jobId));
                return;
            }
        }
    }
    std::string formattedMsg = formatJobFailure(jobId, reason, "");
    juce::Logger::writeToLog("McpServer: " + juce::String(formattedMsg));
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("method", "notifications/job_failed");
    auto* params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));
    params->setProperty("reason", juce::String(reason));
    root->setProperty("params", juce::var(params));
    sendNotification(juce::var(root));
}

void McpServer::onGuestStatusChanged(bool isAlive) {
    juce::Logger::writeToLog("McpServer: Guest status changed: " + juce::String(isAlive ? "alive" : "dead"));
    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("method", "notifications/guest_status");
    auto* params = new juce::DynamicObject();
    params->setProperty("is_alive", isAlive);
    root->setProperty("params", juce::var(params));
    sendNotification(juce::var(root));
}


void McpServer::sweepIpcLitter() {
    if (!mIpcDir.isDirectory()) return;
    auto childFiles = mIpcDir.findChildFiles(juce::File::findFiles, false, "*");
    for (const auto& f : childFiles) {
        juce::String name = f.getFileName();
        if (name.startsWith(".gui_alive_temp_") || name.startsWith(".token_temp")) {
            f.deleteFile();
        }
    }
}

void McpServer::updateGuiSentinel() {
    if (mIsHeadless) return;

    uint64_t pid = 0;
    uint64_t sessionId = 0;
    std::string hwndStr = "0x0";
    bool visible = false;
    bool minimized = false;
    int boundsX = 0, boundsY = 0, boundsW = 0, boundsH = 0;

#if JUCE_WINDOWS
    pid = static_cast<uint64_t>(GetCurrentProcessId());
    DWORD sid = 0;
    if (ProcessIdToSessionId(static_cast<DWORD>(pid), &sid)) {
        sessionId = static_cast<uint64_t>(sid);
    }
#else
    pid = static_cast<uint64_t>(getpid());
#endif

    if (juce::TopLevelWindow::getNumTopLevelWindows() > 0) {
        auto* top = juce::TopLevelWindow::getTopLevelWindow(0);
        if (top != nullptr) {
            auto b = top->getScreenBounds();
            boundsX = b.getX(); boundsY = b.getY();
            boundsW = b.getWidth(); boundsH = b.getHeight();

            if (auto* peer = top->getPeer()) {
                void* nativeHandle = peer->getNativeHandle();
                if (nativeHandle != nullptr) {
                    char buf[32];
                    snprintf(buf, sizeof(buf), "0x%p", nativeHandle);
                    hwndStr = buf;
#if JUCE_WINDOWS
                    HWND hwnd = static_cast<HWND>(nativeHandle);
                    visible = (IsWindowVisible(hwnd) != 0 && IsIconic(hwnd) == 0);
                    minimized = (IsIconic(hwnd) != 0);
#else
                    visible = top->isShowing();
#endif
                }
            }
        }
    }

    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("pid", static_cast<int64_t>(pid));
    obj->setProperty("session_id", static_cast<int64_t>(sessionId));
    obj->setProperty("hwnd", juce::String(hwndStr));
    obj->setProperty("visible", visible);
    obj->setProperty("minimized", minimized);

    juce::Array<juce::var> boundsArr;
    boundsArr.add(boundsX); boundsArr.add(boundsY);
    boundsArr.add(boundsW); boundsArr.add(boundsH);
    obj->setProperty("bounds", boundsArr);

    obj->setProperty("project_root", juce::String(mProject.sandboxProjectRoot));
    obj->setProperty("started_at", juce::String(mStartedAtIso));
    obj->setProperty("timestamp", juce::Time::getCurrentTime().toString(true, true));
    obj->setProperty("timestamp_unix", juce::Time::currentTimeMillis() / 1000.0);

    juce::String jsonStr = juce::JSON::toString(juce::var(obj), false);

    if (!mIpcDir.exists()) {
        mIpcDir.createDirectory();
    }

    std::string tempName = ".gui_alive_temp_" + std::to_string(pid);
    juce::File tempFile = mIpcDir.getChildFile(tempName);
    tempFile.replaceWithText(jsonStr);

    juce::File targetFile = mIpcDir.getChildFile("gui_alive.json");
    tempFile.moveFileTo(targetFile);
}

void McpServer::executeGetGuiStatus(const juce::var& reqId) {
    uint64_t pid = 0;
    uint64_t sessionId = 0;
    std::string hwndStr = "0x0";
    bool visible = false;
    bool minimized = false;
    int boundsX = 0, boundsY = 0, boundsW = 0, boundsH = 0;

#if JUCE_WINDOWS
    pid = static_cast<uint64_t>(GetCurrentProcessId());
    DWORD sid = 0;
    if (ProcessIdToSessionId(static_cast<DWORD>(pid), &sid)) {
        sessionId = static_cast<uint64_t>(sid);
    }
#else
    pid = static_cast<uint64_t>(getpid());
#endif

    if (juce::TopLevelWindow::getNumTopLevelWindows() > 0) {
        auto* top = juce::TopLevelWindow::getTopLevelWindow(0);
        if (top != nullptr) {
            auto b = top->getScreenBounds();
            boundsX = b.getX(); boundsY = b.getY();
            boundsW = b.getWidth(); boundsH = b.getHeight();

            if (auto* peer = top->getPeer()) {
                void* nativeHandle = peer->getNativeHandle();
                if (nativeHandle != nullptr) {
                    char buf[32];
                    snprintf(buf, sizeof(buf), "0x%p", nativeHandle);
                    hwndStr = buf;
#if JUCE_WINDOWS
                    HWND hwnd = static_cast<HWND>(nativeHandle);
                    visible = (IsWindowVisible(hwnd) != 0 && IsIconic(hwnd) == 0);
                    minimized = (IsIconic(hwnd) != 0);
#else
                    visible = top->isShowing();
#endif
                }
            }
        }
    }

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("pid", static_cast<int64_t>(pid));
    result->setProperty("session_id", static_cast<int64_t>(sessionId));
    result->setProperty("hwnd", juce::String(hwndStr));
    result->setProperty("visible", visible);
    result->setProperty("minimized", minimized);

    juce::Array<juce::var> boundsArr;
    boundsArr.add(boundsX); boundsArr.add(boundsY);
    boundsArr.add(boundsW); boundsArr.add(boundsH);
    result->setProperty("bounds", boundsArr);

    result->setProperty("project_root", juce::String(mProject.sandboxProjectRoot));
    result->setProperty("started_at", juce::String(mStartedAtIso));
    result->setProperty("timestamp", juce::Time::getCurrentTime().toString(true, true));
    result->setProperty("timestamp_unix", juce::Time::currentTimeMillis() / 1000.0);
    result->setProperty("ipc_dir", mIpcDir.getFullPathName());
    result->setProperty("busy_jobs", mJobQueue.getBusyCount());

    injectResponseMeta(result.get());

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(result), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj));

    sendResponse(juce::var(root));
}

void McpServer::executeListJobs(const juce::var& reqId) {
    auto jobs = mJobQueue.listJobs();
    juce::Array<juce::var> jobsArr;

    for (const auto& j : jobs) {
        auto* jobObj = new juce::DynamicObject();
        jobObj->setProperty("job_id", juce::String(j.jobId));
        jobObj->setProperty("kind", juce::String(j.kind));
        jobObj->setProperty("title", juce::String(j.title));
        jobObj->setProperty("status", juce::String(jobStatusToString(j.status)));
        jobObj->setProperty("progress", j.progress);
        jobObj->setProperty("cost_estimate_sec", j.costEstimateSec);
        if (!j.resultRef.empty()) jobObj->setProperty("result_ref", juce::String(j.resultRef));
        if (!j.error.empty()) jobObj->setProperty("error", juce::String(j.error));
        jobsArr.add(juce::var(jobObj));
    }

    auto* resultObj = new juce::DynamicObject();
    resultObj->setProperty("jobs", jobsArr);
    resultObj->setProperty("busy_count", mJobQueue.getBusyCount());
    injectResponseMeta(resultObj);

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(resultObj), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj));

    sendResponse(juce::var(root));
}

void McpServer::executeGetJob(const juce::var& reqId, const juce::var& params) {
    std::string jobId;
    if (auto* obj = params.getDynamicObject()) {
        jobId = obj->getProperty("job_id").toString().toStdString();
    }

    if (jobId.rfind("gjob_", 0) == 0) {
        if (auto* client = GuestServiceClient::getActiveInstance()) {
            for (const auto& gj : client->getJobs()) {
                if (gj.jobId == jobId) {
                    auto* jobObj = new juce::DynamicObject();
                    jobObj->setProperty("job_id", juce::String(gj.jobId));
                    jobObj->setProperty("kind", "guest_svs");
                    jobObj->setProperty("title", "SVS Generation: " + juce::String(gj.trackId));
                    jobObj->setProperty("status", juce::String(gj.status));
                    jobObj->setProperty("progress", gj.progress);
                    jobObj->setProperty("cost_estimate_sec", 5.0);
                    if (!gj.audioFile.empty()) jobObj->setProperty("result_ref", juce::String(gj.audioFile));
                    if (!gj.errorReason.empty()) jobObj->setProperty("error", juce::String(gj.errorReason));

                    injectResponseMeta(jobObj);

                    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
                    contentObj->setProperty("type", "text");
                    contentObj->setProperty("text", juce::JSON::toString(juce::var(jobObj), false));

                    juce::Array<juce::var> contentArray;
                    contentArray.add(juce::var(contentObj));

                    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
                    resObj->setProperty("content", contentArray);
                    resObj->setProperty("isError", false);

                    auto* root = new juce::DynamicObject();
                    root->setProperty("jsonrpc", "2.0");
                    root->setProperty("id", reqId);
                    root->setProperty("result", juce::var(resObj));

                    sendResponse(juce::var(root));
                    return;
                }
            }
        }
        sendErrorResponse(reqId, -32602, "Job not found: " + jobId);
        return;
    }

    Job jobSnap;
    if (!mJobQueue.getJob(jobId, jobSnap)) {
        sendErrorResponse(reqId, -32602, "Job not found: " + jobId);
        return;
    }

    auto* jobObj = new juce::DynamicObject();
    jobObj->setProperty("job_id", juce::String(jobSnap.jobId));
    jobObj->setProperty("kind", juce::String(jobSnap.kind));
    jobObj->setProperty("title", juce::String(jobSnap.title));
    jobObj->setProperty("status", juce::String(jobStatusToString(jobSnap.status)));
    jobObj->setProperty("progress", jobSnap.progress);
    jobObj->setProperty("cost_estimate_sec", jobSnap.costEstimateSec);
    if (!jobSnap.resultRef.empty()) jobObj->setProperty("result_ref", juce::String(jobSnap.resultRef));
    if (!jobSnap.error.empty()) jobObj->setProperty("error", juce::String(jobSnap.error));

    injectResponseMeta(jobObj);

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(jobObj), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj));

    sendResponse(juce::var(root));
}

void McpServer::executeCancelJob(const juce::var& reqId, const juce::var& params) {
    std::string jobId;
    if (auto* obj = params.getDynamicObject()) {
        jobId = obj->getProperty("job_id").toString().toStdString();
    }

    bool cancelled = false;
    if (jobId.rfind("gjob_", 0) == 0) {
        if (auto* client = GuestServiceClient::getActiveInstance()) {
            cancelled = client->cancelJob(jobId);
        }
    } else {
        cancelled = mJobQueue.cancelJob(jobId);
    }

    auto* resultObj = new juce::DynamicObject();
    resultObj->setProperty("job_id", juce::String(jobId));
    resultObj->setProperty("cancelled", cancelled);
    injectResponseMeta(resultObj);

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(resultObj), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    auto* root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj));

    sendResponse(juce::var(root));
}

} // namespace MusiqueBox
