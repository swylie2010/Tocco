#include <practice/LessonService.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <remote/RemoteService.h>
#include <state/MovieJobs.h>
#include <state/MoviePersistence.h>
#include <state/HelpTopics.h>
#include <state/LoopSearch.h>
#include <engine/ScoreExport.h>
#include <engine/PluginParameters.h>
#include <state/ReverseRegionCommand.h>
#include <agent/McpHandshake.h>
#include <agent/McpInitializeResult.h>
#include <agent/McpResourceList.h>
#include <state/SongFeelCommand.h>
#include <state/StemsFolderImport.h>   // R39: import_stems_folder
/**
 * McpServer implementation handling JSON-RPC 2.0 stdio stream processing
 * and routing incoming tool actions to core DAW commands.
 */
#include <agent/McpServer.h>
#include <agent/McpToolResult.h>
#include <agent/ValueRules.h>
#include <agent/DialogControl.h>
#include <agent/HearingCheck.h>   // Hearing H1: what_can_you_hear
#include <agent/JobReply.h>       // R38 N38/N39: how much of a job answer a reply carries
#include <agent/BriefReplies.h>   // R38 N45: short preset rows by default
#include <agent/PlayingCheck.h>   // R38 N43: what_can_you_play
#include <agent/OpenedSongTidy.h>
#include <atomic>
#include <cmath>
#include <optional>
#include <state/LoopShelfChoices.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/CollaborationProposals.h>
#include <agent/CollaborationHistory.h>
#include <agent/CollaborationComparisons.h>
#include <agent/MusicalOptions.h>
#include <packs/StylePackStore.h>
#include <theory/MusicalOperations.h>
#include <theory/OperationFamily.h>
#include <engine/PreviewText.h>
#include <engine/ResourceHealth.h>
#include <engine/AudioDeviceSettings.h>
#include <common/SlowSectionLog.h>
#include <engine/InstrumentAudition.h>
#include <engine/LoopAudition.h>
#include <engine/TakeAudition.h>
#include <state/TakeOwnership.h>
#include <state/TakeImportCommand.h>
#include <ui/ControlHarness.h>
#include <ui/MainComponent.h>
#include <agent/GuestServiceClient.h>
#include <agent/SongSwitch.h>
#include <state/CommandVocabulary.h>
#include <state/MixReport.h>   // F68
#include <engine/FreezeCompare.h>   // F68
#include <engine/PreviewSources.h>
#include <state/PitchTakeJobs.h>
#include <state/WordsReading.h>    // Hearing H2: hear_words
#include <state/RecordingWordsCommand.h>   // Hearing H2 part 2: set_recording_words
#include <state/HeardSheet.h>              // Hearing H3: the What I Heard sheet
#include <state/MusicalIdeas.h>            // Hearing H5a: the catalogue of musical ideas
#include <state/IdeaFromCorrection.h>   // Hearing H5c: corrections proposed as ideas
#include <ui/SpeechReaderInstall.h> // Hearing H2: ask_to_install_speech_reader
#include <state/SectionCommands.h>
#include <state/LoopFolderRegistry.h>
#include <state/LibraryPack.h>
#include <state/CreateLoop.h>
#include <state/ProjectTemplates.h>
#include <state/TimingCommands.h>
#include <state/VersionCommands.h>
#include <engine/TimingAnalysisJobs.h>
#include <state/PublishService.h>
#include <state/ProjectArchive.h>
#include <state/SongNotes.h>
#include <engine/ExportFormats.h>
#include <state/DestinationRegistry.h>
#include <engine/AudioMeasurements.h>
#include <state/PathUtils.h>
#include <state/UserPatches.h>
#include <state/GuitarRigs.h>
#include <agent/DrummerTools.h>
#include <agent/SoundControlTools.h>
#include <shadow/ShadowState.h>
#include <common/Version.h>
#include <common/JsonLimits.h>
#include <common/AppLogger.h>
#include <algorithm>
#include <iostream>
#include <sstream>
#include <filesystem>
#include <fstream>
#include <random>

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

// R32 bug 5: each AI connection has its own folder (ipc/conn/<id>/). While one of its
// requests is being served, its reply must go back into that same folder, not the shared
// one -- two connections sharing one reply file was why two Claude sessions timed out.
// Empty means "the shared ipc folder" (older connectors).
thread_local juce::String t_fileIpcReplyFolder;

/** Sets the reply folder for the length of one request, then puts the old one back. */
struct ScopedReplyFolder {
    juce::String previous;
    explicit ScopedReplyFolder(const juce::String& folder) : previous(t_fileIpcReplyFolder) {
        t_fileIpcReplyFolder = folder;
    }
    ~ScopedReplyFolder() { t_fileIpcReplyFolder = previous; }
};

// R33 #4: true while a tools/call request is being answered, so sendResponse can make
// sure the reply carries MCP's `content` array whatever shape the tool built.
thread_local bool t_replyIsToolCall = false;

/** Marks the length of one tools/call, then puts the old value back. */
struct ScopedToolCall {
    bool previous;
    explicit ScopedToolCall(bool on) : previous(t_replyIsToolCall) { t_replyIsToolCall = on; }
    ~ScopedToolCall() { t_replyIsToolCall = previous; }
};

/** A connection folder's name: 1-64 letters, digits, '_' or '-' -- nothing that could
    climb out of ipc/conn (no dots, slashes or drive letters). */
bool isConnectionFolderName(const juce::String& name) {
    return name.isNotEmpty() && name.length() <= 64
        && name.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
}

/** F72: what an agent export job is handed: its own copy of the song, Cancel, progress,
    the error sentence and the JSON result get_job shows. */
using ExternalOutputWork = std::function<bool(ProjectState&, std::function<bool()>, std::function<void(float)>,
                                              std::string&, std::string&)>;

/**
 * F72: queue an export, archive or Finish Song exactly as the window does: on the shared job
 * queue, with a COPY of the song (edits made meanwhile do not change what is written), adding no
 * Undo step and marking nothing unsaved -- a file written elsewhere is not an edit of the song.
 * Returns the job id ("" if the queue refused it).
 */
std::string enqueueExternalOutputJob(const std::string& kind, const std::string& title, const ProjectState& song,
                                     ExternalOutputWork work) {
    return JobQueue::getSharedJobQueue().enqueue(kind, title, 5,
        [work, copy = song](std::function<bool()> cancelled, std::function<void(float)> progress,
                            std::string& error, std::string& resultRef) mutable {
            return work(copy, cancelled, progress, error, resultRef);
        });
}

juce::var stringList(const std::vector<std::string>& values) {
    juce::Array<juce::var> out;
    for (const auto& value : values) out.add(juce::String(value));
    return out;
}

juce::var archiveVar(const ArchiveResult& archived) {
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    row->setProperty("archive_folder", juce::String(archived.archiveDirectoryPath));
    row->setProperty("song_file", juce::String(archived.projectFilePath));
    row->setProperty("contents_list", juce::String(archived.contentsPath));
    row->setProperty("sounds_carried", archived.assetCountCopied);
    row->setProperty("named_versions", archived.versionCountCopied);
    row->setProperty("not_included", stringList(archived.dependencies));
    return juce::var(row.get());
}

/** Every file Finish Song delivered, by path, plus what the song still relies on. */
juce::var finishedSongVar(const PublishResult& published) {
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    row->setProperty("audio", juce::String(published.exportedAudioPath));
    row->setProperty("folder", juce::String(published.songCardDirectoryPath));
    row->setProperty("files", stringList(published.deliveredFiles));
    row->setProperty("stems", stringList(published.stemResult.exportedFilePaths));
    row->setProperty("rendered_seconds", published.renderedSeconds);
    row->setProperty("source_revision", juce::String(published.sourceRevision));
    if (published.archiveResult.success) row->setProperty("archive", archiveVar(published.archiveResult));
    row->setProperty("relies_on", stringList(published.dependencies));
    return juce::var(row.get());
}

// F53 s4: when Tocco began handling the current file-channel request. The reply
// carries the time since then as "tocco_handled_ms", so a caller can tell Tocco's
// own work apart from the channel's 100 ms polling (the qualification tool could
// not: its round trip read 113-177 ms, mostly waiting to be noticed). One per
// process, not per thread: a reply may be written from another thread, and the
// file channel serves one request at a time.
std::atomic<double> s_fileIpcRequestStartMs{0.0};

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
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("type", "object");
    // R32 bug 2: always say "properties", even when empty. MCP needs type "object"; some
    // strict clients also refuse an object schema with no properties map, and one bad
    // tool makes them reject the whole list of 325.
    juce::DynamicObject::Ptr propsObj = new juce::DynamicObject();
    for (const auto& p : properties) {
        propsObj->setProperty(juce::Identifier(p.first), p.second);
    }
    obj->setProperty("properties", juce::var(propsObj.get()));
    if (!requiredFields.empty()) {
        juce::Array<juce::var> reqArr;
        for (const auto& r : requiredFields) {
            reqArr.add(juce::var(juce::String(r)));
        }
        obj->setProperty("required", juce::var(reqArr));
    }
    return juce::var(obj.get());
}

juce::var makeProp(const std::string& type, const std::string& desc) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("type", juce::var(juce::String(type)));
    obj->setProperty("description", juce::var(juce::String(desc)));
    return juce::var(obj.get());
}

/**
 * The schema key that marks an argument as path-shaped, and the policies it may carry.
 *
 * WHY THIS EXISTS (R21 s1): the validator used to decide what to check by comparing the
 * argument's NAME against a hardcoded list of two ("file_path" and "path"), so five other
 * path-shaped arguments flowed unchecked into a write. The mark lives on the schema now,
 * which means a new path argument is validated because it was declared, not because
 * somebody remembered to edit the validator.
 */
namespace PathPolicy {
    constexpr const char* kKey = "x_tocco_path_policy";

    // A file that must resolve inside the project folder.
    constexpr const char* kInProject = "path_in_project";
    // A file the user may legitimately reach for anywhere (open a project, import a song).
    // Still refuses UNC paths, ".." and symlinks.
    constexpr const char* kAnywhere = "path_anywhere";
    // A folder an export may be written into: checked against the permitted roots.
    constexpr const char* kDestination = "destination_folder";
    // A bare file name: no separator, no drive letter, no "..".
    constexpr const char* kFileName = "filename";
    // A literal external folder or identifier. Checked for traversal and UNC, never
    // rewritten: the owning command checks its location and preserves its identity.
    constexpr const char* kOpaque = "opaque_path";
}

/** Builds a string property carrying a path policy mark. */
juce::var makePathProp(const std::string& desc, const char* policy) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("type", juce::var("string"));
    obj->setProperty("description", juce::var(juce::String(desc)));
    obj->setProperty(juce::Identifier(PathPolicy::kKey), juce::var(juce::String(policy)));
    return juce::var(obj.get());
}

juce::var makeEnumProp(const std::string& type, const std::string& desc, const std::vector<std::string>& enumValues) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("type", juce::var(juce::String(type)));
    obj->setProperty("description", juce::var(juce::String(desc)));
    juce::Array<juce::var> arr;
    for (const auto& val : enumValues) {
        arr.add(juce::var(juce::String(val)));
    }
    obj->setProperty("enum", arr);
    return juce::var(obj.get());
}

/**
 * Depth guard for the IPC surface. The limit itself lives in JsonLimits.h, which the
 * project loader reads too, so the two surfaces cannot drift apart (Rule 21).
 */
bool isJsonDepthSafe(const juce::String& text, int maxDepth = JsonLimits::kMaxDepth) {
    return JsonLimits::isDepthSafe(text, maxDepth);
}

juce::var makeArrayProp(const std::string& itemType, const std::string& desc) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("type", "array");
    obj->setProperty("description", juce::var(juce::String(desc)));
    juce::DynamicObject::Ptr items = new juce::DynamicObject();
    items->setProperty("type", juce::var(juce::String(itemType)));
    obj->setProperty("items", juce::var(items.get()));
    return juce::var(obj.get());
}
/** Resource identities are literal external files; the owning command validates each. */
juce::var makeDependencyFilesProp() {
    auto property = makeArrayProp("string", "Absolute external resource files, replacing the previous list.");
    property.getDynamicObject()->setProperty("maxItems", 128);
    property.getDynamicObject()->setProperty("items", makePathProp("External resource file.", PathPolicy::kOpaque));
    return property;
}

/** Rejects the two shapes no path-shaped argument may ever contain, whatever its policy. */
bool hasTraversalShape(const std::string& value) {
    juce::String v(value);
    return v.startsWith("\\\\") || v.startsWith("//") || v.contains("..");
}

/**
 * Validates one path-shaped tool argument against the policy its schema declares.
 *
 * @param argName  Argument name, quoted back in every refusal so the caller knows which one.
 * @param policy   One of the PathPolicy constants, read from the tool's own schema.
 * @param value    The raw argument value as the caller sent it.
 * @param project  The active project, which supplies the roots.
 * @param cleaned  The value to store: the resolved absolute path, or the original for
 *                 filename and opaque policies, which must not be rewritten.
 * @param error    Populated with the refusal when this returns false.
 * @return true when the argument is allowed through.
 */
bool validatePathArgument(const std::string& argName, const std::string& policy,
                          const std::string& value, const ProjectState& project,
                          juce::var& cleaned, std::string& error) {
    if (policy == PathPolicy::kFileName) {
        if (!isSafeFileName(value)) { error = fileNameRefusal(argName, value); return false; }
        cleaned = juce::var(juce::String(value));
        return true;
    }
    if (policy == PathPolicy::kOpaque) {
        if (hasTraversalShape(value)) { error = fileNameRefusal(argName, value); return false; }
        cleaned = juce::var(juce::String(value));
        return true;
    }
    if (policy == PathPolicy::kDestination) {
        juce::File folder;
        if (!resolveExportDestination(argName, value, project, folder, error)) return false;
        cleaned = juce::var(folder.getFullPathName());
        return true;
    }
    juce::File resolved;
    const bool allowOutside = (policy == PathPolicy::kAnywhere);
    if (!isPathSafe(value, project, resolved, allowOutside)) {
        error = "Security Violation (SEC2): Path argument '" + argName + "' is invalid or outside project root: '" + value + "'.";
        return false;
    }
    cleaned = juce::var(resolved.getFullPathName());
    return true;
}

} // namespace


// ==========================================
// DECOUPLED COMMAND PARSING HELPERS (each <= 25 lines)
// ==========================================

// ==========================================
// DECOUPLED COMMAND PARSING HELPERS (each <= 25 lines)
// ==========================================

/** The InsertEffect an add_* tool's arguments describe. Split out of
    parseAddInsertEffect (F33c s1 rule 6) so the master door can build the same
    effect and hand it to the command that carries the master's name. */
inline InsertEffect buildInsertEffectFromArgs(const juce::var& args) {
    auto* obj = args.getDynamicObject();
    if (!obj) return InsertEffect{};
    std::string fxId = obj->getProperty("effect_id").toString().toStdString();
    std::string typeStr = obj->hasProperty("effect_type") ? 
        obj->getProperty("effect_type").toString().toStdString() : 
        obj->getProperty("type").toString().toStdString();
    for (auto& c : typeStr) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    EffectType fxType = EffectType::Reverb;
    if (typeStr == "eq") fxType = EffectType::EQ;
    else if (typeStr == "compressor") fxType = EffectType::Compressor;
    else if (typeStr == "delay") fxType = EffectType::Delay;
    else if (typeStr == "chorus") fxType = EffectType::Chorus;
    else if (typeStr == "limiter") fxType = EffectType::Limiter;
    else if (typeStr == "ampsim" || typeStr == "amp_sim") fxType = EffectType::AmpSim;
    else if (typeStr == "pedalboard") fxType = EffectType::Pedalboard;
    else if (typeStr == "gate") fxType = EffectType::Gate;
    else if (typeStr == "deesser" || typeStr == "de_esser") fxType = EffectType::DeEsser;
    else if (typeStr == "saturation") fxType = EffectType::Saturation;
    else if (typeStr == "stereowidth" || typeStr == "stereo_width") fxType = EffectType::StereoWidth;
    else if (typeStr == "pitchshift" || typeStr == "pitch_shift") fxType = EffectType::PitchShift;
    else if (typeStr == "modulationdelay" || typeStr == "modulation_delay") fxType = EffectType::ModulationDelay;
    else if (typeStr == "vst_plugin" || typeStr == "vst3") fxType = EffectType::VstPlugin;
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
    return fx;
}

inline bool parseAddInsertEffect(const juce::var& args, AudioEngine& eng, ProjectState& proj, UndoStack& stack) {
    auto* obj = args.getDynamicObject();
    if (!obj) return false;
    std::string trackId = obj->getProperty("track_id").toString().toStdString();
    InsertEffect fx = buildInsertEffectFromArgs(args);
    return stack.executeCommand(std::make_unique<AddInsertEffectCommand>(eng, trackId, fx), proj);
}

/** The six effect types the master chain can actually run. Anything else is
    refused by name rather than guessed at: parseAddInsertEffect's fallback for an
    unrecognised type is Reverb, so a guess would quietly install the wrong
    effect and report success. */
inline bool isMasterInsertType(const std::string& typeName) {
    std::string lowered;
    for (char c : typeName) lowered += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lowered == "eq" || lowered == "compressor" || lowered == "reverb"
        || lowered == "delay" || lowered == "chorus" || lowered == "limiter"
        || lowered == "ampsim" || lowered == "amp_sim" || lowered == "pedalboard"
        || lowered == "gate" || lowered == "deesser" || lowered == "de_esser"
        || lowered == "saturation" || lowered == "stereowidth" || lowered == "stereo_width"
        || lowered == "pitchshift" || lowered == "pitch_shift"
        || lowered == "modulationdelay" || lowered == "modulation_delay";
}

/** add_master_insert: accept effect_type, type or plugin_name, then run the
    master's own command (F33c s1 rules 1 and 6). The destination comes from that
    command rather than from an argument, because there is only one master. */
inline bool parseAddMasterInsert(const juce::var& args, AudioEngine& eng, ProjectState& proj,
                                 UndoStack& stack, std::string& outCreatedId) {
    juce::var masterArgs = args.clone();
    auto* obj = masterArgs.getDynamicObject();
    if (!obj) return false;

    juce::String typeName = obj->getProperty("effect_type").toString();
    if (typeName.isEmpty()) typeName = obj->getProperty("type").toString();
    if (typeName.isEmpty()) typeName = obj->getProperty("plugin_name").toString();
    if (!isMasterInsertType(typeName.toStdString())) return false;
    obj->setProperty("effect_type", typeName);

    // The tool called add_master_insert runs AddMasterInsertCommand. Reaching the
    // base class directly would work identically and would leave the command the
    // manifest names with no caller outside a test -- which is the shape of defect
    // round 28 spent a whole review finding.
    InsertEffect fx = buildInsertEffectFromArgs(masterArgs);
    const size_t before = proj.masterInserts.size();
    if (!stack.executeCommand(std::make_unique<AddMasterInsertCommand>(eng, fx), proj)) return false;
    if (proj.masterInserts.size() > before) outCreatedId = proj.masterInserts.back().id;
    return true;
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
    {
        std::random_device rd;
        std::uniform_int_distribution<uint64_t> dist;
        uint64_t r1 = dist(rd);
        uint64_t r2 = dist(rd);
        char tokenBuf[33];
        snprintf(tokenBuf, sizeof(tokenBuf), "%016llx%016llx", static_cast<unsigned long long>(r1), static_cast<unsigned long long>(r2));
        mSessionToken = std::string(tokenBuf);
    }
    mStartedAtIso = juce::Time::getCurrentTime().toString(true, true).toStdString();
    
    // --- STDOUT HARDENING FOR HEADLESS MCP ---
    if (mIsHeadless) {
        std::cout.flush();
        fflush(stdout);

#ifdef _WIN32
        mOriginalStdoutFd = _dup(1);
        if (std::getenv("TOCCO_NO_STDOUT_REDIRECT") == nullptr && _dup2(2, 1) != 0) {
            std::ostringstream oss; oss <<  "Warning: Failed to redirect stdout to stderr on Windows.\n"; writeGlobalAppLog("App", oss.str());
        }
#else
        mOriginalStdoutFd = dup(1);
        if (std::getenv("TOCCO_NO_STDOUT_REDIRECT") == nullptr && dup2(2, 1) != 0) {
            std::ostringstream oss; oss <<  "Warning: Failed to redirect stdout to stderr on POSIX.\n"; writeGlobalAppLog("App", oss.str());
        }
#endif

        mPrivateStdoutFd = mOriginalStdoutFd;
        if (std::getenv("TOCCO_NO_STDOUT_REDIRECT") == nullptr) {
            mOldCoutBuffer = std::cout.rdbuf(std::cerr.rdbuf());
        }
    }

    mIpcDir = resolveIpcDir(mProject);
    logStep("Resolved IPC directory: " + mIpcDir.getFullPathName().toStdString());
    if (fileIpcWanted(mIsHeadless, mEnableFileIpcExplicit)) {
        // R33 #2: only ONE live Tocco may own an IPC folder. A second copy (opened by hand,
        // or by an old connector) used to overwrite the token and take the AI's calls.
        mIpcLock = std::make_unique<InstanceLock>(mIpcDir);
        if (!mIpcLock->owns())
            logStep("Another Tocco already owns " + mIpcDir.getFullPathName().toStdString()
                    + "; this copy will not answer AI apps and will not touch its token.");
    }
    if (ownsIpcFolder()) sweepIpcLitter();

    logStep("Calling initializeRegistry...");
    initializeRegistry();

    logStep("Adding listener to GuestServiceClient...");
    if (auto* client = GuestServiceClient::getActiveInstance()) {
        client->addListener(this);
    }
    if (mIsHeadless) {
        mHeadlessAudioThread = std::make_unique<HeadlessAudioThread>(mEngine);
        mHeadlessAudioThread->startThread();
    }
    logStep("Constructor finished.");
}

McpServer::~McpServer() {
    if (mAliveToken) {
        *mAliveToken = false;
    }
    stopServer();

    // Delete the session token ONLY if it is still ours.
    //
    // Every instance shares one IPC directory (%APPDATA%/Tocco/ipc when no project
    // is open), and this used to delete the token unconditionally. So a second
    // Tocco closing took the agent channel of the FIRST one with it: the survivor
    // kept running perfectly -- window up, sentinel ticking once a second -- while
    // every agent request it received was rejected with "File IPC token mismatch",
    // forever, because the token is published once at startup and never rewritten.
    //
    // Found 2026-09-01: the launcher preserved a visible instance and started a
    // second, the first exited, and the app Sowily was looking at could not be
    // driven at all. Nothing reported a fault, because from the app's side there
    // wasn't one.
    juce::File tokenFile = mIpcDir.getChildFile("token");
    if (tokenFile.existsAsFile() && tokenFile.loadFileAsString().trim() == juce::String(mSessionToken)) {
        tokenFile.deleteFile();
    }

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

std::string McpServer::getToolDescription(const std::string& toolName) const {
    if (toolName == "run_control_harness")
        return "Press the control catalogue through the real JUCE event path and report what changed.";
    if (toolName == "exercise_control")
        return "Exercise one control by its controls_geometry key and report the observation.";
    if (toolName == "get_control_report")
        return "Read the latest control report as structured data and plain language.";
    for (const auto& command : mRegistry)
        if (command.name == toolName) return command.description;
    return {};
}

juce::var McpServer::currentControlReportData()
{
    ShowHarnessReportCommand command;
    return command.execute().structuredData();
}

namespace {
/** R33 #1: writes the "I'm alive" file every second on its OWN thread. It used to be written
    by the request loop, so one long request (30 renders for verify_range) left it stale and
    a connector decided Tocco was closed. */
class HeartbeatThread : public juce::Thread {
public:
    explicit HeartbeatThread(std::function<void()> beat)
        : juce::Thread("Tocco heartbeat"), mBeat(std::move(beat)) {}
    void run() override {
        while (!threadShouldExit()) {
            mBeat();
            wait(1000);  // woken early by stopThread, so closing never waits a full second
        }
    }
private:
    std::function<void()> mBeat;
};
} // namespace

bool McpServer::fileIpcWanted(bool headless, bool explicitlyEnabled) {
    const char* disableEnv = std::getenv("TOCCO_DISABLE_FILE_IPC");
    if (disableEnv != nullptr && std::string(disableEnv) == "1") return false;
    return !headless || explicitlyEnabled;
}

void McpServer::startServer() {
    startThread();
    if (mIsHeadless || !ownsIpcFolder() || mHeartbeatThread != nullptr) return;
    mHeartbeatThread = std::make_unique<HeartbeatThread>([this] { beatOnce(); });
    mHeartbeatThread->startThread();
}

void McpServer::beatOnce() {
    updateGuiSentinel();
    // Re-publish the token if it has gone MISSING, so an instance whose token was deleted
    // underneath it becomes reachable again. Missing only: with the IPC lock no other live
    // Tocco can own this folder, but a stale file from a crashed one is simply replaced.
    juce::File tokenFile = mIpcDir.getChildFile("token");
    if (!tokenFile.existsAsFile()) tokenFile.replaceWithText(mSessionToken);
}

void McpServer::stopServer() {
    if (mHeartbeatThread) {
        mHeartbeatThread->signalThreadShouldExit();
        mHeartbeatThread->stopThread(2000);
        mHeartbeatThread.reset();
    }
    if (mHeadlessAudioThread) {
        mHeadlessAudioThread->signalThreadShouldExit();
        mHeadlessAudioThread->stopThread(1000);
        mHeadlessAudioThread.reset();
    }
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

McpServer::ScopedFileIpcContext::ScopedFileIpcContext(bool isFileIpc)
    : prev(t_isProcessingFileIpc) {
    t_isProcessingFileIpc = isFileIpc;
}

McpServer::ScopedFileIpcContext::~ScopedFileIpcContext() {
    t_isProcessingFileIpc = prev;
}

bool McpServer::isProcessingFileIpc() {
    return t_isProcessingFileIpc;
}

std::function<void()> McpServer::carryFileIpcContext(std::function<void()> work) {
    // Read the answer HERE, on the thread that knows it, and carry it by value.
    // Reading it inside the lambda would read the destination thread's copy,
    // which is the bug this exists to close.
    const bool wasFileIpc = t_isProcessingFileIpc;
    const juce::String replyFolder = t_fileIpcReplyFolder;  // R32: which connection to answer
    const bool wasToolCall = t_replyIsToolCall;               // R33 #4: which kind of reply
    return [wasFileIpc, replyFolder, wasToolCall, work = std::move(work)]() {
        ScopedFileIpcContext ctx(wasFileIpc);
        ScopedReplyFolder folder(replyFolder);
        ScopedToolCall toolCall(wasToolCall);
        work();
    };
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
    struct SnapshotContext {
        McpServer* server;
        ProjectState project;
        uint64_t version{0};
        double playheadBeats;
        bool isPlaying;
        bool isRecording;
        double manualLatencyOffsetMs;
        double inputLatency;
        double outputLatency;
        std::string pluginScanStatus;
        // R29: an ARRAY, not a var. A var here was silently wrapped in a
        // one-element array on its way into serializeProject, so every reader of
        // get_shadow_state received the plugin list one level too deep. The
        // parameter is a ScannedPluginList now, so this line is what has to be
        // right and the compiler enforces it.
        juce::Array<juce::var> scannedPluginsVar;
        int mirrorDesyncCount;
    };
    SnapshotContext ctx;
    ctx.server = this;

    auto capture = [](void* userData) -> void* {
        auto* c = static_cast<SnapshotContext*>(userData);
        c->server->mEngine.pollPluginScan();
        c->project = c->server->mProject;
        c->version = c->server->mUndoStack.getVersion();
        c->playheadBeats = c->server->mEngine.getPlayheadBeats();
        c->isPlaying = c->server->mEngine.isPlaying();
        c->isRecording = c->server->mEngine.isRecording();
        c->manualLatencyOffsetMs = c->server->mEngine.getManualLatencyOffsetMs();
        c->inputLatency = c->server->mEngine.getInputLatency();
        c->outputLatency = c->server->mEngine.getOutputLatency();
        c->pluginScanStatus = c->server->mEngine.getPluginScanStatus();
        c->scannedPluginsVar = c->server->mEngine.getScannedPluginsVar();
        c->mirrorDesyncCount = c->server->mEngine.getMirrorDesyncCount();
        return nullptr;
    };

    if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
        if (messageManager->isThisTheMessageThread()) {
            capture(&ctx);
        } else {
            messageManager->callFunctionOnMessageThread(capture, &ctx);
        }
    } else {
        capture(&ctx);
    }

    const auto scanSnapshot = ctx.pluginScanStatus + juce::JSON::toString(juce::var(ctx.scannedPluginsVar), true).toStdString();
    if (ctx.version == mLastSerializedVersion && scanSnapshot == mLastPluginScanSnapshot && !mCachedShadowState.empty()) {
        if (outProjectPath != nullptr) {
            *outProjectPath = ctx.project.projectFilePath;
        }
        return mCachedShadowState;
    }

    std::string currentJson = serializeProject(ctx.project, ctx.playheadBeats, ctx.isPlaying, ctx.isRecording, 
                                               ctx.manualLatencyOffsetMs, ctx.inputLatency, ctx.outputLatency, 
                                               "", "", {}, ctx.pluginScanStatus, ctx.scannedPluginsVar, ctx.mirrorDesyncCount);

    if (outProjectPath != nullptr) {
        *outProjectPath = ctx.project.projectFilePath;
    }

    mCachedShadowState = currentJson;
    mLastPluginScanSnapshot = scanSnapshot;
    mLastSerializedVersion = ctx.version;
    return currentJson;
}

namespace {

/** Region and take ids from a timing tool's arguments ("" take = the active take). */
std::pair<std::string, std::string> timingToolIds(juce::DynamicObject* obj) {
    return {obj->getProperty("region_id").toString().toStdString(), obj->getProperty("take_id").toString().toStdString()};
}

std::vector<std::string> stringList(const juce::var& v) {
    std::vector<std::string> out;
    if (auto* arr = v.getArray()) for (const auto& s : *arr) out.push_back(s.toString().toStdString());
    return out;
}

std::vector<double> numberList(const juce::var& v) {
    std::vector<double> out;
    if (auto* arr = v.getArray()) for (const auto& n : *arr) out.push_back(static_cast<double>(n));
    return out;
}

/** A percentage argument as a fraction; absent = `fallbackPercent`. Out-of-range values pass
    through unchanged so the command refuses them by name rather than being clamped here. */
double percentArg(juce::DynamicObject* obj, const char* name, double fallbackPercent) {
    return (obj->hasProperty(name) ? static_cast<double>(obj->getProperty(name)) : fallbackPercent) / 100.0;
}

/**
 * R38 N41: after an import whose tempo nobody knows (it plays at its own speed), Tocco measures the
 * tempo itself, in a job, and the import's answer says so. Nothing is changed: the AI and the person
 * decide. An explicit "ignore" from the caller is a decision, so nothing is measured then.
 * Side effects: may queue a read-only job and add one sentence to the result message.
 */
void measureTempoIfUnknown(const ProjectState& proj, UndoStack& stack, const std::string& regionId, const std::string& policy) {
    if (policy == "ignore") return;
    const Region* region = nullptr;
    for (const auto& t : proj.tracks) for (const auto& r : t.regions) if (r.id == regionId) region = &r;
    if (!region || region->type != RegionType::Audio || region->isGenerated || region->loopOriginalBpm > 0) return;
    std::string error;
    const auto job = enqueueTempoMeasurement(proj, regionId, nullptr, error);
    if (job.empty()) return;   // a recording too odd to measure is still imported; nothing to add
    const auto said = stack.getLastResultMessage();
    stack.setLastResultMessage(said + (said.empty() ? "" : " ") + "Tocco is measuring its tempo from the sound (a few "
        "seconds): get_job job_id=" + job + ". Until then its bar numbers use the song's tempo, not the recording's.");
}

/** Runs a version command outside the UndoStack (it does not edit the song) and reports as a tool. */
bool runVersionStoreCommand(Command& cmd, ProjectState& proj, UndoStack& stack, std::string& outCreatedId) {
    if (!cmd.execute(proj)) {
        stack.setLastErrorMsg(cmd.getErrorMessage());
        return false;
    }
    stack.setLastResultMessage(cmd.getResultMessage());
    outCreatedId = cmd.getCreatedId();
    return true;
}

/** list_versions as JSON: every version of the open song, the store's size and anything unreadable. */
std::string versionListingJson(const ProjectState& proj, const std::string& restoreJobId) {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    const auto store = versionStoreFolder(proj);
    root->setProperty("song_saved", store != juce::File());
    root->setProperty("store_folder", store.getFullPathName());
    if (store == juce::File()) root->setProperty("summary", juce::String(versionsNeedSavedSongSentence()));
    const auto listing = listVersions(store);
    juce::Array<juce::var> versions, skipped;
    for (const auto& v : listing.versions) versions.add(versionToVar(v));
    for (const auto& s : listing.skipped) skipped.add(juce::String(s));
    root->setProperty("versions", versions);
    root->setProperty("unreadable", skipped);
    root->setProperty("kept_sounds_bytes", static_cast<juce::int64>(listing.storeBytes));
    if (!listing.error.empty()) root->setProperty("error", juce::String(listing.error));
    RestoreCommitRecord commit;
    if (!restoreJobId.empty()) {
        juce::DynamicObject::Ptr c = new juce::DynamicObject();
        const bool known = findRestoreCommit(restoreJobId, commit);
        c->setProperty("job_id", juce::String(restoreJobId));
        c->setProperty("state", known ? (commit.applied ? "applied" : "not_applied") : "not_reached_the_song_yet");
        c->setProperty("sentence", juce::String(commit.sentence));
        root->setProperty("restore", juce::var(c.get()));
    }
    return juce::JSON::toString(juce::var(root.get()), true).toStdString();
}

/**
 * F49 stage 2: compare and listen, for an agent. The same two commands the Versions
 * window's Compare, Listen and Restore buttons run. Neither changes the song.
 */
/** F57 s3: interrupted takes as JSON -- the same list the window's dialog shows. */
std::string interruptedTakesJson(const std::vector<InterruptedTake>& takes) {
    juce::Array<juce::var> list;
    for (const auto& take : takes) {
        juce::DynamicObject::Ptr item = new juce::DynamicObject();
        item->setProperty("track_id", juce::String(take.marker.trackId));
        item->setProperty("track_name", juce::String(take.marker.trackName));
        item->setProperty("seconds_on_disk", take.totalSeconds());
        item->setProperty("passes_with_sound", static_cast<int>(take.passes.size()));
        item->setProperty("started_at", juce::String(take.marker.startedAt));
        item->setProperty("take_file", take.markerFile.getFileName().dropLastCharacters(15));   // minus ".recording.json"
        if (!take.problem.empty()) item->setProperty("problem", juce::String(take.problem));
        list.add(juce::var(item.get()));
    }
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("interrupted_takes", list);
    return juce::JSON::toString(juce::var(root.get()), true).toStdString();
}

/** F57 s3: the agent's door to the window's "Takes still recording when Tocco
    closed" dialog -- the same list and the same two actions. */
template <typename Registry>
void addInterruptedTakeTools(Registry& registry) {
    registry.push_back({"list_interrupted_takes",
        "List the open song's audio takes that were still recording when Tocco closed (crash, power loss, killed "
        "process): track, seconds of sound actually on disk, how many cycle passes hold sound, when it started, and a "
        "problem when nothing can be recovered. The window asks the same question when the song opens. Read-only.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            if (eng.isRecording()) {
                stack.setLastErrorMsg("Tocco is recording now; interrupted takes are listed when it is not.");
                return false;
            }
            stack.setLastResultMessage(interruptedTakesJson(interruptedTakesForSong(proj)));
            return true;
        }});
    registry.push_back({"recover_interrupted_takes",
        "Act on every take list_interrupted_takes shows. choice 'add': each becomes a new region on its track where it "
        "was played, from a repaired copy (<take>_recovered.wav) -- the original file is never changed; one Undo step. "
        "choice 'leave_out': they are not offered again, files kept, song unchanged. Never arms, monitors or records.",
        true,
        makeSchema({{"choice", makeProp("string", "'add' or 'leave_out'.")}}, {"choice"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            const std::string choice = args.getProperty("choice", "").toString().toStdString();
            auto takes = interruptedTakesForSong(proj);
            if (eng.isRecording() || takes.empty() || (choice != "add" && choice != "leave_out")) {
                stack.setLastErrorMsg(eng.isRecording() ? "Tocco is recording now; stop first."
                                      : takes.empty() ? "The open song has no interrupted takes."
                                      : "choice must be 'add' or 'leave_out', not '" + choice + "'.");
                return false;
            }
            if (choice == "leave_out") {
                stack.setLastResultMessage(leaveInterruptedTakesOut(takes));
                return true;
            }
            // executeCommand records the result sentence or the refusal for the reply.
            return stack.executeCommand(std::make_unique<RecoverInterruptedTakesCommand>(takes, &eng), proj);
        }});
}

template <typename Registry>
void addVersionReviewTools(Registry& registry) {
    registry.push_back({"compare_versions",
        "List every difference in the music between two sides, each a version id (v0001) or \"current\" (the song as it "
        "is now): tracks, regions, notes, takes, tempo and time-signature changes, sections, effects and automation, one "
        "line per thing, matched by stable id. Sounds are compared by their content, not their file name. Also lists what a "
        "version cannot supply (damaged sounds, missing instruments or plugins) -- ask from \"current\" to a version before "
        "restoring it. Read-only. Returns created_id = job id; get_job's result_ref is the comparison as JSON.",
        false,
        makeSchema({{"from", makeProp("string", "A version id or \"current\".")},
                    {"to", makeProp("string", "A version id or \"current\".")}}, {"from", "to"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& createdId) {
            CompareVersionsCommand cmd(args.getProperty("from", "").toString().toStdString(),
                                       args.getProperty("to", "").toString().toStdString());
            return runVersionStoreCommand(cmd, proj, stack, createdId);
        }});
    registry.push_back({"audition_version",
        "Render a version (or \"current\") to listen to, WITHOUT putting it into the song: the same offline renderer an "
        "export uses, over a range in beats (default: the cycle bracket if it is on, else the whole of the longer song; at "
        "most 2 minutes). Writes <song>.versions/.audition/<side>.wav. It is not played aloud from here; the Versions "
        "window's Listen buttons play it for a person. Read-only. Returns created_id = job id; get_job's result_ref has "
        "file, start_beat, end_beat, seconds, peak, rms and cannot_be_heard.",
        false,
        makeSchema({{"side", makeProp("string", "A version id or \"current\".")},
                    {"start_beat", makeProp("number", "Optional start, in beats.")},
                    {"end_beat", makeProp("number", "Optional end, in beats; omit for the default range.")}}, {"side"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& createdId) {
            AuditionRequest request;
            request.side = args.getProperty("side", "").toString().toStdString();
            request.startBeat = static_cast<double>(args.getProperty("start_beat", 0.0));
            request.endBeat = static_cast<double>(args.getProperty("end_beat", 0.0));
            AuditionVersionCommand cmd(request);
            return runVersionStoreCommand(cmd, proj, stack, createdId);
        }});
}

/** F67: patch controls and the arpeggiator -- the same commands the sidebar runs. */
template <typename Registry>
void addPatchControlTools(Registry& registry) {
    registry.push_back({"list_patch_controls",
        "A track's playable sound controls (from its patch) and its arpeggiator. For each control: label, purpose, kind "
        "(knob/toggle/pad), position 0..1, and per target the value the control implies, the value actually on the track, "
        "available (+reason), agrees (false = set by hand since the control moved) and automated. Read-only.",
        false,
        makeSchema({{"track_id", makeProp("string", "Track ID.")}}, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            const Track* track = findTrack(proj, args["track_id"].toString().toStdString());
            if (track == nullptr) { stack.setLastErrorMsg("Track '" + args["track_id"].toString().toStdString() + "' does not exist."); return false; }
            stack.setLastResultMessage(sound_control_tools::describeTrack(*track));
            return true;
        }});
    registry.push_back({"set_patch_control",
        "Move one of a track's sound controls (list_patch_controls) to a position from 0 to 1 -- a pad takes value (left-right) "
        "and value_y (down-up); a toggle is off below 0.5. Every parameter the control moves is written at once, one Undo. "
        "Same command as letting go of the knob in the Patch Controls panel.",
        true,
        makeSchema({{"track_id", makeProp("string", "Track ID.")}, {"control_id", makeProp("string", "Control id, e.g. tone.")},
                    {"value", makeProp("number", "0..1 (pads: left-right).")}, {"value_y", makeProp("number", "Pads only: 0..1 down-up.")}},
                   {"track_id", "control_id", "value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            std::string error;
            std::optional<float> x, y;
            if (!sound_control_tools::readNumberArg(args, "value", x, error) || !sound_control_tools::readNumberArg(args, "value_y", y, error) || !x) {
                stack.setLastErrorMsg(error.empty() ? "value must be a number from 0 to 1." : error);
                return false;
            }
            return stack.executeCommand(std::make_unique<SetPatchControlCommand>(&eng, args["track_id"].toString().toStdString(),
                args["control_id"].toString().toStdString(), *x, y), proj);
        }});
}

template <typename Registry>
void addPatchControlMapTools(Registry& registry) {
    registry.push_back({"edit_patch_control_map",
        "Change what a sound control moves. action: set_target (parameter_id like fx_12:peak_gain or synth:attack, min, max, "
        "curve linear|exponential|smooth, axis x|y for pads), remove_target, add_control (label, kind knob|toggle|pad), "
        "remove_control, relabel (label/purpose/x_label/y_label/smoothing_ms). Refuses a parameter another control already "
        "moves, and a target the track does not have. Each accepted edit adds 1 to map_revision; one Undo.",
        true,
        makeSchema({{"track_id", makeProp("string", "Track ID.")}, {"control_id", makeProp("string", "Control id.")},
                    {"action", makeProp("string", "set_target, remove_target, add_control, remove_control or relabel.")},
                    {"parameter_id", makeProp("string", "fx_<id>:<parameter> or synth:<attack|decay|sustain|release>.")},
                    {"min", makeProp("number", "Target value at position 0.")}, {"max", makeProp("number", "Target value at position 1.")},
                    {"curve", makeProp("string", "linear, exponential (both ends > 0) or smooth.")},
                    {"axis", makeProp("string", "Pads: x (left-right) or y (down-up).")},
                    {"label", makeProp("string", "Shown name.")}, {"purpose", makeProp("string", "What you hear.")},
                    {"kind", makeProp("string", "knob, toggle or pad (add_control).")},
                    {"x_label", makeProp("string", "Pad left-right name.")}, {"y_label", makeProp("string", "Pad down-up name.")},
                    {"smoothing_ms", makeProp("number", "Glide time constant, 0-2000 ms.")}},
                   {"track_id", "control_id", "action"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            PatchControlMapEdit edit;
            std::string error;
            if (!sound_control_tools::readMapEdit(args, edit, error)) { stack.setLastErrorMsg(error); return false; }
            return stack.executeCommand(std::make_unique<EditPatchControlMapCommand>(&eng, args["track_id"].toString().toStdString(),
                args["control_id"].toString().toStdString(), edit), proj);
        }});
    registry.push_back({"record_patch_control_motion",
        "Record a sound control moving over time: points [{beat, value 0..1}] onto the control's own lane. Playback and "
        "export move every target the same way, except a target with its own hand-drawn lane (that lane wins) and synth "
        "envelope targets (not automatable). Replaces earlier motion between the first and last beat. One Undo.",
        true,
        makeSchema({{"track_id", makeProp("string", "Track ID.")}, {"control_id", makeProp("string", "Control id.")},
                    {"axis", makeProp("string", "Pads: x or y. Default x.")},
                    {"points", makeArrayProp("object", "[{\"beat\": 0, \"value\": 0.2}, ...], up to 4096.")}},
                   {"track_id", "control_id", "points"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            std::vector<AutomationPoint> points;
            std::string error;
            if (!sound_control_tools::readMotionPoints(args, points, error)) { stack.setLastErrorMsg(error); return false; }
            const int axis = args.getProperty("axis", "x").toString() == "y" ? 1 : 0;
            return stack.executeCommand(std::make_unique<WritePatchControlMotionCommand>(&eng, args["track_id"].toString().toStdString(),
                args["control_id"].toString().toStdString(), axis, points), proj);
        }});
}

inline std::string serializeInsertChainJson(const ProjectState& proj, const AudioEngine& eng,
                                            const std::string& trackId, const std::vector<InsertEffect>& chain) {
    juce::Array<juce::var> arr;
    for (size_t i = 0; i < chain.size(); ++i) {
        const auto& fx = chain[i];
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("slot_index", static_cast<int>(i));
        o->setProperty("id", juce::String(fx.id));
        o->setProperty("type", juce::String(fx.unknownTypeName.empty() ? effectTypeToString(fx.type) : fx.unknownTypeName));
        o->setProperty("bypass", fx.isBypassed);
        o->setProperty("preset_name", juce::String(fx.presetName));
        o->setProperty("unknown_type_name", juce::String(fx.unknownTypeName));
        o->setProperty("gain_reduction_db", eng.getInsertGainReductionDb(trackId, fx.id));
        juce::DynamicObject::Ptr pObj = new juce::DynamicObject();
        for (const auto& [k, v] : fx.parameters) pObj->setProperty(juce::Identifier(k), v);
        o->setProperty("parameters", juce::var(pObj.get()));
        arr.add(juce::var(o.get()));
    }
    juce::ignoreUnused(proj);
    return juce::JSON::toString(juce::var(arr), true).toStdString();
}

inline std::string listEffectPresetsJson(const ProjectState& proj, const std::string& filterType) {
    juce::Array<juce::var> arr;
    for (const auto& p : getAvailableEffectPresets(proj.projectFilePath)) {
        const std::string& tStr = p.effectType;
        if (!filterType.empty() && !juce::String(tStr).equalsIgnoreCase(juce::String(filterType))) continue;
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("name", juce::String(p.name));
        o->setProperty("filename", juce::String(p.filename));
        o->setProperty("effect_type", juce::String(tStr));
        arr.add(juce::var(o.get()));
    }
    return juce::JSON::toString(juce::var(arr), true).toStdString();
}

inline std::string listChannelStripPresetsJson(const ProjectState& proj) {
    juce::Array<juce::var> arr;
    for (const auto& p : getAvailableChannelStripPresets(proj.projectFilePath)) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("name", juce::String(p.name));
        o->setProperty("filename", juce::String(p.filename));
        arr.add(juce::var(o.get()));
    }
    return juce::JSON::toString(juce::var(arr), true).toStdString();
}

template <typename Registry>
void addEffectPresetAndStripTools(Registry& registry) {
    registry.push_back({"list_effect_presets",
        "List single-effect presets from assets/effect_presets (optional effect_type filter). Read-only.",
        false,
        makeSchema({{"effect_type", makeProp("string", "Optional effect type filter, e.g. EQ or Compressor.")}}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            const std::string filter = args.getProperty("effect_type", "").toString().toStdString();
            stack.setLastResultMessage(listEffectPresetsJson(proj, filter));
            return true;
        }});
    registry.push_back({"apply_effect_preset",
        "Apply a curated single-effect preset from assets/effect_presets to an insert slot on a track, bus, or master. Undoable.",
        true,
        makeSchema({{"track_id", makeProp("string", "Track ID, bus ID, or 'master'.")},
                    {"effect_id", makeProp("string", "Insert effect ID.")},
                    {"preset_name", makeProp("string", "Preset display name or filename stem.")}},
                   {"track_id", "effect_id", "preset_name"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<ApplyEffectPresetCommand>(
                eng, args["track_id"].toString().toStdString(),
                args["effect_id"].toString().toStdString(),
                args["preset_name"].toString().toStdString()), proj);
        }});
    registry.push_back({"list_channel_strip_presets",
        "List channel-strip presets from assets/channel_strips. Read-only.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(listChannelStripPresetsJson(proj));
            return true;
        }});
    registry.push_back({"apply_channel_strip_preset",
        "Apply a channel-strip preset from assets/channel_strips to a track or bus. Undoable.",
        true,
        makeSchema({{"track_id", makeProp("string", "Track or bus ID.")},
                    {"preset_name", makeProp("string", "Channel-strip preset name or filename.")}},
                   {"track_id", "preset_name"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<ApplyChannelStripPresetCommand>(
                eng, args["track_id"].toString().toStdString(),
                args["preset_name"].toString().toStdString()), proj);
        }});
}

template <typename Registry>
void addEffectChainTools(Registry& registry) {
    registry.push_back({"move_insert_effect",
        "Move an insert effect to target_slot_index on a track, bus, or master chain. Processing order follows slot order. Undoable.",
        true,
        makeSchema({{"track_id", makeProp("string", "Track ID, bus ID, or 'master'.")},
                    {"effect_id", makeProp("string", "Insert effect ID.")},
                    {"target_slot_index", makeProp("integer", "0-based destination slot index.")}},
                   {"track_id", "effect_id", "target_slot_index"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<MoveInsertEffectCommand>(
                eng, args["track_id"].toString().toStdString(),
                args["effect_id"].toString().toStdString(),
                static_cast<int>(args["target_slot_index"])), proj);
        }});
    registry.push_back({"reset_insert_effect",
        "Reset an insert effect's parameters to its documented defaults and clear its preset name. Undoable.",
        true,
        makeSchema({{"track_id", makeProp("string", "Track ID, bus ID, or 'master'.")},
                    {"effect_id", makeProp("string", "Insert effect ID.")}},
                   {"track_id", "effect_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<ResetInsertEffectCommand>(
                eng, args["track_id"].toString().toStdString(),
                args["effect_id"].toString().toStdString()), proj);
        }});
    registry.push_back({"get_insert_chain",
        "Inspect the ordered insert chain on a track, bus, or 'master', including slot_index, id, type, bypass, preset_name, gain_reduction_db, and parameters. Read-only.",
        false,
        makeSchema({{"track_id", makeProp("string", "Track ID, bus ID, or 'master'.")}}, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            const std::string tid = args["track_id"].toString().toStdString();
            const auto* chain = resolveInsertChain(proj, tid);
            if (!chain) { stack.setLastErrorMsg(insertDestinationRefusal(proj, tid)); return false; }
            stack.setLastResultMessage(serializeInsertChainJson(proj, eng, tid, *chain));
            return true;
        }});
    addEffectPresetAndStripTools(registry);
}

/** F70: a rig stage by name ("delay") -> the insert the F69 commands move and switch. */
inline std::string rigStageIdOrError(ProjectState& proj, const juce::var& args, UndoStack& stack) {
    const std::string trackId = args["track_id"].toString().toStdString(), stage = args["stage"].toString().toStdString();
    const Track* track = findTrack(proj, trackId);
    const std::string id = track ? rigStageEffectId(*track, stage) : "";
    if (id.empty()) stack.setLastErrorMsg(track ? "'" + track->name + "' has no rig stage '" + stage + "'. get_rig lists them." : "Track '" + trackId + "' does not exist.");
    return id;
}

template <typename Registry>
void addRigReadTools(Registry& registry) {
    registry.push_back({"list_rigs",
        "List guitar and bass rigs: Tocco's ten (guitar clean / edge of breakup / high gain, bass clean / warm / driven) "
        "and the musician's own (key 'user:...'), plus 'none' = no rig, the clean DI sound. Read-only.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(rigCatalogueToJson(rigCatalogue(proj)));
            return true;
        }});
    registry.push_back({"get_rig",
        "The rig on an audio track: its name, whether it was edited since it was chosen, rig on/off, each stage in "
        "order (stage name, effect_id, on/off, amp and cabinet names, every setting), and the monitoring delay. Read-only.",
        false, makeSchema({{"track_id", makeProp("string", "Audio track ID.")}}, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            const Track* track = findTrack(proj, args["track_id"].toString().toStdString());
            if (track == nullptr) { stack.setLastErrorMsg("Track '" + args["track_id"].toString().toStdString() + "' does not exist."); return false; }
            stack.setLastResultMessage(rigToJson(*track, rigCatalogue(proj), eng));
            return true;
        }});
}

/** F73 stage 2: the sound device's rate and block size, for the agent. The same
    AudioDeviceManager the person's Options > Audio Settings changes; a SETTING, not a
    song edit (no Undo, the song is not marked changed). See AudioDeviceSettings.h. */
template <typename Registry>
void addAudioDeviceTools(Registry& registry) {
    registry.push_back({"get_audio_device",
        "The sound device Tocco plays through: driver, device, sample rate, block size, the rates and block sizes it "
        "offers, its reported input/output latency (driver figures, not a loopback measurement) and what its own dropout "
        "count counts on this driver. Read-only.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine& eng, UndoStack& stack, std::string&) {
            const auto d = describeAudioDevice(eng.getDeviceManager());
            stack.setLastResultMessage(juce::JSON::toString(audioDeviceDescriptionToVar(d), true).toStdString());
            return true;
        }});
    registry.push_back({"set_audio_device",
        "Choose the sound device's sample rate and/or block size (only values get_audio_device lists; anything else is "
        "refused by name, never rounded). A computer setting, not a song edit: no Undo, the song is unchanged, it applies "
        "at once and is kept for the next launch.",
        false, makeSchema({{"sample_rate", makeProp("number", "e.g. 44100 or 48000; omit to keep.")},
                           {"block_size", makeProp("integer", "Samples per block, e.g. 128, 256, 512; omit to keep.")}}, {}),
        [](const juce::var& args, ProjectState&, AudioEngine& eng, UndoStack& stack, std::string&) {
            const double rate = static_cast<double>(args.getProperty("sample_rate", 0.0));
            const int block = static_cast<int>(args.getProperty("block_size", 0));
            if (rate < 0.0 || block < 0) { stack.setLastErrorMsg("sample_rate and block_size must be positive."); return false; }
            if (auto why = applyAudioDeviceSettings(eng.getDeviceManager(), rate, block); !why.empty()) {
                stack.setLastErrorMsg(why);
                return false;
            }
            const auto d = describeAudioDevice(eng.getDeviceManager());
            stack.setLastResultMessage(juce::JSON::toString(audioDeviceDescriptionToVar(d), true).toStdString());
            return true;
        }});
}

template <typename Registry>
void addRigEditTools(Registry& registry) {
    registry.push_back({"apply_rig",
        "Put a guitar/bass rig on an audio track (rig = list_rigs key or name; 'none' = clean DI). Replaces only the "
        "previous rig's stages -- effects the musician added stay. One Undo.",
        true, makeSchema({{"track_id", makeProp("string", "Audio track ID.")}, {"rig", makeProp("string", "Rig key or name, or 'none'.")}}, {"track_id", "rig"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<ApplyRigCommand>(eng, args["track_id"].toString().toStdString(), args["rig"].toString().toStdString()), proj);
        }});
    registry.push_back({"set_rig_on",
        "Switch a track's whole rig on or off to compare with the clean DI sound. Each stage keeps its own on/off. One Undo.",
        true, makeSchema({{"track_id", makeProp("string", "Audio track ID.")}, {"on", makeProp("boolean", "true = rig heard, false = clean DI.")}}, {"track_id", "on"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<SetRigBypassCommand>(eng, args["track_id"].toString().toStdString(), !static_cast<bool>(args["on"])), proj);
        }});
    registry.push_back({"set_rig_stage",
        "Turn one rig stage (gate, drive, comp, amp, mod, delay, reverb) on or off. Same command as the effect's Bypass. One Undo.",
        true, makeSchema({{"track_id", makeProp("string", "Audio track ID.")}, {"stage", makeProp("string", "Stage name.")}, {"enabled", makeProp("boolean", "On or off.")}}, {"track_id", "stage", "enabled"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            const auto id = rigStageIdOrError(proj, args, stack);
            if (id.empty()) return false;
            const float bypassed = static_cast<bool>(args["enabled"]) ? 0.0f : 1.0f;
            return stack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(eng, args["track_id"].toString().toStdString(), id, "bypassed", bypassed), proj);
        }});
    registry.push_back({"move_rig_stage",
        "Move a rig stage to another place in the track's chain (0 = first). Order changes the sound: drive before delay "
        "distorts the notes, delay before drive distorts the echoes too. Same command as move_insert_effect. One Undo.",
        true, makeSchema({{"track_id", makeProp("string", "Audio track ID.")}, {"stage", makeProp("string", "Stage name.")}, {"to_slot_index", makeProp("integer", "0-based place in the chain.")}}, {"track_id", "stage", "to_slot_index"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            const auto id = rigStageIdOrError(proj, args, stack);
            if (id.empty()) return false;
            return stack.executeCommand(std::make_unique<MoveInsertEffectCommand>(eng, args["track_id"].toString().toStdString(), id, static_cast<int>(args["to_slot_index"])), proj);
        }});
}

template <typename Registry>
void addRigSaveTool(Registry& registry) {
    registry.push_back({"add_guitar_bass_track",
        "Add an audio track for a plugged-in guitar or bass: input monitoring on, already wearing a rig (default "
        "'guitar_clean_sparkle'; any list_rigs key, or 'none'). One Undo. Returns the new track id.",
        true, makeSchema({{"name", makeProp("string", "Track name (default 'Guitar').")}, {"rig", makeProp("string", "Rig key or name.")}}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& created) {
            const std::string rigKey = args.getProperty("rig", "guitar_clean_sparkle").toString().toStdString();
            return stack.executeCommand(std::make_unique<AddGuitarBassTrackCommand>(eng, args.getProperty("name", "").toString().toStdString(), rigKey), proj, &created);
        }});
    registry.push_back({"save_rig",
        "Save the track's rig, as it is now, as the musician's own rig (key 'user:<name>'), usable on every song. Writes a "
        "file (not undoable); then the track's rig is called by that name (one Undo). overwrite=true replaces your rig of that name.",
        true, makeSchema({{"track_id", makeProp("string", "Audio track ID.")}, {"name", makeProp("string", "Rig name.")}, {"overwrite", makeProp("boolean", "Replace your existing rig of this name.")}}, {"track_id", "name"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            const Track* track = findTrack(proj, args["track_id"].toString().toStdString());
            if (track == nullptr) { stack.setLastErrorMsg("Track '" + args["track_id"].toString().toStdString() + "' does not exist."); return false; }
            const auto saved = saveTrackRig(*track, proj, args["name"].toString().toStdString(), static_cast<bool>(args.getProperty("overwrite", false)));
            if (!saved.ok) { stack.setLastErrorMsg(saved.error); return false; }
            if (!stack.executeCommand(std::make_unique<RenameRigCommand>(eng, track->id, args["name"].toString().toStdString()), proj)) return false;
            stack.setLastResultMessage(saved.message + " Key: " + saved.key);
            return true;
        }});
}

template <typename Registry>
void addArpeggiatorTools(Registry& registry) {
    registry.push_back({"set_arpeggiator",
        "Turn a MIDI track's arpeggiator on/off or change it. The written notes never change: each region's held chords "
        "play as a pattern on the song's grid. mode up|down|up_down|order (order = the order keys went down), rate "
        "1/4|1/8|1/16|1/32|1/8T|1/16T, octaves 1-4, gate 0.05-1 (share of a step each note sounds), latch (keep the last "
        "chord going). Armed, the track also arpeggiates keys played live. One Undo.",
        true,
        makeSchema({{"track_id", makeProp("string", "MIDI track ID.")}, {"enabled", makeProp("boolean", "On or off.")},
                    {"mode", makeProp("string", "up, down, up_down or order.")}, {"rate", makeProp("string", "1/4, 1/8, 1/16, 1/32, 1/8T or 1/16T.")},
                    {"octaves", makeProp("number", "1 to 4.")}, {"gate", makeProp("number", "0.05 to 1.0.")},
                    {"latch", makeProp("boolean", "Keep playing the last chord after the keys are let go.")}},
                   {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            ArpeggiatorChange change;
            std::string error;
            if (!sound_control_tools::readArpChange(args, change, error)) { stack.setLastErrorMsg(error); return false; }
            return stack.executeCommand(std::make_unique<SetArpeggiatorCommand>(&eng, args["track_id"].toString().toStdString(), change), proj);
        }});
    registry.push_back({"capture_arpeggio",
        "Capture as MIDI: the arpeggio a region plays becomes a new take of ordinary notes you can edit, and is what plays. "
        "The written chords stay as the take before it (select_take brings them back, and they arpeggiate again). One Undo. "
        "Returns the new take id.",
        true,
        makeSchema({{"region_id", makeProp("string", "MIDI region on a track whose arpeggiator is on.")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& created) {
            return stack.executeCommand(std::make_unique<CaptureArpeggioCommand>(&eng, args["region_id"].toString().toStdString()), proj, &created);
        }});
}

/**
 * F49 stage 1: named versions, for an agent. The same commands File > Versions runs.
 * A template so it can push the server's private CommandInfo without naming it.
 */
template <typename Registry>
void addVersionTools(Registry& registry, std::shared_ptr<std::atomic<bool>> aliveToken) {
    registry.push_back({"save_named_version",
        "Keep the song as it is now as a named version (\"Vocal I like\") that outlives Undo, beside the song's file. "
        "Every sound it uses is copied into the version, once per distinct sound. Does not change the song or its Undo "
        "list. Runs as a background job: returns created_id = job id; get_job's result_ref is the version as JSON. "
        "Refused for a song that has never been saved.",
        false,
        makeSchema({{"label", makeProp("string", "The version's name, up to 80 characters.")},
                    {"note", makeProp("string", "Optional note, up to 1000 characters.")}}, {"label"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& createdId) {
            SaveNamedVersionCommand cmd(args.getProperty("label", "").toString().toStdString(),
                                        args.getProperty("note", "").toString().toStdString());
            return runVersionStoreCommand(cmd, proj, stack, createdId);
        }});
    registry.push_back({"list_versions",
        "Read the open song's named versions: id, label, note, time, origin (named or safety_before_restore), each sound's "
        "status (kept / unavailable_when_saved / instrument_reference) and the bytes the kept sounds use. Pass "
        "restore_job_id to learn whether a restore_version job was applied to the song. Read-only.",
        false,
        makeSchema({{"restore_job_id", makeProp("string", "Optional job id from restore_version.")}}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(versionListingJson(proj, args.getProperty("restore_job_id", "").toString().toStdString()));
            return true;
        }});
    registry.push_back({"rename_version",
        "Change a named version's label and note. Changes the version folder, not the song; not an Undo step.",
        false,
        makeSchema({{"version_id", makeProp("string", "Version id, like v0001.")},
                    {"label", makeProp("string", "The new name, up to 80 characters.")},
                    {"note", makeProp("string", "Optional new note.")}}, {"version_id", "label"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& createdId) {
            RenameVersionCommand cmd(args.getProperty("version_id", "").toString().toStdString(),
                                     args.getProperty("label", "").toString().toStdString(),
                                     args.getProperty("note", "").toString().toStdString());
            return runVersionStoreCommand(cmd, proj, stack, createdId);
        }});
    registry.push_back({"delete_version",
        "Delete a named version for good (it cannot be undone), and remove kept sounds no other version needs. The song "
        "and its own audio folder are never touched. Requires confirm=true.",
        false,
        makeSchema({{"version_id", makeProp("string", "Version id, like v0001.")},
                    {"confirm", makeProp("boolean", "Must be true: deleting a version cannot be undone.")}}, {"version_id", "confirm"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& createdId) {
            if (!static_cast<bool>(args.getProperty("confirm", false))) {
                stack.setLastErrorMsg("Not deleted: pass confirm=true. A deleted version cannot be brought back.");
                return false;
            }
            DeleteVersionCommand cmd(args.getProperty("version_id", "").toString().toStdString());
            return runVersionStoreCommand(cmd, proj, stack, createdId);
        }});
    registry.push_back({"restore_version",
        "Put the song back the way a named version recorded it. First keeps the song as it is now as a safety version, then "
        "prepares the old one in the background and applies it as ONE Undo step. Sounds whose file changed are copied back "
        "under a free name, never replaced by a file that merely has the same name; a sound that cannot be restored is named. "
        "Refused if the song changes while it is prepared. Returns created_id = job id; then call list_versions with "
        "restore_job_id to learn whether it was applied.",
        true,
        makeSchema({{"version_id", makeProp("string", "Version id, like v0001.")}}, {"version_id"}),
        [aliveToken](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& createdId) {
            std::weak_ptr<std::atomic<bool>> alive = aliveToken;
            ProjectState* song = &proj;
            AudioEngine* engine = &eng;
            UndoStack* undo = &stack;
            RequestRestoreVersionCommand cmd(args.getProperty("version_id", "").toString().toStdString(),
                [alive, song, engine, undo](const Job& job, std::shared_ptr<const RestoreJobOutcome> outcome) {
                    const auto token = alive.lock();
                    if (!token || !token->load()) return;  // the server is gone; the song it served is too
                    commitPreparedRestore(*undo, *song, *engine, job, outcome);
                });
            return runVersionStoreCommand(cmd, proj, stack, createdId);
        }});
    addVersionReviewTools(registry);
    addInterruptedTakeTools(registry);
}

} // namespace

void McpServer::registerTimingQuantizeTools() {
    const auto regionTake = [] { return std::vector<std::pair<std::string, juce::var>>{
        {"region_id", makeProp("string", "Audio region ID.")},
        {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")}}; };
    auto withRegionTake = [&](std::vector<std::pair<std::string, juce::var>> extra) {
        auto props = regionTake();
        props.insert(props.end(), extra.begin(), extra.end());
        return props;
    };
    mRegistry.push_back({"propose_timing_quantize",
        "Propose moving a take's timing anchors toward a musical grid, and start PLAYING the proposal so it can be heard "
        "before it is kept (accept_timing_proposal keeps it, one undo step). Each chosen anchor travels strength_percent of "
        "the way to its nearest grid line in song beats; pinned anchors and region edges stay. Anchor the notes first "
        "(anchor_timing_notes_in_place). Refuses, by name, a proposal whose anchors would cross or stretch past 0.5x-2x.",
        true,
        makeSchema(withRegionTake({
            {"grid_beats", makeProp("number", "Grid step in beats: 1 = quarter notes, 0.5 = eighths, 0.25 = sixteenths.")},
            {"strength_percent", makeProp("number", "0-100; 100 lands exactly on the grid, 50 goes halfway. Default 100.")},
            {"swing_percent", makeProp("number", "0-100; delays every second grid line, 100 = a triplet feel. Default 0.")},
            {"anchor_ids", makeArrayProp("string", "Optional anchor IDs to quantize; omitted = every anchor that is not a region edge.")}
        }), {"region_id", "grid_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingToolIds(obj);
            const TimingGrid grid{static_cast<double>(obj->getProperty("grid_beats")), percentArg(obj, "swing_percent", 0.0)};
            return stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>(regionId, takeId,
                stringList(obj->getProperty("anchor_ids")), grid, percentArg(obj, "strength_percent", 100.0)), proj);
        }});
    mRegistry.push_back({"set_timing_listen",
        "Choose which version of a take plays: 'edited' (its kept timing edits), 'original' (the recording as recorded, "
        "at its own length) or 'proposed' (a quantize waiting to be accepted). Saved with the song.",
        true,
        makeSchema(withRegionTake({{"version", makeProp("string", "edited, original or proposed.")}}), {"region_id", "version"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingToolIds(obj);
            TimingListen listen;
            if (!parseTimingListen(obj->getProperty("version").toString().toStdString(), listen)) {
                stack.setLastErrorMsg("version must be 'edited', 'original' or 'proposed'.");
                return false;
            }
            return stack.executeCommand(std::make_unique<SetTimingListenCommand>(regionId, takeId, listen), proj);
        }});
    registerTimingProposalTools();
}

void McpServer::registerTimingProposalTools() {
    const auto regionTakeSchema = [] { return makeSchema({
        {"region_id", makeProp("string", "Audio region ID.")},
        {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")}}, {"region_id"}); };
    auto simple = [&](const char* name, const char* description, std::function<std::unique_ptr<Command>(std::string, std::string)> make) {
        mRegistry.push_back({name, description, true, regionTakeSchema(),
            [make](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
                auto* obj = args.getDynamicObject();
                if (!obj) return false;
                auto [regionId, takeId] = timingToolIds(obj);
                return stack.executeCommand(make(regionId, takeId), proj);
            }});
    };
    simple("accept_timing_proposal", "Keep a take's proposed quantize as its timing edits, in one undo step. The edits it "
           "replaces are kept among the take's earlier versions (restore_timing_version).",
           [](std::string r, std::string t) { return std::make_unique<AcceptTimingProposalCommand>(std::move(r), std::move(t)); });
    simple("discard_timing_proposal", "Throw away a take's proposed quantize; its kept edits play again.",
           [](std::string r, std::string t) { return std::make_unique<DiscardTimingProposalCommand>(std::move(r), std::move(t)); });
    mRegistry.push_back({"restore_timing_version",
        "Bring back one of a take's earlier timing edits (set aside by reset_timing or accept_timing_proposal). The edits in "
        "place now take its slot, so restoring the same index twice returns to where it started. list_timing_anchors "
        "reports earlier_versions.",
        true,
        makeSchema({{"region_id", makeProp("string", "Audio region ID.")},
                    {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
                    {"index", makeProp("integer", "0 = the oldest kept version.")}}, {"region_id", "index"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingToolIds(obj);
            return stack.executeCommand(std::make_unique<RestoreTimingAlternativeCommand>(regionId, takeId,
                static_cast<int>(obj->getProperty("index"))), proj);
        }});
    mRegistry.push_back({"anchor_timing_notes_in_place",
        "Anchor moments of a take's recording WHERE THEY SOUND NOW (normally the clear transients from detect_transients), "
        "so they can be quantized. Changes no sound; a moment within 10 ms of an existing anchor is skipped. One undo step; "
        "returns how many anchors were added.",
        true,
        makeSchema({{"region_id", makeProp("string", "Audio region ID.")},
                    {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
                    {"source_seconds", makeArrayProp("number", "Seconds into the recording FILE, one per note.")}}, {"region_id", "source_seconds"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingToolIds(obj);
            return stack.executeCommand(std::make_unique<AddTimingAnchorsInPlaceCommand>(regionId, takeId,
                numberList(obj->getProperty("source_seconds"))), proj, &outCreatedId);
        }});
    mRegistry.push_back({"take_timing_groove",
        "Keep a groove from part of a reference track: how early or late its onsets sat against a grid, per position in the "
        "bar. A MIDI region's note starts are read directly; an AUDIO region needs its transients' source_seconds. The "
        "reference is only read, never changed. Returns the groove id (grv_N); grooves are listed in get_shadow_state under "
        "project_metadata.timing_grooves.",
        true,
        makeSchema({{"region_id", makeProp("string", "The REFERENCE region (MIDI or audio).")},
                    {"start_beat", makeProp("number", "Project beat where the reference range starts.")},
                    {"end_beat", makeProp("number", "Project beat where it ends.")},
                    {"grid_beats", makeProp("number", "Grid step in beats the feel is measured against (0.25 = sixteenths).")},
                    {"source_seconds", makeArrayProp("number", "Audio references only: recording moments of its onsets.")}},
                   {"region_id", "start_beat", "end_beat", "grid_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            return stack.executeCommand(std::make_unique<CreateTimingGrooveCommand>(obj->getProperty("region_id").toString().toStdString(),
                static_cast<double>(obj->getProperty("start_beat")), static_cast<double>(obj->getProperty("end_beat")),
                static_cast<double>(obj->getProperty("grid_beats")), numberList(obj->getProperty("source_seconds"))), proj, &outCreatedId);
        }});
    mRegistry.push_back({"propose_timing_groove",
        "Propose moving a take's anchors toward a kept groove (its grid line plus the reference's push or drag there), and "
        "start playing the proposal. Kept only by accept_timing_proposal; the reference track is never changed.",
        true,
        makeSchema({{"region_id", makeProp("string", "Audio region ID to change.")},
                    {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
                    {"groove_id", makeProp("string", "Groove id from take_timing_groove.")},
                    {"strength_percent", makeProp("number", "0-100. Default 100.")},
                    {"anchor_ids", makeArrayProp("string", "Optional anchor IDs; omitted = every anchor that is not a region edge.")}},
                   {"region_id", "groove_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingToolIds(obj);
            return stack.executeCommand(std::make_unique<ProposeTimingGrooveCommand>(regionId, takeId, stringList(obj->getProperty("anchor_ids")),
                obj->getProperty("groove_id").toString().toStdString(), percentArg(obj, "strength_percent", 100.0)), proj);
        }});
}

namespace {
/** F59 s2: reads crossing_policy; an unknown word is refused by name, never guessed. */
bool crossingPolicyArg(const juce::var& args, UndoStack& stack, CrossingPolicy& out) {
    const auto word = args.getProperty("crossing_policy", "").toString().toStdString();
    if (parseCrossingPolicy(word, out)) return true;
    stack.setLastErrorMsg("crossing_policy '" + word + "' is not one of: refuse, keep_with_start, split_at_boundaries.");
    return false;
}

juce::var idArray(const std::vector<std::string>& ids) {
    juce::Array<juce::var> out;
    for (const auto& id : ids) out.add(juce::String(id));
    return out;
}

/** F59 s2: the read-only preview as JSON, from the same functions the commands use. */
std::string sectionEditPreviewJson(const ProjectState& proj, const std::string& sectionId, const std::string& action,
                                   const std::string& beforeId, std::string& error) {
    SectionEditKind kind;
    if (action == "reorder") kind = SectionEditKind::Reorder;
    else if (action == "duplicate") kind = SectionEditKind::Duplicate;
    else if (action == "delete") kind = SectionEditKind::Delete;
    else if (action == "move") kind = SectionEditKind::Move;
    else { error = "action '" + action + "' is not one of: reorder, duplicate, delete, move."; return {}; }
    std::vector<double> boundaries; bool ripple = false;
    if (!sectionEditBoundaries(proj, sectionId, kind, beforeId, boundaries, ripple, error)) return {};
    const auto p = previewSectionEdit(proj, boundaries, ripple);
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("tracks", idArray(p.trackIds));
    o->setProperty("regions", idArray(p.regionIds));
    o->setProperty("crossing_regions", idArray(p.crossingRegionIds));
    o->setProperty("automation_points", p.automationPoints);
    o->setProperty("timeline_events", p.timelineEvents);
    o->setProperty("needs_crossing_policy", !p.crossingRegionIds.empty());
    return juce::JSON::toString(juce::var(o.get()), true).toStdString();
}
} // namespace

/**
 * F68 s3 (review 1, finding 3): compare_freeze renders two stretches of a track, which
 * took 0.15-0.21 s on the simplest track -- too long for the message thread -- so it is
 * a bounded job. Refusals that need no render (no such track, not frozen, bad range)
 * are answered at once. The reply is {"job_id", "status"}; the job's result_ref is the
 * comparison as JSON; a requested audition starts when the job finishes.
 */
namespace {

/** The sentence refusing a comparison that needs no render to refuse, or "" when it may run. */
std::string freezeComparisonRefusal(ProjectState& proj, const Track* track, const std::string& trackId,
                                    double start, double beats) {
    if (track == nullptr) return missingTargetSentence(proj, trackId);
    if (!track->isFrozen) return "Only a frozen track can be compared with itself live.";
    if (!std::isfinite(start) || start < 0.0 || !(beats > 0.0) || beats > 64.0)
        return "Compare a stretch of 1 to 64 beats from beat 0 or later.";
    return {};
}

/** The finished comparison as the JSON `get_job` hands back. */
std::string freezeComparisonJson(const FreezeComparison& result, const std::string& name) {
    juce::DynamicObject::Ptr o(new juce::DynamicObject());
    o->setProperty("ok", true);
    o->setProperty("summary", juce::String(freezeComparisonSentence(result, name)));
    o->setProperty("largest_difference_db", result.largestDifferenceDb);
    o->setProperty("peak_db", result.peakDb);
    return juce::JSON::toString(juce::var(o.get()), true).toStdString();
}

/** The immediate reply: which job to ask about. */
std::string queuedJobReply(const std::string& jobId) {
    juce::DynamicObject::Ptr reply(new juce::DynamicObject());
    reply->setProperty("job_id", juce::String(jobId));
    reply->setProperty("status", "queued");
    return juce::JSON::toString(juce::var(reply.get()), true).toStdString();
}

} // namespace

bool McpServer::queueFreezeComparison(const juce::var& args, ProjectState& proj, AudioEngine& eng, std::string& outResult) {
    const auto trackId = args.getProperty("track_id", "").toString().toStdString();
    const auto play = args.getProperty("play", "none").toString().toStdString();
    const double start = static_cast<double>(args.getProperty("start_beat", 0.0));
    const double beats = static_cast<double>(args.getProperty("beats", 32.0));
    const auto* track = findTrack(proj, trackId);
    outResult = freezeComparisonRefusal(proj, track, trackId, start, beats);
    if (!outResult.empty()) return false;
    const ProjectState song = proj;   // the job renders a copy; the song may change meanwhile
    const std::string name = track->name;
    auto result = std::make_shared<FreezeComparison>();
    std::weak_ptr<std::atomic<bool>> alive = mAliveToken;
    AudioEngine* engine = &eng;
    const auto jobId = JobQueue::getSharedJobQueue().enqueue("freeze_compare", "Compare live and frozen", 5,
        [song, trackId, start, beats, name, result](std::function<bool()>, std::function<void(float)>,
                                                    std::string& error, std::string& resultRef) {
            *result = compareFreeze(song, trackId, start, beats);
            if (!result->ok) { error = result->error; return false; }
            resultRef = freezeComparisonJson(*result, name);
            return true;
        },
        [alive, engine, result, play](const Job& job) {
            auto token = alive.lock();   // the server may have closed while the job ran
            if (!token || !token->load() || job.status != JobStatus::Done || !result->ok) return;
            if (play != "live" && play != "frozen") return;
            std::string why;
            engine->previews().claim(PreviewKind::Comparison, "Freeze compare: " + play,
                std::make_shared<SharedBufferSource>(play == "live" ? result->live : result->frozen), {}, &why);
        });
    if (jobId.empty()) { outResult = "The comparison could not be queued."; return false; }
    outResult = queuedJobReply(jobId);
    return true;
}

/** R34 (0.1.2 retest #3): new_project and load_project used to drop an unsaved song with no
 *  question, while quit_app refused in the same case. Same rule here: refuse unless the AI says
 *  unsaved='discard' (N3: Undo cannot be relied on to bring it back). Returns true when it may go on. */
/**
 * R36 (0.1.3 retest N2): ask a connected AI service for something on an AI's behalf. Every way
 * this can fail comes back in `out` as a sentence for that AI. It used to reach the person
 * instead, as a blocking pop-up, while the AI read "Command execution returned false."
 * Output: true with the job id in `out`, or false with the reason in `out`.
 */
static bool submitServiceTool(const std::string& serviceId, const std::string& capability, const std::string& trackId,
                              double startBeat, double lengthBeats, const juce::var& args, std::string& out) {
    out = aiCapabilityRefusal(capability);
    if (!out.empty()) return false;
    auto* client = GuestServiceClient::getActiveInstance();
    GuestServiceClient::QuietFailures quiet(*client);
    out = client->submitCapabilityJob(serviceId, capability, trackId, startBeat, lengthBeats, args);
    if (out.empty()) {
        out = quiet.reason().empty() ? "No AI service is connected, so nothing was asked for." : quiet.reason();
        return false;
    }
    client->markAgentJob(out);
    return true;
}

// Defined further down, beside the other helpers for tool replies; the tools below call them.
static bool mayWriteSongFile(const std::string& path, const ProjectState& song, juce::File& resolvedFile);
static juce::String helpWithManual(const juce::String& query);

static bool leavingUnsavedSongAllowed(const juce::var& args, const UndoStack& stack, const char* tool, std::string& out) {
    const juce::String mode = args.getProperty("unsaved", "refuse").toString();
    if (mode != "refuse" && mode != "discard") { out = "unsaved must be 'refuse' or 'discard'."; return false; }
    if (!stack.hasUnsavedChanges() || mode == "discard") return true;
    out = std::string("The song has unsaved changes, so ") + tool + " did nothing. Save it with save_project "
          "first, or call " + tool + " with unsaved='discard' to leave it; its unsaved changes are then gone.";
    return false;
}

void McpServer::initializeRegistry() {
    // Helper schema creation functions have been moved to the anonymous namespace.

    // 1. play
    mRegistry.push_back({
        "play",
        "Start audio playback.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outError) {
            return stack.executeDirect(std::make_unique<TransportPlayCommand>(eng), proj);
        }
    });

    // 2. stop
    mRegistry.push_back({
        "stop",
        "Stop audio playback.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outError) {
            bool wasRecording = eng.isRecording();
            bool success = stack.executeDirect(std::make_unique<TransportStopCommand>(eng), proj);
            if (success && wasRecording) {
                std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
                eng.stopAudioRecording(recordedFiles);
                std::vector<RecordedMidiNote> recordedMidi;
                eng.stopMidiRecording(recordedMidi);
                if (CommitRecordingCommand::hasSomethingToReport(recordedMidi, recordedFiles, eng)) {
                    // R28 stage 7: this result used to be discarded. Since stage 5 made an
                    // engine-sync failure fatal, CommitRecordingCommand reverts the whole take
                    // and returns false -- so a discarded result meant the performance was
                    // dropped while this tool still answered "success". Read the reason through
                    // UndoStack, which captures it before the command is destroyed (A29-02).
                    if (!stack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedMidi, recordedFiles, &eng), proj)) {
                        outError = "Recording stopped, but the take could not be committed to the project: "
                                 + stack.getLastErrorMsg();
                        writeGlobalAppLog("McpServer", "ERROR: " + outError);
                        return false;
                    }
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
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outError) {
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
                if (CommitRecordingCommand::hasSomethingToReport(recordedMidi, recordedFiles, eng)) {
                    // R28 stage 7: this result used to be discarded. Since stage 5 made an
                    // engine-sync failure fatal, CommitRecordingCommand reverts the whole take
                    // and returns false -- so a discarded result meant the performance was
                    // dropped while this tool still answered "success". Read the reason through
                    // UndoStack, which captures it before the command is destroyed (A29-02).
                    if (!stack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedMidi, recordedFiles, &eng), proj)) {
                        outError = "Recording stopped, but the take could not be committed to the project: "
                                 + stack.getLastErrorMsg();
                        writeGlobalAppLog("McpServer", "ERROR: " + outError);
                        return false;
                    }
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
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outError) {
            bool wasRecording = eng.isRecording();
            bool success = stack.executeDirect(std::make_unique<ToggleRecordingCommand>(eng), proj);
            if (success && wasRecording) {
                std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
                eng.stopAudioRecording(recordedFiles);
                std::vector<RecordedMidiNote> recordedMidi;
                eng.stopMidiRecording(recordedMidi);
                if (CommitRecordingCommand::hasSomethingToReport(recordedMidi, recordedFiles, eng)) {
                    // R28 stage 7: this result used to be discarded. Since stage 5 made an
                    // engine-sync failure fatal, CommitRecordingCommand reverts the whole take
                    // and returns false -- so a discarded result meant the performance was
                    // dropped while this tool still answered "success". Read the reason through
                    // UndoStack, which captures it before the command is destroyed (A29-02).
                    if (!stack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedMidi, recordedFiles, &eng), proj)) {
                        outError = "Recording stopped, but the take could not be committed to the project: "
                                 + stack.getLastErrorMsg();
                        writeGlobalAppLog("McpServer", "ERROR: " + outError);
                        return false;
                    }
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
        "Set the time signature. With no start_beat this is the signature the song "
        "begins in; with one, the signature changes at that beat.",
        true,
        makeSchema({
            {"numerator", makeProp("integer", "Beats per bar.")},
            {"denominator", makeProp("integer", "Which note gets the beat: 2, 4, 8 or 16.")},
            {"start_beat", makeProp("number", "Beat the signature starts on. Defaults to 0.")}
        }, {"numerator", "denominator"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& engine, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            int num = static_cast<int>(obj->getProperty("numerator"));
            int den = static_cast<int>(obj->getProperty("denominator"));
            double startBeat = obj->hasProperty("start_beat")
                ? static_cast<double>(obj->getProperty("start_beat")) : 0.0;

            // F32c s3.3: this used to dispatch the SCALAR command, so the agent
            // could only ever describe a song with one signature all the way
            // through -- while the metronome had been reading the MAP since F32.
            // The two numbers on the project are still set for beat 0, because
            // every surface that has not learned the map yet reads them.
            if (!stack.executeCommand(std::make_unique<SetTimeSignatureEventCommand>(startBeat, num, den), proj)) {
                return false;
            }
            if (startBeat <= 0.0) {
                proj.timeSignatureNumerator = num;
                proj.timeSignatureDenominator = den;
            }
            engine.syncProjectGlobalState(proj);
            return true;
        }
    });

    // 6b. add_tempo_event
    mRegistry.push_back({
        "add_tempo_event",
        "Add a tempo event at a beat position with a BPM and curve type.",
        true,
        makeSchema({
            {"start_beat", makeProp("number", "Beat position of the tempo event.")},
            {"bpm", makeProp("number", "Target BPM.")},
            {"curve_type", makeProp("string", "Curve type: 'step' or 'linear_ramp'.")}
        }, {"start_beat", "bpm"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double bpm = static_cast<double>(obj->getProperty("bpm"));
            std::string curveStr = obj->hasProperty("curve_type") ? obj->getProperty("curve_type").toString().toStdString() : "step";
            TempoCurveType curve = tempoCurveTypeFromString(curveStr);
            if (!stack.executeCommand(std::make_unique<AddTempoEventCommand>(startBeat, bpm, curve), proj)) return false;
            // F32c s2: the tempo map only reaches the transport through this call.
            // Without it the agent could add a tempo change, be told it worked, and
            // hear nothing -- the project knew and the engine did not.
            eng.syncProjectGlobalState(proj);
            // N9: a ramp bends toward the NEXT event. With none, nothing bends, and nobody said so.
            const bool hasLaterEvent = std::any_of(proj.tempoMap.events.begin(), proj.tempoMap.events.end(),
                [startBeat](const TempoEvent& e) { return e.startBeat > startBeat; });
            if (curve == TempoCurveType::LinearRamp && !hasLaterEvent)
                stack.setLastResultMessage(stack.getLastResultMessage()
                    + " A ramp bends toward the next tempo event, and there is none yet, so this tempo holds steady.");
            return true;
        }
    });

    // 6b-ii. edit_tempo_event
    mRegistry.push_back({
        "edit_tempo_event",
        "Move a tempo event, change its BPM, or change its curve type. "
        "Anything not supplied keeps the value it has.",
        true,
        makeSchema({
            {"event_id", makeProp("string", "Id of the tempo event, from list_tempo_map.")},
            {"start_beat", makeProp("number", "New beat position.")},
            {"bpm", makeProp("number", "New BPM.")},
            {"curve_type", makeProp("string", "Curve type: 'step' or 'linear_ramp'.")}
        }, {"event_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& resultMsg) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string eventId = obj->getProperty("event_id").toString().toStdString();

            const TempoEvent* found = nullptr;
            for (const auto& ev : proj.tempoMap.events) {
                if (ev.id == eventId) { found = &ev; break; }
            }
            if (found == nullptr) {
                // Naming the ids that DO exist: an agent that guessed an id needs to
                // know what it could have said, not just that it was wrong.
                resultMsg = "No tempo event with id '" + eventId + "'. The project has "
                          + std::to_string(proj.tempoMap.events.size()) + " tempo event(s); "
                          + "list_tempo_map names them.";
                return false;
            }

            double beat = obj->hasProperty("start_beat") ? static_cast<double>(obj->getProperty("start_beat")) : found->startBeat;
            double bpm = obj->hasProperty("bpm") ? static_cast<double>(obj->getProperty("bpm")) : found->bpm;
            TempoCurveType curve = obj->hasProperty("curve_type")
                ? tempoCurveTypeFromString(obj->getProperty("curve_type").toString().toStdString())
                : found->curveType;

            if (!stack.executeCommand(std::make_unique<EditTempoEventCommand>(eventId, beat, bpm, curve), proj)) return false;
            eng.syncProjectGlobalState(proj);
            return true;
        }
    });

    // 6b-iii. delete_tempo_event
    mRegistry.push_back({
        "delete_tempo_event",
        "Remove a tempo event. The tempo before it then carries on through where it was.",
        true,
        makeSchema({
            {"event_id", makeProp("string", "Id of the tempo event, from list_tempo_map.")}
        }, {"event_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& resultMsg) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string eventId = obj->getProperty("event_id").toString().toStdString();
            if (!stack.executeCommand(std::make_unique<DeleteTempoEventCommand>(eventId), proj)) {
                resultMsg = "No tempo event with id '" + eventId + "'. The project has "
                          + std::to_string(proj.tempoMap.events.size()) + " tempo event(s); "
                          + "list_tempo_map names them.";
                return false;
            }
            eng.syncProjectGlobalState(proj);
            return true;
        }
    });

    // 6b-v. set_project_transpose
    mRegistry.push_back({
        "set_project_transpose",
        "Set one offset for the whole song, replacing transposition lane events. Drummer and fixed-pitch tracks stay unchanged.",
        true,
        makeSchema({
            {"semitones", makeProp("integer", "Semitones, -24 to +24.")}
        }, {"semitones"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& resultMsg) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            int semis = static_cast<int>(obj->getProperty("semitones"));
            if (semis < -24 || semis > 24) {
                resultMsg = "Transpose must be between -24 and +24 semitones; asked for "
                          + std::to_string(semis) + ".";
                return false;
            }
            if (!stack.executeCommand(std::make_unique<SetProjectTransposeCommand>(semis), proj)) return false;
            eng.syncProjectGlobalState(proj);
            return true;
        }
    });

    mRegistry.push_back({
        "set_transposition_event", transpositionDescription(), true,
        makeSchema({{"start_beat", makeProp("number", "Nonnegative beat, inclusive boundary.")},
                    {"semitones", makeProp("integer", "Absolute offset from -24 to +24.")}}, {"start_beat", "semitones"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& message) {
            const double amount = static_cast<double>(args["semitones"]);
            if (!std::isfinite(amount) || std::floor(amount) != amount || amount < -24 || amount > 24) {
                message = "Transposition requires whole semitones from -24 to +24."; return false;
            }
            const bool ok = stack.executeCommand(std::make_unique<SetTranspositionEventCommand>(
                static_cast<double>(args["start_beat"]), static_cast<int>(amount)), proj);
            message = ok ? transpositionDescription() : stack.getLastErrorMsg();
            return ok;
        }
    });
    mRegistry.push_back({
        "delete_transposition_event", "Remove the absolute transposition event at a beat.", true,
        makeSchema({{"start_beat", makeProp("number", "Exact event beat.")}}, {"start_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& message) {
            const bool ok = stack.executeCommand(std::make_unique<SetTranspositionEventCommand>(
                static_cast<double>(args["start_beat"]), 0, true), proj);
            message = ok ? transpositionDescription() : stack.getLastErrorMsg();
            return ok;
        }
    });
    mRegistry.push_back({
        "set_track_transpose_follow", "Choose whether pitched material follows song transposition. Drummer tracks never follow.", true,
        makeSchema({{"track_id", makeProp("string", "Track ID.")},
                    {"follow", makeProp("boolean", "False keeps the track at its source pitch.")}}, {"track_id", "follow"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& message) {
            const bool ok = stack.executeCommand(std::make_unique<SetTrackTransposeFollowCommand>(
                args["track_id"].toString().toStdString(), static_cast<bool>(args["follow"])), proj);
            message = ok ? transpositionDescription() : stack.getLastErrorMsg();
            return ok;
        }
    });
    mRegistry.push_back({
        "get_transposition_map", transpositionDescription(), false, makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& message) {
            auto result = serializeTransposition(proj);
            result.getDynamicObject()->setProperty("initial_semitones", proj.transpositionMap.valueAtBeat(0, proj.projectTranspose));
            result.getDynamicObject()->setProperty("legacy_fallback_semitones", proj.projectTranspose);
            result.getDynamicObject()->setProperty("capability", juce::String(transpositionDescription()));
            message = juce::JSON::toString(result).toStdString();
            return true;
        }
    });

    // 6b-iv. add_time_signature_event
    mRegistry.push_back({
        "add_time_signature_event",
        "Change the time signature partway through the song, at a beat. "
        "A change already at that beat is replaced.",
        true,
        makeSchema({
            {"start_beat", makeProp("number", "Beat the new time signature starts on.")},
            {"numerator", makeProp("integer", "Beats per bar.")},
            {"denominator", makeProp("integer", "Which note gets the beat: 4, 8, 2.")}
        }, {"start_beat", "numerator", "denominator"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            int num = static_cast<int>(obj->getProperty("numerator"));
            int den = static_cast<int>(obj->getProperty("denominator"));
            if (!stack.executeCommand(std::make_unique<SetTimeSignatureEventCommand>(startBeat, num, den), proj)) return false;
            eng.syncProjectGlobalState(proj);
            return true;
        }
    });

    // 6c. list_tempo_map
    mRegistry.push_back({
        "list_tempo_map",
        "Retrieve the list of tempo events and time signatures in the project.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& resultMsg) {
            std::string msg = "Tempo Events (" + std::to_string(proj.tempoMap.events.size()) + "):\n";
            for (const auto& te : proj.tempoMap.events) {
                msg += "  id=" + te.id + " beat=" + std::to_string(te.startBeat) + " bpm=" + std::to_string(te.bpm) + " curve=" + tempoCurveTypeToString(te.curveType) + "\n";
            }
            msg += "Time Signature Events (" + std::to_string(proj.timeSignatureMap.events.size()) + "):\n";
            for (const auto& tse : proj.timeSignatureMap.events) {
                msg += "  id=" + tse.id + " beat=" + std::to_string(tse.startBeat) + " " + std::to_string(tse.numerator) + "/" + std::to_string(tse.denominator) + "\n";
            }
            resultMsg = msg;
            return true;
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

    // 8. set_count_in was registered HERE as well, taking `enabled`, and it
    //    shadowed the real one.
    //
    //    F34c s2 deleted it. Dispatch is first-match-wins, and validation runs
    //    against the FIRST registration's schema, so this copy answered every
    //    `set_count_in` call and rejected the bar count as a missing `enabled`.
    //    `SetCountInBarsCommand` therefore had no route from an agent at all.
    //    The survivor is "59c. set_count_in" below: one tool, one schema, and
    //    a bar count of 0 means off -- which is also what the Count-In button
    //    does when it walks round to off, so the two doors cannot disagree
    //    (Rule 21). `SetCountInCommand` still runs; the button calls it.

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

    // 8d. clear_cycle (R30 s1): the agent's Playback > Clear Cycle -- the same
    // command, so a person and an agent remove the bracket identically.
    mRegistry.push_back({
        "clear_cycle",
        "Remove the cycle / loop bracket entirely (cycle playback turns off). One undo step. "
        "To keep the range but stop looping, use set_cycle_enabled false instead.",
        true,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<ClearCycleCommand>(&eng), proj);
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
            // A value nobody asked for is REFUSED BY NAME, not folded into the
            // last branch of a chain.
            //
            // What stood here sent every unrecognised type to Drummer, so
            // "Audio", "synth", "vocal", or a missing type produced a drummer
            // track wearing the right name. Found in Sowily's own 8bar_demo.json,
            // where all five tracks -- including "Lead Vocal" and "Rhythm
            // Guitar" -- are drummers: the song looks right in the track list and
            // the vocal never sings. That is his "one track will simply not be
            // there". The schema has declared this enum all along and nothing
            // enforced it.
            TrackType type;
            if (typeStr == "audio")        { type = TrackType::Audio; }
            else if (typeStr == "midi")    { type = TrackType::Midi; }
            else if (typeStr == "drummer") { type = TrackType::Drummer; }
            else {
                stack.setLastErrorMsg("Refused: '" + typeStr + "' is not a track type. Use 'audio', 'midi', 'drummer' or 'bus'.");
                return false;
            }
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
                juce::DynamicObject::Ptr tkObj = new juce::DynamicObject();
                tkObj->setProperty("take_id", juce::String(tk.takeId));
                tkObj->setProperty("label", juce::String(tk.label));
                std::string srcStr = tk.source == TakeSource::Generated ? "generated" :
                                     (tk.source == TakeSource::Edited ? "edited" : "recorded");
                tkObj->setProperty("source", juce::String(srcStr));
                tkObj->setProperty("is_active", tk.takeId == region->activeTakeId);
                takesArr.add(juce::var(tkObj.get()));
            }
            outResult = juce::JSON::toString(takesArr).toStdString();
            return true;
        }
    });

    // 9e-bis. list_tracks (F33c s3, at Sowily's direction)
    //
    // WHY THIS DID NOT EXIST AND SHOULD HAVE. This server has around 140 tools
    // and, until now, no way for an agent to see what is IN the project. Every
    // tool that acts on a track takes a track_id, and nothing hands one out --
    // so an agent connected to a live window could mute a track only by being
    // told its id by the person sitting in front of it. Found on 2026-09-05
    // while trying to set up Sowily's reference-track comparison for him: the
    // window answered every call and could not answer "what is open?".
    mRegistry.push_back({
        "list_tracks",
        "List every track in the project: id, name, type, volume, mute/solo/arm state, region count and insert count.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            juce::Array<juce::var> arr;
            for (const auto& t : proj.tracks) {
                juce::DynamicObject::Ptr o = new juce::DynamicObject();
                o->setProperty("track_id", juce::String(t.id));
                o->setProperty("name", juce::String(t.name));
                std::string typeStr = t.type == TrackType::Midi ? "midi" :
                                      (t.type == TrackType::Audio ? "audio" : "other");
                o->setProperty("type", juce::String(typeStr));
                o->setProperty("volume_db", t.volumeDb);
                o->setProperty("muted", t.isMuted);
                o->setProperty("soloed", t.isSoloed);
                o->setProperty("armed", t.isArmed);
                o->setProperty("region_count", static_cast<int>(t.regions.size()));
                o->setProperty("insert_count", static_cast<int>(t.inserts.size()));
                arr.add(juce::var(o.get()));
            }
            outResult = juce::JSON::toString(juce::var(arr)).toStdString();
            return true;
        }
    });

    mRegistry.push_back({"add_take_from_region", "Add an imported/recorded audio or MIDI region as another take, retaining both originals.", true,
        makeSchema({{"region_id", makeProp("string", "Target region ID.")}, {"source_region_id", makeProp("string", "Existing source region ID of the same type.")}}, {"region_id", "source_region_id"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string&) {
            engine.previews().stopAll();
            return stack.executeCommand(std::make_unique<AddRegionAsTakeCommand>(args["region_id"].toString().toStdString(),
                args["source_region_id"].toString().toStdString()), song);
        }});
    // F58: same take commands as the region menu; auditions never enter musical history.
    mRegistry.push_back({"rename_take", "Rename one take without changing its source.", true,
        makeSchema({{"region_id", makeProp("string", "Region ID.")}, {"take_id", makeProp("string", "Take ID.")},
                    {"label", makeProp("string", "Name, 1 to 128 bytes.")}}, {"region_id", "take_id", "label"}),
        [](const juce::var& args, ProjectState& song, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<RenameTakeCommand>(args["region_id"].toString().toStdString(),
                args["take_id"].toString().toStdString(), args["label"].toString().toStdString()), song);
        }});
    mRegistry.push_back({"delete_take", "Deliberately remove a take choice, retaining source files and Undo.", true,
        makeSchema({{"region_id", makeProp("string", "Region ID.")}, {"take_id", makeProp("string", "Take ID.")}}, {"region_id", "take_id"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string&) {
            engine.previews().stopAll();
            return stack.executeCommand(std::make_unique<DeleteTakeCommand>(args["region_id"].toString().toStdString(),
                args["take_id"].toString().toStdString(), true), song);
        }});
    mRegistry.push_back({"set_midi_recording_mode", "Replace the capture interval or overdub while retaining originals.", true,
        makeSchema({{"mode", makeEnumProp("string", "Explicit recording mode.", {"replace", "overdub"})}}, {"mode"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string&) {
            const auto mode = args["mode"].toString();
            if (engine.isRecording()) { stack.setLastErrorMsg("Stop recording before changing MIDI recording mode."); return false; }
            if (mode != "replace" && mode != "overdub") { stack.setLastErrorMsg("MIDI mode must be replace or overdub."); return false; }
            return stack.executeCommand(std::make_unique<SetMidiOverdubCommand>(mode == "overdub"), song);
        }});
    mRegistry.push_back({"audition_take", "Hear one bounded take without selecting it. Stop or a song/take change cancels late playback.", false,
        makeSchema({{"region_id", makeProp("string", "Region ID.")}, {"take_id", makeProp("string", "Take ID.")},
                    {"play", makeProp("boolean", "Default true; false renders/measures only.")}}, {"region_id", "take_id"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string& created) {
            if (engine.isRecording()) { stack.setLastErrorMsg("Stop recording before auditioning a take."); return false; }
            AuditionTakeCommand command(args["region_id"].toString().toStdString(), args["take_id"].toString().toStdString(),
                bool(args.getProperty("play", true)) ? &engine.previews() : nullptr);
            return runVersionStoreCommand(command, song, stack, created);
        }});
    mRegistry.push_back({"get_take_status", "Current recording pass and active/finished take choices; read-only.", false,
        makeSchema({}), [](const juce::var&, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string&) {
            juce::DynamicObject::Ptr data = new juce::DynamicObject();
            data->setProperty("recording", engine.isRecording());
            data->setProperty("current_pass", engine.isRecording() ? engine.recordingPassIndex() + 1 : 0);
            data->setProperty("midi_mode", song.midiOverdub ? "overdub" : "replace");
            juce::Array<juce::var> rows;
            for (const auto& track : song.tracks) for (const auto& region : track.regions) {
                juce::DynamicObject::Ptr row = new juce::DynamicObject();
                row->setProperty("region_id", juce::String(region.id));
                row->setProperty("active_take_id", juce::String(region.activeTakeId));
                row->setProperty("finished_takes", static_cast<int>(region.takes.size()));
                row->setProperty("next_action", region.takes.empty() ? "Arm this track, turn Cycle on and record another pass." : "Select or audition a take; splice a chosen phrase.");
                rows.add(juce::var(row.get()));
            }
            data->setProperty("regions", rows);
            stack.setLastResultMessage(juce::JSON::toString(juce::var(data.get())).toStdString()); return true;
        }});

    mRegistry.push_back({"inspect_take_sources", "List protected sources and their take/Undo owners before removing any choice. Never deletes source files.", false,
        makeSchema({}), [](const juce::var&, ProjectState& song, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(juce::JSON::toString(protectedTakeSources(song, stack), true).toStdString()); return true;
        }});
    // 9f. select_take
    mRegistry.push_back({
        "select_take",
        "Select an active take from a region's take stack.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Region ID.")},
            {"take_id", makeProp("string", "Take ID to select as active.")}
        }, {"region_id", "take_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& engine, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            std::string tkId = obj->getProperty("take_id").toString().toStdString();
            engine.previews().stopAll();
            return stack.executeCommand(std::make_unique<SelectTakeCommand>(regId, tkId, true), proj);
        }
    });

    // F48 s1: timing edits. Every one of these runs the same command a person's
    // editor will run (stage 2); `take_id` may be omitted to mean the active take.
    auto timingIds = [](juce::DynamicObject* obj) {
        return std::make_pair(obj->getProperty("region_id").toString().toStdString(),
                              obj->getProperty("take_id").toString().toStdString());
    };
    mRegistry.push_back({
        "add_timing_anchor",
        "Pin a moment of an audio take's recording to a project beat, without changing the recording. "
        "The first anchor on a take also anchors the region's start and end. An anchor placed away from where its moment "
        "sounds moves like move_timing_anchor. Refuses, by name, anchors out of order, "
        "closer than 10 ms, or that would stretch the audio past 0.5x-2x. Returns the new anchor id.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
            {"source_seconds", makeProp("number", "Seconds into the recording FILE (not the song).")},
            {"target_beat", makeProp("number", "Project beat that moment should sound at.")},
            {"pinned", makeProp("boolean", "Optional; a pinned anchor is left alone by quantize. Default false.")}
        }, {"region_id", "source_seconds", "target_beat"}),
        [timingIds](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingIds(obj);
            auto cmd = std::make_unique<AddTimingAnchorCommand>(regionId, takeId,
                static_cast<double>(obj->getProperty("source_seconds")), static_cast<double>(obj->getProperty("target_beat")),
                static_cast<bool>(obj->getProperty("pinned")));
            return stack.executeCommand(std::move(cmd), proj, &outCreatedId);
        }
    });
    mRegistry.push_back({
        "move_timing_anchor",
        "Move a timing anchor to a new project beat; the recording moment it holds stays the same. "
        "The next anchor stays put; if the next one is the region's unpinned END, the end moves with it and the region "
        "grows or shrinks (the rest keeps its speed). The end itself may be moved; the region's start never is.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
            {"anchor_id", makeProp("string", "Anchor ID from add_timing_anchor or list_timing_anchors.")},
            {"target_beat", makeProp("number", "New project beat.")}
        }, {"region_id", "anchor_id", "target_beat"}),
        [timingIds](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingIds(obj);
            return stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>(regionId, takeId,
                obj->getProperty("anchor_id").toString().toStdString(), static_cast<double>(obj->getProperty("target_beat"))), proj);
        }
    });
    mRegistry.push_back({
        "remove_timing_anchor",
        "Remove one timing anchor from a take (not a region edge).",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
            {"anchor_id", makeProp("string", "Anchor ID.")}
        }, {"region_id", "anchor_id"}),
        [timingIds](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingIds(obj);
            return stack.executeCommand(std::make_unique<RemoveTimingAnchorCommand>(regionId, takeId,
                obj->getProperty("anchor_id").toString().toStdString()), proj);
        }
    });
    mRegistry.push_back({
        "set_timing_anchor_pinned",
        "Pin or unpin a timing anchor. A pinned anchor keeps its beat. Pinning the region's END keeps the region's "
        "length, so what follows an edit is squeezed to fit instead. The region's start is always pinned.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
            {"anchor_id", makeProp("string", "Anchor ID.")},
            {"pinned", makeProp("boolean", "true to pin, false to unpin.")}
        }, {"region_id", "anchor_id", "pinned"}),
        [timingIds](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingIds(obj);
            return stack.executeCommand(std::make_unique<SetTimingAnchorPinnedCommand>(regionId, takeId,
                obj->getProperty("anchor_id").toString().toStdString(), static_cast<bool>(obj->getProperty("pinned"))), proj);
        }
    });
    mRegistry.push_back({
        "reset_timing",
        "Remove every timing edit from a take so it plays exactly as recorded, at its own length again. One undo step.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")}
        }, {"region_id"}),
        [timingIds](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingIds(obj);
            return stack.executeCommand(std::make_unique<ResetTimingCommand>(regionId, takeId), proj);
        }
    });
    // F48 s3: the Timing editor's Slower / Faster buttons, for an agent (Sowily's "slow that one part down").
    mRegistry.push_back({
        "set_timing_part_speed",
        "Slow down or speed up ONE PART of an audio take, leaving the rest at its own speed: the part between start_beat "
        "and end_beat (project beats, where they sound now) plays at speed x its current speed, and everything after it "
        "moves later or earlier to make room, so the region grows or shrinks -- up to a pinned anchor, or a pinned region "
        "end, which stays put. One undo step. Refuses, by name, a pinned anchor inside the part and stretches past 0.5x-2x.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Audio region ID.")},
            {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
            {"start_beat", makeProp("number", "Project beat where the part starts.")},
            {"end_beat", makeProp("number", "Project beat where the part ends.")},
            {"speed", makeProp("number", "Relative to how the part plays now: 0.9 = ten percent slower, 1.1 = ten percent faster.")}
        }, {"region_id", "start_beat", "end_beat", "speed"}),
        [timingIds](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            auto [regionId, takeId] = timingIds(obj);
            return stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>(regionId, takeId,
                static_cast<double>(obj->getProperty("start_beat")), static_cast<double>(obj->getProperty("end_beat")),
                static_cast<double>(obj->getProperty("speed"))), proj);
        }
    });
    registerTimingQuantizeTools();
    mRegistry.push_back({"create_loop", "Create an owned user loop from one region. Audio bakes the current sound; MIDI preserves notes for the selected voice. Async, 60 seconds/256 beats, new folder only; song Undo unchanged.", false,
        makeSchema({{"region_id", makeProp("string", "Selected region ID.")}, {"destination", makePathProp("New absolute loop folder.", PathPolicy::kOpaque)},
                    {"author", makeProp("string", "Author name.")}, {"midi", makeProp("boolean", "Keep MIDI rather than render audio; default false.")}}, {"region_id", "destination", "author"}),
        [](const juce::var& args, ProjectState& song, AudioEngine&, UndoStack& stack, std::string& created) {
            if (!juce::File::isAbsolutePath(args["destination"].toString())) {
                stack.setLastErrorMsg("Choose an absolute destination folder for the loop."); return false;
            }
            CreateLoopCommand command(args["region_id"].toString().toStdString(), juce::File(args["destination"].toString()),
                                      args["author"].toString(), bool(args.getProperty("midi", false)));
            return runVersionStoreCommand(command, song, stack, created);
        }});
    mRegistry.push_back({"library_folder", "Register or unregister a user loop folder in the shared browser library. Async; unregister never deletes source files or project media. Song Undo is unchanged.", false,
        makeSchema({{"action", makeProp("string", "register or unregister.")},
                    {"path", makePathProp("Absolute user-folder path.", PathPolicy::kOpaque)}}, {"action", "path"}),
        [](const juce::var& args, ProjectState& song, AudioEngine&, UndoStack& stack, std::string& created) {
            LibraryFolderCommand command(args["action"].toString().toStdString(), args["path"].toString().toStdString());
            return runVersionStoreCommand(command, song, stack, created);
        }});
    addVersionTools(mRegistry, mAliveToken);
    addPatchControlTools(mRegistry);   // F67: list/set
    addPatchControlMapTools(mRegistry);   // F67: map edits, recorded motion
    addArpeggiatorTools(mRegistry);   // F67
    addEffectChainTools(mRegistry);   // F69
    addRigReadTools(mRegistry);       // F70
    addRigEditTools(mRegistry);
    addRigSaveTool(mRegistry);
    addAudioDeviceTools(mRegistry);   // F73
    mRegistry.push_back({"list_library_packs", "Published optional loop packs with stable IDs and availability. Read-only, paged.", false,
        makeSchema({{"offset", makeProp("number", "Offset, default 0.")}, {"limit", makeProp("number", "Page size 1-100.")}}, {}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(juce::JSON::toString(listLibraryPacks(int(args.getProperty("offset", 0)), int(args.getProperty("limit", 24))), true).toStdString()); return true;
        }});
    mRegistry.push_back({"library_pack", "Inspect/install a loop-pack folder, or remove an installed ID. Async shared validator; result_ref reports hashes/decoded contents. Install publishes all-or-nothing. Remove keeps a reinstallable owned copy and never touches source/project media. Song Undo is unchanged.", false,
        makeSchema({{"action", makeProp("string", "inspect, install, update, or remove. Updates require an explicit manifest version and atomically select a validated revision.")},
                    {"target", makePathProp("Absolute pack-folder path for inspect/install; installed ID for remove.", PathPolicy::kOpaque)}}, {"action", "target"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string& created) {
            const auto action = args["action"].toString().toStdString();
            if (action == "remove") engine.previews().stopAll();
            LibraryPackCommand command(action, args["target"].toString().toStdString());
            return runVersionStoreCommand(command, song, stack, created);
        }});
    mRegistry.push_back({"list_instrument_presets", "Installed instrument presets: name, stable ID (asset_id), family, tags, type and whether it is ready. detail=full adds measured trim, sample paths, effects and audition levels (about 10 times longer). Search with query (every word must match name, group, family or a tag) and/or family. Read-only.", false,
        makeSchema({{"offset", makeProp("number", "Zero-based offset.")}, {"limit", makeProp("number", "Page size 1-100.")},
                    {"query", makeProp("string", "Words to find, e.g. \"soft piano\" or \"pizz\". Same search as the Find Instrument window.")},
                    {"family", makeProp("string", "piano, electric_piano, organ, plucked_strings, electric_guitar, bass, bowed_strings, brass, winds, tuned_percussion, synth_lead, synth_pad, or other.")},
                    {"detail", makeProp("string", "Optional: brief (default) or full.")}}, {}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
            const auto detail = args.getProperty("detail", "brief").toString().trim().toLowerCase();
            if (detail != "brief" && detail != "full") { stack.setLastErrorMsg("detail must be brief or full (got \"" + detail.toStdString() + "\")."); return false; }
            auto result = instrumentAuditionCatalog(int(args.getProperty("offset", 0)), int(args.getProperty("limit", 24)),
                                                    args.getProperty("query", "").toString(), args.getProperty("family", "").toString());
            if (result.hasProperty("error")) { stack.setLastErrorMsg(result["error"].toString().toStdString()); return false; }
            if (detail == "brief") briefPresetRows(result);   // R38 N45: ~80 characters a preset, not ~800
            stack.setLastResultMessage(juce::JSON::toString(result, true).toStdString()); return true;
        }});
    // F64 stage 2: the same save the instrument menu's "Save this sound as my patch" runs.
    mRegistry.push_back({"save_track_patch", "Save a MIDI track's sound -- its instrument, envelope, built-in effects in order and level trim -- as the musician's own patch in My Patches. Does not change the song. Returns the preset key (user:<name>) for set_track_instrument. Refuses, naming why: a shipped instrument's name, an existing patch unless overwrite, an external plugin effect, or missing sound files.", false,
        makeSchema({{"track_id", makeProp("string", "Track ID.")}, {"name", makeProp("string", "Patch name, up to 60 letters.")},
                    {"overwrite", makeProp("boolean", "Replace a saved patch with the same name. Default false.")}}, {"track_id", "name"}),
        [](const juce::var& args, ProjectState& song, AudioEngine&, UndoStack& stack, std::string&) {
            const auto* track = findTrack(song, args["track_id"].toString().toStdString());
            if (track == nullptr) { stack.setLastErrorMsg("Track '" + args["track_id"].toString().toStdString() + "' does not exist."); return false; }
            const auto saved = saveTrackAsPatch(*track, song, args["name"].toString().toStdString(), bool(args.getProperty("overwrite", false)));
            if (!saved.ok) { stack.setLastErrorMsg(saved.error); return false; }
            stack.setLastResultMessage(saved.message + " Preset key: " + saved.presetKey + "."); return true;
        }});
    mRegistry.push_back({"audition_loop", "Prepare a loop at a timeline beat using insertion's tempo/key resolver. Job result includes full-phrase levels. play=false measures only; Stop cancels late playback; bypass/reset changes preview only.", false,
        makeSchema({{"asset_id", makeProp("string", "Stable ID from list_loops.")},
                    {"at_beat", makeProp("number", "Landing beat; defaults to the current playhead, as in the GUI.")},
                    {"play", makeProp("boolean", "Play on current output, default true.")},
                    {"bypass", makeProp("boolean", "Bypass measured trim, default false.")}}, {"asset_id"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string& created) {
            const auto library = LoopLibrary::scanAggregate(LoopFolderRegistry::starterFolder(), LoopFolderRegistry::libraryFolders());
            const auto* asset = library.findByAssetId(args["asset_id"].toString().toStdString());
            if (!asset || !asset->available) { stack.setLastErrorMsg("Loop ID is missing or unavailable."); return false; }
            const bool play = bool(args.getProperty("play", true));
            AuditionLoopCommand command(juce::File(asset->absolutePath), double(args.getProperty("at_beat", engine.getPlayheadBeats())),
                play ? engine.previews().outputRate() : 44100, bool(args.getProperty("bypass", false)), play ? &engine.previews() : nullptr);
            return runVersionStoreCommand(command, song, stack, created);
        }});
    mRegistry.push_back({"audition_instrument", "Prepare a three-register/three-velocity instrument phrase without editing the song. Returns job ID; result_ref contains measured trim and note/release levels. play=true sends it to the shared output; inspect get_engine_status for active preview. Stop cancels late playback. bypass=true removes correction but retains the -9 dB audition fader; false resets measured level.", false,
        makeSchema({{"preset", makeProp("string", "Preset name or preset: ID from list_instrument_presets.")},
                    {"play", makeProp("boolean", "Play through the current audio output (default true). False measures only.")},
                    {"bypass", makeProp("boolean", "Bypass measured preview trim (default false).")}}, {"preset"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string& created) {
            auto preset = args["preset"].toString();
            if (preset.startsWith("preset:")) preset = preset.substring(7);
            else if (preset.startsWith("sfz:")) preset = preset.substring(4);
            const bool play = bool(args.getProperty("play", true));
            const int rate = play ? engine.previews().outputRate() : 44100;
            AuditionInstrumentCommand command(preset.toStdString(), rate, bool(args.getProperty("bypass", false)), {}, play ? &engine.previews() : nullptr);
            return runVersionStoreCommand(command, song, stack, created);
        }});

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
            {"file_path", makePathProp("Absolute path to the audio file.", PathPolicy::kInProject)},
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
            
            if (!stack.executeCommand(std::make_unique<ImportAudioFileCommand>(trackId, resolvedFile.getFullPathName().toStdString(), startBeat, regionId, loopOriginalBpm, loopBpmPolicy), proj, &outCreatedId))
                return false;
            measureTempoIfUnknown(proj, stack, outCreatedId, loopBpmPolicy);
            return true;
        }
    });

    // R22 s2 rule 4/5: the repair path, reachable from the agent as well as the
    // File menu, and undoable from both.
    mRegistry.push_back({
        "relink_asset",
        "Repair audio references this project cannot find. Point at the moved FILE, or at the FOLDER the files moved to -- a folder repairs every missing file found inside it.",
        true,
        makeSchema({
            {"path", makePathProp("The moved file, or the folder the missing files now live in.", PathPolicy::kAnywhere)}
        }, {"path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("path").toString().toStdString();
            bool ok = stack.executeCommand(std::make_unique<RelinkAssetCommand>(path), proj);
            if (ok) syncEngineTracks(proj, eng);
            return ok;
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
            {"file_path", makePathProp("Absolute path to the MIDI file.", PathPolicy::kInProject)},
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

    // R39: a whole exported stems folder at once, on one clock. The folder follows the same rule as import_audio_file
    // and import_midi_file (inside the song's own folder); a folder anywhere else is the person's to bring in.
    mRegistry.push_back({
        "import_stems_folder",
        "Import a stems folder: the audio and MIDI files one music service exported together for one song. They share "
        "one clock, so everything lands at beat 0: the song takes the MIDI files' tempo map, MIDI tracks of the same "
        "instrument merge into one MUTED track (the notes are for reading; the recordings play), and each recording "
        "plays at its own speed. Only into an EMPTY song (new_project first); files that disagree on the tempo are "
        "refused by name. preview (the default) changes nothing and says what would happen; preview=false imports as "
        "one Undo step. The folder must be inside the song's own folder; for a folder anywhere else, ask the person "
        "to use File > Import a Stems Folder... in Tocco. Reply under 1 KB.",
        true,
        makeSchema({
            {"folder", makePathProp("Absolute path to the stems folder, inside the song's own folder.", PathPolicy::kInProject)},
            {"preview", makeProp("boolean", "true (default): change nothing, say what would happen. false: import.")}
        }, {"folder"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            const std::string folderPath = obj->getProperty("folder").toString().toStdString();
            juce::File folder;
            if (!isPathSafe(folderPath, proj, folder, false)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + folderPath + "'. An AI may "
                    "read a stems folder only inside the song's own folder; ask the person to use File > Import a Stems Folder... for this one.");
                return false;
            }
            const bool preview = !obj->hasProperty("preview") || static_cast<bool>(obj->getProperty("preview"));
            if (preview) {
                const auto plan = stems_folder::previewPlan(proj, folder);
                if (!plan.refusal.empty()) { stack.setLastErrorMsg(plan.refusal); return false; }
                stack.setLastResultMessage(stems_folder::aiReply(stems_folder::describe(plan), true));
                return true;
            }
            if (!stack.executeCommand(std::make_unique<stems_folder::ImportStemsFolderCommand>(folder.getFullPathName().toStdString(), &eng), proj))
                return false;
            stack.setLastResultMessage(stems_folder::aiReply(stack.getLastResultMessage(), false));
            return true;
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
        "Quantize note onsets; optional note_ids limits the edit, and quantize_ends explicitly changes lengths.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "MIDI region ID.")},
            {"grid_beats", makeProp("number", "Grid division in beats (e.g., 0.25 for 1/16 note, 1.0 for 1/4 note).")},
            {"note_ids", makeArrayProp("string", "Optional note IDs; omitted or empty means all notes in this region.")},
            {"quantize_ends", makeProp("boolean", "Also quantize note ends. Default false preserves lengths.")}
        }, {"region_id", "grid_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            double grid = static_cast<double>(obj->getProperty("grid_beats"));
            std::vector<std::string> ids;
            if (auto* values = obj->getProperty("note_ids").getArray())
                for (const auto& value : *values) ids.push_back(value.toString().toStdString());
            const bool ends = static_cast<bool>(obj->getProperty("quantize_ends"));
            return stack.executeCommand(std::make_unique<QuantizeMidiRegionCommand>(regionId, grid,
                1.0f, 0.0f, ends, std::move(ids)), proj);
        }
    });

    mRegistry.push_back({
        "transpose_midi_region",
        "Transpose notes in a region by a semitone offset; optional note_ids limits the edit.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "MIDI region ID.")},
            {"semitones", makeProp("integer", "Semitone offset (positive or negative integer).")},
            {"note_ids", makeArrayProp("string", "Optional note IDs; omitted or empty means all notes in this region.")}
        }, {"region_id", "semitones"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            int semitones = static_cast<int>(obj->getProperty("semitones"));
            std::vector<std::string> ids;
            if (auto* values = obj->getProperty("note_ids").getArray())
                for (const auto& value : *values) ids.push_back(value.toString().toStdString());
            return stack.executeCommand(std::make_unique<TransposeMidiRegionCommand>(regionId, semitones, std::move(ids)), proj);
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
        "set_timing_window",
        "Choose the timing-map renderer window: standard 120 ms for sustained material or shorter 100 ms. "
        "Both are phase-vocoder presets; percussion can smear and dense sustained sound can warble. Audition before keeping.",
        true,
        makeSchema({{"region_id", makeProp("string", "Audio region ID.")},
                    {"short_window", makeProp("boolean", "Use the shorter existing preset.")}},
                   {"region_id", "short_window"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj || !obj->getProperty("short_window").isBool()) return false;
            return stack.executeCommand(std::make_unique<SetTimingWindowCommand>(
                obj->getProperty("region_id").toString().toStdString(), static_cast<bool>(obj->getProperty("short_window"))), proj);
        }
    });

    mRegistry.push_back({
        "set_region_reverse",
        "Reverse the region's selected source window before timing and pitch fitting. Original audio is preserved.",
        true,
        makeSchema({{"region_id", makeProp("string", "Audio region ID.")},
                    {"reversed", makeProp("boolean", "Whether the source window plays backwards.")}},
                   {"region_id", "reversed"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj || !obj->getProperty("reversed").isBool()) return false;
            return stack.executeCommand(std::make_unique<SetRegionReverseCommand>(
                obj->getProperty("region_id").toString().toStdString(), static_cast<bool>(obj->getProperty("reversed"))), proj);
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

    // F57 s1: mono/stereo input and input monitoring, the same commands the
    // track header runs.
    mRegistry.push_back({
        "set_track_input_width",
        "Record an audio track from one input (1 = mono) or from its input and the next one as a stereo pair (2). Shapes the next take; existing takes are untouched.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Audio track ID.")},
            {"channels", makeProp("integer", "1 = mono, 2 = stereo pair starting at the track's input.")}
        }, {"track_id", "channels"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            int channels = static_cast<int>(obj->getProperty("channels"));
            return stack.executeCommand(std::make_unique<SetTrackInputWidthCommand>(trackId, channels), proj);
        }
    });

    mRegistry.push_back({
        "set_track_midi_channel",
        "Choose which MIDI channel a MIDI or drummer track listens to while armed: 0 = any channel, 1-16 = only that channel. Lets two armed tracks take two parts from one keyboard or two keyboards.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "MIDI or drummer track ID.")},
            {"channel", makeProp("integer", "0 = any channel, 1-16 = that channel only.")}
        }, {"track_id", "channel"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            int channel = static_cast<int>(obj->getProperty("channel"));
            return stack.executeCommand(std::make_unique<SetTrackMidiChannelCommand>(trackId, channel), proj);
        }
    });

    mRegistry.push_back({
        "set_track_monitor",
        "Turn input monitoring on or off for an audio track: whether its armed input is heard through the output while recording. Separate from arming.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Audio track ID.")},
            {"monitor", makeProp("boolean", "true = hear the input while armed; false = record without hearing it.")}
        }, {"track_id", "monitor"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            bool monitor = static_cast<bool>(obj->getProperty("monitor"));
            return stack.executeCommand(std::make_unique<SetTrackMonitorCommand>(trackId, monitor), proj);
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
    // F59 s1: the agent door to Alt + edge drag. Same command, same limits.
    mRegistry.push_back({
        "stretch_region", "Change how long a region takes to play its material (time stretch, pitch kept), "
        "by giving its new start and end beats; the edge you do not move stays put. Trim changes which "
        "material plays instead. Works between 0.25x and 4x; refuses looped, comp and timing-edited regions.",
        true,
        makeSchema({{"region_id", makeProp("string", "Region ID.")},
                    {"start_beat", makeProp("number", "New start beat.")},
                    {"end_beat", makeProp("number", "New end beat.")}},
                   {"region_id", "start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<StretchRegionCommand>(
                args.getProperty("region_id", "").toString().toStdString(),
                static_cast<double>(args.getProperty("start_beat", 0.0)),
                static_cast<double>(args.getProperty("end_beat", 0.0))), proj);
        }
    });
    // F59 s1: the same lock the track header's "Lock Edits" sets. UndoStack refuses
    // any edit that would change a locked track, whichever route asked.
    mRegistry.push_back({
        "set_track_edit_lock",
        "Lock or unlock a track's arrangement. A locked track refuses every edit to its regions, notes "
        "and automation (from the GUI and from agents alike) but still plays and keeps mixer controls. "
        "Not freeze.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID.")},
            {"locked", makeProp("boolean", "true to lock, false to unlock.")}
        }, {"track_id", "locked"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            const auto trackId = obj->getProperty("track_id").toString().toStdString();
            const bool locked = static_cast<bool>(obj->getProperty("locked"));
            return stack.executeCommand(std::make_unique<SetTrackEditLockCommand>(trackId, locked), proj);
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
            {"plugin_path", makePathProp("Optional VST3 instrument plugin path/identifier.", PathPolicy::kOpaque)},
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
                // N7: passing only attack replaced a sampled flute with the plain synth and emptied its
                // sfz_path. Replacing an instrument must be asked for, so wave_shape is that request.
                const Track* current = findTrack(proj, trackId);
                if (current != nullptr && !current->sfzPath.empty() && !obj->hasProperty("wave_shape")) {
                    stack.setLastErrorMsg("This track plays a sampled instrument, and attack, decay, sustain and release "
                                          "belong to the built-in synth. Nothing was changed. To replace the instrument with "
                                          "the synth, also pass wave_shape.");
                    return false;
                }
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
            {"effect_type", makeEnumProp("string", "Effect type.", {"EQ", "Compressor", "Reverb", "Delay", "Chorus", "Limiter", "AmpSim", "Pedalboard", "Gate", "DeEsser", "Saturation", "StereoWidth", "PitchShift", "ModulationDelay", "vst_plugin"})},
            {"parameters", makeProp("object", "Optional initial parameters.")},
            {"plugin_path", makePathProp("Optional VST3 plugin path.", PathPolicy::kOpaque)},
            {"plugin_name", makeProp("string", "Optional VST3 plugin name.")},
            {"is_instrument", makeProp("boolean", "Optional VST3 instrument flag.")},
            {"state_base64", makeProp("string", "Optional VST3 base64 state chunk.")}
        }, {"track_id", "effect_id", "effect_type"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return parseAddInsertEffect(args, eng, proj, stack);
        }
    });

    // 28b. add_master_insert
    //
    // F33c s1 rule 6: there were TWO registrations of this name -- this one and a
    // second at the bottom of the file requiring "plugin_name". Dispatch is
    // first-match-wins, and validateAndCleanArgs validates against whichever
    // registration matched, so every call written against the second schema was
    // refused with "Missing required argument" and the second registration could
    // never run. The second is deleted; this one accepts what either schema asked
    // for, because an agent that reads a stale doc should still be understood.
    mRegistry.push_back({
        "add_master_insert",
        "Add a built-in insert effect (EQ, Compressor, Reverb, Delay, Chorus, Limiter) to the master bus. "
        "The master chain runs built-in effects only; VST plugins go on a track.",
        true,
        makeSchema({
            {"effect_type", makeEnumProp("string", "Effect type.", {"EQ", "Compressor", "Reverb", "Delay", "Chorus", "Limiter", "AmpSim", "Pedalboard", "Gate", "DeEsser", "Saturation", "StereoWidth", "PitchShift", "ModulationDelay"})},
            {"type", makeProp("string", "Alias for effect_type.")},
            {"plugin_name", makeProp("string", "Alias for effect_type, e.g. \"Limiter\".")},
            {"effect_id", makeProp("string", "Optional effect ID.")},
            {"parameters", makeProp("object", "Optional initial parameters.")}
        }, {}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            return parseAddMasterInsert(args, eng, proj, stack, outCreatedId);
        }
    });

    // 28b-2. apply_master_preset (F33c s1 rule 5)
    mRegistry.push_back({
        "apply_master_preset",
        "Replace the master bus insert chain with a saved master preset from assets/channel_strips "
        "(for example 'master_gentle_glue'). Undoable; the previous chain comes back.",
        true,
        makeSchema({
            {"preset_name", makeProp("string", "Preset file name without .json, or a full path.")},
            {"name", makeProp("string", "Alias for preset_name.")}
        }, {}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            juce::String presetName = obj->getProperty("preset_name").toString();
            if (presetName.isEmpty()) presetName = obj->getProperty("name").toString();
            if (presetName.isEmpty()) return false;
            return stack.executeCommand(
                std::make_unique<ApplyMasterPresetCommand>(eng, presetName.toStdString()), proj);
        }
    });

    // 28c. set_monitor_dim
    mRegistry.push_back({
        "set_monitor_dim",
        "Set master monitor dim (-20 dB monitor gain reduction). Does not alter render_to_file output.",
        true,
        makeSchema({
            {"dimmed", makeProp("boolean", "True to enable dim, false to disable.")}
        }, {"dimmed"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool dimmed = static_cast<bool>(obj->getProperty("dimmed"));
            // F33c s3 rule 2: this used to build SetMonitorDimCommand, a second
            // dim command that wrote the field and never told the engine. The
            // Dim button has always used SetMasterDimCommand; now so does the
            // agent, so the two cannot mean different things (Rule 21).
            return stack.executeCommand(std::make_unique<SetMasterDimCommand>(eng, dimmed), proj);
        }
    });

    // 28d. set_monitor_mono
    mRegistry.push_back({
        "set_monitor_mono",
        "Set master monitor mono summing. Does not alter render_to_file output.",
        true,
        makeSchema({
            {"mono", makeProp("boolean", "True to enable mono summing, false to disable.")}
        }, {"mono"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool mono = static_cast<bool>(obj->getProperty("mono"));
            return stack.executeCommand(std::make_unique<SetMonitorMonoCommand>(eng, mono), proj);
        }
    });

    // 28e. reset_master_clip
    mRegistry.push_back({
        "reset_master_clip",
        "Reset the latched master output clip indicator.",
        true,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeDirect(std::make_unique<ResetMasterClipCommand>(eng), proj);
        }
    });

    // 28f. import_reference_track
    mRegistry.push_back({
        "import_reference_track",
        "Import an audio file as a Reference Track for loudness-matched mix comparison.",
        true,
        makeSchema({
            {"file_path", makePathProp("Path to reference audio file.", PathPolicy::kInProject)}
        }, {"file_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("file_path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(path, proj, resolvedFile, true)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Reference track file path is outside project root: '" + path + "'.");
                return false;
            }
            return stack.executeCommand(std::make_unique<ImportReferenceTrackCommand>(eng, resolvedFile.getFullPathName().toStdString()), proj);
        }
    });

    // 28g. set_reference_track_active
    mRegistry.push_back({
        "set_reference_track_active",
        "Toggle A/B listening between the active mix and the imported reference track.",
        true,
        makeSchema({
            {"active", makeProp("boolean", "True to listen to reference track, false for active mix.")}
        }, {"active"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool active = static_cast<bool>(obj->getProperty("active"));
            return stack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(eng, active), proj);
        }
    });

    // 28h. set_reference_track_gain
    mRegistry.push_back({
        "set_reference_track_gain",
        "Set volume gain in dB for the reference track.",
        true,
        makeSchema({
            {"gain_db", makeProp("number", "Gain adjustment in dB.")}
        }, {"gain_db"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            float gainDb = static_cast<float>(static_cast<double>(obj->getProperty("gain_db")));
            return stack.executeCommand(std::make_unique<SetReferenceTrackGainCommand>(eng, gainDb), proj);
        }
    });

    // 28i. match_reference_loudness
    mRegistry.push_back({
        "match_reference_loudness",
        "Automatically match reference track gain to the active mix's integrated loudness.",
        true,
        makeSchema({
            {"start_beat", makeProp("number", "Optional start beat (default 0.0).")},
            {"end_beat", makeProp("number", "Optional end beat (default 16.0).")}
        }, {}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            double startBeat = (obj && obj->hasProperty("start_beat")) ? static_cast<double>(obj->getProperty("start_beat")) : 0.0;
            double endBeat = (obj && obj->hasProperty("end_beat")) ? static_cast<double>(obj->getProperty("end_beat")) : 16.0;
            return stack.executeCommand(std::make_unique<MatchReferenceLoudnessCommand>(eng, startBeat, endBeat), proj);
        }
    });

    // 28j. get_master_loudness
    mRegistry.push_back({
        "get_master_loudness",
        "Get honest loudness over a beat range on the master: ITU-R BS.1770-4 integrated LUFS "
        "(absent, with a reason, when it could not be measured), 4x oversampled true peak in dBTP, "
        "plus unweighted RMS and sample peak in dBFS. Every figure carries its unit and its method.",
        false,
        makeSchema({
            {"start_beat", makeProp("number", "Start beat position.")},
            {"end_beat", makeProp("number", "End beat position.")}
        }, {"start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));

            RenderRangeToBufferCommand renderCmd(startBeat, endBeat, 44100);
            if (!renderCmd.execute(proj)) {
                stack.setLastErrorMsg(renderCmd.getErrorMessage());
                return false;
            }
            AudioMeasurements m = AudioMeasurementCalculator::compute(renderCmd.getBuffer(), 44100, endBeat - startBeat);
            outResult = m.toJsonString();
            return true;
        }
    });

    // 28k. set_ducking
    mRegistry.push_back({
        "set_ducking",
        "Set ducking mode on a track: make it the source that ducks the other tracks, "
        "or duck it under the source. One control does both.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"is_duck_source", makeProp("boolean", "True if track is the duck source (leader).")},
            {"is_ducked", makeProp("boolean", "True if track is ducked when source plays.")},
            {"duck_source_track_id", makeProp("string", "Optional explicit duck source track ID.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            bool isDuckSource = obj->hasProperty("is_duck_source") ? static_cast<bool>(obj->getProperty("is_duck_source")) : false;
            bool isDucked = obj->hasProperty("is_ducked") ? static_cast<bool>(obj->getProperty("is_ducked")) : false;
            std::string sourceId = obj->hasProperty("duck_source_track_id") ? obj->getProperty("duck_source_track_id").toString().toStdString() : "";
            // F33c s2: the constructor's order is (isDucked, isDuckSource). This
            // call handed it the two the other way round, so an agent asking for
            // a duck SOURCE got a track marked DUCKED, and serializeProject wrote
            // that inversion into the saved file.
            return stack.executeCommand(std::make_unique<SetDuckingCommand>(eng, trackId, isDucked, isDuckSource, sourceId), proj);
        }
    });

    // 28l. set_sidechain_source
    mRegistry.push_back({
        "set_sidechain_source",
        "Set a sidechain source track for a compressor insert effect.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID (or 'master').")},
            {"insert_index", makeProp("integer", "0-based insert index of the compressor.")},
            {"sidechain_track_id", makeProp("string", "Sidechain source track ID, or 'none'/'self' to disable.")}
        }, {"track_id", "insert_index", "sidechain_track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            int insertIndex = static_cast<int>(obj->getProperty("insert_index"));
            std::string sidechainTrackId = obj->getProperty("sidechain_track_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetSidechainSourceCommand>(eng, trackId, insertIndex, sidechainTrackId), proj);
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
        "Clear current project and create a new project state. With unsaved changes it refuses unless unsaved='discard'.",
        true,
        makeSchema({
            {"unsaved", makeProp("string", "'refuse' (default) or 'discard' (the old song stays one Undo away).")}
        }, {}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& out) {
            if (!leavingUnsavedSongAllowed(args, stack, "new_project", out)) return false;
            const std::string leaving = proj.projectId;
            bool success = stack.executeCommand(std::make_unique<NewProjectCommand>(), proj);
            if (success) {
                retireSongBeingLeft(leaving, eng, "Pending result cancelled because the agent started a new song");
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
            {"path", makePathProp("Target file path.", PathPolicy::kAnywhere)}
        }, {"path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("path").toString().toStdString();
            juce::File resolvedFile;
            if (!mayWriteSongFile(path, proj, resolvedFile)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            bool success = stack.executeDirect(std::make_unique<SaveProjectCommand>(resolvedFile.getFullPathName().toStdString(), &stack, nullptr, &eng), proj);
            if (success) {
                eng.syncProjectGlobalState(proj);
                // R33 live walk: the song is saved, so the window must not ask "save changes?"
                // on quit as if it were not (File > Save clears the same flag).
                stack.setHasUnsavedChanges(false);
            }
            return success;
        }
    });

    // freeze_track
    mRegistry.push_back({
        "freeze_track",
        "Freeze a track, rendering its inserts and instruments to a frozen audio file and disabling plugin processing.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID to freeze.")}
        }, {"track_id"}),
        [this](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& err) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            if (!findTrack(proj, trackId)) {
                err = "Freeze track does not exist: " + trackId;
                return false;
            }
            ProjectState source = proj;
            auto completed = std::make_shared<FreezeRenderResult>();
            std::weak_ptr<std::atomic<bool>> alive = mAliveToken;
            ProjectState* targetProject = &proj;
            AudioEngine* targetEngine = &eng;
            UndoStack* targetStack = &stack;
            if (proj.projectId.empty()) proj.projectId = juce::Uuid().toString().toStdString();
            ProjectJobContext context{proj.projectId, 0, stack.getVersion(), {trackId},
                                      juce::Uuid().toString().toStdString()};
            const auto jobId = JobQueue::getSharedJobQueue().enqueue(
                "freeze_track", "Freeze Track", 60,
                [source, trackId, completed](std::function<bool()> cancelled,
                                             std::function<void(float)> progress,
                                             std::string& jobError,
                                             std::string& resultRef) {
                    *completed = OfflineRenderService::renderFreezeGeneration(
                        source, trackId, std::move(cancelled), std::move(progress));
                    if (!completed->success) {
                        jobError = completed->errorMessage;
                        return false;
                    }
                    resultRef = completed->filePath;
                    return true;
                },
                [alive, targetProject, targetEngine, targetStack, completed, context, trackId](const Job& job) {
                    auto token = alive.lock();
                    if (!token || !token->load() || job.status != JobStatus::Done
                        || !completed->success) return;
                    std::string reason;
                    if (!JobQueue::getSharedJobQueue().claimProjectCompletion(
                            job.jobId, targetProject->projectId, 0, targetStack->getVersion(),
                            context.affectedIds, reason)) {
                        juce::File(completed->filePath).deleteFile();
                        return;
                    }
                    targetStack->executeCommand(std::make_unique<FreezeTrackCommand>(
                        *targetEngine, trackId, *completed), *targetProject);
                }, "", nullptr, context);
            if (jobId.empty()) { err = "Track freeze could not be queued"; return false; }
            // R33 #6: "Command executed successfully" claimed a freeze that had only been
            // queued. Say what really happened and hand back the job to follow.
            err = jobId;
            stack.setLastResultMessage("Freezing track " + trackId + " in the background as job " + jobId
                + ". It is frozen only when get_job (job_id) says done; until then is_frozen stays false. "
                  "Any edit to the song before then cancels the freeze (the job then says stale).");
            return true;
        }
    });

    // unfreeze_track
    mRegistry.push_back({
        "unfreeze_track",
        "Unfreeze a track, restoring live plugin processing and synth/sampler execution.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID to unfreeze.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<UnfreezeTrackCommand>(eng, trackId), proj);
        }
    });

    // export_stems
    mRegistry.push_back({
        "export_stems",
        "Export individual track stems to audio files in a target directory.",
        true,
        makeSchema({
            {"destination_folder", makePathProp("Destination folder path for stem files.", PathPolicy::kDestination)},
            {"format", makeProp("string", "Audio format: wav, aiff, mp3 or m4a (AAC). Defaults to 'wav'. list_export_formats gives every allowed rate/depth/bitrate.")},
            {"sample_rate", makeProp("number", "Sample rate in Hz. Defaults to 44100.")},
            {"bit_depth", makeProp("number", "Bit depth for wav/aiff. Defaults to 16.")},
            {"bitrate_kbps", makeProp("number", "Bitrate in kbps for mp3/m4a. Defaults to 192.")},
            {"include_master_chain", makeProp("boolean", "Include master bus processing in stems. Defaults to false.")},
            {"start_beat", makeProp("number", "Start beat of export range (default 0).")},
            {"end_beat", makeProp("number", "End beat of export range (default: the end of the song).")}
        }, {"destination_folder"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string destDir = obj->getProperty("destination_folder").toString().toStdString();
            std::string format = obj->hasProperty("format") ? obj->getProperty("format").toString().toStdString() : "wav";
            int sampleRate = obj->hasProperty("sample_rate") ? static_cast<int>(obj->getProperty("sample_rate")) : 44100;
            int bitDepth = obj->hasProperty("bit_depth") ? static_cast<int>(obj->getProperty("bit_depth")) : 16;
            int bitrate = obj->hasProperty("bitrate_kbps") ? static_cast<int>(obj->getProperty("bitrate_kbps")) : 192;
            bool masterChain = obj->hasProperty("include_master_chain") ? static_cast<bool>(obj->getProperty("include_master_chain")) : false;
            double startBeat = obj->hasProperty("start_beat") ? static_cast<double>(obj->getProperty("start_beat")) : 0.0;
            // F72: the default range is the whole song (it was 4 beats, so an agent asking for
            // "the stems" got the first bar).
            double endBeat = obj->hasProperty("end_beat") ? static_cast<double>(obj->getProperty("end_beat")) : getLastRegionEnd(proj);
            auto cmd = std::make_shared<ExportStemsCommand>(destDir, startBeat, endBeat, sampleRate, bitDepth, format, bitrate, masterChain);
            outCreatedId = enqueueExternalOutputJob("export_stems", "Export Stems", proj,
                [cmd](ProjectState& song, auto cancelled, auto progress, std::string& error, std::string& resultRef) {
                    const bool ok = cmd->execute(song, cancelled, progress);
                    if (!ok) error = cmd->getErrorMessage();
                    else resultRef = juce::JSON::toString(stringList(cmd->getExportedFiles()), true).toStdString();
                    return ok;
                });
            if (outCreatedId.empty()) stack.setLastErrorMsg("The stem export could not be queued.");
            return !outCreatedId.empty();
        }
    });

    mRegistry.push_back({"search_help", "Search the same offline help shown by F1. Read-only; all query words must match.", false,
        makeSchema({{"query", makeProp("string", "Search words, up to 256 characters; empty lists all help.")}}, {}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(helpWithManual(args.getProperty("query", "").toString()).toStdString());
            return true;
        }});
    mRegistry.push_back({"list_project_templates", "Installed project templates and their musical contents. Read-only, paged.", false,
        makeSchema({{"offset", makeProp("integer", "Offset, default 0.")}, {"limit", makeProp("integer", "Page size 1-100.")}}, {}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
            juce::Array<juce::var> rows; const auto entries = listProjectTemplates();
            const int offset = std::max(0, int(args.getProperty("offset", 0)));
            const int limit = juce::jlimit(1, 100, int(args.getProperty("limit", 24)));
            for (int i = offset; i < std::min(int(entries.size()), offset + limit); ++i) {
                juce::DynamicObject::Ptr row = new juce::DynamicObject(); const auto& entry = entries[size_t(i)];
                row->setProperty("id", juce::String(entry.id)); row->setProperty("name", juce::String(entry.displayName));
                row->setProperty("summary", juce::String(entry.summary)); row->setProperty("available", true);
                row->setProperty("plays_on_its_own", entry.playsOnItsOwn); rows.add(juce::var(row.get()));
            }
            if (entries.empty()) { stack.setLastErrorMsg("No installed project templates are available."); return false; }
            juce::DynamicObject::Ptr result = new juce::DynamicObject();
            result->setProperty("items", rows); result->setProperty("total", int(entries.size()));
            stack.setLastResultMessage(juce::JSON::toString(juce::var(result.get()), true).toStdString()); return true;
        }});
    mRegistry.push_back({"new_from_template", "Replace the song with an unsaved copy of an installed template. Same LoadProjectCommand as the GUI; installed files are unchanged.", true,
        makeSchema({{"template_id", makeProp("string", "Exact installed template ID from list_project_templates; may contain spaces.")}}, {"template_id"}),
        [](const juce::var& args, ProjectState& song, AudioEngine& engine, UndoStack& stack, std::string&) {
            const auto id = args["template_id"].toString().toStdString();
            for (const auto& entry : listProjectTemplates()) if (entry.id == id) {
                const std::string leaving = song.projectId;
                const bool ok = stack.executeCommand(std::make_unique<LoadProjectCommand>(entry.filePath, &engine, true), song);
                if (ok) { retireSongBeingLeft(leaving, engine, "Pending result cancelled because the agent replaced the song with a template");
                    engine.syncProjectGlobalState(song);
                    syncEngineTracks(song, engine); syncEngineMidiNotes(song, engine); }
                return ok;
            }
            stack.setLastErrorMsg("Installed template is unavailable: " + id); return false;
        }});

    // 33. load_project
    mRegistry.push_back({
        "load_project",
        "Load project state from file. With unsaved changes it refuses unless unsaved='discard'.",
        true,
        makeSchema({
            {"path", makePathProp("Project file path.", PathPolicy::kAnywhere)},
            {"disable_plugins", makeProp("boolean", "Recover with plugin slots inactive, retaining their state for this session.")},
            {"unsaved", makeProp("string", "'refuse' (default) or 'discard' (the old song stays one Undo away).")}
        }, {"path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& out) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("path").toString().toStdString();
            juce::File resolvedFile;
            if (!isPathSafe(path, proj, resolvedFile, true)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            if (!leavingUnsavedSongAllowed(args, stack, "load_project", out)) return false;
            const std::string leaving = proj.projectId;
            bool success = stack.executeCommand(std::make_unique<LoadProjectCommand>(resolvedFile.getFullPathName().toStdString(), &eng,
                false, static_cast<bool>(obj->getProperty("disable_plugins"))), proj);
            if (success) {
                retireSongBeingLeft(leaving, eng, "Pending result cancelled because the agent opened another song");
                // The same Generated audio cleanup the person's File > Open runs; its sentence rides in the result.
                const std::string tidied = tidyGeneratedAudioOfOpenedSong(proj, stack, JobQueue::getSharedJobQueue());
                if (!tidied.empty())
                    stack.setLastResultMessage(stack.getLastResultMessage().empty() ? tidied : stack.getLastResultMessage() + " " + tidied);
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
        "Render project audio offline to a WAV file. Runs as a background job, like File > Export: the reply "
        "comes at once with created_id = job id; the file exists when get_job says 'done' (Cancel is in the Jobs drawer).",
        true,
        makeSchema({
            {"file_path", makePathProp("Output audio file path; its ending must match the format.", PathPolicy::kInProject)},
            {"start_beat", makeProp("number", "Timeline start beat.")},
            {"end_beat", makeProp("number", "Timeline end beat.")},
            {"sample_rate", makeProp("integer", "Optional sample rate (default 44100).")},
            {"bit_depth", makeProp("integer", "Optional bit depth for wav/aiff (default 16).")},
            {"format", makeProp("string", "Optional: wav (default), aiff, mp3 or m4a. See list_export_formats.")},
            {"bitrate_kbps", makeProp("integer", "Optional bitrate for mp3/m4a (default 192).")}
        }, {"file_path", "start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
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
            // F53 s4, DECIDED by Sowily 2026-09-29: an agent export takes the GUI's route --
            // a job. Rendering here, before replying, held the message thread (a 5-minute
            // song froze the window past the agent's 5 s limit). The song is COPIED into
            // the job, so edits made meanwhile do not change what is written; like the
            // GUI export it pushes no undo entry and marks nothing unsaved (defect D1).
            const std::string format = obj->hasProperty("format") ? obj->getProperty("format").toString().toStdString() : "wav";
            const int bitrate = obj->hasProperty("bitrate_kbps") ? static_cast<int>(obj->getProperty("bitrate_kbps")) : 192;
            auto cmd = std::make_shared<RenderToFileCommand>(resolvedFile.getFullPathName().toStdString(), startBeat, endBeat, sampleRate, bitDepth, format, bitrate);
            outCreatedId = JobQueue::getSharedJobQueue().enqueue("export_audio", "Export Audio", 5,
                [cmd, song = proj](std::function<bool()> cancelled, std::function<void(float)> progress,
                                   std::string& error, std::string&) mutable {
                    const bool ok = cmd->execute(song, cancelled, progress);
                    if (!ok) error = cmd->getErrorMessage();
                    return ok;
                });
            return !outCreatedId.empty();
        }
    });

    // 35. undo
    mRegistry.push_back({
        "undo",
        "Undo the last executed command.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            // F33c s3: undo restores a JSON snapshot and no command's undo() runs,
            // so the engine has to be told separately. One function, both doors.
            return undoAndSync(stack, proj, eng);
        }
    });

    // 36. redo
    mRegistry.push_back({
        "redo",
        "Redo the last undone command.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return redoAndSync(stack, proj, eng);
        }
    });

    // Read-only descriptors make plugin automation targets discoverable without guessing indices.
    mRegistry.push_back({"list_plugin_parameters", "List hosted parameter names, values and automation IDs.", false,
        makeSchema({{"track_id", makeProp("string", "Track ID or master.")},
                    {"plugin_id", makeProp("string", "Insert ID.")}}, {"track_id", "plugin_id"}),
        [](const juce::var& args, ProjectState&, AudioEngine& eng, UndoStack&, std::string& result) {
            const auto id = args.getProperty("plugin_id", "").toString();
            auto* instance = eng.getPluginInstance(args.getProperty("track_id", "").toString().toStdString(), id.toStdString());
            if (!instance) { result = "Plugin is not loaded."; return false; }
            juce::Array<juce::var> rows; int index = 0;
            const auto keys = pluginParameterKeys(*instance);
            for (auto* parameter : instance->getParameters()) {
                juce::var row(new juce::DynamicObject());
                auto* data = row.getDynamicObject();
                data->setProperty("name", parameter->getName(64)); data->setProperty("value", parameter->getValue());
                data->setProperty("parameter_id", juce::String(keys[static_cast<size_t>(index)]));
                data->setProperty("automation_id", "plugin_" + id + "_" + juce::String(index++));
                data->setProperty("automatable", parameter->isAutomatable()); rows.add(row);
            }
            result = juce::JSON::toString(juce::var(rows)).toStdString(); return true;
        }});

    // 37. set_plugin_parameter
    mRegistry.push_back({
        "set_plugin_parameter",
        "Set a parameter on a hosted plugin.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"plugin_id", makeProp("string", "Target plugin ID.")},
            {"parameter_name", makeProp("string", "Parameter ID from list_plugin_parameters, or a unique parameter name.")},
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
        "Scan system folders for installed VST3 and CLAP plugins.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeDirect(std::make_unique<ScanPluginsCommand>(eng), proj);
        }
    });

    mRegistry.push_back({"cancel_plugin_scan", "Cancel the running isolated plugin scan without changing the song.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeDirect(std::make_unique<CancelPluginScanCommand>(eng), proj);
        }});

    mRegistry.push_back({"set_plugin_dependencies", "Declare up to 128 external plugin sample/resource files for comparison identity. Unknown dependencies remain non-reproducible.",
        true, makeSchema({{"track_id", makeProp("string", "Track or master.")},
            {"plugin_id", makeProp("string", "Stable insert ID.")},
            {"files", makeDependencyFilesProp()}}, {"track_id", "plugin_id", "files"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            std::vector<std::string> paths; const auto files = args.getProperty("files", {});
            if (!files.isArray()) return false;
            for (const auto& path : *files.getArray()) {
                if (!path.isString() || hasTraversalShape(path.toString().toStdString())) return false;
                paths.push_back(path.toString().toStdString());
            }
            return stack.executeCommand(std::make_unique<SetPluginDependenciesCommand>(
                args.getProperty("track_id", "").toString().toStdString(),
                args.getProperty("plugin_id", "").toString().toStdString(), std::move(paths)), proj);
        }});

    // 38b. clear_plugin_quarantine
    mRegistry.push_back({
        "clear_plugin_quarantine",
        "Clear quarantine status for a plugin path or all plugins.",
        false,
        makeSchema({
            {"plugin_path", makePathProp("Optional plugin file path or identifier to clear. If omitted or empty, clears all quarantine entries.", PathPolicy::kOpaque)}
        }),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            std::string path = "";
            if (auto* obj = args.getDynamicObject()) {
                path = obj->getProperty("plugin_path").toString().toStdString();
            }
            return stack.executeDirect(std::make_unique<ClearPluginQuarantineCommand>(eng, path), proj);
        }
    });

    // 38c. rescan_plugin
    mRegistry.push_back({
        "rescan_plugin",
        "Rescan a single plugin file path after clearing its quarantine status.",
        false,
        makeSchema({
            {"plugin_path", makePathProp("Plugin file path or identifier to rescan.", PathPolicy::kOpaque)}
        }, {"plugin_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("plugin_path").toString().toStdString();
            return stack.executeDirect(std::make_unique<RescanPluginCommand>(eng, path), proj);
        }
    });

    // 38d. get_plugin_hosting_policy
    mRegistry.push_back({
        "get_plugin_hosting_policy",
        "Get Tocco's official plugin hosting format policy statement.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack&, std::string& outResult) {
            outResult = AudioEngine::getPluginHostingPolicyStatement();
            return true;
        }
    });

    // 38e. list_plugins
    //
    // The read half of plugin management. Until this existed an agent could
    // trigger a scan but never see what it found, so it could not name a
    // plugin to load or to remove -- a lane nothing read. It reports all three
    // states, because "not in the list" has three different causes and the
    // fix differs for each: never scanned, crashed the scanner (quarantined),
    // or deliberately removed by the user (excluded).
    mRegistry.push_back({
        "list_plugins",
        "List the plugins Tocco knows about, the extra folders it searches, and "
        "the plugins excluded by the user. Shows each plugin's name, format and "
        "identifier, and whether it is available or quarantined.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine& eng, UndoStack&, std::string& outResult) {
            std::ostringstream out;
            const auto& known = eng.getKnownPluginList();
            auto types = known.getTypes();
            out << "PLUGINS FOUND (" << types.size() << "):\n";
            for (const auto& d : types) {
                std::string id = d.fileOrIdentifier.toStdString();
                out << "  [" << (eng.isPluginQuarantined(id) ? "QUARANTINED" : "OK") << "] "
                    << d.name.toStdString() << " (" << d.pluginFormatName.toStdString()
                    << ") -- " << id << "\n";
            }
            const auto quarantined = eng.getQuarantinedPluginsList();
            out << "QUARANTINED PATHS (" << quarantined.size() << ") -- retry with rescan_plugin:\n";
            for (const auto& path : quarantined) out << "  " << path << "\n";
            if (!eng.getEngineStatusMessage().empty()) out << "STATUS: " << eng.getEngineStatusMessage() << "\n";
            auto folders = eng.getPluginSearchFolders();
            out << "USER-ADDED SEARCH FOLDERS (" << folders.size() << "):\n";
            for (const auto& f : folders) out << "  " << f << "\n";

            auto excluded = eng.getExcludedPluginsList();
            out << "EXCLUDED BY THE USER (" << excluded.size()
                << ") -- skipped by every scan until restored:\n";
            for (const auto& e : excluded) out << "  " << e << "\n";

            outResult = out.str();
            return true;
        }
    });

    // 38f. add_plugin_folder
    mRegistry.push_back({
        "add_plugin_folder",
        "Add a folder for Tocco to search when scanning for plugins, for plugins "
        "installed outside the standard system locations. Run scan_plugins afterwards.",
        false,
        makeSchema({
            {"folder_path", makePathProp("Absolute path of the folder to search.", PathPolicy::kOpaque)}
        }, {"folder_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("folder_path").toString().toStdString();
            bool ok = stack.executeDirect(std::make_unique<AddPluginFolderCommand>(eng, path), proj);
            // Report WHY a refusal happened (folder missing, a whole drive,
            // already listed) rather than a bare false the agent cannot act on.
            outResult = ok ? stack.getLastResultMessage() : stack.getLastErrorMsg();
            return ok;
        }
    });

    // 38g. remove_plugin_folder
    mRegistry.push_back({
        "remove_plugin_folder",
        "Stop searching a folder previously added with add_plugin_folder.",
        false,
        makeSchema({
            {"folder_path", makePathProp("Absolute path of the folder to stop searching.", PathPolicy::kOpaque)}
        }, {"folder_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("folder_path").toString().toStdString();
            return stack.executeDirect(std::make_unique<RemovePluginFolderCommand>(eng, path), proj);
        }
    });

    // 38h. exclude_plugin
    mRegistry.push_back({
        "exclude_plugin",
        "Remove a plugin from the list and keep it out of future scans. This is the "
        "user's choice to hide a plugin, NOT quarantine (which Tocco applies itself "
        "after a plugin crashes the scanner). Reversible with restore_plugin.",
        false,
        makeSchema({
            {"plugin_id", makePathProp("Plugin file path or identifier, as reported by list_plugins.", PathPolicy::kOpaque)}
        }, {"plugin_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("plugin_id").toString().toStdString();
            return stack.executeDirect(std::make_unique<ExcludePluginCommand>(eng, id), proj);
        }
    });

    // 38i. restore_plugin
    mRegistry.push_back({
        "restore_plugin",
        "Undo exclude_plugin so the plugin can be found again. Run scan_plugins afterwards.",
        false,
        makeSchema({
            {"plugin_id", makePathProp("Plugin file path or identifier to restore.", PathPolicy::kOpaque)}
        }, {"plugin_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string id = obj->getProperty("plugin_id").toString().toStdString();
            return stack.executeDirect(std::make_unique<UnexcludePluginCommand>(eng, id), proj);
        }
    });

    // 39. add_automation_point
    mRegistry.push_back({
        "add_automation_point",
        "Add a new automation point to a track parameter lane.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID, or 'master' for the master's own lanes.")},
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
        "Set the automation mode for a track (Read, Touch or Latch). All three play the lane.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"mode", makeEnumProp("string", "Automation mode: Read plays the lane; Touch records while a control is held during playback; Latch records from the first move until Stop.", {"Read", "Touch", "Latch"})}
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
            if (track == nullptr) { outResult = "Track with ID '" + trackId + "' does not exist."; return false; }
            outResult = trackAutomationModeToString(track->automationMode);
            return true;
        }
    });

    // 41d. write_automation_gesture
    mRegistry.push_back({
        "write_automation_gesture",
        "Record/write an automation gesture pass for a track parameter (single undo step).",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"parameter_id", makeProp("string", "Parameter ID (e.g. 'volume', 'pan').")},
            {"points", makeArrayProp("object", "Array of objects with 'beat' and 'value' fields.")}
        }, {"track_id", "parameter_id", "points"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string paramId = obj->getProperty("parameter_id").toString().toStdString();
            auto* ptsArr = obj->getProperty("points").getArray();
            if (!ptsArr) return false;
            std::vector<AutomationPoint> rawPoints;
            for (int i = 0; i < ptsArr->size(); ++i) {
                auto* ptObj = ptsArr->getReference(i).getDynamicObject();
                if (ptObj) {
                    double beat = static_cast<double>(ptObj->getProperty("beat"));
                    float val = static_cast<float>(ptObj->getProperty("value"));
                    rawPoints.push_back({"", beat, val});
                }
            }
            return stack.executeCommand(std::make_unique<WriteAutomationGestureCommand>(trackId, paramId, rawPoints), proj);
        }
    });

    // 41e. trim_automation
    mRegistry.push_back({
        "trim_automation",
        "Trim or offset values of automation points in a beat range for a track parameter lane.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"parameter_id", makeProp("string", "Target parameter ID (e.g. 'volume').")},
            {"start_beat", makeProp("number", "Start beat of the trim region.")},
            {"end_beat", makeProp("number", "End beat of the trim region.")},
            {"delta_value", makeProp("number", "Value offset to apply to points in the range.")}
        }, {"track_id", "parameter_id", "start_beat", "end_beat", "delta_value"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string paramId = obj->getProperty("parameter_id").toString().toStdString();
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            float deltaVal = static_cast<float>(obj->getProperty("delta_value"));
            return stack.executeCommand(std::make_unique<TrimAutomationCommand>(trackId, paramId, startBeat, endBeat, deltaVal), proj);
        }
    });

    // 41e. list_automation_points
    mRegistry.push_back({
        "list_automation_points",
        "List all automation points for a track parameter lane.",
        false,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"parameter_id", makeProp("string", "Optional target parameter ID (e.g. 'volume').")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string paramId = obj->hasProperty("parameter_id") ? obj->getProperty("parameter_id").toString().toStdString() : "";
            auto target = automationTargetFor(proj, trackId);   // F68: "master" too
            if (!target.lanes) { outResult = missingTargetSentence(proj, trackId); return false; }
            juce::Array<juce::var> lanesList;
            for (const auto& lane : *target.lanes) {
                if (!paramId.empty() && lane.parameterId != paramId) continue;
                juce::DynamicObject::Ptr laneObj = new juce::DynamicObject();
                laneObj->setProperty("parameter_id", juce::String(lane.parameterId));
                juce::Array<juce::var> ptsList;
                for (const auto& pt : lane.points) {
                    juce::DynamicObject::Ptr ptObj = new juce::DynamicObject();
                    ptObj->setProperty("id", juce::String(pt.id));
                    ptObj->setProperty("beat", pt.beat);
                    ptObj->setProperty("value", pt.value);
                    ptsList.add(juce::var(ptObj.get()));
                }
                laneObj->setProperty("points", ptsList);
                lanesList.add(juce::var(laneObj.get()));
            }
            outResult = juce::JSON::toString(juce::var(lanesList)).toStdString();
            return true;
        }
    });

    // F68 s2: paste copied automation points (same command as Ctrl+V in Automation mode)
    mRegistry.push_back({
        "paste_automation_points",
        "Paste automation points into a lane so the first lands on at_beat. The pasted span replaces what was there; "
        "just before and after it the lane keeps its own values (one Undo). Same command as copy/paste in Automation mode.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID, or 'master'.")},
            {"parameter_id", makeProp("string", "Lane parameter ID ('volume', 'pan', 'fx_N:param', 'control:<id>').")},
            {"points", makeArrayProp("object", "Objects with 'beat' and 'value'; beats are relative (only their spacing matters).")},
            {"at_beat", makeProp("number", "Where the first pasted point lands.")}
        }, {"track_id", "parameter_id", "points", "at_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            auto* arr = obj ? obj->getProperty("points").getArray() : nullptr;
            if (!arr) return false;
            std::vector<AutomationPoint> points;
            for (const auto& item : *arr)
                if (auto* p = item.getDynamicObject())
                    points.push_back({"", static_cast<double>(p->getProperty("beat")), static_cast<float>(p->getProperty("value")), "linear"});
            return stack.executeCommand(std::make_unique<PasteAutomationPointsCommand>(
                obj->getProperty("track_id").toString().toStdString(), obj->getProperty("parameter_id").toString().toStdString(),
                points, static_cast<double>(obj->getProperty("at_beat"))), proj);
        }
    });

    // F68 s3: a frozen track against itself live -- measured, and optionally heard.
    mRegistry.push_back({
        "compare_freeze",
        "Render the same bars of a frozen track twice -- frozen, and with its instrument and effects live -- "
        "and report the largest difference in dB. Runs as a background job: the reply gives job_id; get_job "
        "returns the comparison when it is done. play='live' or 'frozen' auditions that version when the "
        "job finishes (one at a time, like any preview). The song is not changed.",
        false,
        makeSchema({
            {"track_id", makeProp("string", "A frozen track.")},
            {"start_beat", makeProp("number", "First beat (default 0).")},
            {"beats", makeProp("number", "How many beats, 1 to 64 (default 32 = 8 bars of 4/4).")},
            {"play", makeEnumProp("string", "Hear one version: none (default), live or frozen.", {"none", "live", "frozen"})}
        }, {"track_id"}),
        [this](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack&, std::string& outResult) {
            return queueFreezeComparison(args, proj, eng, outResult);
        }
    });

    // F68: what the mix does at a beat -- the same resolver and solo rule the engine plays.
    mRegistry.push_back({
        "get_mix_values",
        "The mix at a beat: each track's fader volume and pan there (automation included, exactly what its strip shows), "
        "its VCA group's level (vca_db, added on top), mute/solo, whether "
        "it is heard under the current solo, where it goes, and what its meter measures; plus the master.",
        false,
        makeSchema({{"beat", makeProp("number", "Beat to read (default: 0).")}}, {}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            const double beat = args.getDynamicObject() && args.getDynamicObject()->hasProperty("beat")
                ? static_cast<double>(args.getProperty("beat", 0.0)) : 0.0;
            outResult = juce::JSON::toString(mixValuesAt(proj, beat)).toStdString();
            return true;
        }
    });

    // 42. set_drummer_params (F65: the full direction; regenerates ONE region at most)
    mRegistry.push_back({
        "set_drummer_params",
        "Direct a Drummer track: style, Soft..Loud, Simple..Busy, swing, fills, which kit parts play, seed. Settings only change the notes of region_id if given -- a tweak refines that region's untouched drummer take; another_take=true (or a new seed) adds a new take to compare, keeping the old one. Hand-edited takes are never replaced. Same command as the drummer panel.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target Drummer track ID.")},
            {"style", makeProp("string", "Drummer style id (list_drummer_styles): straight_acoustic, pop_rock, heavy_rock, swung_acoustic, sparse, hip_hop, electronic_dance, percussion, half_time (backbeat on 3). Older names (Rock, jack_rock...) resolve to the closest style.")},
            {"intensity", makeProp("number", "Soft (0) to Loud (1).")},
            {"complexity", makeProp("number", "Simple (0) to Busy (1). Simpler parts drop their least important hits first; the backbeat stays.")},
            {"swing", makeProp("number", "0 straight .. 1 full 2:1 triplet swing, or the string \"style\" for the style's own feel.")},
            {"fills", makeProp("number", "0 no fills .. 0.5 some (every 8 bars and the section end) .. 1 lots (every 4 bars, two beats long).")},
            {"kit_parts", makeProp("object", "Families on/off, e.g. {\"hihat\": false}. Keys: kick, snare, hihat, cymbals, toms, percussion. A family off plays nothing.")},
            {"seed", makeProp("number", "Same settings + same seed = the same part.")},
            {"follow_track_id", makeProp("string", "Optional track whose rhythm the drummer follows ('' to stop).")},
            {"region_id", makeProp("string", "Optional drummer region to play the new direction now.")},
            {"another_take", makeProp("boolean", "Make a new take with the next seed, keeping the current one to compare.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            const std::string trackId = args["track_id"].toString().toStdString();
            const Track* track = findTrack(proj, trackId);
            if (track == nullptr) { stack.setLastErrorMsg("Track '" + trackId + "' does not exist."); return false; }
            DrummerDirectionChange change;
            std::string error;
            if (!drummer_tools::readDirection(args, *track, change, error)) { stack.setLastErrorMsg(error); return false; }
            const std::string regionId = args.getProperty("region_id", "").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(&eng, trackId, change, regionId), proj, &outCreatedId);
        }
    });

    // 43. generate_drum_pattern (pre-F39 name; the same command as generate_drummer_pattern)
    mRegistry.push_back({
        "generate_drum_pattern",
        "Generate a new drummer take into a region (made if missing) with the track's current direction. Earlier takes are kept. Same as generate_drummer_pattern.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target Drummer track ID.")},
            {"region_id", makeProp("string", "Optional target region ID. If omitted, finds or creates one.")},
            {"start_beat", makeProp("number", "Optional start beat position (default 0.0).")},
            {"length_beats", makeProp("number", "Optional length in beats (default 16.0).")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            const std::string trackId = args["track_id"].toString().toStdString();
            const std::string regionId = args.getProperty("region_id", "").toString().toStdString();
            const double startBeat = static_cast<double>(args.getProperty("start_beat", 0.0));
            const double lengthBeats = static_cast<double>(args.getProperty("length_beats", 16.0));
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
            {"file_path", makePathProp("Output MIDI file path (.mid).", PathPolicy::kInProject)}
        }, {"file_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("file_path").toString().toStdString();
            juce::File resolvedFile;
            if (!mayWriteSongFile(path, proj, resolvedFile)) {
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
            {"file_path", makePathProp("Output MusicXML file path (.musicxml).", PathPolicy::kInProject)},
            {"track_id", makeProp("string", "Optional track ID to export. If omitted, exports all tracks.")}
        }, {"file_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("file_path").toString().toStdString();
            std::string trackId = obj->hasProperty("track_id") ? obj->getProperty("track_id").toString().toStdString() : "";
            juce::File resolvedFile;
            if (!mayWriteSongFile(path, proj, resolvedFile)) {
                stack.setLastErrorMsg("Security Violation (SEC2): Path is outside project root: '" + path + "'.");
                return false;
            }
            return stack.executeDirect(std::make_unique<ExportMusicXmlCommand>(resolvedFile.getFullPathName().toStdString(), trackId), proj);
        }
    });

    mRegistry.push_back({"export_score_pdf", "Export an immutable score to PDF in a cancellable job (60-second renderer deadline). External file output has no Undo.", false,
        makeSchema({{"file_path", makePathProp("Output PDF path", PathPolicy::kInProject)},
            {"track_id", makeProp("string", "Optional MIDI track; omitted means all tracks.")}}, {"file_path"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& created) {
            juce::File file; const auto path = args["file_path"].toString().toStdString();
            if (!isPathSafe(path, project, file, false)) { stack.setLastErrorMsg("Security Violation (SEC2): PDF path is outside project root."); return false; }
            std::string error;
            created = enqueueScoreExport(project, args["track_id"].toString().toStdString(), file, 40,
                JobQueue::getSharedJobQueue(), error);
            if (created.empty()) { stack.setLastErrorMsg(error); return false; }
            stack.setLastResultMessage("Score export queued. Observe list_jobs; cancel with cancel_job."); return true;
        }});

    // 47b. set_note_lyrics
    juce::DynamicObject::Ptr lyricItemProps = new juce::DynamicObject();
    lyricItemProps->setProperty("note_id", makeProp("string", "The ID of the MIDI note to update."));
    lyricItemProps->setProperty("lyric", makeProp("string", "The syllable text."));
    lyricItemProps->setProperty("is_melisma", makeProp("boolean", "Optional: whether this note extends the previous note's lyric."));

    juce::Array<juce::var> lyricItemRequired;
    lyricItemRequired.add("note_id");
    lyricItemRequired.add("lyric");

    juce::DynamicObject::Ptr lyricItemsObj = new juce::DynamicObject();
    lyricItemsObj->setProperty("type", "object");
    lyricItemsObj->setProperty("properties", juce::var(lyricItemProps.get()));
    lyricItemsObj->setProperty("required", lyricItemRequired);

    juce::DynamicObject::Ptr lyricArrayProp = new juce::DynamicObject();
    lyricArrayProp->setProperty("type", "array");
    lyricArrayProp->setProperty("description", "Array of note lyrics to set.");
    lyricArrayProp->setProperty("items", juce::var(lyricItemsObj.get()));

    juce::DynamicObject::Ptr setLyricsSchema = new juce::DynamicObject();
    setLyricsSchema->setProperty("type", "object");
    juce::DynamicObject::Ptr setLyricsProps = new juce::DynamicObject();
    setLyricsProps->setProperty("notes", juce::var(lyricArrayProp.get()));
    setLyricsSchema->setProperty("properties", juce::var(setLyricsProps.get()));

    juce::Array<juce::var> setLyricsRequired;
    setLyricsRequired.add("notes");
    setLyricsSchema->setProperty("required", setLyricsRequired);

    mRegistry.push_back({
        "set_note_lyrics",
        "Set lyrics and melisma status for multiple MIDI notes.",
        true,
        juce::var(setLyricsSchema.get()),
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
    juce::DynamicObject::Ptr distLyricsSchema = new juce::DynamicObject();
    distLyricsSchema->setProperty("type", "object");

    juce::DynamicObject::Ptr distLyricsProps = new juce::DynamicObject();
    distLyricsProps->setProperty("region_id", makeProp("string", "The ID of the target MIDI region."));
    distLyricsProps->setProperty("syllables", makeProp("string", "Hyphenated string or list of syllables to distribute across region notes in onset order."));
    distLyricsProps->setProperty("allow_partial", makeProp("boolean", "Optional: if true, apply partial mapping when syllable count exceeds note count (default false)."));

    distLyricsSchema->setProperty("properties", juce::var(distLyricsProps.get()));
    juce::Array<juce::var> distLyricsRequired;
    distLyricsRequired.add("region_id");
    distLyricsRequired.add("syllables");
    distLyricsSchema->setProperty("required", distLyricsRequired);

    mRegistry.push_back({
        "distribute_lyrics",
        "Distribute hyphenated lyrics across MIDI notes in onset order.",
        true,
        juce::var(distLyricsSchema.get()),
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

            // Same route as the GUI: the edit lock applies and it is one Undo step.
            // executeDirect skipped both, so the next Ctrl+Z erased the lyrics for good.
            auto cmd = std::make_unique<DistributeLyricsCommand>(regionId, syllables, allowPartial);
            return stack.executeCommand(std::move(cmd), proj);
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
    juce::DynamicObject::Ptr notesProps = new juce::DynamicObject();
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

    juce::DynamicObject::Ptr itemsObj = new juce::DynamicObject();
    itemsObj->setProperty("type", "object");
    itemsObj->setProperty("properties", juce::var(notesProps.get()));
    itemsObj->setProperty("required", notesRequired);

    juce::DynamicObject::Ptr notesArrayProp = new juce::DynamicObject();
    notesArrayProp->setProperty("type", "array");
    notesArrayProp->setProperty("description", "Array of MIDI notes to add.");
    notesArrayProp->setProperty("items", juce::var(itemsObj.get()));

    juce::DynamicObject::Ptr addNotesSchema = new juce::DynamicObject();
    addNotesSchema->setProperty("type", "object");
    juce::DynamicObject::Ptr addNotesProps = new juce::DynamicObject();
    addNotesProps->setProperty("region_id", makeProp("string", "Target MIDI region ID."));
    addNotesProps->setProperty("notes", juce::var(notesArrayProp.get()));
    addNotesSchema->setProperty("properties", juce::var(addNotesProps.get()));

    juce::Array<juce::var> addNotesRequired;
    addNotesRequired.add("region_id");
    addNotesRequired.add("notes");
    addNotesSchema->setProperty("required", addNotesRequired);

    mRegistry.push_back({
        "add_notes",
        "Batch add an array of notes to a MIDI region.",
        true,
        juce::var(addNotesSchema.get()),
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
        "Cancel a pending or running background or guest job.",
        false,
        makeSchema({
            {"job_id", makeProp("string", "The ID of the job to cancel.")}
        }, {"job_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack&, std::string& errorMsg) {
            auto* obj = args.getDynamicObject();
            if (!obj) {
                errorMsg = "Invalid arguments object";
                return false;
            }
            std::string jobId = obj->getProperty("job_id").toString().toStdString();
            CancelJobCommand command(jobId, &JobQueue::getSharedJobQueue(),
                                     GuestServiceClient::getActiveInstance());
            const bool ok = command.execute(project);
            if (!ok) errorMsg = command.getErrorMessage();
            return ok;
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
            juce::Array<juce::var> arr;
            for (const auto& v : voices) {
                juce::DynamicObject::Ptr vObj = new juce::DynamicObject();
                vObj->setProperty("id", juce::String(v.id));
                vObj->setProperty("display_name", juce::String(v.displayName));
                juce::Array<juce::var> tagArr;
                for (const auto& tag : v.tags) {
                    tagArr.add(juce::String(tag));
                }
                vObj->setProperty("tags", juce::var(tagArr));
                vObj->setProperty("license", juce::String(v.licenseName));
                vObj->setProperty("provenance", juce::String(v.provenance));
                vObj->setProperty("is_verified", v.isVerified);
                vObj->setProperty("rejection_reason", juce::String(v.rejectionReason));
                arr.add(juce::var(vObj.get()));
            }
            outResult = juce::JSON::toString(juce::var(arr)).toStdString();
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

    // 56a2. set_selection (F37 - Multi-Region Selection)
    mRegistry.push_back({
        "set_selection",
        "Set the active selection state (selected track, region, or note IDs).",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Selected track ID.")},
            {"region_id", makeProp("string", "Selected region ID.")},
            {"track_ids", makeArrayProp("string", "Selected track IDs.")},
            {"region_ids", makeArrayProp("string", "Selected region IDs.")},
            {"automation_point_ids", makeArrayProp("string", "Selected automation point IDs.")}
        }, {}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            SelectionState sel;
            auto* obj = args.getDynamicObject();
            if (obj) {
                if (obj->hasProperty("track_id")) sel.selectedTrackIds.push_back(obj->getProperty("track_id").toString().toStdString());
                if (obj->hasProperty("region_id")) sel.selectedRegionIds.push_back(obj->getProperty("region_id").toString().toStdString());
                // R32 bug 3: sending track_id AND track_ids with the same id stored it twice.
                // Each id is kept once, in the order first given.
                auto append = [](const juce::var& value, std::vector<std::string>& target) {
                    if (auto* array = value.getArray())
                        for (const auto& item : *array) {
                            const std::string id = item.toString().toStdString();
                            if (std::find(target.begin(), target.end(), id) == target.end()) target.push_back(id);
                        }
                };
                append(obj->getProperty("track_ids"), sel.selectedTrackIds);
                append(obj->getProperty("region_ids"), sel.selectedRegionIds);
                append(obj->getProperty("automation_point_ids"), sel.selectedAutomationPointIds);
            }
            return stack.executeCommand(std::make_unique<SetSelectionCommand>(sel), proj);
        }
    });

    // F45. Sections and grouped arrangement edits.
    mRegistry.push_back({
        "add_section", "Add a named arrangement section span.", true,
        makeSchema({{"name", makeProp("string", "Section name.")},
                    {"start_beat", makeProp("number", "Section start beat.")},
                    {"length_beats", makeProp("number", "Section length in beats.")}},
                   {"name", "start_beat", "length_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outId) {
            auto* obj = args.getDynamicObject(); if (!obj) return false;
            auto cmd = std::make_unique<AddSectionCommand>(obj->getProperty("name").toString().toStdString(),
                static_cast<double>(obj->getProperty("start_beat")), static_cast<double>(obj->getProperty("length_beats")));
            return stack.executeCommand(std::move(cmd), proj, &outId);
        }
    });
    mRegistry.push_back({
        "move_section", "Move a section and every contained arrangement item to a start beat (it lands on "
        "whatever is there; use reorder_section to swap places).", true,
        makeSchema({{"section_id", makeProp("string", "Section ID.")},
                    {"start_beat", makeProp("number", "New section start beat.")},
                    {"crossing_policy", makeProp("string", "refuse | keep_with_start | split_at_boundaries (default refuse).")}},
                   {"section_id", "start_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject(); if (!obj) return false;
            CrossingPolicy policy;
            if (!crossingPolicyArg(args, stack, policy)) return false;
            return stack.executeCommand(std::make_unique<MoveSectionCommand>(
                obj->getProperty("section_id").toString().toStdString(),
                static_cast<double>(obj->getProperty("start_beat")), policy), proj);
        }
    });
    // F59 s2: the rest of the section vocabulary the GUI's section menu already had,
    // through the same commands. crossing_policy: "refuse" (default), "keep_with_start"
    // or "split_at_boundaries" -- a crossing region is never cut without being asked.
    mRegistry.push_back({
        "reorder_section", "Move a whole song section to just before another section (or to the end). "
        "The sections in between trade places; regions, notes, automation, markers, tempo and signature "
        "events travel with the section they start in.", true,
        makeSchema({{"section_id", makeProp("string", "Section to move.")},
                    {"before_section_id", makeProp("string", "Section it should come before; empty or omitted = the end.")},
                    {"crossing_policy", makeProp("string", "refuse | keep_with_start | split_at_boundaries (default refuse).")}},
                   {"section_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            CrossingPolicy policy;
            if (!crossingPolicyArg(args, stack, policy)) return false;
            return stack.executeCommand(std::make_unique<ReorderSectionCommand>(
                args.getProperty("section_id", "").toString().toStdString(),
                args.getProperty("before_section_id", "").toString().toStdString(), policy), proj);
        }
    });
    mRegistry.push_back({
        "duplicate_section", "Insert a copy of a section right after it; everything later moves later by the "
        "section's length. With start_beat, the copy is instead laid at that beat over whatever is there "
        "(nothing moves). The copy's regions are new regions playing the same media.", true,
        makeSchema({{"section_id", makeProp("string", "Section to duplicate.")},
                    {"start_beat", makeProp("number", "Optional: lay the copy here instead of inserting it.")},
                    {"crossing_policy", makeProp("string", "refuse | keep_with_start | split_at_boundaries (default refuse; insert only).")}},
                   {"section_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outId) {
            const auto sectionId = args.getProperty("section_id", "").toString().toStdString();
            if (args.hasProperty("start_beat"))  // F45 overlay: lands on what is there, moves nothing
                return stack.executeCommand(std::make_unique<DuplicateSectionCommand>(
                    sectionId, static_cast<double>(args.getProperty("start_beat", 0.0))), proj, &outId);
            CrossingPolicy policy;
            if (!crossingPolicyArg(args, stack, policy)) return false;
            return stack.executeCommand(std::make_unique<InsertSectionCopyCommand>(sectionId, policy), proj, &outId);
        }
    });
    mRegistry.push_back({
        "rename_section", "Rename a song section.", true,
        makeSchema({{"section_id", makeProp("string", "Section ID.")}, {"name", makeProp("string", "New name.")}},
                   {"section_id", "name"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<RenameSectionCommand>(
                args.getProperty("section_id", "").toString().toStdString(),
                args.getProperty("name", "").toString().toStdString()), proj);
        }
    });
    mRegistry.push_back({
        "delete_section", "Delete a section. With delete_contents true, the material starting inside is "
        "removed and later material closes the gap; false keeps all material and removes only the name.", true,
        makeSchema({{"section_id", makeProp("string", "Section ID.")},
                    {"delete_contents", makeProp("boolean", "Remove the section's material and close the gap.")},
                    {"crossing_policy", makeProp("string", "refuse | keep_with_start | split_at_boundaries (default refuse).")}},
                   {"section_id", "delete_contents"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            CrossingPolicy policy;
            if (!crossingPolicyArg(args, stack, policy)) return false;
            return stack.executeCommand(std::make_unique<DeleteSectionCommand>(
                args.getProperty("section_id", "").toString().toStdString(),
                static_cast<bool>(args.getProperty("delete_contents", false)), policy), proj);
        }
    });
    mRegistry.push_back({
        "preview_section_edit", "Changes nothing. Says which tracks, regions, automation points and timeline "
        "events a section edit would move, and which regions cross a section edge (those need a crossing_policy).",
        false,
        makeSchema({{"section_id", makeProp("string", "Section ID.")},
                    {"action", makeProp("string", "reorder | duplicate | delete | move")},
                    {"before_section_id", makeProp("string", "For reorder: the section it would come before.")}},
                   {"section_id", "action"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            std::string error;
            const auto json = sectionEditPreviewJson(proj, args.getProperty("section_id", "").toString().toStdString(),
                args.getProperty("action", "").toString().toStdString(),
                args.getProperty("before_section_id", "").toString().toStdString(), error);
            if (json.empty()) { stack.setLastErrorMsg(error); return false; }
            stack.setLastResultMessage(json);
            return true;
        }
    });
    mRegistry.push_back({
        "batch_move_regions", "Move selected regions together as one undoable edit.", true,
        makeSchema({{"region_ids", makeArrayProp("string", "Region IDs to move.")},
                    {"delta_beats", makeProp("number", "Beat delta applied to every region.")}},
                   {"region_ids", "delta_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject(); if (!obj) return false;
            std::vector<BatchMoveRegionsCommand::RegionMove> moves;
            const double delta = static_cast<double>(obj->getProperty("delta_beats"));
            if (auto* ids = obj->getProperty("region_ids").getArray())
                for (const auto& id : *ids) moves.push_back({id.toString().toStdString(), delta});
            return stack.executeCommand(std::make_unique<BatchMoveRegionsCommand>(std::move(moves)), proj);
        }
    });
    mRegistry.push_back({
        "set_automation_curve_shape", "Set the audible and drawn curve shape for automation points.", true,
        makeSchema({{"track_id", makeProp("string", "Track ID, or master.")},
                    {"parameter_id", makeProp("string", "Automation parameter ID.")},
                    {"point_ids", makeArrayProp("string", "Automation point IDs.")},
                    {"shape", makeProp("string", "linear, exponential, or scurve.")}},
                   {"track_id", "parameter_id", "point_ids", "shape"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject(); if (!obj) return false;
            std::vector<std::string> ids;
            if (auto* array = obj->getProperty("point_ids").getArray())
                for (const auto& id : *array) ids.push_back(id.toString().toStdString());
            return stack.executeCommand(std::make_unique<SetAutomationCurveShapeCommand>(
                obj->getProperty("track_id").toString().toStdString(),
                obj->getProperty("parameter_id").toString().toStdString(), std::move(ids),
                obj->getProperty("shape").toString().toStdString()), proj);
        }
    });

    // 56b. set_region_voice (F38 - More Than One Voice)
    mRegistry.push_back({
        "set_region_voice",
        "Set the singing voice override for a specific region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "The target region ID.")},
            {"voice_id", makeProp("string", "The voice ID to override with (or empty string to clear).")}
        }, {"region_id", "voice_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::string voiceId = obj->getProperty("voice_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetRegionVoiceCommand>(regionId, voiceId), proj);
        }
    });

    // 56c. double_take (F38 - Double Take)
    mRegistry.push_back({
        "double_take",
        "Generate a double-tracked vocal performance with timing and expression jitter onto two hard-panned take lanes.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "The target region ID to double-track.")},
            {"jitter", makeProp("number", "Optional timing/expression jitter amount (default 0.05).")},
            {"seed", makeProp("number", "Optional PRNG seed for reproducible double-tracking (default 42).")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            float jitter = obj->hasProperty("jitter") ? static_cast<float>(obj->getProperty("jitter")) : 0.05f;
            uint32_t seed = obj->hasProperty("seed") ? static_cast<uint32_t>(static_cast<int64_t>(obj->getProperty("seed"))) : 42;
            return stack.executeCommand(std::make_unique<DoubleTakeCommand>(regionId, jitter, seed), proj, &outCreatedId);
        }
    });

    // 56d. add_shadow_voice (F38 - Shadow Voice)
    mRegistry.push_back({
        "add_shadow_voice",
        "Add a theory-correct diatonic harmony shadow track following a lead track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "The lead track ID.")},
            {"harmony_type", makeProp("string", "Optional harmony type: 'third', 'fifth', 'octave' (default 'third').")},
            {"degree_offset", makeProp("number", "Optional scale degree offset (default 2 for third).")},
            {"num_voices", makeProp("number", "Number of distinct harmony tracks to add (default 1).")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string harmonyType = obj->hasProperty("harmony_type") ? obj->getProperty("harmony_type").toString().toStdString() : "third";
            int degreeOffset = obj->hasProperty("degree_offset") ? static_cast<int>(obj->getProperty("degree_offset")) : 2;
            int numVoices = obj->hasProperty("num_voices") ? static_cast<int>(obj->getProperty("num_voices")) : 1;
            return stack.executeCommand(std::make_unique<AddShadowVoiceCommand>(trackId, harmonyType, degreeOffset, numVoices), proj, &outCreatedId);
        }
    });

    // 56e. stack_part (F38 - Stack This Macro)
    mRegistry.push_back({
        "stack_part",
        "Macro action: double-track a vocal region and build a theory-correct diatonic shadow section with provenance tags.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "The target lead track ID.")},
            {"region_id", makeProp("string", "Optional specific region ID on the lead track.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string regionId = obj->hasProperty("region_id") ? obj->getProperty("region_id").toString().toStdString() : "";
            return stack.executeCommand(std::make_unique<StackPartCommand>(trackId, regionId), proj, &outCreatedId);
        }
    });

    // 56f. set_drummer_character (F39 name; F65 routes it through the full direction)
    mRegistry.push_back({
        "set_drummer_character",
        "Choose a Drummer track's style (and optionally a track to follow). Same command as set_drummer_params with only style/follow_track_id.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target Drummer track ID.")},
            {"character_id", makeProp("string", "Drummer style id (list_drummer_styles): straight_acoustic, pop_rock, heavy_rock, swung_acoustic, sparse, hip_hop, electronic_dance, percussion, half_time (backbeat on 3). Older names (Rock, jack_rock...) resolve to the closest style.")},
            {"follow_track_id", makeProp("string", "Optional track ID for drummer rhythm alignment.")}
        }, {"track_id", "character_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            DrummerDirectionChange change;
            change.style = args["character_id"].toString().toStdString();
            change.followTrackId = args.getProperty("follow_track_id", "").toString().toStdString();
            return stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(&eng, args["track_id"].toString().toStdString(), change), proj);
        }
    });
    // 56g. generate_drummer_pattern (F39; F65: a new take, region and take reported back)
    mRegistry.push_back({
        "generate_drummer_pattern",
        "Generate a new drummer take with the track's direction (or a style override) into region_id, or a new region at start_beat. Earlier takes stay to compare; keep_drummer_take keeps one. Returns the region id; the result message names anything the kit lacked.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target Drummer track ID.")},
            {"character_id", makeProp("string", "Optional style override for this take only.")},
            {"region_id", makeProp("string", "Optional existing drummer region to add the take to.")},
            {"start_beat", makeProp("number", "Where a new region starts (default 0).")},
            {"length_beats", makeProp("number", "Optional length in beats (default 16.0).")},
            {"follow_track_id", makeProp("string", "Optional track ID for drummer rhythm alignment.")}
        }, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId) {
            const std::string trackId = args["track_id"].toString().toStdString();
            auto cmd = std::make_unique<GenerateDrummerPatternCommand>(&eng, trackId, args.getProperty("region_id", "").toString().toStdString(),
                static_cast<double>(args.getProperty("start_beat", 0.0)), static_cast<double>(args.getProperty("length_beats", 16.0)));
            cmd->setStyleAndFollow(args.getProperty("character_id", "").toString().toStdString(),
                                   args.getProperty("follow_track_id", "").toString().toStdString());
            return stack.executeCommand(std::move(cmd), proj, &outCreatedId);
        }
    });
    // F65: keep one drummer take, and the styles an agent can choose from.
    mRegistry.push_back({"keep_drummer_take", "Keep the drummer take being heard in a region and delete the other takes (one Undo restores them).", true,
        makeSchema({{"region_id", makeProp("string", "Drummer region ID.")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<KeepDrummerTakeCommand>(args["region_id"].toString().toStdString()), proj);
        }});
    mRegistry.push_back({"drummer_for_sections", "Lay a drummer region over every song section that has no drum part yet, each with its own loudness from the section's name (chorus louder than verse, intro softer; the last section ends on a fill), then check every join for doubled hits, a missing first beat and hanging notes. The result message lists any problem with its beat. Sections that already have drums are untouched.", true,
        makeSchema({{"track_id", makeProp("string", "Drummer track ID.")}}, {"track_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<DrummerForSectionsCommand>(&eng, args["track_id"].toString().toStdString()), proj);
        }});
    mRegistry.push_back({"list_drummer_styles", "The drummer styles: id, name, what each actually plays, its kit (and whether that kit is synthesized in Tocco), its own swing; plus the kit_parts names. Read-only.", false,
        makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(juce::JSON::toString(drummer_tools::describeStyles(), true).toStdString());
            return true;
        }});
    // 56h. resume_job (F40 - Resume Unfinished Job)
    mRegistry.push_back({
        "resume_job",
        "Resume an unfinished job from the job queue.",
        true,
        makeSchema({
            {"job_id", makeProp("string", "The ID of the unfinished job to resume.")}
        }, {"job_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string jobId = obj->getProperty("job_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<ResumeJobCommand>(jobId), proj);
        }
    });

    // 56i. discard_job (F40 - Discard Unfinished Job)
    mRegistry.push_back({
        "discard_job",
        "Discard an unfinished job from the job queue.",
        true,
        makeSchema({
            {"job_id", makeProp("string", "The ID of the unfinished job to discard.")}
        }, {"job_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string jobId = obj->getProperty("job_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<DiscardJobCommand>(jobId), proj);
        }
    });

    // 56j. publish_song (F41 - Finish and Publish Master)
    mRegistry.push_back({
        "publish_song",
        "Render finished master audio, measure loudness (LUFS), generate song card, and deliver to destination.",
        true,
        makeSchema({
            {"destination_id", makeProp("string", "Destination ID from destinations data registry (e.g. 'local_folder', 'ostinati_handoff').")},
            {"destination_folder", makePathProp("Target export directory path (optional).", PathPolicy::kDestination)},
            {"format", makeProp("string", "Output audio format: wav, aiff, mp3 or m4a. Omit for the destination's format. See list_export_formats.")},
            {"bit_depth", makeProp("number", "Bit depth for wav/aiff. Omit for the destination's default.")},
            {"bitrate_kbps", makeProp("number", "Bitrate in kbps for mp3/m4a. Omit for the destination's default.")},
            {"sample_rate", makeProp("number", "Render sample rate (for example 44100 or 48000).")},
            {"start_beat", makeProp("number", "First beat to publish (defaults to 0).")},
            {"end_beat", makeProp("number", "Last beat to publish (defaults to the real end of the song).")},
            {"source_version_id", makeProp("string", "Named version id (v0001); omit for the song as it is now.")},
            {"tail_mode", makeProp("string", "Tail after the range: none, fixed, or auto (bounded by tail_seconds).")},
            {"tail_seconds", makeProp("number", "Fixed tail length or auto-tail maximum in seconds (up to 30).")},
            {"archive_project", makeProp("boolean", "Whether to create a self-contained project archive.")},
            {"export_stems", makeProp("boolean", "Whether to export individual stems.")}
        }, {}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            PublishParams p;
            auto* obj = args.getDynamicObject();
            if (obj) {
                if (obj->hasProperty("destination_id")) p.destinationId = obj->getProperty("destination_id").toString().toStdString();
                if (obj->hasProperty("destination_folder")) p.destinationFolder = obj->getProperty("destination_folder").toString().toStdString();
                if (obj->hasProperty("format")) p.format = obj->getProperty("format").toString().toStdString();
                if (obj->hasProperty("bit_depth")) p.bitDepth = static_cast<int>(obj->getProperty("bit_depth"));
                if (obj->hasProperty("bitrate_kbps")) p.bitrateKbps = static_cast<int>(obj->getProperty("bitrate_kbps"));
                if (obj->hasProperty("sample_rate")) p.sampleRate = static_cast<int>(obj->getProperty("sample_rate"));
                if (obj->hasProperty("start_beat")) p.startBeat = static_cast<double>(obj->getProperty("start_beat"));
                if (obj->hasProperty("end_beat")) p.endBeat = static_cast<double>(obj->getProperty("end_beat"));
                if (obj->hasProperty("source_version_id")) p.sourceVersionId = obj->getProperty("source_version_id").toString().toStdString();
                if (obj->hasProperty("tail_mode")) p.tailMode = obj->getProperty("tail_mode").toString().toStdString();
                if (obj->hasProperty("tail_seconds")) p.tailSeconds = static_cast<double>(obj->getProperty("tail_seconds"));
                if (obj->hasProperty("archive_project")) p.archiveProject = static_cast<bool>(obj->getProperty("archive_project"));
                if (obj->hasProperty("export_stems")) p.exportStems = static_cast<bool>(obj->getProperty("export_stems"));
            }
            // F72: the same Finish Song job the window queues. It writes files outside the song, so
            // it adds no Undo step and does not mark the song unsaved. get_job's result lists the files.
            outCreatedId = enqueueExternalOutputJob("publish_song", "Finish Song", proj,
                [p](ProjectState& song, auto cancelled, auto progress, std::string& error, std::string& resultRef) mutable {
                    p.isCancelled = cancelled;
                    p.onProgress = progress;
                    PublishSongCommand command(p);
                    const bool ok = command.execute(song);
                    if (!ok) error = command.getErrorMessage();
                    else resultRef = juce::JSON::toString(finishedSongVar(command.getLastResult()), true).toStdString();
                    return ok;
                });
            if (outCreatedId.empty()) stack.setLastErrorMsg("Finish Song could not be queued.");
            return !outCreatedId.empty();
        }
    });

    // 56k. archive_project (F41 - Project Archive Package)
    mRegistry.push_back({
        "archive_project",
        "Collect every referenced asset into a self-contained directory with relative paths so the project can be moved.",
        true,
        makeSchema({
            {"destination_folder", makePathProp("Target directory where the archive folder will be created.", PathPolicy::kDestination)},
            {"archive_name", makePathProp("Name of the archive directory and .mbx project file.", PathPolicy::kFileName)}
        }, {"destination_folder"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string destFolder = obj->getProperty("destination_folder").toString().toStdString();
            std::string archName = obj->hasProperty("archive_name") ? obj->getProperty("archive_name").toString().toStdString() : "MyProjectArchive";
            // F72: the archive is file work of any size, so it is a job like the window's, and a
            // copy made elsewhere is not an edit of this song (no Undo step, nothing unsaved).
            outCreatedId = enqueueExternalOutputJob("archive_project", "Archive Project", proj,
                [destFolder, archName](ProjectState& song, auto cancelled, auto, std::string& error, std::string& resultRef) {
                    ArchiveProjectCommand command(destFolder, archName); // the window's command too
                    command.execute(song, cancelled);
                    const auto archived = command.getLastResult();
                    if (!archived.success) error = archived.errorMessage;
                    else resultRef = juce::JSON::toString(archiveVar(archived), true).toStdString();
                    return archived.success;
                });
            if (outCreatedId.empty()) stack.setLastErrorMsg("The archive could not be queued.");
            return !outCreatedId.empty();
        }
    });

    // F72 stage 2: the one export-format table, as the agent sees it (engine/ExportFormats.h).
    mRegistry.push_back({"list_export_formats",
        "Every audio format Tocco writes, with the exact sample rates, bit depths and bitrates each allows. "
        "Anything not listed is refused by every export, never changed into something else. Read-only.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
            juce::Array<juce::var> rows;
            for (const auto& format : exportFormats()) {
                juce::DynamicObject::Ptr row = new juce::DynamicObject();
                row->setProperty("format", juce::String(format.id));
                row->setProperty("extension", juce::String(format.extension));
                row->setProperty("description", juce::String(format.description));
                juce::Array<juce::var> rates, depths, bitrates;
                for (int v : format.sampleRates) rates.add(v);
                for (int v : format.bitDepths) depths.add(v);
                for (int v : format.bitratesKbps) bitrates.add(v);
                row->setProperty("sample_rates", rates);
                row->setProperty("bit_depths", depths);
                row->setProperty("bitrates_kbps", bitrates);
                row->setProperty("encoder", juce::String(format.encoder));
                // F72: asked of Windows on this computer, not assumed (MP3/AAC need Media Foundation).
                const bool here = exportEncoderAvailable(format.id);
                row->setProperty("available_here", here);
                if (!here) row->setProperty("why_not", juce::String(missingEncoderSentence(format.id)));
                rows.add(juce::var(row.get()));
            }
            stack.setLastResultMessage(juce::JSON::toString(juce::var(rows), true).toStdString());
            return true;
        }});

    #include "PracticeTools.inc"
    #include "RemoteTools.inc"
    // F77: worker preparation and command commits are shared with the movie window.
    mRegistry.push_back({"get_movie", "Reference movie metadata and offset in seconds. Read-only.", false, makeSchema({}),
        [](const juce::var&, ProjectState& p, AudioEngine&, UndoStack& stack, std::string&) {
            stack.setLastResultMessage(juce::JSON::toString(serializeMovie(p.movie)).toStdString()); return true;
        }});
    mRegistry.push_back({"set_movie_offset", "Set movie start in project seconds; one Undo restores it.", true,
        makeSchema({{"seconds", makeProp("number", "Movie start on the audio clock, in seconds.")}}, {"seconds"}),
        [](const juce::var& a, ProjectState& p, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<SetMovieOffsetCommand>(static_cast<double>(a["seconds"])), p);
        }});
    mRegistry.push_back({"remove_movie", "Remove the reference movie; one Undo restores it. Original media is retained.", true, makeSchema({}),
        [](const juce::var&, ProjectState& p, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<ClearMovieCommand>(), p);
        }});
    mRegistry.push_back({"import_movie", "Import an owned MP4 H264/AAC reference movie as a bounded job. Optional audio becomes a separate track.", true,
        makeSchema({{"path", makePathProp("MP4 movie file.", PathPolicy::kAnywhere)},
                    {"reference_audio", makeProp("boolean", "Import reference audio too (default false).")}}, {"path"}),
        [this](const juce::var& a, ProjectState& p, AudioEngine&, UndoStack& stack, std::string& created) {
            if (p.projectId.empty()) p.projectId = juce::Uuid().toString().toStdString();
            auto prepared = std::make_shared<MovieImportResult>(); auto source = p;
            auto path = a["path"].toString().toStdString(); bool audio = static_cast<bool>(a["reference_audio"]);
            std::weak_ptr<std::atomic<bool>> alive = mAliveToken; auto* target = &p; auto* history = &stack;
            ProjectJobContext context{p.projectId, 0, stack.getVersion(), {"movie"}, juce::Uuid().toString().toStdString()};
            created = JobQueue::getSharedJobQueue().enqueue("movie_import", "Import Movie", 10,
                [source, path, audio, prepared](auto cancel, auto, std::string& error, std::string& ref) {
                    auto result = prepareMovieImport(source, path, audio, *prepared, cancel);
                    error = result.error; ref = prepared->movie.path; return result.success;
                }, [alive, target, history, prepared, context](const Job& job) {
                    auto token = alive.lock(); if (!token || !token->load() || job.status != JobStatus::Done) return;
                    std::string reason;
                    if (!JobQueue::getSharedJobQueue().claimProjectCompletion(job.jobId, target->projectId, 0,
                            history->getVersion(), context.affectedIds, reason)) return;
                    history->executeCommand(std::make_unique<ImportMovieCommand>(*prepared), *target);
                }, "", nullptr, context);
            stack.setLastResultMessage(created); return !created.empty();
        }});
    mRegistry.push_back({"export_movie_soundtrack", "Export an aligned WAV or MP4 movie copy. Duration is the movie duration; tails are cut. Source movie is never modified.", true,
        makeSchema({{"destination", makePathProp("Output WAV or MP4 path.", PathPolicy::kDestination)},
                    {"mix_original", makeProp("boolean", "Mix original movie audio; false replaces it.")},
                    {"movie_output", makeProp("boolean", "True writes MP4; false writes WAV.")}}, {"destination", "mix_original", "movie_output"}),
        [](const juce::var& a, ProjectState& p, AudioEngine&, UndoStack& stack, std::string& created) {
            auto source = p; auto destination = a["destination"].toString().toStdString();
            bool mix = static_cast<bool>(a["mix_original"]), movie = static_cast<bool>(a["movie_output"]);
            ProjectJobContext context{p.projectId, 0, stack.getVersion(), {"movie"}, juce::Uuid().toString().toStdString()};
            created = JobQueue::getSharedJobQueue().enqueue("movie_export", "Export Movie Soundtrack", 30,
                [source, destination, mix, movie](auto cancel, auto, std::string& error, std::string& ref) {
                    auto result = renderMovieDelivery(source, destination, mix, movie, cancel);
                    error = result.error; if (result.success) ref = destination; return result.success;
                }, nullptr, "", nullptr, context);
            stack.setLastResultMessage(created); return !created.empty();
        }});

    // F72 stage 3: the musician's own song notes. Same command as the window's Song Notes box.
    mRegistry.push_back({"get_song_notes", "The song's notes exactly as the musician wrote them (plain text). Read-only.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            juce::DynamicObject::Ptr row = new juce::DynamicObject();
            row->setProperty("song_notes", juce::String::fromUTF8(proj.songNotes.c_str()));
            row->setProperty("bytes", static_cast<int>(proj.songNotes.size()));
            stack.setLastResultMessage(juce::JSON::toString(juce::var(row.get()), true).toStdString());
            return true;
        }});
    mRegistry.push_back({"set_song_notes",
        "Replace the song's notes with this plain text (up to 64 KB). One Undo puts the old notes back. "
        "Write only what the musician asked for; Tocco never fills notes in by itself.",
        true, makeSchema({{"text", makeProp("string", "The whole new text of the notes; empty clears them.")}}, {"text"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<SetSongNotesCommand>(args["text"].toString().toStdString()), proj);
        }});
    mRegistry.push_back({"export_song_notes", "Write the song's notes to NOTES.txt (UTF-8) in a folder. Writes a file; changes nothing in the song.",
        true, makeSchema({{"destination_folder", makePathProp("Folder to write NOTES.txt into.", PathPolicy::kDestination)}}, {"destination_folder"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            juce::File folder;
            std::string error;
            if (proj.songNotes.empty()) { stack.setLastErrorMsg("This song has no notes to export yet."); return false; }
            if (!resolveExportDestination("destination_folder", args["destination_folder"].toString().toStdString(), proj, folder, error)
                || (!folder.isDirectory() && !folder.createDirectory())
                || !writeSongNotesFile(folder.getChildFile(kSongNotesFileName), proj.songNotes, error)) {
                stack.setLastErrorMsg(error.empty() ? "Could not create the folder for the notes." : error);
                return false;
            }
            stack.setLastResultMessage("Song notes written to " + folder.getChildFile(kSongNotesFileName).getFullPathName().toStdString());
            return true;
        }});

    // 56l. export_lyrics (F41 - LyricMapper JSON Handoff)
    mRegistry.push_back({
        "export_lyrics",
        "Export structured lyric syllables, pitch, and precise time positions into a JSON file for Ostinati consumption.",
        true,
        makeSchema({
            {"destination_folder", makePathProp("Target directory where the lyrics JSON file will be written.", PathPolicy::kDestination)},
            {"filename", makePathProp("Optional filename (defaults to 'lyrics.json').", PathPolicy::kFileName)}
        }, {"destination_folder"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            ExportLyricsParams p;
            p.destinationFolder = obj->getProperty("destination_folder").toString().toStdString();
            if (obj->hasProperty("filename")) p.filename = obj->getProperty("filename").toString().toStdString();
            // F72: writing a file elsewhere is not an edit of the song: no Undo step, nothing unsaved.
            return stack.executeDirect(std::make_unique<ExportLyricsCommand>(p), proj);
        }
    });

    // 56m. export_for_ostinati (F41 - Complete Ostinati Handoff Package)
    mRegistry.push_back({
        "export_for_ostinati",
        "Export master render, stems, lyrics JSON, song card, and project archive in one folder for Ostinati handoff.",
        true,
        makeSchema({
            {"destination_folder", makePathProp("Target parent directory where the Ostinati handoff bundle will be created.", PathPolicy::kDestination)},
            {"format", makeProp("string", "Audio format ('wav', 'mp3', 'aac', default 'wav').")},
            {"bit_depth", makeProp("number", "Bit depth (16, 24, 32, default 24).")}
        }, {"destination_folder"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            OstinatiExportParams p;
            p.destinationFolder = obj->getProperty("destination_folder").toString().toStdString();
            if (obj->hasProperty("format")) p.format = obj->getProperty("format").toString().toStdString();
            if (obj->hasProperty("bit_depth")) p.bitDepth = static_cast<int>(obj->getProperty("bit_depth"));
            return stack.executeDirect(std::make_unique<ExportForOstinatiCommand>(p), proj); // F72: no Undo step
        }
    });

    // 56n. analyze_song (F43 Sitting 1 - Import and Analyze Reference Audio)
    mRegistry.push_back({
        "analyze_song",
        "Set an audio file as the song's reference track and analyze its tempo, key, chord markers and section structure. This changes the song, as one undoable step.",
        true,
        makeSchema({
            {"audio_path", makePathProp("Absolute path to imported audio file.", PathPolicy::kAnywhere)},
            {"fallback_bpm", makeProp("number", "Optional fallback BPM (default 120.0).")},
            {"fallback_key", makeProp("string", "Optional fallback key (default 'C').")}
        }, {"audio_path"}),
        [this](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& err) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string path = obj->getProperty("audio_path").toString().toStdString();
            double bpm = obj->hasProperty("fallback_bpm") ? static_cast<double>(obj->getProperty("fallback_bpm")) : 120.0;
            std::string key = obj->hasProperty("fallback_key") ? obj->getProperty("fallback_key").toString().toStdString() : "C";
            ProjectState source = proj;
            struct CompletedAnalysis {
                std::string referencePath;
                SongAnalysisData analysis;
            };
            auto completed = std::make_shared<CompletedAnalysis>();
            std::weak_ptr<std::atomic<bool>> alive = mAliveToken;
            ProjectState* targetProject = &proj;
            UndoStack* targetStack = &stack;
            if (proj.projectId.empty()) proj.projectId = juce::Uuid().toString().toStdString();
            ProjectJobContext context{proj.projectId, 0, stack.getVersion(), {"song_analysis"},
                                      juce::Uuid().toString().toStdString()};
            const auto jobId = JobQueue::getSharedJobQueue().enqueue(
                "song_analysis", "Analyze Imported Song", 5,
                [source, path, bpm, key, completed](std::function<bool()> isCancelled,
                                         std::function<void(float)> progress,
                                         std::string& jobError,
                                         std::string& resultRef) mutable {
                    AnalyzeImportedSongCommand command(path, bpm, key, isCancelled, progress);
                    if (!command.execute(source)) {
                        jobError = command.getErrorMessage();
                        return false;
                    }
                    completed->referencePath = source.referenceTrackPath;
                    completed->analysis = source.songAnalysis;
                    resultRef = SongAnalyzer::toJson(source.songAnalysis);
                    return true;
                },
                [alive, targetProject, targetStack, completed, context](const Job& job) {
                    auto token = alive.lock();
                    if (!token || !token->load() || job.status != JobStatus::Done ||
                        !completed->analysis.hasAnalysis) return;
                    std::string reason;
                    if (!JobQueue::getSharedJobQueue().claimProjectCompletion(job.jobId,
                            targetProject->projectId, 0, targetStack->getVersion(),
                            context.affectedIds, reason)) return;
                    targetStack->executeCommand(
                        std::make_unique<AnalyzeImportedSongCommand>(
                            completed->referencePath, completed->analysis, true), *targetProject);
                }, "", nullptr, context);
            if (jobId.empty()) err = "Song analysis could not be queued";
            return !jobId.empty();
        }
    });

    // 56o. adopt_analysis (F43 Sitting 1 - Adopt Analyzed Song Tempo Map and Key)
    mRegistry.push_back({
        "adopt_analysis",
        "Adopt analyzed song tempo map, key, and section markers into active project state.",
        true,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<AdoptAnalysisCommand>(), proj);
        }
    });

    // 56p. update_detected_downbeat (F43 Sitting 1 - Drag/Update Detected Downbeat)
    mRegistry.push_back({
        "update_detected_downbeat",
        "Update the detected start beat or BPM of a downbeat event in song analysis.",
        true,
        makeSchema({
            {"event_index", makeProp("integer", "0-based index of the detected downbeat event.")},
            {"new_start_beat", makeProp("number", "New start beat position.")},
            {"new_bpm", makeProp("number", "Optional updated BPM for this event segment (default 0.0 for unchanged).")}
        }, {"event_index", "new_start_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            size_t idx = static_cast<size_t>(static_cast<int>(obj->getProperty("event_index")));
            double startBeat = static_cast<double>(obj->getProperty("new_start_beat"));
            double bpm = obj->hasProperty("new_bpm") ? static_cast<double>(obj->getProperty("new_bpm")) : 0.0;
            return stack.executeCommand(std::make_unique<UpdateDetectedDownbeatCommand>(idx, startBeat, bpm), proj);
        }
    });

    // Compatibility tool name retained. The shared result label tells the
    // caller whether a model separated sources or the fallback split bands.
    mRegistry.push_back({
        "separate_stems",
        "Separate audio offline into vocals, drums, bass, and other with the registered local model. If its verified runtime is unavailable, return explicitly labelled frequency bands instead.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Optional target track ID containing audio region.")},
            {"audio_path", makePathProp("Optional audio file path (defaults to reference track or project audio).", PathPolicy::kAnywhere)}
        }),
        [this](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& err) {
            auto* obj = args.getDynamicObject();
            std::string trackId = (obj && obj->hasProperty("track_id")) ? obj->getProperty("track_id").toString().toStdString() : "";
            std::string audioPath = (obj && obj->hasProperty("audio_path")) ? obj->getProperty("audio_path").toString().toStdString() : "";
            ProjectState source = proj;
            auto completed = std::make_shared<StemSeparationResult>();
            std::weak_ptr<std::atomic<bool>> alive = mAliveToken;
            ProjectState* targetProject = &proj;
            UndoStack* targetStack = &stack;
            if (proj.projectId.empty()) proj.projectId = juce::Uuid().toString().toStdString();
            std::vector<std::string> affectedIds;
            for (const auto& track : proj.tracks) affectedIds.push_back(track.id);
            ProjectJobContext context{proj.projectId, 0, stack.getVersion(), std::move(affectedIds),
                                      juce::Uuid().toString().toStdString()};
            const auto jobId = JobQueue::getSharedJobQueue().enqueue(
                "source_separation", "Separate Into Stems", 300,
                [source, trackId, audioPath, completed](std::function<bool()> isCancelled,
                                             std::function<void(float)> progress,
                                             std::string& jobError,
                                             std::string& resultRef) mutable {
                    progress(0.05f);
                    SeparateStemsCommand command(trackId, audioPath, isCancelled);
                    command.setProgressReporter(progress);
                    if (!command.execute(source)) {
                        jobError = command.getErrorMessage();
                        return false;
                    }
                    *completed = command.getResult();
                    progress(1.0f);
                    resultRef = completed->displayLabel;
                    return true;
                },
                [alive, targetProject, targetStack, completed, context](const Job& job) {
                    auto token = alive.lock();
                    if (!token || !token->load() || job.status != JobStatus::Done ||
                        !completed->success) return;
                    std::string reason;
                    if (!JobQueue::getSharedJobQueue().claimProjectCompletion(job.jobId,
                            targetProject->projectId, 0, targetStack->getVersion(),
                            context.affectedIds, reason)) return;
                    targetStack->executeCommand(
                        std::make_unique<SeparateStemsCommand>(*completed), *targetProject);
                }, "", nullptr, context);
            if (jobId.empty()) err = "Stem separation could not be queued";
            return !jobId.empty();
        }
    });

    // 56r. propose_arrangement (F43 Sitting 3 - "Something Like This" Arrangement Proposals)
    mRegistry.push_back({
        "propose_arrangement",
        "Propose tempo, key, section markers, drummer character, and muted accompaniment regions in the neighbourhood of imported/analyzed song without melodic copying.",
        true,
        makeSchema({
            {"source_path", makePathProp("Optional audio path for analysis if no song active in project.", PathPolicy::kAnywhere)},
            {"neighbourhood_radius", makeProp("number", "Optional radius offset fraction (default 0.05).")}
        }),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            std::string srcPath = (obj && obj->hasProperty("source_path")) ? obj->getProperty("source_path").toString().toStdString() : "";
            double radius = (obj && obj->hasProperty("neighbourhood_radius")) ? static_cast<double>(obj->getProperty("neighbourhood_radius")) : 0.05;
            auto cmd = std::make_unique<ProposeArrangementCommand>(srcPath, radius);
            // R38 N44: this used to write "Propose arrangement failed" into the out text, which the
            // door shows INSTEAD of the command's own reason, so an AI never learned why. The
            // command's refusal (stack.getLastErrorMsg) now reaches it unchanged.
            return stack.executeCommand(std::move(cmd), proj);
        }
    });

    // 56b. generate_variation (F43 Sitting 4 - Whole-Arrangement Variations)
    mRegistry.push_back({
        "generate_variation",
        "Generate a side-by-side whole-arrangement variation (feel_shift, density_shift, reinstrument, whole_arrangement) with F29 measurements.",
        true,
        makeSchema({
            {"variation_type", makeProp("string", "Optional variation type (feel_shift, density_shift, reinstrument, whole_arrangement, default: whole_arrangement).")},
            {"budget_max_cost", makeProp("number", "Optional budget max cost ceiling (default 0.50).")},
            {"target_section", makeProp("string", "Optional target section name or ID.")}
        }),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& err) {
            auto* obj = args.getDynamicObject();
            std::string varType = (obj && obj->hasProperty("variation_type")) ? obj->getProperty("variation_type").toString().toStdString() : "whole_arrangement";
            double maxCost = (obj && obj->hasProperty("budget_max_cost")) ? static_cast<double>(obj->getProperty("budget_max_cost")) : 0.50;
            std::string targetSec = (obj && obj->hasProperty("target_section")) ? obj->getProperty("target_section").toString().toStdString() : "";
            ProjectState source = proj;
            LastVariation::clear();
            const auto jobId = JobQueue::getSharedJobQueue().enqueue(
                "generate_variation", "Generate Variation — estimated cost 0.10", 1,
                [source, varType, maxCost, targetSec](std::function<bool()> isCancelled,
                                                     std::function<void(float)> progress,
                                                     std::string& jobError,
                                                     std::string& resultRef) mutable {
                    GenerateVariationCommand command(varType, maxCost, targetSec, false, isCancelled);
                    progress(0.05f);
                    if (!command.execute(source)) {
                        jobError = command.getErrorMessage();
                        return false;
                    }
                    if (isCancelled()) { jobError = "Variation generation was cancelled"; return false; }
                    progress(1.0f);
                    resultRef = command.getResult().variationId;
                    return true;
                });
            if (jobId.empty()) err = "Variation generation could not be queued";
            return !jobId.empty();
        }
    });

    // 56c. accept_variation (R20 s3 - a generated variation can be kept)
    mRegistry.push_back({
        "accept_variation",
        "Adopt the variation this session last generated, replacing the current arrangement. Undoable.",
        true,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& err) {
            // No argument: both surfaces accept the same variation, the one
            // LastVariation holds, so the menu and the agent cannot disagree
            // about which one is on offer (Rule 21).
            auto cmd = std::make_unique<AcceptVariationCommand>();
            bool ok = stack.executeCommand(std::move(cmd), proj);
            if (!ok) {
                err = stack.getLastErrorMsg();
            }
            return ok;
        }
    });

    mRegistry.push_back({"analyze_pitch", "Analyze a monophonic take without changing it. Reads takes up to 20 minutes, read whole; a longer take is refused. Returns a cancellable job with notes, confidence and source SHA.", false,
        makeSchema({{"region_id", makeProp("string", "Audio region")}, {"take_id", makeProp("string", "Optional take; active by default")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& id) {
            std::string error;
            id = enqueuePitchAnalysis(project, args.getProperty("region_id", "").toString().toStdString(),
                args.getProperty("take_id", "").toString().toStdString(), nullptr, error);
            if (id.empty()) stack.setLastErrorMsg(error);
            return !id.empty();
        }});

    // Hearing H4: how a take was sung, at its times. Read-only job, plain text.
    mRegistry.push_back({"hear_delivery", "Read how a recorded take was sung, without changing it: each phrase with its "
        "time and level against the take's typical phrase (pushes / holds back), short breaks where the pitch drops out "
        "while the voice keeps sounding, how each long note is held (vibrato width and speed, or straight), and where "
        "each phrase comes in against the beat. Breaks are counted per phrase with the longest three named; breaks=all "
        "lists every one. Measured, never graded. Returns a cancellable job; its result is text.", false,
        makeSchema({{"region_id", makeProp("string", "Audio region")}, {"take_id", makeProp("string", "Optional take; active by default")},
                    {"breaks", makeProp("string", "Optional: summary (default: count and the longest three per phrase) or all (every break on its own line).")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& id) {
            std::string error;
            const auto breaks = args.getProperty("breaks", "summary").toString().trim().toLowerCase();
            if (breaks != "summary" && breaks != "all") {   // R38 N40: refused, never guessed
                stack.setLastErrorMsg("breaks must be summary or all (got \"" + breaks.toStdString() + "\").");
                return false;
            }
            id = enqueueDeliveryReading(project, args.getProperty("region_id", "").toString().toStdString(),
                args.getProperty("take_id", "").toString().toStdString(), nullptr, error, breaks == "all");
            if (id.empty()) stack.setLastErrorMsg(error);
            return !id.empty();
        }});

    // R38 N41: a recording's tempo, measured from its sound. Read-only job, a short JSON answer.
    mRegistry.push_back({"measure_recording_tempo", "Measure a recording's tempo from its sound, without changing it "
        "(no AI call): BPM to 0.05, where a beat falls, whether each minute agrees (steady), and the half or double "
        "reading when it is close. Tocco runs this by itself after an import whose tempo is not known. Returns a "
        "cancellable job. To put the song on the recording's grid, ask the person, then adopt_recording_tempo with the "
        "measured bpm and first_beat_sec (not set_region_loop_bpm then set_tempo: that stretches the length twice).", false,
        makeSchema({{"region_id", makeProp("string", "Audio region")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& id) {
            std::string error;
            id = enqueueTempoMeasurement(project, args.getProperty("region_id", "").toString().toStdString(), nullptr, error);
            if (id.empty()) stack.setLastErrorMsg(error);
            return !id.empty();
        }});
    mRegistry.push_back({"read_song_card", "Everything Tocco can measure about a recorded vocal, on one card of about "
        "1.5 KB: its tempo (and whether the song follows it), key and range of the sung notes, phrases and where the voice "
        "rests, where it pushes, and big moments (leaps, sighs), each line naming the tool for the detail. Start here "
        "instead of several long reads. Read-only; returns a job whose result is text.", false,
        makeSchema({{"region_id", makeProp("string", "Audio region (the vocal)")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& id) {
            std::string error;
            id = enqueueSongCard(project, args.getProperty("region_id", "").toString().toStdString(), nullptr, error);
            if (id.empty()) stack.setLastErrorMsg(error);
            return !id.empty();
        }});
    mRegistry.push_back({"adopt_recording_tempo", "Set the song's tempo to a recording's own tempo (from "
        "measure_recording_tempo) in one undoable step. The recording keeps its own speed and length; with align_beats "
        "(default true) it moves later by under a beat so its beats land on the grid's beats. Which beat starts a bar is "
        "not measured. Changes the song: ask the person first.", true,
        makeSchema({{"region_id", makeProp("string", "Audio region")}, {"bpm", makeProp("number", "The measured tempo, 30-300.")},
                    {"first_beat_sec", makeProp("number", "Where a beat falls in the file, seconds (from the measurement). Default 0.")},
                    {"align_beats", makeProp("boolean", "Move the recording so its beats land on the grid. Default true.")}}, {"region_id", "bpm"}),
        [](const juce::var& args, ProjectState& project, AudioEngine& engine, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<AdoptRecordingTempoCommand>(engine,
                args.getProperty("region_id", "").toString().toStdString(), double(args.getProperty("bpm", 0.0)),
                double(args.getProperty("first_beat_sec", 0.0)), bool(args.getProperty("align_beats", true))), project);
        }});

    // Hearing H5b: the catalogue's ideas Tocco can see in a take's notes, by moment. Read-only job, plain text.
    mRegistry.push_back({"spot_musical_ideas", "Find musical ideas from the catalogue in a recorded take's notes, "
        "without changing it: each sigh (a phrase ending on a falling half or whole step), leap up of a fifth or more "
        "onto a held note, falling lament line, and five-note figure sung three or more times close together, with its time, its "
        "notes, and its bar and beat when known. Note shapes, not meanings: check the word sung at each moment "
        "(hear_words) and read the idea (read_musical_idea) before leaning on one. Ideas the person marked wrong are "
        "left out. Returns a cancellable job; its result is text.", false,
        makeSchema({{"region_id", makeProp("string", "Audio region")}, {"take_id", makeProp("string", "Optional take; active by default")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& id) {
            std::string error;
            id = enqueueIdeaSpotting(project, args.getProperty("region_id", "").toString().toStdString(),
                args.getProperty("take_id", "").toString().toStdString(), nullptr, error);
            if (id.empty()) stack.setLastErrorMsg(error);
            return !id.empty();
        }});

    // Hearing H5d: measured checks of a part against the vocal and the sheet. Read-only job, plain text.
    mRegistry.push_back({"check_part_fit", "Check a part you wrote (a MIDI region) against a recorded vocal and the What "
        "I Heard sheet, without changing anything. Four questions, each with what was measured and whether it holds: "
        "room where the voice is busy (fewer notes while it sings than in its rests), busier where the voice pushes "
        "(+3 dB phrases), a change at each turn the sheet names, and no half-step clash with the sung note. Measured, "
        "never graded: a part may break one on purpose, but say so to the person. Fix the part and check again. "
        "Returns a cancellable job; its result is text.", false,
        makeSchema({{"vocal_region_id", makeProp("string", "The recorded vocal (audio region)")},
                    {"part_region_id", makeProp("string", "The part to check (MIDI region)")}}, {"vocal_region_id", "part_region_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& id) {
            std::string error;
            id = enqueueFitCheck(project, args.getProperty("vocal_region_id", "").toString().toStdString(),
                args.getProperty("part_region_id", "").toString().toStdString(), nullptr, error);
            if (id.empty()) stack.setLastErrorMsg(error);
            return !id.empty();
        }});

    // Hearing H2: the words of a recorded take, read by the offline speech reader. Read-only job.
    mRegistry.push_back({"hear_words", "Read the words of a recorded take, without changing the song: each voiced "
        "stretch with its time and the words heard in it, words the reader was unsure of marked (?), and the stretches "
        "where no voice was detected (never read). Read by a machine: it can mishear and can invent words over music, "
        "so confirm doubtful words with the person. Needs a speech reader installed (see ask_to_install_speech_reader). "
        "Returns a cancellable job; its result is text.", false,
        makeSchema({{"region_id", makeProp("string", "Audio region")}, {"take_id", makeProp("string", "Optional take; active by default")}}, {"region_id"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& id) {
            std::string error;
            id = enqueueWordsReading(project, args.getProperty("region_id", "").toString().toStdString(),
                args.getProperty("take_id", "").toString().toStdString(), nullptr, error);
            if (id.empty()) stack.setLastErrorMsg(error);
            return !id.empty();
        }});

    // Hearing H2 part 2: words the person has agreed to go into the song, one undoable step. Tocco writes the
    // source line itself (rule 2); the AI only says which of two honest origins the words have.
    mRegistry.push_back({"set_recording_words", "Put words into a recording's lyrics, as one undoable step, once the "
        "person agrees they are the words. from='speech_reader': hear_words read them and the person checked them "
        "(correct every (?) word with them first). from='the_person': the person gave you the words. Tocco records "
        "the source and the date beside the words. Empty words clear them. Never put in an unchecked reading.", true,
        makeSchema({{"region_id", makeProp("string", "Audio region")},
                    {"words", makeProp("string", "The words, as plain text; newlines between lines are kept")},
                    {"from", makeEnumProp("string", "Where the words came from", {"speech_reader", "the_person"})}},
                   {"region_id", "words", "from"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string&) {
            const auto from = args.getProperty("from", "").toString();
            if (from != "speech_reader" && from != "the_person") {
                stack.setLastErrorMsg("from must be 'speech_reader' or 'the_person'."); return false;
            }
            const auto regionId = args.getProperty("region_id", "").toString().toStdString();
            const Region* region = findRegion(project, regionId).second;
            const auto source = recordingWordsSource(from == "the_person" ? WordsDoor::AiFromThePerson : WordsDoor::AiFromSpeechReader,
                                                     region ? region->activeTakeId : "");
            return stack.executeCommand(std::make_unique<SetRecordingWordsCommand>(
                regionId, args.getProperty("words", "").toString().toStdString(), source), project);
        }});

    // Hearing H3: the What I Heard sheet. Meaning is never measured; the AI's reading is written where the
    // person sees and corrects it, each point at a moment of a recording, and the person's word stands.
    mRegistry.push_back({"read_heard_sheet", "Read the What I Heard sheet: every point (what the song is about, its "
        "mood, where it turns), the moment of the recording it points at, who wrote it, and, where the person "
        "changed an AI's point, what the AI had written. Read it before writing more, and after the person has looked.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState& project, AudioEngine&, UndoStack&, std::string& out) {
            out = heardSheetText(project);
            return true;
        }});
    mRegistry.push_back({"add_heard_points", "Write what you heard onto the What I Heard sheet, one undoable step. "
        "Each point is tied to a moment of a recording: say what you heard there, not a grade. kind is about, mood, "
        "turn or other. The person sees the sheet in File > What I Heard and can change any point; their changes "
        "are theirs, and you cannot change them back.", true,
        makeSchema({{"points", makeArrayProp("object", "[{\"region_id\": \"r1\", \"at_seconds\": 42.0, \"kind\": \"turn\", "
                                                       "\"text\": \"...\"}], up to 50 per call.")}}, {"points"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string&) {
            std::vector<NewHeardPoint> adds;
            const auto* list = args.getProperty("points", {}).getArray();
            if (!list || list->isEmpty()) { stack.setLastErrorMsg("points must be a list of at least one point."); return false; }
            for (const auto& item : *list) {
                NewHeardPoint add{item.getProperty("region_id", "").toString().toStdString(),
                                  static_cast<double>(item.getProperty("at_seconds", -1.0)),
                                  item.getProperty("kind", "").toString().toStdString(),
                                  item.getProperty("text", "").toString().toStdString()};
                if (const auto why = heardMomentProblem(project, add.regionId, add.atSeconds); !why.empty()) {
                    stack.setLastErrorMsg(why + " Nothing was added."); return false;
                }
                adds.push_back(std::move(add));
            }
            return stack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Ai, std::move(adds),
                                                                                 std::vector<HeardChange>{}), project);
        }});
    mRegistry.push_back({"change_heard_point", "Change the words of one of your own points on the What I Heard sheet, "
        "or remove it with empty text, as one undoable step. Refused for a point the person wrote or changed: that "
        "point is theirs; ask them, or add a point of your own.", true,
        makeSchema({{"point_id", makeProp("string", "From read_heard_sheet, e.g. heard_3")},
                    {"text", makeProp("string", "The new words; empty removes the point")}}, {"point_id", "text"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string&) {
            std::vector<HeardChange> changes{{args.getProperty("point_id", "").toString().toStdString(),
                                              args.getProperty("text", "").toString().toStdString()}};
            return stack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Ai, std::vector<NewHeardPoint>{},
                                                                                 std::move(changes)), project);
        }});

    // Hearing H5a: the catalogue of musical ideas, the "hat" (Sowily: "We mine them for your gold"). Read freely;
    // an AI may add, but its additions stay unchecked until the person checks them in File > Musical Ideas.
    mRegistry.push_back({"find_musical_ideas", "Look up musical ideas by what you want the music to do or mean (e.g. "
        "'release after holding back', 'defiant joy', 'grief'). Each idea is an ingredient used across centuries: how it "
        "looks in notes, what it has meant, where it shows up, and whether the person has checked it. Use it to look "
        "past your first idea; tie anything you use to a moment in this vocal. No query lists every idea.", false,
        makeSchema({{"query", makeProp("string", "What the music should do or mean; empty lists everything")},
                    {"limit", makeProp("number", "Most ideas to return (default 8, at most 50)")}}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack&, std::string& out) {
            std::string error;
            const auto all = loadMusicalIdeas(error);
            const auto query = args.getProperty("query", "").toString().toStdString();
            const auto limit = static_cast<size_t>(juce::jlimit(1, 50, static_cast<int>(args.getProperty("limit", query.empty() ? 50 : 8))));
            out = musicalIdeasLookupText(findMusicalIdeas(all, query, limit), query, all.size());
            if (!error.empty()) out += "Note: " + error + " Only the built-in ideas are shown.\n";
            return true;
        }});
    mRegistry.push_back({"read_musical_idea", "Read one musical idea in full, by its id from find_musical_ideas.", false,
        makeSchema({{"id", makeProp("string", "The idea's id, e.g. sigh")}}, {"id"}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack& stack, std::string& out) {
            std::string error;
            const auto id = args.getProperty("id", "").toString().toStdString();
            for (const auto& idea : loadMusicalIdeas(error)) if (idea.id == id) { out = musicalIdeaText(idea); return true; }
            stack.setLastErrorMsg("There is no musical idea " + id + ". find_musical_ideas lists them.");
            return false;
        }});
    mRegistry.push_back({"add_musical_idea", "Add a musical idea to the catalogue. It is marked 'added by an AI' and "
        "'unchecked' until the person checks it. Never put in a protected song's melody or words: name songs and years "
        "only. Give a source if you have one; otherwise it is recorded as your memory.", false,
        makeSchema({{"name", makeProp("string", "Plain words first, the scholar's word in brackets")},
                    {"what", makeProp("string", "What it is, for someone who does not read music")},
                    {"notes", makeProp("string", "How it looks in notes")},
                    {"meant", makeProp("string", "What it has meant")},
                    {"set_against", makeProp("string", "What it usually answers or contrasts with")},
                    {"examples", makeProp("string", "Songs and moments, by name and year only")},
                    {"source", makeProp("string", "A citable source, if any")}}, {"name", "what", "notes"}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack& stack, std::string& out) {
            auto get = [&args](const char* key) { return args.getProperty(key, "").toString().toStdString(); };
            MusicalIdea idea{"", get("name"), get("what"), get("notes"), get("meant"), get("set_against"), get("examples"),
                             get("source"), "an AI", "unchecked"};
            if (const auto why = saveMusicalIdea(idea); !why.empty()) { stack.setLastErrorMsg(why); return false; }
            out = "Added " + idea.id + " (\"" + idea.name + "\"), unchecked until the person checks it in File > Musical Ideas.";
            return true;
        }});

    // Hearing H5c: the person's correction on the What I Heard sheet, proposed as a catalogue idea. Tocco writes where
    // it came from; the AI only names the point. It waits for the person's word in File > Musical Ideas.
    mRegistry.push_back({"propose_idea_from_correction", "Propose a musical idea for the catalogue from the person's "
        "correction on the What I Heard sheet: a point they wrote, or changed from what an AI wrote (read_heard_sheet "
        "shows which). Say the general idea their correction teaches, not this song's melody or words. Tocco records "
        "which point and what they wrote; the idea waits, unchecked, until the person accepts it (Checked: I agree) or "
        "rejects it (Wrong: leave it out) in File > Musical Ideas. One idea per correction.", false,
        makeSchema({{"point_id", makeProp("string", "The sheet point the person wrote or changed, e.g. heard_3")},
                    {"name", makeProp("string", "Plain words first, the scholar's word in brackets")},
                    {"what", makeProp("string", "What it is, for someone who does not read music")},
                    {"notes", makeProp("string", "How it looks in notes")},
                    {"meant", makeProp("string", "What it means, in the person's terms")},
                    {"set_against", makeProp("string", "What it answers or contrasts with (e.g. what the AI first heard)")},
                    {"examples", makeProp("string", "Other songs and moments, by name and year only")}},
                   {"point_id", "name", "what", "notes"}),
        [](const juce::var& args, ProjectState& project, AudioEngine&, UndoStack& stack, std::string& out) {
            auto get = [&args](const char* key) { return args.getProperty(key, "").toString().toStdString(); };
            MusicalIdea idea{"", get("name"), get("what"), get("notes"), get("meant"), get("set_against"), get("examples"),
                             "", "an AI", "unchecked"};
            if (const auto why = proposeIdeaFromCorrection(project, get("point_id"), idea); !why.empty()) {
                stack.setLastErrorMsg(why); return false;
            }
            out = "Proposed " + idea.id + " (\"" + idea.name + "\") from the person's correction " + get("point_id")
                + ". It waits for their word in File > Musical Ideas; tell them it is there.";
            return true;
        }});

    // Hearing H2, both doors: an AI may ASK the person to install a speech reader. The question is
    // person-only (rule 4): answer_dialog can close it but cannot press an install button.
    mRegistry.push_back({"ask_to_install_speech_reader", "Ask the person, in Tocco's window, to install a speech reader "
        "so hear_words can read a vocal's words. The question lists each size (78 MB to 1.5 GB) and what it is good for; "
        "only the person can choose one, and nothing downloads until they do. Tell the person why you are asking. "
        "Afterwards, list_jobs shows a speech_model_install job if they chose one.", false,
        makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack& stack, std::string& out) {
            const auto why = showSpeechReaderInstall("An AI");
            if (!why.empty()) { stack.setLastErrorMsg(why); return false; }
            out = "The question is open in Tocco's window. Only the person can choose a size; ask them to.";
            return true;
        }});

    // 57. tune_take (F18 - True Pitch)
    mRegistry.push_back({
        "tune_take",
        "Perform non-destructive pitch correction on a take and render to a new take lane. Always starts from the ORIGINAL recording the take came from (a tuned take is traced back), so each strength is a fresh try; the new take records tuned_from_take_id.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Target region ID.")},
            {"take_id", makeProp("string", "Optional target take ID (defaults to active take).")},
            {"strength_pct", makeProp("number", "Correction 0–100; 0 is exact bypass. Confidence is separate.")},
            {"transpose_semitones", makeProp("number", "Optional -2 to +2 semitones; 0 corrects notes. Duration preserved; formant preservation unsupported.")},
            {"material", makeProp("string", "Supported: monophonic voice/instrument ('monophonic'). Polyphonic correction is refused.")},
            {"target_tuning", makeProp("string", "Optional project or declared tuning ID")},
            {"quantize_to_key", makeProp("boolean", "Target the project's key/scale")},
            {"selected_note", makeProp("integer", "Zero-based note in analyze_pitch; omit for all")},
            {"range_start_seconds", makeProp("number", "Source range start, default 0")},
            {"range_end_seconds", makeProp("number", "Source range end; omit for whole source")},
            {"target_hz", makeProp("number", "Optional explicit frequency for selected notes")},
            {"expected_source_sha256", makeProp("string", "Source identity from analyze_pitch; refuses changed source")},
            {"from_original", makeProp("boolean", "Default true; false selects exactly the named take")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::string takeId = obj->hasProperty("take_id") ? obj->getProperty("take_id").toString().toStdString() : "";
            float strengthPct = obj->hasProperty("strength_pct") ? static_cast<float>(obj->getProperty("strength_pct")) : 80.0f;
            auto [track, region] = findRegion(proj, regionId);
            if (region && region->type != RegionType::Audio)
                return stack.executeCommand(std::make_unique<TuneTakeCommand>(regionId,takeId,strengthPct),proj,&outCreatedId);
            PitchTakeOptions options; options.regionId=regionId; options.takeId=takeId; options.strength=strengthPct;
            options.transpose=static_cast<double>(args.getProperty("transpose_semitones",0));
            options.material=args.getProperty("material","monophonic").toString().toStdString();
            options.tuning=args.getProperty("target_tuning", "").toString().toStdString();
            options.quantizeToKey=static_cast<bool>(args.getProperty("quantize_to_key",false));
            options.selectedNote=static_cast<int>(args.getProperty("selected_note",-1));
            options.startSeconds=static_cast<double>(args.getProperty("range_start_seconds",0));
            options.endSeconds=static_cast<double>(args.getProperty("range_end_seconds",-1));
            options.targetHz=static_cast<double>(args.getProperty("target_hz",0));
            options.fromOriginal=static_cast<bool>(args.getProperty("from_original",true));
            options.expectedSourceHash=args.getProperty("expected_source_sha256", "").toString().toStdString();
            std::string error; outCreatedId=enqueuePitchTake(proj,stack,options,error);
            if (outCreatedId.empty()) stack.setLastErrorMsg(error);
            return !outCreatedId.empty();
        }
    });

    // 58. set_punch_bounds (F16 - Install The Switches)
    mRegistry.push_back({
        "set_punch_bounds",
        "Set punch in and punch out beat boundaries.",
        true,
        makeSchema({
            {"punch_in_beat", makeProp("number", "Start beat of punch window.")},
            {"punch_out_beat", makeProp("number", "End beat of punch window.")}
        }, {"punch_in_beat", "punch_out_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double inBeat = static_cast<double>(obj->getProperty("punch_in_beat"));
            double outBeat = static_cast<double>(obj->getProperty("punch_out_beat"));
            return stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(eng, inBeat, outBeat), proj);
        }
    });

    // 59. toggle_punch (F16 - Install The Switches)
    mRegistry.push_back({
        "toggle_punch",
        "Enable or disable punch in/out recording window.",
        true,
        makeSchema({
            {"enabled", makeProp("boolean", "True to enable punch recording, false to disable.")}
        }, {"enabled"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            bool enabled = static_cast<bool>(obj->getProperty("enabled"));
            return stack.executeCommand(std::make_unique<TogglePunchCommand>(eng, enabled), proj);
        }
    });

    // 59b. set_preroll (F34 - Punch For Real)
    mRegistry.push_back({
        "set_preroll",
        "Set pre-roll and post-roll durations in beats for punch recording.",
        true,
        makeSchema({
            {"pre_roll_beats", makeProp("number", "Pre-roll duration in beats.")},
            {"post_roll_beats", makeProp("number", "Post-roll duration in beats.")}
        }, {"pre_roll_beats", "post_roll_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double preRoll = static_cast<double>(obj->getProperty("pre_roll_beats"));
            double postRoll = static_cast<double>(obj->getProperty("post_roll_beats"));
            // F34c s2: the engine, so the two numbers reach the audio thread
            // that has to decide when a post-roll is over. The parameter was
            // unnamed here, which is how nobody noticed it was never used.
            return stack.executeCommand(std::make_unique<SetPrePostRollCommand>(eng, preRoll, postRoll), proj);
        }
    });

    // 59c. set_count_in (F34 - Punch For Real; sole registration since F34c s2)
    mRegistry.push_back({
        "set_count_in",
        "Set the recording count-in length in bars. 0 turns the count-in off.",
        true,
        makeSchema({
            {"count_in_bars", makeProp("number", "Number of count-in bars (0 = off).")}
        }, {"count_in_bars"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            int bars = static_cast<int>(obj->getProperty("count_in_bars"));
            return stack.executeCommand(std::make_unique<SetCountInBarsCommand>(eng, bars), proj);
        }
    });

    // 59d. get_punch_state (F34 - Punch For Real)
    mRegistry.push_back({
        "get_punch_state",
        "Get active punch in/out range, pre/post roll, and count-in configuration.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outCreatedId) {
            juce::DynamicObject::Ptr meta = new juce::DynamicObject();
            meta->setProperty("punch_enabled", proj.punchEnabled);
            meta->setProperty("punch_in_beat", proj.punchInBeat);
            meta->setProperty("punch_out_beat", proj.punchOutBeat);
            meta->setProperty("pre_roll_beats", proj.preRollBeats);
            meta->setProperty("post_roll_beats", proj.postRollBeats);
            meta->setProperty("count_in_bars", proj.countInBars);
            outCreatedId = juce::JSON::toString(juce::var(meta.get())).toStdString();
            return true;
        }
    });

    // 60. join_regions (F16 - Install The Switches)
    mRegistry.push_back({
        "join_regions",
        "Join two adjacent regions of the same track into a single region.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "The target track ID.")},
            {"region_id_1", makeProp("string", "First region ID.")},
            {"region_id_2", makeProp("string", "Second region ID.")}
        }, {"track_id", "region_id_1", "region_id_2"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string r1 = obj->getProperty("region_id_1").toString().toStdString();
            std::string r2 = obj->getProperty("region_id_2").toString().toStdString();
            return stack.executeCommand(std::make_unique<JoinRegionsCommand>(trackId, r1, r2), proj);
        }
    });

    // 61. reorder_track (F16 - Install The Switches)
    mRegistry.push_back({
        "reorder_track",
        "Move a track to a new index in the track order, identified by track_id or from_index.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Track ID to move.")},
            {"from_index", makeProp("integer", "Original track index (0-based, fallback).")},
            {"to_index", makeProp("integer", "New track index (0-based).")}
        }, {"to_index"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            int toIdx = static_cast<int>(obj->getProperty("to_index"));
            std::string trackId;
            if (obj->hasProperty("track_id")) {
                trackId = obj->getProperty("track_id").toString().toStdString();
            }
            if (trackId.empty() && obj->hasProperty("from_index")) {
                int fromIdx = static_cast<int>(obj->getProperty("from_index"));
                if (fromIdx >= 0 && fromIdx < static_cast<int>(proj.tracks.size())) {
                    trackId = proj.tracks[static_cast<size_t>(fromIdx)].id;
                }
            }
            if (trackId.empty()) return false;
            return stack.executeCommand(std::make_unique<ReorderTrackCommand>(trackId, toIdx), proj);
        }
    });

    // 62. copy_regions (F16 - Install The Switches)
    mRegistry.push_back({
        "copy_regions",
        "Copy specified region IDs to the global region clipboard.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "The track ID containing the regions.")},
            {"region_ids", makeArrayProp("string", "List of region IDs to copy.")}
        }, {"track_id", "region_ids"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::vector<std::string> regionIds;
            if (auto* arr = obj->getProperty("region_ids").getArray()) {
                for (const auto& item : *arr) regionIds.push_back(item.toString().toStdString());
            }
            return stack.executeCommand(std::make_unique<CopyRegionsCommand>(trackId, regionIds), proj);
        }
    });

    // 63. paste_regions (F16 - Install The Switches)
    mRegistry.push_back({
        "paste_regions",
        "Paste regions from global clipboard onto a track at target beat.",
        true,
        makeSchema({
            {"target_track_id", makeProp("string", "Target track ID.")},
            {"target_beat", makeProp("number", "Target start beat for pasted regions.")}
        }, {"target_track_id", "target_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string targetTrackId = obj->getProperty("target_track_id").toString().toStdString();
            double targetBeat = static_cast<double>(obj->getProperty("target_beat"));
            return stack.executeCommand(std::make_unique<PasteRegionsCommand>(targetTrackId, targetBeat), proj);
        }
    });

    // 64. splice_take (F25 - Crossfades and Comping)
    // splice_take: agent tool for take splicing -> SpliceTakeCommand
    juce::DynamicObject::Ptr spliceItemProps = new juce::DynamicObject();
    spliceItemProps->setProperty("split_beat", makeProp("number", "Beat position relative to region start where take choice begins."));
    spliceItemProps->setProperty("take_id", makeProp("string", "Take ID to select for this span."));

    juce::Array<juce::var> spliceItemRequired;
    spliceItemRequired.add("split_beat");
    spliceItemRequired.add("take_id");

    juce::DynamicObject::Ptr spliceItemObj = new juce::DynamicObject();
    spliceItemObj->setProperty("type", "object");
    spliceItemObj->setProperty("properties", juce::var(spliceItemProps.get()));
    spliceItemObj->setProperty("required", spliceItemRequired);

    juce::DynamicObject::Ptr splicesArrayProp = new juce::DynamicObject();
    splicesArrayProp->setProperty("type", "array");
    splicesArrayProp->setProperty("description", "Optional explicit list of take splices (split_beat, take_id).");
    splicesArrayProp->setProperty("items", juce::var(spliceItemObj.get()));

    juce::DynamicObject::Ptr spliceTakeSchema = new juce::DynamicObject();
    spliceTakeSchema->setProperty("type", "object");
    juce::DynamicObject::Ptr spliceTakeProps = new juce::DynamicObject();
    spliceTakeProps->setProperty("end_beat", makeProp("number", "Exclusive end relative to the region; preserves everything after it."));
    spliceTakeProps->setProperty("crossfade_beats", makeProp("number", "Overlap inside the comp interval, 0 to 1 beat, default 0.05."));
    spliceTakeProps->setProperty("region_id", makeProp("string", "Target region ID containing multiple takes."));
    spliceTakeProps->setProperty("splices", juce::var(splicesArrayProp.get()));
    spliceTakeSchema->setProperty("properties", juce::var(spliceTakeProps.get()));

    juce::Array<juce::var> spliceTakeRequired;
    spliceTakeRequired.add("region_id");
    spliceTakeSchema->setProperty("required", spliceTakeRequired);

    mRegistry.push_back({
        "splice_take",
        "Splice active takes into a comped region for a multi-take region.",
        true,
        juce::var(spliceTakeSchema.get()),
        [](const juce::var& args, ProjectState& proj, AudioEngine& engine, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            std::vector<TakeSpliceChoice> splices;
            if (obj->hasProperty("splices")) {
                if (auto* arr = obj->getProperty("splices").getArray()) {
                    for (int i = 0; i < arr->size(); ++i) {
                        if (auto* sObj = arr->getReference(i).getDynamicObject()) {
                            double beat = static_cast<double>(sObj->getProperty("split_beat"));
                            std::string tId = sObj->getProperty("take_id").toString().toStdString();
                            splices.push_back({ beat, tId });
                        }
                    }
                }
            }
            engine.previews().stopAll();
            return stack.executeCommand(std::make_unique<SpliceTakeCommand>(regionId, splices,
                double(args.getProperty("end_beat", -1)), double(args.getProperty("crossfade_beats", 0.05)), true), proj);
        }
    });

    // 64b. set_region_crossfade (F25 - Crossfades and Comping)
    mRegistry.push_back({
        "set_region_crossfade",
        "Set crossfade length and shape (equal_power or linear) for an audio region.",
        true,
        makeSchema({
            {"region_id", makeProp("string", "Target audio region ID.")},
            {"crossfade_beats", makeProp("number", "Crossfade overlap duration in beats.")},
            {"shape", makeEnumProp("string", "Crossfade shape: equal_power or linear (default equal_power).", {"equal_power", "linear"})}
        }, {"region_id", "crossfade_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            double beats = static_cast<double>(obj->getProperty("beat") ? obj->getProperty("beat") : obj->getProperty("crossfade_beats"));
            std::string shape = obj->hasProperty("shape") ? obj->getProperty("shape").toString().toStdString() : "equal_power";
            return stack.executeCommand(std::make_unique<SetRegionCrossfadeCommand>(regionId, beats, shape), proj);
        }
    });

    // 65. set_track_vca_group (R17 - The Switches That Do Something)
    mRegistry.push_back({
        "set_track_vca_group",
        "Set the VCA group index (0-8, 0=none) for a track.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"vca_group", makeProp("integer", "VCA group index (0 for none, 1-8 for groups 1-8).")}
        }, {"track_id", "vca_group"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine& engine, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            int vcaGroup = static_cast<int>(obj->getProperty("vca_group"));
            return stack.executeCommand(std::make_unique<SetTrackVcaGroupCommand>(engine, trackId, vcaGroup), proj);
        }
    });

    // 66. listen (F26 - The Harness Can Hear)
    mRegistry.push_back({
        "listen",
        "Perform offline render of beat range and compute perception measurements (peak, RMS, pitch, spectral centroid, flatness, clipping).",
        false,
        makeSchema({
            {"start_beat", makeProp("number", "Start beat position.")},
            {"end_beat", makeProp("number", "End beat position.")},
            {"track_id", makeProp("string", "Optional target track ID. Default master bus.")},
            {"bus_name", makeProp("string", "Optional target bus name.")}
        }, {"start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            std::string trackId = obj->hasProperty("track_id") ? obj->getProperty("track_id").toString().toStdString() : "";
            
            // N5: bus_name was accepted and dropped, so any bus name measured the whole mix.
            if (trackId.empty() && obj->hasProperty("bus_name")) trackId = obj->getProperty("bus_name").toString().toStdString();
            const bool targetExists = trackId.empty() || std::any_of(proj.tracks.begin(), proj.tracks.end(),
                [&trackId](const Track& t) { return t.id == trackId || t.name == trackId; });
            if (!targetExists) {
                outResult = "There is no track or bus called '" + trackId + "'. list_tracks names them.";
                return false;
            }

            std::string jobId = JobQueue::getSharedJobQueue().enqueue(
                "listen",
                "Listen: beats " + std::to_string(startBeat) + "-" + std::to_string(endBeat),
                1,
                [startBeat, endBeat, trackId, projCopy = proj](
                    std::function<bool()> isCancelled,
                    std::function<void(float)> updateProgress,
                    std::string& outError,
                    std::string& outResultRef) -> bool
                {
                    updateProgress(0.1f);
                    // N4: a render starts silent at its first beat, so a final chord ringing into
                    // the range read -120 dB. Starting earlier and cutting that part away lets held
                    // notes and reverb tails sound, as they do when the song plays through.
                    constexpr double kLeadInBeats = 16.0;
                    const double renderStart = std::max(0.0, startBeat - kLeadInBeats);
                    RenderRangeToBufferCommand renderCmd(renderStart, endBeat, 44100, trackId);
                    if (!renderCmd.execute(const_cast<ProjectState&>(projCopy))) {
                        outError = renderCmd.getErrorMessage();
                        return false;
                    }
                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(0.5f);
                    const auto& rendered = renderCmd.getBuffer();
                    const int leadIn = juce::jlimit(0, rendered.getNumSamples(), static_cast<int>(std::lround(
                        projCopy.tempoMap.beatsToSecondsSpan(renderStart, startBeat, projCopy.bpm) * 44100.0)));
                    juce::AudioBuffer<float> measured(rendered.getNumChannels(), rendered.getNumSamples() - leadIn);
                    for (int channel = 0; channel < rendered.getNumChannels(); ++channel)
                        measured.copyFrom(channel, 0, rendered, channel, leadIn, measured.getNumSamples());
                    
                    std::atomic<bool> cancelToken{false};
                    auto m = AudioMeasurementCalculator::compute(measured, 44100, endBeat - startBeat, "equal_temperament", &cancelToken);
                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(1.0f);
                    outResultRef = juce::JSON::toString(m.toVar()).toStdString();
                    return true;
                }
            );

            auto startWait = std::chrono::steady_clock::now();
            Job jobSnap;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startWait).count() < 3000) {
                if (JobQueue::getSharedJobQueue().getJob(jobId, jobSnap)) {
                    if (jobSnap.status == JobStatus::Done) {
                        outResult = jobSnap.resultRef;
                        return true;
                    }
                    if (jobSnap.status == JobStatus::Failed || jobSnap.status == JobStatus::Cancelled) {
                        outResult = jobSnap.error.empty() ? "Job failed or cancelled." : jobSnap.error;
                        return false;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            // N16: a long render outlasts this wait. Saying so stops an AI reading the job as the answer.
            outResult = "{\"job_id\":\"" + jobId + "\",\"status\":\"" + jobStatusToString(jobSnap.status)
                      + "\",\"note\":\"Still rendering. Call get_job with this job_id for the measurements.\"}";
            return true;
        }
    });

    // 67. describe_range (F26 - The Harness Can Hear)
    mRegistry.push_back({
        "describe_range",
        "Perform offline render of beat range and return factual natural-language perception description.",
        false,
        makeSchema({
            {"start_beat", makeProp("number", "Start beat position.")},
            {"end_beat", makeProp("number", "End beat position.")},
            {"track_id", makeProp("string", "Optional target track ID. Default master bus.")}
        }, {"start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            std::string trackId = obj->hasProperty("track_id") ? obj->getProperty("track_id").toString().toStdString() : "";
            
            std::string jobId = JobQueue::getSharedJobQueue().enqueue(
                "describe_range",
                "Describe Range: beats " + std::to_string(startBeat) + "-" + std::to_string(endBeat),
                1,
                [startBeat, endBeat, trackId, projCopy = proj](
                    std::function<bool()> isCancelled,
                    std::function<void(float)> updateProgress,
                    std::string& outError,
                    std::string& outResultRef) -> bool
                {
                    updateProgress(0.1f);
                    RenderRangeToBufferCommand renderCmd(startBeat, endBeat, 44100, trackId);
                    if (!renderCmd.execute(const_cast<ProjectState&>(projCopy))) {
                        outError = renderCmd.getErrorMessage();
                        return false;
                    }
                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(0.5f);
                    
                    std::atomic<bool> cancelToken{false};
                    auto m = AudioMeasurementCalculator::compute(renderCmd.getBuffer(), 44100, endBeat - startBeat, "equal_temperament", &cancelToken);
                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(1.0f);
                    outResultRef = m.describe(startBeat, endBeat, trackId.empty() ? "mix" : trackId);
                    return true;
                }
            );

            auto startWait = std::chrono::steady_clock::now();
            Job jobSnap;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startWait).count() < 3000) {
                if (JobQueue::getSharedJobQueue().getJob(jobId, jobSnap)) {
                    if (jobSnap.status == JobStatus::Done) {
                        outResult = jobSnap.resultRef;
                        return true;
                    }
                    if (jobSnap.status == JobStatus::Failed || jobSnap.status == JobStatus::Cancelled) {
                        outResult = jobSnap.error.empty() ? "Job failed or cancelled." : jobSnap.error;
                        return false;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            outResult = "{\"job_id\":\"" + jobId + "\",\"status\":\"" + jobStatusToString(jobSnap.status) + "\"}";
            return true;
        }
    });

    // 68. verify_range (F26 - The Harness Can Hear)
    mRegistry.push_back({
        "verify_range",
        "Verify audio quality and track isolation expectations over a beat range.",
        false,
        makeSchema({
            {"start_beat", makeProp("number", "Start beat position.")},
            {"end_beat", makeProp("number", "End beat position.")}
        }, {"start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            
            RangeExpectation exp;
            if (obj->hasProperty("min_peak_db")) exp.expectedPeakDbFSMin = static_cast<float>(static_cast<double>(obj->getProperty("min_peak_db")));
            if (obj->hasProperty("max_peak_db")) exp.expectedPeakDbFSMax = static_cast<float>(static_cast<double>(obj->getProperty("max_peak_db")));
            if (obj->hasProperty("expected_sounding_tracks")) {
                auto tracksArr = obj->getProperty("expected_sounding_tracks").getArray();
                if (tracksArr) {
                    for (const auto& t : *tracksArr) exp.expectedSoundingTracks.push_back(t.toString().toStdString());
                }
            }
            
            std::string jobId = JobQueue::getSharedJobQueue().enqueue(
                "verify_range",
                "Verify Range: beats " + std::to_string(startBeat) + "-" + std::to_string(endBeat),
                1,
                [startBeat, endBeat, exp, projCopy = proj](
                    std::function<bool()> isCancelled,
                    std::function<void(float)> updateProgress,
                    std::string& outError,
                    std::string& outResultRef) -> bool
                {
                    updateProgress(0.1f);
                    VerifyRangeCommand cmd = VerifyRangeCommand(startBeat, endBeat, exp);
                    cmd.setJobHooks(isCancelled, updateProgress);   // R34: moves, and can be stopped
                    if (!cmd.execute(const_cast<ProjectState&>(projCopy))) {
                        outError = cmd.getErrorMessage();
                        return false;
                    }
                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(1.0f);
                    outResultRef = cmd.getResult().toJsonString();
                    // R34: a range that was measured but missed an expectation used to come back
                    // "failed" with no text at all. Say so, and keep the measurements.
                    if (!cmd.getResult().met) {
                        const auto& r = cmd.getResult();
                        std::string why;
                        for (const auto& line : r.expectationsUnmet) why += (why.empty() ? "" : " ") + line;
                        for (const auto& line : r.standingWarnings) why += (why.empty() ? "" : " ") + line;
                        outError = "The range was measured and found a problem: "
                                 + (why.empty() ? std::string("see the measurements") : why);
                    }
                    return cmd.getResult().met;
                }
            );

            auto startWait = std::chrono::steady_clock::now();
            Job jobSnap;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startWait).count() < 3000) {
                if (JobQueue::getSharedJobQueue().getJob(jobId, jobSnap)) {
                    if (jobSnap.status == JobStatus::Done || jobSnap.status == JobStatus::Failed) {
                        outResult = jobSnap.resultRef.empty() ? jobSnap.error : jobSnap.resultRef;
                        return (jobSnap.status == JobStatus::Done);
                    }
                    if (jobSnap.status == JobStatus::Cancelled) {
                        outResult = "Job cancelled.";
                        return false;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            outResult = "{\"job_id\":\"" + jobId + "\",\"status\":\"" + jobStatusToString(jobSnap.status) + "\"}";
            return true;
        }
    });

    // 69. verify_asset (F26 - The Harness Can Hear)
    mRegistry.push_back({
        "verify_asset",
        "Verify local audio asset file against expected criteria (sample rate, channels, bit depth, max duration).",
        false,
        makeSchema({
            {"file_path", makePathProp("Path to target audio asset file.", PathPolicy::kInProject)}
        }, {"file_path"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string filePath = obj->getProperty("file_path").toString().toStdString();
            
            std::string jobId = JobQueue::getSharedJobQueue().enqueue(
                "verify_asset",
                "Verify Asset: " + filePath,
                1,
                [filePath, projCopy = proj](
                    std::function<bool()> isCancelled,
                    std::function<void(float)> updateProgress,
                    std::string& outError,
                    std::string& outResultRef) -> bool
                {
                    updateProgress(0.1f);
                    VerifyAssetCommand cmd(filePath);
                    if (!cmd.execute(const_cast<ProjectState&>(projCopy))) {
                        outError = cmd.getErrorMessage();
                        return false;
                    }
                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(1.0f);
                    outResultRef = juce::JSON::toString(cmd.getMeasurements().toVar()).toStdString();
                    return cmd.isValid();
                }
            );

            auto startWait = std::chrono::steady_clock::now();
            Job jobSnap;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startWait).count() < 3000) {
                if (JobQueue::getSharedJobQueue().getJob(jobId, jobSnap)) {
                    if (jobSnap.status == JobStatus::Done || jobSnap.status == JobStatus::Failed) {
                        outResult = jobSnap.resultRef.empty() ? jobSnap.error : jobSnap.resultRef;
                        return (jobSnap.status == JobStatus::Done);
                    }
                    if (jobSnap.status == JobStatus::Cancelled) {
                        outResult = "Job cancelled.";
                        return false;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            outResult = "{\"job_id\":\"" + jobId + "\",\"status\":\"" + jobStatusToString(jobSnap.status) + "\"}";
            return true;
        }
    });

    // 70. audit_project_assets (F29: Ears That Hear In Tune)
    mRegistry.push_back({
        "audit_project_assets",
        "Open every audio asset the project references, measure it, and report per-file peak/RMS/pitch plus any contradiction between the audio and what the project believes about it. Files that could not be opened come back measured:false and carry no measurement.",
        false,
        makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            AuditProjectAssetsCommand cmd;
            cmd.execute(proj);
            outResult = juce::JSON::toString(cmd.getResult().toVar()).toStdString();
            return true;
        }
    });

    // 71. suggest_part (F27 - The Seat Inside The Machine)
    mRegistry.push_back({
        "suggest_part",
        "Request an interior guest service capability proposal for a new MIDI part within a beat range.",
        false,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"start_beat", makeProp("number", "Start beat position.")},
            {"length_beats", makeProp("number", "Length in beats.")},
            {"service_id", makeProp("string", "Optional service ID (default 'singing_voice').")}
        }, {"track_id", "start_beat", "length_beats"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double lengthBeats = static_cast<double>(obj->getProperty("length_beats"));
            std::string serviceId = obj->hasProperty("service_id") ? obj->getProperty("service_id").toString().toStdString() : "singing_voice";
            return submitServiceTool(serviceId, "suggest_part", trackId, startBeat, lengthBeats, args, outResult);
        }
    });

    // 71. continue_part (F27 - The Seat Inside The Machine)
    mRegistry.push_back({
        "continue_part",
        "Request an interior guest service capability proposal extending an existing region.",
        false,
        makeSchema({
            {"region_id", makeProp("string", "Target region ID to extend.")},
            {"service_id", makeProp("string", "Optional service ID (default 'singing_voice').")}
        }, {"region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string regId = obj->getProperty("region_id").toString().toStdString();
            std::string serviceId = obj->hasProperty("service_id") ? obj->getProperty("service_id").toString().toStdString() : "singing_voice";
            auto [track, region] = findRegion(proj, regId);
            if (!region || !track) { outResult = "No region called '" + regId + "' exists in this song."; return false; }
            return submitServiceTool(serviceId, "continue_part", track->id, region->startBeat + region->lengthBeats, 4.0, args, outResult);
        }
    });

    // 72. critique_range (F27 - The Seat Inside The Machine)
    mRegistry.push_back({
        "critique_range",
        "Request an interior guest service assessment and suggestions for a beat range.",
        false,
        makeSchema({
            {"start_beat", makeProp("number", "Start beat position.")},
            {"end_beat", makeProp("number", "End beat position.")},
            {"service_id", makeProp("string", "Optional service ID (default 'singing_voice').")}
        }, {"start_beat", "end_beat"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack&, std::string& outResult) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            double startBeat = static_cast<double>(obj->getProperty("start_beat"));
            double endBeat = static_cast<double>(obj->getProperty("end_beat"));
            std::string serviceId = obj->hasProperty("service_id") ? obj->getProperty("service_id").toString().toStdString() : "singing_voice";
            return submitServiceTool(serviceId, "critique_range", "", startBeat, endBeat - startBeat, args, outResult);
        }
    });

    // 73. accept_proposal (F27 - The Seat Inside The Machine)
    mRegistry.push_back({
        "accept_proposal",
        "Accept a guest service proposal region or take in one undoable step.",
        true,
        makeSchema({
            {"track_id", makeProp("string", "Target track ID.")},
            {"region_id", makeProp("string", "Proposed region ID to commit.")}
        }, {"track_id", "region_id"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            std::string trackId = obj->getProperty("track_id").toString().toStdString();
            std::string regionId = obj->getProperty("region_id").toString().toStdString();
            return stack.executeCommand(std::make_unique<AcceptProposalCommand>(trackId, regionId), proj);
        }
    });

    // 74. set_service_budget (F27 - The Seat Inside The Machine)
    mRegistry.push_back({
        "set_service_budget",
        "Set the project interior service request budget limit.",
        true,
        makeSchema({
            {"budget", makeProp("integer", "Maximum interior service calls allowed (>= 0).")}
        }, {"budget"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            auto* obj = args.getDynamicObject();
            if (!obj) return false;
            int budget = static_cast<int>(obj->getProperty("budget"));
            return stack.executeCommand(std::make_unique<SetServiceBudgetCommand>(budget), proj);
        }
    });

    // Hearing H1: the sound check (agent/HearingCheck.h). Read-only.
    mRegistry.push_back({
        "what_can_you_hear",
        "Before you write music for a song, ask what Tocco can hear in it: each recording, how long it is, whether its "
        "notes and key can be read (analyze_pitch), and which layers Tocco cannot give yet (words, delivery). "
        "Plain text; it does not change the song.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& out) {
            out = hearingCheck(proj);
            return true;
        }
    });
    // R38 N43: the partner of what_can_you_hear: which parts Tocco plays, and what the AI writes.
    mRegistry.push_back({
        "what_can_you_play",
        "Before you write a part, ask what Tocco can play by itself: per part (drums, chords, bass, melody) which tool "
        "plays it and what you must write, and what it cannot play yet. Plain text, about 2 KB; it does not change the song.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& out) {
            out = playingCheck(proj);
            return true;
        }
    });

    // R39: how the song walks (normal, half-time, double-time), never its tempo. Sowily: ask when it cannot tell.
    mRegistry.push_back({
        "read_song_feel",
        "How the song walks: normal (backbeat on 2 and 4), half-time (one big backbeat on 3, felt at half the tempo) or "
        "double-time, and where Tocco got it (the person, or the drum notes). One line, under 250 characters. When it "
        "says not known, ask the person and then call set_song_feel. It does not change the song.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState& proj, AudioEngine&, UndoStack&, std::string& out) {
            out = song_feel::feelLine(proj);
            return true;
        }
    });
    mRegistry.push_back({
        "set_song_feel",
        "Record how the person says the song walks. Use only the person's answer, never a guess. A new drummer then "
        "starts in that feel (half_time style for half-time). Changes no tempo and no notes; one Undo.",
        true,
        makeSchema({
            {"feel", makeProp("string", "normal, half_time, double_time, or not_known to clear the person's word.")}
        }, {"feel"}),
        [](const juce::var& args, ProjectState& proj, AudioEngine&, UndoStack& stack, std::string&) {
            return stack.executeCommand(std::make_unique<SetSongFeelCommand>(args["feel"].toString().toStdString()), proj);
        }
    });

    // R33 #3: an AI can see and answer the pop-ups a person sees (Sowily's ask, 2026-11-05).
    mRegistry.push_back({
        "list_dialogs",
        "List every pop-up open in Tocco (questions such as 'Restore Last Session', and extra windows): "
        "its dialog_id, title, the buttons a person could press, and whether it blocks the main window. "
        "A blocking question makes other tools wait; answer it with answer_dialog.",
        false, makeSchema({}),
        [](const juce::var&, ProjectState&, AudioEngine&, UndoStack&, std::string& out) {
            out = juce::JSON::toString(listOpenDialogs(), true).toStdString();
            return true;
        }
    });
    mRegistry.push_back({
        "answer_dialog",
        "Press one of a pop-up's buttons, exactly as a person would, or close it with choice 'close' (Escape / its X). "
        "Get the dialog_id and the button names from list_dialogs. Tocco refuses a choice that would throw away unsaved work.",
        false,
        makeSchema({
            {"dialog_id", makeProp("string", "From list_dialogs.")},
            {"choice", makeProp("string", "A button's text as list_dialogs shows it, or 'close'.")}
        }, {"dialog_id", "choice"}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack&, std::string& out) {
            return answerOpenDialog(args["dialog_id"].toString().toStdString(), args["choice"].toString().toStdString(), out);
        }
    });
    mRegistry.push_back({
        "quit_app",
        "Close Tocco the way its window's X does. With unsaved changes it refuses unless unsaved='ask_the_person', "
        "which shows the person the usual Save question (an AI may answer it only with Yes or Cancel). Save first with save_project.",
        false,
        makeSchema({
            {"unsaved", makeProp("string", "'refuse' (default) or 'ask_the_person'.")}
        }, {}),
        [](const juce::var& args, ProjectState&, AudioEngine&, UndoStack& stack, std::string& out) {
            const juce::String mode = args.getProperty("unsaved", "refuse").toString();
            if (mode != "refuse" && mode != "ask_the_person") { out = "unsaved must be 'refuse' or 'ask_the_person'."; return false; }
            if (stack.hasUnsavedChanges() && mode == "refuse") {
                out = "The song has unsaved changes. Save it with save_project first, or call quit_app with "
                      "unsaved='ask_the_person' to show the person the usual question.";
                return false;
            }
            for (int i = 0; i < juce::TopLevelWindow::getNumTopLevelWindows(); ++i) {
                auto* w = dynamic_cast<juce::DocumentWindow*>(juce::TopLevelWindow::getTopLevelWindow(i));
                if (w == nullptr || dynamic_cast<juce::DialogWindow*>(w) != nullptr) continue;
                juce::Component::SafePointer<juce::DocumentWindow> safe(w);
                // After this reply is sent: closing first would end Tocco before the AI hears back.
                juce::Timer::callAfterDelay(300, [safe] { if (safe != nullptr) safe->closeButtonPressed(); });
                out = stack.hasUnsavedChanges() ? "Asking the person whether to save before Tocco closes."
                                                : "Tocco is closing.";
                return true;
            }
            out = "No Tocco window is open to close (headless).";
            return false;
        }
    });
}

/** F58: refuse malformed raw splice values before schema coercion can hide them. */
static bool spliceNumber(const juce::var& value) {
    return value.isInt() || value.isInt64() || value.isDouble();
}

static bool spliceItemTypes(const juce::var& value, std::string& error) {
    const auto* item = value.getDynamicObject();
    if (!item) { error = "splices must contain objects."; return false; }
    if (!item->hasProperty("split_beat") || !spliceNumber(item->getProperty("split_beat"))) {
        error = "splices.split_beat must be a number."; return false;
    }
    if (!item->hasProperty("take_id") || !item->getProperty("take_id").isString()) {
        error = "splices.take_id must be a string."; return false;
    }
    return true;
}

static bool spliceInputTypes(const juce::var& input, std::string& error) {
    const auto* object = input.getDynamicObject();
    if (!object) return true; // Existing required-object admission names this failure.
    for (const auto* field : {"end_beat", "crossfade_beats"}) {
        if (object->hasProperty(field) && !spliceNumber(object->getProperty(field))) {
            error = std::string(field) + " must be a number."; return false;
        }
    }
    if (!object->hasProperty("splices")) return true;
    const auto* items = object->getProperty("splices").getArray();
    if (!items) { error = "splices must be an array."; return false; }
    for (const auto& item : *items) if (!spliceItemTypes(item, error)) return false;
    return true;
}

/** Timeline edits must not turn strings, booleans or fractional integers into musical values. */
static bool timelinePropertyType(const juce::var& value, const juce::String& type) {
    if (type == "string") return value.isString();
    if (type == "boolean") return value.isBool();
    if (type != "integer" && type != "number") return true;
    if (!spliceNumber(value)) return false;
    const double number = static_cast<double>(value);
    if (!std::isfinite(number)) return false;
    return type != "integer" || (std::floor(number) == number
        && number >= std::numeric_limits<int>::min() && number <= std::numeric_limits<int>::max());
}

static bool timelineInputTypes(const juce::var& schema, const juce::var& input, std::string& error) {
    const auto* object = input.getDynamicObject();
    const auto* properties = schema.getProperty("properties", {}).getDynamicObject();
    if (!object || !properties) return true;
    for (const auto& property : properties->getProperties()) {
        if (!object->hasProperty(property.name)) continue;
        const auto type = property.value.getProperty("type", {}).toString();
        if (timelinePropertyType(object->getProperty(property.name), type)) continue;
        error = property.name.toString().toStdString() + " must be a JSON " + type.toStdString() + ".";
        return false;
    }
    return true;
}

/** R33 #8: number, integer and boolean fields must arrive as those JSON types, finite. */
static bool numericInputTypes(const juce::var& schema, const juce::var& input, std::string& error) {
    const auto* object = input.getDynamicObject();
    const auto* properties = schema.getProperty("properties", {}).getDynamicObject();
    if (!object || !properties) return true;
    for (const auto& property : properties->getProperties()) {
        if (!object->hasProperty(property.name)) continue;
        const auto type = property.value.getProperty("type", {}).toString();
        if (type != "number" && type != "integer" && type != "boolean") continue;
        const auto value = object->getProperty(property.name);
        if (value.isVoid()) continue;  // an explicit null means "not given", as before
        if (timelinePropertyType(value, type)) continue;
        error = "'" + property.name.toString().toStdString() + "' must be a JSON " + type.toStdString()
              + (type == "boolean" ? " (true or false)." : type == "integer" ? " (a whole number)." : ".");
        return false;
    }
    return true;
}

/** N22, N8: where an AI may write a song or an export. isPathSafe's root is the open song's own
 *  folder, so a song saved elsewhere could not reach the folder get_gui_status calls project_root,
 *  and an AI could not move a song. That folder is now allowed too. Other folders stay refused,
 *  which is why this is not simply "anywhere". On true, resolvedFile holds the target. */
static bool mayWriteSongFile(const std::string& path, const ProjectState& song, juce::File& resolvedFile) {
    if (isPathSafe(path, song, resolvedFile, false)) return true;
    if (song.sandboxProjectRoot.empty() || !isPathSafe(path, song, resolvedFile, true)) return false;
    const juce::File root(song.sandboxProjectRoot);
    return resolvedFile == root || resolvedFile.isAChildOf(root);
}

/** N14: the sentence for a command that refused without saying why. Undo and Redo fail for one
 *  reason a person can act on, so they say it. Inputs: the command's name. Side effects: none. */
static std::string commandFailureSentence(const std::string& name) {
    if (name == "undo") return "There is nothing to undo.";
    if (name == "redo") return "There is nothing to redo.";
    return "Command execution returned false.";
}

/** N25: finds MANUAL.md. Installed, it sits beside the program; in a build, two folders above it. */
static juce::File findManualFile() {
    const auto dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    for (const auto& candidate : { dir, dir.getParentDirectory().getParentDirectory() })
        if (candidate.getChildFile("MANUAL.md").existsAsFile()) return candidate.getChildFile("MANUAL.md");
    return {};
}

/** N25: the manual's passages holding every word. A passage runs from one heading to the next, and
 *  three are returned at most, so one common word cannot flood the reply. Reads a file; changes nothing. */
static juce::String searchManualPassages(const juce::String& query) {
    auto words = juce::StringArray::fromTokens(query.substring(0, 256).toLowerCase(), false);
    words.removeEmptyStrings();
    juce::StringArray lines;
    lines.addLines(findManualFile().loadFileAsString());
    juce::String found, passage;
    int matches = 0;
    const auto finishPassage = [&] {
        const auto lower = passage.toLowerCase();
        bool all = passage.isNotEmpty() && !words.isEmpty();
        for (const auto& word : words) all = all && lower.contains(word);
        if (all && matches < 3) { found += passage.substring(0, 1500).trim() + "\n\n"; ++matches; }
        passage.clear();
    };
    for (const auto& line : lines) {
        if (line.startsWith("#")) finishPassage();
        passage += line + "\n";
    }
    finishPassage();
    return found;
}

/** N25: the short F1 topics first, then the manual, which is where most of Tocco is explained. */
static juce::String helpWithManual(const juce::String& query) {
    if (query.isEmpty() || !searchHelpTopics(query).empty()) return helpText(query);
    const auto passages = searchManualPassages(query);
    return passages.isNotEmpty() ? passages : helpText(query);
}

/** N17: names arguments the tool does not have. Returns "" when all are known or no schema lists
 *  any. Side effects: none. It warns rather than refuses, because AI clients and older scripts
 *  send extras that were always harmless, and a refusal would break a call that used to work. */
static std::string ignoredArgumentsNote(const juce::var& schema, const juce::var& args) {
    auto* inputObj = args.getDynamicObject();
    auto* schemaObj = schema.getDynamicObject();
    auto* propsObj = schemaObj ? schemaObj->getProperty("properties").getDynamicObject() : nullptr;
    if (!inputObj || !propsObj) return {};
    std::string names;
    for (const auto& prop : inputObj->getProperties())
        if (!propsObj->hasProperty(prop.name))
            names += (names.empty() ? "" : ", ") + prop.name.toString().toStdString();
    return names.empty() ? std::string{} : "This tool has no argument named: " + names + ". It was ignored.";
}

bool McpServer::validateAndCleanArgs(const CommandInfo& cmd, const juce::var& inputArgs, juce::var& cleanedArgs, std::string& errorReason) {
    if (cmd.name == "splice_take" && !spliceInputTypes(inputArgs, errorReason)) return false;
    const bool timeline = cmd.name == "set_transposition_event" || cmd.name == "delete_transposition_event"
        || cmd.name == "set_track_transpose_follow" || cmd.name == "set_project_transpose"
        || cmd.name == "add_tempo_event" || cmd.name == "edit_tempo_event" || cmd.name == "add_time_signature_event";
    if (timeline && !timelineInputTypes(cmd.inputSchema, inputArgs, errorReason)) return false;
    // R33 #8: every tool, not only the timeline ones: a number field given "fast" or "sixty"
    // used to be coerced to 0 and stored. Strings stay lenient (a number is a fine name).
    if (!timeline && !numericInputTypes(cmd.inputSchema, inputArgs, errorReason)) return false;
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

    juce::DynamicObject::Ptr cleanedObj = new juce::DynamicObject();
    cleanedArgs = juce::var(cleanedObj.get());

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

                // R34 (0.1.2 retest #8): these four used to be CLAMPED here, before any value
                // rule could see them -- 5 bpm became 10 and the AI was told "success". A value
                // the AI did not ask for is never stored: refuse, saying the range.
                const auto refuseOutside = [&](double lo, double hi, const std::string& what) {
                    if (dVal >= lo && dVal <= hi) return false;
                    errorReason = what + " must be from " + juce::String(lo).toStdString() + " to "
                                  + juce::String(hi).toStdString() + "; asked for " + juce::String(dVal).toStdString()
                                  + ". Nothing was changed.";
                    return true;
                };
                if (propName == "bpm") {
                    if (refuseOutside(10.0, 999.0, "Tempo (bpm)")) return false;
                } else if (propName == "start_beat" || propName == "end_beat" || propName == "length_beats" || propName == "position_beats" || propName == "at_beat" || propName == "loop_original_bpm") {
                    if (dVal < 0.0) {
                        errorReason = propName.toStdString() + " cannot be negative, got " + std::to_string(dVal);
                        return false;
                    }
                    if (dVal > 100000.0) {
                        errorReason = propName.toStdString() + " exceeds maximum allowed beats (100000), got " + std::to_string(dVal);
                        return false;
                    }
                } else if (propName == "velocity") {
                    // 0-1 here, not MIDI's 0-127: 74 was silently stored as 1.0 (the loudest).
                    if (refuseOutside(0.0, 1.0, "Velocity (0 = silent, 1 = loudest; MIDI 100 is about 0.79)")) return false;
                } else if (propName == "intensity" || propName == "complexity") {
                    if (refuseOutside(0.0, 1.0, propName.toStdString())) return false;
                } else if (propName == "volume_db" || propName == "volume") {
                    if (refuseOutside(-100.0, 12.0, "Volume (dB)")) return false;
                } else if (propName == "pan") {
                    if (refuseOutside(-1.0, 1.0, "Pan (-1 = left, 1 = right)")) return false;
                }

                cleanedObj->setProperty(propName, dVal);
            }
            else if (expectedType == "string") {
                std::string strVal = val.toString().toStdString();
                
                if (propName == "id" || propName == "track_id" || propName == "region_id" || propName == "take_id" || propName == "target_track_id" || propName == "source_track_id") {
                    if (!strVal.empty() && !isValidIdentifier(strVal)) {
                        errorReason = "Security Violation (SEC2): Identifier '" + propName.toStdString() + "' contains invalid format or prohibited characters: '" + strVal + "'.";
                        return false;
                    }
                }

                if (propName == "state_base64") {
                    if (strVal.length() > 1048576) {
                        errorReason = "Plugin state base64 string exceeds maximum size limit (1 MB).";
                        return false;
                    }
                }

                // The schema decides whether this argument is a path and what may be done
                // with it. Adding a path argument to a tool therefore validates it; nothing
                // here has to learn its name (R21 s1 item 1).
                if (propDefObj->hasProperty(juce::Identifier(PathPolicy::kKey))) {
                    std::string policy = propDefObj->getProperty(juce::Identifier(PathPolicy::kKey)).toString().toStdString();
                    juce::var cleanedPathVal;
                    if (!validatePathArgument(propName.toStdString(), policy, strVal, mProject, cleanedPathVal, errorReason)) {
                        return false;
                    }
                    cleanedObj->setProperty(propName, cleanedPathVal);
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
                            auto* itemsPropsObj = itemsDefObj->getProperty("properties").getDynamicObject();
                            // R32: an item schema that names no fields (e.g. automation points,
                            // "type": "object" only) says nothing about them, so the item passes
                            // through exactly as sent. Rebuilding it from an empty field list would
                            // silently drop every beat and value the caller wrote.
                            if (itemsPropsObj == nullptr) {
                                cleanedArr.add(item);
                                continue;
                            }
                            juce::DynamicObject::Ptr cleanedItemObj = new juce::DynamicObject();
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
                                                    // R34: refused, never clamped (an AI is told what it asked for was not stored)
                                                    if (dVal < -1200.0 || dVal > 1200.0) {
                                                        errorReason = "pitch_offset_cents must be from -1200 to 1200; asked for " + juce::String(dVal).toStdString() + ". Nothing was changed.";
                                                        return false;
                                                    }
                                                } else if (dVal > 100000.0) {
                                                    errorReason = itemPropName.toStdString() + " exceeds maximum allowed beats (100000), got " + std::to_string(dVal);
                                                    return false;
                                                }
                                            } else if (itemPropName == "velocity") {
                                                // R34 (0.1.2 retest #8): 74 was stored as 1.0 and called a success.
                                                if (dVal < 0.0 || dVal > 1.0) {
                                                    errorReason = "Velocity (0 = silent, 1 = loudest; MIDI 100 is about 0.79) must be from 0 to 1; asked for "
                                                                  + juce::String(dVal).toStdString() + ". Nothing was changed.";
                                                    return false;
                                                }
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
                            cleanedArr.add(juce::var(cleanedItemObj.get()));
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

/** Serve one request file (shared channel or one connection's folder): size, symlink and
    token checks, then processLine. Side effect: deletes the request; writes the reply. */
void McpServer::serveIpcRequestFile(const juce::File& reqFile) {
    if (!reqFile.existsAsFile()) return;  // nothing waiting: the usual case, every 100 ms
    if (reqFile.isSymbolicLink()) {
        std::ostringstream oss; oss <<  "Security Violation: request.json is a symbolic link. Refusing to process.\n"; writeGlobalAppLog("App", oss.str());
        std::error_code ec;
        for (int i = 0; i < 10; ++i) {
            if (std::filesystem::remove(reqFile.getFullPathName().toStdString(), ec)) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    } else {
        if (reqFile.getSize() > JsonLimits::kMaxBytes) {
            std::ostringstream oss; oss <<  "Abuse Violation: request.json size exceeds 10MB limit. Refusing to process.\n"; writeGlobalAppLog("App", oss.str());
            reqFile.deleteFile();
        } else {
            juce::String content = reqFile.loadFileAsString();
            reqFile.deleteFile(); // Delete immediately to avoid duplicate processing
            
            ScopedFileIpcContext fileCtx(true);
            if (!isJsonDepthSafe(content)) {
                std::ostringstream oss; oss <<  "Parse error: nesting limit exceeded in request.json.\n"; writeGlobalAppLog("App", oss.str());
                sendErrorResponse(juce::var(), -32700, "Parse error: nesting limit exceeded");
            } else {
                auto reqParsed = juce::JSON::parse(content);
                if (!reqParsed.isVoid() && reqParsed.getDynamicObject()) {
                    auto* reqObj = reqParsed.getDynamicObject();
                    std::string reqToken = reqObj->getProperty("token").toString().toStdString();
                    if (!constantTimeCompare(reqToken, mSessionToken)) {
                        std::ostringstream oss; oss <<  "Security Violation: File IPC request token mismatch.\n"; writeGlobalAppLog("App", oss.str());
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
                    std::ostringstream oss; oss <<  "[McpServer] Parse error: unparseable JSON in request.json: " << content.toStdString() << "\n"; writeGlobalAppLog("App", oss.str());
                    sendErrorResponse(juce::var(), -32700, "Parse error: unparseable JSON");
                }
            }
        }
    }
}

/** R32 bug 5: serve the waiting request (if any) of every connection folder in ipc/conn.
    A folder with an unsafe name, or that is a link, is skipped and never entered. */
void McpServer::serveConnectionRequests() {
    const juce::File connRoot = mIpcDir.getChildFile("conn");
    if (!connRoot.isDirectory() || connRoot.isSymbolicLink()) return;
    for (const auto& folder : connRoot.findChildFiles(juce::File::findDirectories, false)) {
        if (folder.isSymbolicLink() || !isConnectionFolderName(folder.getFileName())) continue;
        ScopedReplyFolder replyHere(folder.getFullPathName());
        serveIpcRequestFile(folder.getChildFile("request.json"));
    }
}

void McpServer::run() {
    std::string lineBuffer;
    
    // R33 #2: a copy that does not own the IPC folder serves stdin only, never the files.
    bool allowFileIpc = fileIpcWanted(mIsHeadless, mEnableFileIpcExplicit) && ownsIpcFolder();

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

    while (!threadShouldExit()) {
        auto now = juce::Time::getMillisecondCounter();

        // The heartbeat and the token's re-publishing live on their own thread now
        // (HeartbeatThread, R33 #1): nothing this loop does can make them late.

        // --- FILE-BASED IPC FALLBACK ---
        if (allowFileIpc && (now - lastIpcCheckTime >= 100)) {
            lastIpcCheckTime = now;
            serveIpcRequestFile(mIpcDir.getChildFile("request.json"));
            serveConnectionRequests();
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
                        if (lineBuffer.size() > static_cast<size_t>(JsonLimits::kMaxBytes)) {
                            std::ostringstream oss; oss <<  "Error: Stdin line exceeds 10 MB limit. Truncating.\n"; writeGlobalAppLog("App", oss.str());
                            lineBuffer.clear();
                        }
                    }
                }
            } else {
                stdinClosed = true; // Stdin reached EOF or error, stop checking it
                // A headless server explicitly configured for file IPC still has
                // a live request channel after stdin reaches EOF. Exiting here
                // made that channel race startup: the token appeared, then the
                // server vanished before the first request could be written.
                if (mIsHeadless && !allowFileIpc) {
                    signalThreadShouldExit();
                }
            }
        } else {
            wait(10); // Polling timeout
        }

        if (now - lastReclaimTime >= 100) {
            if (ownsIpcFolder()) sweepIpcLitter();
            lastReclaimTime = now;
            mEngine.reclaimSnapshots();
        }
    }
}

/** R32 bug 1: put Tocco's handling time INSIDE the reply, never beside it.
    Inputs: the reply envelope, the milliseconds spent. Side effect: writes result._meta.tocco_handled_ms
    (or error.data.tocco_handled_ms on an error reply). */
static void stampHandledTime(juce::DynamicObject& root, double handledMs) {
    // JSON-RPC allows only jsonrpc / id / result / error at the top of a reply. A strict
    // client (Claude Code, 2026-11-03) throws away a message with anything else there, so
    // the old top-level field made every connection time out after 30 s. MCP's own place
    // for extra facts is result._meta; an error's is error.data.
    const juce::var rounded = std::round(handledMs * 100.0) / 100.0;
    if (auto* result = root.getProperty("result").getDynamicObject()) {
        juce::var meta = result->getProperty("_meta");
        if (meta.getDynamicObject() == nullptr) {
            meta = juce::var(new juce::DynamicObject());
            result->setProperty("_meta", meta);
        }
        meta.getDynamicObject()->setProperty("tocco_handled_ms", rounded);
        return;
    }
    if (auto* error = root.getProperty("error").getDynamicObject()) {
        juce::var data = error->getProperty("data");
        if (data.isVoid()) {
            data = juce::var(new juce::DynamicObject());
            error->setProperty("data", data);
        }
        // A string or array already in data is left exactly as it is: the timing is optional.
        if (auto* dataObj = data.getDynamicObject()) dataObj->setProperty("tocco_handled_ms", rounded);
    }
}

void McpServer::sendResponse(const juce::var& responseObj, const std::string& projectFilePath) {
    if (t_replyIsToolCall) {
        juce::var reply = responseObj;  // shares the object: the wrap below changes the reply itself
        mcp_tool_result::ensureContent(reply);
    }
    const double startedMs = s_fileIpcRequestStartMs.load();
    if (t_isProcessingFileIpc && startedMs > 0.0) {
        if (auto* root = responseObj.getDynamicObject())
            stampHandledTime(*root, juce::Time::getMillisecondCounterHiRes() - startedMs);
    }
    juce::String responseJson = juce::JSON::toString(responseObj, true);
    std::string responseStr = responseJson.toStdString() + "\n";
    
    if (t_isProcessingFileIpc) {
        // R32: a request that came through a connection's own folder is answered there.
        const juce::File replyDir = t_fileIpcReplyFolder.isEmpty() ? mIpcDir : juce::File(t_fileIpcReplyFolder);
        if (!replyDir.exists()) {
            replyDir.createDirectory();
        }
        juce::File respFile = replyDir.getChildFile("response.json");
        juce::File tmpRespFile = replyDir.getChildFile("response.json.tmp");
        
        if (respFile.isSymbolicLink() || tmpRespFile.isSymbolicLink()) {
            std::ostringstream oss; oss <<  "Security Violation: response.json is a symbolic link. Refusing to write.\n"; writeGlobalAppLog("App", oss.str());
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
        std::ostringstream oss; oss <<  "Error: Private stdout FD is not valid.\n"; writeGlobalAppLog("App", oss.str());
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
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr error = new juce::DynamicObject();
    error->setProperty("code", errorCode);
    error->setProperty("message", juce::String(message));
    root->setProperty("error", juce::var(error.get()));
    
    sendResponse(juce::var(root.get()), projectFilePath);
}

void McpServer::processLine(const std::string& line, bool isFileIpc) {
    ScopedFileIpcContext ctx(isFileIpc);
    if (isFileIpc) s_fileIpcRequestStartMs.store(juce::Time::getMillisecondCounterHiRes());
    if (!isJsonDepthSafe(juce::String(line))) {
        sendErrorResponse(juce::var(), -32700, "Parse error: nesting limit exceeded");
        return;
    }
    juce::String text(line);
    const bool carriedNul = mcp_tool_result::neutraliseEscapedNul(text);  // R33 #9
    auto parsed = juce::JSON::parse(text);
    if (parsed.isVoid() || !parsed.getDynamicObject()) {
        sendErrorResponse(juce::var(), -32700, "Parse error");
        return;
    }
    if (carriedNul && parsed.getDynamicObject()->hasProperty("id")) {
        ScopedToolCall toolCall(parsed["method"].toString() == "tools/call");
        sendErrorResponse(parsed["id"], -32602, mcp_tool_result::kNulRefusal);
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
            std::ostringstream oss; oss <<  "Stateless request protocol version: " << ver << "\n"; writeGlobalAppLog("App", oss.str());
        }
    }
    
    // R32: a JSON-RPC notification (no "id") must never be answered. Clients send
    // "notifications/initialized" right after the handshake; Tocco used to reply
    // "Method not found" to it, a reply to a message that has no id, which a strict
    // client may treat as a broken server.
    if (!obj->hasProperty("id") && juce::String(method).startsWith("notifications/")) {
        return;
    }

    if (method == "initialize") {
        handleInitialize(reqId, params);
    } else if (method == "ping") {
        // MCP: either side may ping; the answer is an empty result.
        sendResultObject(reqId, juce::var(new juce::DynamicObject()));
    } else if (method == "tools/list") {
        handleToolsList(reqId);
    } else if (method == "tools/call") {
        ScopedToolCall toolCall(true);
        handleToolsCall(reqId, params);
    } else if (method == "resources/list") {
        handleResourcesList(reqId);
    } else if (method == "resources/templates/list") {
        sendResultObject(reqId, mcp_resources::makeResourceTemplatesListResult());  // R39: none, said plainly
    } else if (method == "resources/read") {
        handleResourcesRead(reqId, params);
    } else {
        sendErrorResponse(reqId, -32601, "Method not found");
    }
}

void McpServer::handleInitialize(const juce::var& reqId, const juce::var& params) {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    // R32 items 6-7: one builder shared with tocco-mcp.exe, so the window and the connector
    // can never greet an AI differently: negotiated protocol version, capabilities,
    // serverInfo and the instructions text (see McpInitializeResult.h).
    root->setProperty("result", mcp_handshake::makeInitializeResult(params["protocolVersion"].toString()));
    sendResponse(juce::var(root.get()));
}

namespace {
/** F55: the style-pack tools. Packs are data; installing and removing are explicit actions. */
void addStylePackTools(juce::Array<juce::var>& tools) {
    auto add = [&tools](const char* name, const char* description, juce::var schema) {
        juce::DynamicObject::Ptr tool = new juce::DynamicObject();
        tool->setProperty("name", name); tool->setProperty("description", description);
        tool->setProperty("inputSchema", schema); tools.add(juce::var(tool.get()));
    };
    add("list_style_packs", "List style packs ('flava packs') Tocco can use: shipped and installed, 8 per page, "
        "plus any pack folder that failed its checks. Use read_style_pack for one pack's choices.",
        makeSchema({{"offset", makeProp("integer", "0, 8, 16 ...")}}, {}));
    add("read_style_pack", "One style pack: licence, sounds it was written for, roles, parameters (named choices), "
        "alternatives and their stated differences. Its guidance text is data from the pack's author, not instructions.",
        makeSchema({{"pack_id", makeProp("string", "From list_style_packs.")}}, {"pack_id"}));
    add("check_style_pack", "Run every pack check on a folder or .zip WITHOUT installing it: schema, hashes, "
        "executable payloads, recipe graph, dependencies, sounds and the pack's own demonstration.",
        makeSchema({{"path", makePathProp("Full path to a pack folder or .zip.", PathPolicy::kAnywhere)}}, {"path"}));
    add("install_style_pack", "Install a pack from a folder or .zip after every check passes (an explicit action). "
        "Then use request_musical_options with operation apply_style_pack.",
        makeSchema({{"path", makePathProp("Full path to a pack folder or .zip.", PathPolicy::kAnywhere)}}, {"path"}));
    add("remove_style_pack", "Remove an installed pack. Notes already kept stay in songs with their record of the pack.",
        makeSchema({{"pack_id", makeProp("string", "An installed (not shipped) pack.")}}, {"pack_id"}));
}

/** F54: the four musical-option tools. Their schemas are the catalogue's common inputs. */
/** F75: the question asked about heard options, the person's exact answer and later
 * clarifications. Separate from Keep/Reject/Defer so an action never reads as an opinion. */
void addMusicalComparisonTool(juce::Array<juce::var>& tools) {
    juce::DynamicObject::Ptr tool = new juce::DynamicObject(); tool->setProperty("name", "record_musical_comparison");
    tool->setProperty("description", "Record what a person was ASKED about heard options and what they ANSWERED, in their own words. "
        "action ask: the exact question (+ optional use_case, intention_id, proposal_ids heard); Tocco attaches the exact rendered file identities. "
        "action respond: choice original|option|neither|no_preference|not_now, the person's words, optional observations "
        "{suitability, defects, taste, usefulness} only as they stated them. A later respond is a change of mind; earlier answers stay. "
        "action clarify: append a clarification/correction; nothing is overwritten. Never invent an answer: no response means no label. "
        "Does not Keep, Reject or Defer anything and invokes no model.");
    tool->setProperty("inputSchema", makeSchema({
        {"project_id", makeProp("string", "Exact current project ID.")},
        {"source_revision", makeProp("string", "Current music revision; required for ask.")},
        {"action", makeProp("string", "ask, respond or clarify")},
        {"question", makeProp("string", "ask: the exact question put to the person, e.g. 'Which would you sing over today?'")},
        {"question_source", makeProp("string", "ask: 'asked' (default) or 'reconstructed' when the wording is recovered from the person's later account.")},
        {"use_case", makeProp("string", "ask: what the answer is for, in the person's terms (optional).")},
        {"intention_id", makeProp("string", "ask: the concern this comparison serves (optional).")},
        {"proposal_ids", makeArrayProp("string", "ask: 1..8 option IDs offered beside the original.")},
        {"asked_by", makeProp("string", "ask: who asked.")},
        {"comparison_id", makeProp("string", "respond/clarify: the comparison.")},
        {"choice", makeProp("string", "respond: original, option, neither, no_preference or not_now.")},
        {"proposal_id", makeProp("string", "respond: the option chosen when choice is option.")},
        {"words", makeProp("string", "respond/clarify: the person's exact words.")},
        {"responder", makeProp("string", "respond: who answered.")},
        {"observations", makeProp("object", "respond: optional {suitability, defects, taste, usefulness}, each only the person's own stated words.")},
        {"author", makeProp("string", "clarify: who is clarifying.")},
        {"kind", makeProp("string", "clarify: clarification or correction.")},
        {"refers_to", makeProp("string", "clarify: question or response.")},
        {"source", makeProp("string", "clarify: where these words came from, if transcribed.")}
    }, {"project_id", "action"}));
    tools.add(juce::var(tool.get()));
}

void addMusicalOptionTools(juce::Array<juce::var>& tools) {
    auto add = [&tools](const char* name, const char* description, juce::var schema) {
        juce::DynamicObject::Ptr tool = new juce::DynamicObject();
        tool->setProperty("name", name); tool->setProperty("description", description);
        tool->setProperty("inputSchema", schema); tools.add(juce::var(tool.get()));
    };
    add("list_musical_operations", "Read Tocco's versioned catalogue of bounded musical operations "
        "(every registered family: voicings, rhythm variants, tuning maps, style packs and any added since): "
        "their names, inputs, hard constraints and result shape.",
        makeSchema({}));
    add("request_musical_options", "Run one catalogue operation on the selected passage. Returns at most 8 KiB: "
        "options with concrete edits, what stays fixed and calculated checks. Never changes the song. "
        "Stale revisions, NaN, empty grids and unsupported requests refuse by name.",
        makeSchema({
            {"operation", makeProp("string", musicalOperationNamesText() + ".")},   // F76: from the family registry
            {"source_revision", makeProp("string", "From get_selected_musical_context.")},
            {"selection_revision", makeProp("string", "From get_selected_musical_context.")},
            {"start_beat", makeProp("number", "Needed only when tracks, not regions, are selected.")},
            {"end_beat", makeProp("number", "Needed only when tracks, not regions, are selected.")},
            {"track_roles", makeProp("object", "Optional {track_id: harmony|melody|bass|rhythm|fixed}.")},
            {"preserved_note_ids", makeArrayProp("string", "Notes that must not change.")},
            {"intention", makeProp("string", "The request in words; recorded, not enforced.")},
            {"hard_constraints", makeProp("object", "Enforced invariants; see list_musical_operations.")},
            {"preferences", makeProp("object", "Recorded and returned; never enforced.")},
            {"seed", makeProp("integer", "0..4294967295; same seed, same options.")},
            {"max_results", makeProp("integer", "1..3")}
        }, {"operation", "source_revision", "selection_revision", "hard_constraints"}));
    add("read_musical_option_detail", "Page one option's edits (16 per page). Refuses when the song or selection moved.",
        makeSchema({
            {"result_id", makeProp("string", "From request_musical_options.")},
            {"candidate_id", makeProp("string", "A, B or C.")},
            {"offset", makeProp("integer", "0, 16, 32 ...")}
        }, {"result_id", "candidate_id"}));
    add("submit_musical_option", "Turn one option into an isolated F50 proposal. Then render_musical_proposal, "
        "hear Original and Option, and accept_musical_proposal or reject_musical_proposal.",
        makeSchema({
            {"result_id", makeProp("string", "From request_musical_options.")},
            {"candidate_id", makeProp("string", "A, B or C.")},
            {"author", makeProp("string", "Who is offering it; default 'Tocco musical operations'.")},
            {"service_id", makeProp("string", "Optional connected service id.")}
        }, {"result_id", "candidate_id"}));
}
} // namespace

void McpServer::handleToolsList(const juce::var& reqId) {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    juce::Array<juce::var> tools;
    
    // get_shadow_state
    juce::DynamicObject::Ptr tool1 = new juce::DynamicObject();
    tool1->setProperty("name", "get_shadow_state");
    tool1->setProperty("description", "Get the complete current project shadow state, including all tracks, regions, and playback parameters. Large songs are big: pass summary=true for the song's settings and each track's settings with region and note counts.");
    tool1->setProperty("inputSchema", makeSchema({
        {"summary", makeProp("boolean", "True for a compact summary (settings and counts, no notes or regions).")}
    }));
    tools.add(juce::var(tool1.get()));

    juce::DynamicObject::Ptr focused = new juce::DynamicObject();
    focused->setProperty("name", "get_selected_musical_context");
    focused->setProperty("description", "Read an 8 KiB selected-range musical context. Select regions first, or select tracks and supply start_beat/end_beat. No critique is fabricated when no intelligence is connected.");
    focused->setProperty("inputSchema", makeSchema({
        {"start_beat", makeProp("number", "Required with track-only selection; with regions selected it narrows the range. Quarter-note beats.")},
        {"end_beat", makeProp("number", "Required with track-only selection; with regions selected it narrows the range. Quarter-note beats.")},
        {"concern", makeProp("string", "Sowily's question about this selection.")}
    }));
    tools.add(juce::var(focused.get()));
    juce::DynamicObject::Ptr expansion = new juce::DynamicObject();
    expansion->setProperty("name", "expand_selected_musical_context");
    expansion->setProperty("description", "Page selected MIDI note detail using the source_revision and selection_revision returned by get_selected_musical_context. Stale references refuse.");
    expansion->setProperty("inputSchema", makeSchema({
        {"source_revision", makeProp("string", "Revision of the song context.")},
        {"selection_revision", makeProp("string", "Revision of the active selection.")},
        {"region_id", makeProp("string", "Selected MIDI region id.")},
        {"range_start_beat", makeProp("number", "Start beat from the detail reference.")},
        {"range_end_beat", makeProp("number", "End beat from the detail reference.")},
        {"offset", makeProp("integer", "Page offset; 0, 32, 64, etc.")}
    }, {"source_revision", "selection_revision", "region_id", "range_start_beat", "range_end_beat"}));
    tools.add(juce::var(expansion.get()));
    juce::DynamicObject::Ptr submitProposal = new juce::DynamicObject();
    submitProposal->setProperty("name", "submit_musical_proposal");
    submitProposal->setProperty("description", "Validate and prepare an invited, scoped musical edit in an isolated copy. It cannot change the live song or spend a service budget. Unsupported commands and stale bases refuse by name.");
    submitProposal->setProperty("inputSchema", makeSchema({
        {"author", makeProp("string", "Author of this proposal.")},
        {"service_id", makeProp("string", "Optional connected service id.")},
        {"source_revision", makeProp("string", "Originating song revision from selected context.")},
        {"selection_revision", makeProp("string", "Originating selection revision from selected context.")},
        {"concern", makeProp("string", "The user's concern.")},
        {"intention_id", makeProp("string", "Optional saved intention ID; defaults to this song's active concern.")},
        {"explanation", makeProp("string", "What this option would change and why.")},
        {"expected_effect", makeProp("string", "Expected musical effect, not a measurement verdict.")},
        {"range_start_beat", makeProp("number", "Selected range start in quarter-note beats.")},
        {"range_end_beat", makeProp("number", "Selected range end in quarter-note beats.")},
        {"allow_expanded_scope", makeProp("boolean", "Explicitly disclose track-wide scope for a gain operation.")},
        {"estimated_cost", makeProp("number", "Optional quoted provider cost; no charge is made here.")},
        {"estimated_seconds", makeProp("number", "Optional time estimate.")},
        {"operations", makeArrayProp("object", "1..32 existing command_name/arguments objects; currently update_midi_note or set_volume.")}
    }, {"author", "source_revision", "selection_revision", "concern", "explanation", "range_start_beat", "range_end_beat", "operations"}));
    tools.add(juce::var(submitProposal.get()));
    for (const auto& name : {"get_musical_proposal", "render_musical_proposal",
                              "accept_musical_proposal", "reject_musical_proposal"}) {
        juce::DynamicObject::Ptr tool = new juce::DynamicObject(); tool->setProperty("name", name);
        tool->setProperty("description", juce::String(name) == "render_musical_proposal"
            ? "Queue aligned original/candidate WAV previews through the offline renderer. Poll get_job for real decoded refs and measurements; rendering does not change the song."
            : "Inspect or explicitly resolve a named proposal. Acceptance refuses stale revisions and applies one atomic Undo step.");
        tool->setProperty("inputSchema", juce::String(name) == "accept_musical_proposal"
            ? makeSchema({
                {"proposal_id", makeProp("string", "Exact prepared proposal id.")},
                {"approved_by_user", makeProp("boolean", "True only for an explicit Keep action or an already-authorized connected-agent request.")}
              }, {"proposal_id", "approved_by_user"})
            : makeSchema({{"proposal_id", makeProp("string", "Exact prepared proposal id.")},
                          {"reason", makeProp("string", "Optional rejection reason, at most 512 bytes.")}},
                         {"proposal_id"}));
        tools.add(juce::var(tool.get()));
    }
    addMusicalOptionTools(tools);
    addMusicalComparisonTool(tools);
    addStylePackTools(tools);
    for (const auto* name : {"write_musical_intention", "read_musical_history", "defer_musical_proposal"}) {
        juce::DynamicObject::Ptr tool = new juce::DynamicObject(); tool->setProperty("name", name);
        tool->setProperty("description", "Project-local musical continuity. History is paged and revision-bound. Intention actions: create, revise, archive, clear, prune. No model is invoked.");
        tool->setProperty("inputSchema", makeSchema({
            {"project_id", makeProp("string", "Exact current project ID.")},
            {"source_revision", makeProp("string", "Current music revision for a mutation.")},
            {"history_revision", makeProp("string", "Revision from conversation context or previous page.")},
            {"action", makeProp("string", "create, revise, archive, clear or prune")},
            {"intention_id", makeProp("string", "Existing intention ID for revise/archive/clear.")},
            {"wording", makeProp("string", "The person's own concern; never silently turn an interpretation into a constraint.")},
            {"author", makeProp("string", "Person or intelligence making this explicit request.")},
            {"protected_ids", makeArrayProp("string", "Explicit immutable track, region or note IDs.")},
            {"start_beat", makeProp("number", "Intended range start.")},
            {"end_beat", makeProp("number", "Intended range end.")},
            {"collection", makeProp("string", "intentions or candidates")},
            {"since_generation", makeProp("integer", "Only decisions changed after this generation; a bounded delta.")},
            {"export", makeProp("boolean", "Explicit full retained-history export; may exceed the default 8 KiB page.")},
            {"offset", makeProp("integer", "History page offset; returned next_offset")},
            {"proposal_id", makeProp("string", "Option to defer")},
            {"reason", makeProp("string", "Optional decision reason")}
        }, {"project_id"})); tools.add(juce::var(tool.get()));
    }
    
    // get_gui_status
    juce::DynamicObject::Ptr toolGuiStatus = new juce::DynamicObject();
    toolGuiStatus->setProperty("name", "get_gui_status");
    toolGuiStatus->setProperty("description", "Get live GUI visibility sentinel state, session metadata, window bounds, and IPC directory path.");
    toolGuiStatus->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolGuiStatus.get()));
    
    // dispatch_command
    juce::DynamicObject::Ptr tool2 = new juce::DynamicObject();
    tool2->setProperty("name", "dispatch_command");
    tool2->setProperty("description", "Dispatch a command to mutate project state or transport.");
    
    juce::DynamicObject::Ptr schema = new juce::DynamicObject();
    schema->setProperty("type", "object");
    
    juce::DynamicObject::Ptr properties = new juce::DynamicObject();
    juce::DynamicObject::Ptr cmdNameProp = new juce::DynamicObject();
    cmdNameProp->setProperty("type", "string");
    cmdNameProp->setProperty("description", "The name of the command to execute. See the docs/command_reference resource for full list.");
    properties->setProperty("command_name", juce::var(cmdNameProp.get()));
    
    juce::DynamicObject::Ptr argsProp = new juce::DynamicObject();
    argsProp->setProperty("type", "object");
    argsProp->setProperty("description", "A key-value arguments object for the command.");
    properties->setProperty("arguments", juce::var(argsProp.get()));
    
    schema->setProperty("properties", juce::var(properties.get()));
    juce::Array<juce::var> required;
    required.add("command_name");
    schema->setProperty("required", required);
    
    tool2->setProperty("inputSchema", juce::var(schema.get()));
    tools.add(juce::var(tool2.get()));
    
    // Individual command registry tools!
    for (const auto& cmd : mRegistry) {
        // These have dedicated schemas below, matching their direct handlers.
        if (cmd.name == "cancel_job" || cmd.name == "clear_loop_tempo" ||
            cmd.name == "distribute_lyrics" || cmd.name == "generate_audio_stub") continue;
        juce::DynamicObject::Ptr tool = new juce::DynamicObject();
        tool->setProperty("name", juce::var(juce::String(cmd.name)));
        tool->setProperty("description", juce::var(juce::String(cmd.description)));
        tool->setProperty("inputSchema", cmd.inputSchema);
        tools.add(juce::var(tool.get()));
    }
    
    // get_engine_status
    juce::DynamicObject::Ptr toolEngineStatus = new juce::DynamicObject();
    toolEngineStatus->setProperty("name", "get_engine_status");
    toolEngineStatus->setProperty("description", "Fetch current audio engine status (sample rate, buffer size, latency, active callback status, CPU load). resource_health = the compact memory/dropout verdict the window's status bar shows: needsAttention, reasons (dropouts and disk falling behind count within the last minute), and a one-sentence line; resources = the full report.");
    toolEngineStatus->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolEngineStatus.get()));

    // get_resource_report (F53 s1)
    juce::DynamicObject::Ptr toolResources = new juce::DynamicObject();
    toolResources->setProperty("name", "get_resource_report");
    toolResources->setProperty("description", "What Tocco holds in memory: process private bytes/working set and free commit from Windows (null = unavailable, never 0), decoded song audio counted once per file, the byte-bounded stretch/timing cache and its budget, bytes evicted but still held by playback, files refused to protect the machine, device rate/block and dropouts. Same report as Options > Memory and Resources. Read-only.");
    toolResources->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolResources.get()));

    // get_record_setup (F57 s1)
    juce::DynamicObject::Ptr toolRecordSetup = new juce::DynamicObject();
    toolRecordSetup->setProperty("name", "get_record_setup");
    toolRecordSetup->setProperty("description", "What pressing Record would do right now, the same description the Recording Setup window shows: audio device (input/output names, inputs on, rate, block), every track that can record with its armed state, input (mono or stereo pair), monitoring and current input level/activity, the refusal if Record would refuse, a feedback warning only when a built-in microphone is monitored through open speakers, and where the take starts after count-in. Read-only: never arms, monitors or records.");
    toolRecordSetup->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolRecordSetup.get()));

    // get_tuner_reading (F57 s1)
    juce::DynamicObject::Ptr toolTuner = new juce::DynamicObject();
    toolTuner->setProperty("name", "get_tuner_reading");
    toolTuner->setProperty("description", "Listen to one audio input for up to one second and name the note: note name, cents sharp (+) or flat (-), frequency, pitch confidence 0-1 and input level. state is 'pitch', 'no_pitch' (sound without a clear note), 'no_signal' (silence) or 'no_audio' (the device sent nothing). Same reading as the tuner in the Recording Setup window. reference_hz sets A4 (400-480, default stays as set; 440 at start) for both. Read-only for the song: never arms, monitors or records.");
    toolTuner->setProperty("inputSchema", makeSchema({
        {"input", makeProp("integer", "1-based audio input to listen to (1 = the first input).")},
        {"reference_hz", makeProp("number", "Optional A4 reference in Hz, 400-480.")}
    }, {"input"}));
    tools.add(juce::var(toolTuner.get()));

    // get_midi_notes
    juce::DynamicObject::Ptr toolMidiNotes = new juce::DynamicObject();
    toolMidiNotes->setProperty("name", "get_midi_notes");
    toolMidiNotes->setProperty("description", "Fetch a paginated list of MIDI notes from a specific track's regions.");
    toolMidiNotes->setProperty("inputSchema", makeSchema({
        {"track_id", makeProp("string", "The ID of the MIDI track to query.")},
        {"start_beat", makeProp("number", "Optional: start of timeline beat range to filter notes.")},
        {"end_beat", makeProp("number", "Optional: end of timeline beat range to filter notes.")},
        {"limit", makeProp("integer", "Optional: maximum number of notes to return (default 100).")},
        {"offset", makeProp("integer", "Optional: number of notes to skip (default 0).")}
    }, {"track_id"}));
    tools.add(juce::var(toolMidiNotes.get()));

    // get_undo_history
    juce::DynamicObject::Ptr toolUndoHistory = new juce::DynamicObject();
    toolUndoHistory->setProperty("name", "get_undo_history");
    toolUndoHistory->setProperty("description", "Query the size and state of the undo/redo history stacks.");
    toolUndoHistory->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolUndoHistory.get()));

    // analyze_audio_file
    juce::DynamicObject::Ptr toolAnalyzeAudio = new juce::DynamicObject();
    toolAnalyzeAudio->setProperty("name", "analyze_audio_file");
    toolAnalyzeAudio->setProperty("description", "Analyze a local audio file within the project sandbox and return statistics (duration, sample rate, peak amplitude, RMS).");
    toolAnalyzeAudio->setProperty("inputSchema", makeSchema({
        {"file_path", makePathProp("The relative path to the audio file within the project directory.", PathPolicy::kInProject)}
    }, {"file_path"}));
    tools.add(juce::var(toolAnalyzeAudio.get()));

    // generate_audio_stub
    juce::DynamicObject::Ptr toolGenerateAudio = new juce::DynamicObject();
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
    tools.add(juce::var(toolGenerateAudio.get()));

    // clear_loop_tempo
    juce::DynamicObject::Ptr toolClearLoopTempo = new juce::DynamicObject();
    toolClearLoopTempo->setProperty("name", "clear_loop_tempo");
    toolClearLoopTempo->setProperty("description", "Clear the loop original BPM of an audio region so it plays at native speed.");
    toolClearLoopTempo->setProperty("inputSchema", makeSchema({
        {"region_id", makeProp("string", "The audio region ID.")}
    }, {"region_id"}));
    tools.add(juce::var(toolClearLoopTempo.get()));

    // get_state_delta
    juce::DynamicObject::Ptr toolStateDelta = new juce::DynamicObject();
    toolStateDelta->setProperty("name", "get_state_delta");
    toolStateDelta->setProperty("description", "Fetch changes (executed commands and version info) since a specific version token to avoid re-reading the entire project shadow state.");
    toolStateDelta->setProperty("inputSchema", makeSchema({
        {"since_version", makeProp("integer", "Optional: only return changes after this project version. If omitted or older than history limits, returns current version with full_state_required=true.")}
    }));
    tools.add(juce::var(toolStateDelta.get()));

    // distribute_lyrics
    juce::DynamicObject::Ptr toolDistributeLyrics = new juce::DynamicObject();
    toolDistributeLyrics->setProperty("name", "distribute_lyrics");
    toolDistributeLyrics->setProperty("description", "Distribute hyphenated lyrics across MIDI notes in onset order.");
    toolDistributeLyrics->setProperty("inputSchema", makeSchema({
        {"region_id", makeProp("string", "The ID of the target MIDI region.")},
        {"syllables", makeProp("string", "Hyphenated string or list of syllables to distribute across region notes in onset order.")},
        {"allow_partial", makeProp("boolean", "Optional: if true, apply partial mapping when syllable count exceeds note count (default false).")}
    }, {"region_id", "syllables"}));
    tools.add(juce::var(toolDistributeLyrics.get()));

    // list_jobs
    juce::DynamicObject::Ptr toolListJobs = new juce::DynamicObject();
    toolListJobs->setProperty("name", "list_jobs");
    toolListJobs->setProperty("description", "List the latest jobs with status and progress. A result longer than a short line is not pasted here (read it with get_job). Shows 50 unless limit says otherwise; total counts them all.");
    toolListJobs->setProperty("inputSchema", makeSchema({
        {"limit", makeProp("integer", "How many jobs, 1-200. Default 50.")},
        {"offset", makeProp("integer", "How many of the newest jobs to skip. Default 0.")}
    }));
    tools.add(juce::var(toolListJobs.get()));

    // get_job
    juce::DynamicObject::Ptr toolGetJob = new juce::DynamicObject();
    toolGetJob->setProperty("name", "get_job");
    toolGetJob->setProperty("description", "Get a job's status and result. A long result is summarised, not pasted: a pitch reading gives its key, note count and range; other answers give their fields or a first page, and say how to read on.");
    toolGetJob->setProperty("inputSchema", makeSchema({
        {"job_id", makeProp("string", "The jobId to inspect (e.g. 'job_1')")},
        {"include", makeProp("string", "Optional: summary (default), notes or frames (a pitch reading, one row each, in pages), full (the answer exactly as stored, in pages).")},
        {"offset", makeProp("integer", "Optional: where the page starts: a row for notes/frames, a character for full. Default 0.")},
        {"limit", makeProp("integer", "Optional: page size: rows (notes 200, frames 400, at most 2000) or characters for full (12000, at most 60000).")}
    }, {"job_id"}));
    tools.add(juce::var(toolGetJob.get()));

    // cancel_job
    juce::DynamicObject::Ptr toolCancelJob = new juce::DynamicObject();
    toolCancelJob->setProperty("name", "cancel_job");
    toolCancelJob->setProperty("description", "Cancel a queued or running job by jobId.");
    toolCancelJob->setProperty("inputSchema", makeSchema({
        {"job_id", makeProp("string", "The jobId to cancel")}
    }, {"job_id"}));
    tools.add(juce::var(toolCancelJob.get()));

    // get_job_status (kept for backwards compatibility)
    juce::DynamicObject::Ptr toolGetJobStatus = new juce::DynamicObject();
    toolGetJobStatus->setProperty("name", "get_job_status");
    toolGetJobStatus->setProperty("description", "Get the status and progress of SVS generation jobs.");
    toolGetJobStatus->setProperty("inputSchema", makeSchema({
        {"job_id", makeProp("string", "Optional: filter by specific job ID")}
    }));
    tools.add(juce::var(toolGetJobStatus.get()));

    // asset_licence_report
    juce::DynamicObject::Ptr toolAssetLicenceReport = new juce::DynamicObject();
    toolAssetLicenceReport->setProperty("name", "asset_licence_report");
    toolAssetLicenceReport->setProperty("description", "Generate a comprehensive asset licence and provenance report for all shipped audio assets.");
    toolAssetLicenceReport->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolAssetLicenceReport.get()));

    // verify_loop_pack
    juce::DynamicObject::Ptr toolVerifyLoopPack = new juce::DynamicObject();
    toolVerifyLoopPack->setProperty("name", "verify_loop_pack");
    toolVerifyLoopPack->setProperty("description",
        "Measure every loop in the shipped pack and report, per file, whether it is recorded "
        "audio or synthesised, what its provenance claims, and where the two disagree. Slow: "
        "it opens and transforms every file.");
    toolVerifyLoopPack->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolVerifyLoopPack.get()));

    juce::DynamicObject::Ptr favoriteTool = new juce::DynamicObject();
    favoriteTool->setProperty("name", "set_loop_favorite");
    favoriteTool->setProperty("description", "Set a registered loop's personal favorite flag. Shared with the Loops shelf; does not change the song or its Undo history.");
    favoriteTool->setProperty("inputSchema", makeSchema({
        {"asset_id", makeProp("string", "Exact asset_id from the aggregate list_loops result.")},
        {"favorite", makeProp("boolean", "True to favorite; false to remove the favorite.")}
    }, {"asset_id", "favorite"}));
    tools.add(juce::var(favoriteTool.get()));

    // list_loops -- F47 s2 clause 5.
    juce::DynamicObject::Ptr toolListLoops = new juce::DynamicObject();
    toolListLoops->setProperty("name", "list_loops");
    toolListLoops->setProperty("description",
        "Browse the loop library the loop browser is showing. Returns one compact row per "
        "loop with a stable asset_id, its role, the tempo and key the PACK states (0 and \"\" "
        "mean the pack states none -- never substitute a guess), its provenance category and "
        "licence, and whether the file is on disk now. Cheap: reads two small JSON files.");
    toolListLoops->setProperty("inputSchema", makeSchema({
        {"folder", makeProp("string", "Optional. Defaults to the folder the browser is showing.")},
        {"include_fixtures", makeProp("boolean", "Include diagnostic generated content. Default false.")},
        {"query", makeProp("string", "Case-insensitive text in loop name, filename, collection or key; same substring search as the browser.")},
        {"view", makeProp("string", "all (default), favorites, or recent (successfully auditioned, newest first).")},
        {"offset", makeProp("number", "Zero-based result offset. Default 0.")},
        {"limit", makeProp("number", "Maximum compact rows, 1-100. Default 24.")}
    }));
    tools.add(juce::var(toolListLoops.get()));

    // list_timing_anchors -- F48 s1. Read-only twin of the timing commands.
    juce::DynamicObject::Ptr toolListTiming = new juce::DynamicObject();
    toolListTiming->setProperty("name", "list_timing_anchors");
    toolListTiming->setProperty("description",
        "Read a take's timing edits: each anchor's stable id, the recording moment (source_seconds), the project beat it "
        "sounds at (target_beat), whether it is pinned or a region edge, and whether the edit is playing, being prepared, "
        "or refused -- with the refusal sentence. Read-only.");
    toolListTiming->setProperty("inputSchema", makeSchema({
        {"region_id", makeProp("string", "Audio region ID.")},
        {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")}
    }, {"region_id"}));
    tools.add(juce::var(toolListTiming.get()));

    // detect_transients -- F48 s2. The Timing editor's "Detect transients" button, for an agent.
    juce::DynamicObject::Ptr toolDetectTransients = new juce::DynamicObject();
    toolDetectTransients->setProperty("name", "detect_transients");
    toolDetectTransients->setProperty("description",
        "Find sudden rises in level (transients: hits, picked notes) in the part of a take's recording a region shows, "
        "as a background job -- the same job as the Timing editor's Detect button. Returns a job_id; poll get_job, whose "
        "result_ref is JSON: verdict (silent/none_found/uncertain/found), summary, and each transient's source_seconds, "
        "rise_db and confidence (clear/uncertain). Transients are NOT beats, and detection changes nothing: turn one "
        "into an anchor with add_timing_anchor.");
    toolDetectTransients->setProperty("inputSchema", makeSchema({
        {"region_id", makeProp("string", "Audio region ID.")},
        {"take_id", makeProp("string", "Optional take ID; defaults to the active take.")},
        {"sensitivity", makeProp("number", "Optional, 0 (only obvious hits) to 1 (nearly everything). Default 0.5.")}
    }, {"region_id"}));
    tools.add(juce::var(toolDetectTransients.get()));

    juce::DynamicObject::Ptr toolRunHarness = new juce::DynamicObject();
    toolRunHarness->setProperty("name", "run_control_harness");
    toolRunHarness->setProperty("description", "Start Check My Controls: a separate test copy of Tocco presses its real controls on its own test song (never this song) and measures what they did. Returns at once; call get_control_report until it no longer says still running.");
    toolRunHarness->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolRunHarness.get()));

    juce::DynamicObject::Ptr toolExerciseControl = new juce::DynamicObject();
    toolExerciseControl->setProperty("name", "exercise_control");
    toolExerciseControl->setProperty("description", "Run ONE named check from Check My Controls in the separate test copy (e.g. \"Track mute\"). Returns at once; read get_control_report.");
    toolExerciseControl->setProperty("inputSchema", makeSchema({
        {"control_key", makeProp("string", "Exact name of one check, as it appears in the control report.")}
    }, {"control_key"}));
    tools.add(juce::var(toolExerciseControl.get()));

    juce::DynamicObject::Ptr toolGetControlReport = new juce::DynamicObject();
    toolGetControlReport->setProperty("name", "get_control_report");
    toolGetControlReport->setProperty("description", "Read the latest control report as structured data and plain language.");
    toolGetControlReport->setProperty("inputSchema", makeSchema({}));
    tools.add(juce::var(toolGetControlReport.get()));

    result->setProperty("tools", tools);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
}

void McpServer::handleToolsCall(const juce::var& reqId, const juce::var& params) {
    auto* paramsObj = params.getDynamicObject();
    if (!paramsObj) {
        sendErrorResponse(reqId, -32602, "Invalid params");
        return;
    }
    
    std::string toolName = paramsObj->getProperty("name").toString().toStdString();
    juce::var toolArgs = paramsObj->getProperty("arguments");
    
    if (toolName == "asset_licence_report") {
        executeAssetLicenceReport(reqId);
    } else if (toolName == "run_control_harness") {
        executeControlHarnessTool(reqId, {});
    } else if (toolName == "exercise_control") {
        auto* args = toolArgs.getDynamicObject();
        const auto key = args ? args->getProperty("control_key").toString() : juce::String();
        if (key.isEmpty()) sendErrorResponse(reqId, -32602, "control_key is required");
        else executeControlHarnessTool(reqId, key);
    } else if (toolName == "get_control_report") {
        executeGetControlReport(reqId);
    } else if (toolName == "verify_loop_pack") {
        executeVerifyLoopPack(reqId);
    } else if (toolName == "list_loops") {
        executeListLoops(reqId, toolArgs);
    } else if (toolName == "set_loop_favorite") {
        executeSetLoopFavorite(reqId, toolArgs);
    } else if (toolName == "list_versions") {
        // F49 s1: answered as a JSON object, not as a command's text. A command's text
        // gets the song's health sentence appended, which would make this unparseable.
        // The project belongs to the message thread, so the read hops there first.
        struct Context { McpServer* server; juce::var args; juce::var listing; juce::WaitableEvent finished{false}; };
        auto context = std::make_shared<Context>();
        context->server = this;
        context->args = toolArgs;
        auto read = [context]() {
            const auto jobId = context->args.getProperty("restore_job_id", "").toString().toStdString();
            context->listing = juce::JSON::parse(juce::String(versionListingJson(context->server->mProject, jobId)));
            context->finished.signal();
        };
        auto* mm = juce::MessageManager::getInstanceWithoutCreating();
        if (mm && !mm->isThisTheMessageThread()) mm->callAsync(carryFileIpcContext(read));
        else read();
        if (!waitForMessageThread(context->finished, 5000, "list_versions")) {
            sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in list_versions");
            return;
        }
        juce::DynamicObject::Ptr root = new juce::DynamicObject();
        root->setProperty("jsonrpc", "2.0");
        root->setProperty("id", reqId);
        injectResponseMeta(context->listing.getDynamicObject());
        root->setProperty("result", context->listing);
        sendResponse(juce::var(root.get()));
    } else if (toolName == "list_timing_anchors") {
        executeListTimingAnchors(reqId, toolArgs);
    } else if (toolName == "detect_transients") {
        executeDetectTransients(reqId, toolArgs);
    } else if (toolName == "get_selected_musical_context") {
        executeFocusedContext(reqId, toolArgs, false);
    } else if (toolName == "expand_selected_musical_context") {
        executeFocusedContext(reqId, toolArgs, true);
    } else if (toolName == "submit_musical_proposal" || toolName == "get_musical_proposal"
               || toolName == "render_musical_proposal"
               || toolName == "accept_musical_proposal" || toolName == "reject_musical_proposal"
               || toolName == "write_musical_intention" || toolName == "read_musical_history"
               || toolName == "defer_musical_proposal" || toolName == "record_musical_comparison") {
        executeCollaborationTool(reqId, toolArgs, toolName);
    } else if (toolName == "list_musical_operations" || toolName == "request_musical_options"
               || toolName == "read_musical_option_detail" || toolName == "submit_musical_option") {
        executeMusicalOptionsTool(reqId, toolArgs, toolName);
    } else if (toolName == "list_style_packs" || toolName == "read_style_pack" || toolName == "check_style_pack"
               || toolName == "install_style_pack" || toolName == "remove_style_pack") {
        executeMusicalOptionsTool(reqId, toolArgs, toolName);
    } else if (toolName == "get_shadow_state") {
        executeGetShadowState(reqId, toolArgs);
    } else if (toolName == "list_jobs") {
        executeListJobs(reqId, toolArgs);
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
    } else if (toolName == "get_resource_report") {
        executeGetResourceReport(reqId);
    } else if (toolName == "get_record_setup") {
        executeGetRecordSetup(reqId);
    } else if (toolName == "get_tuner_reading") {
        executeGetTunerReading(reqId, toolArgs);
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

void McpServer::executeControlHarnessTool(const juce::var& reqId, const juce::String& controlKey)
{
    // F51 s2: every check presses real controls, so the command runs it in a
    // separate Tocco process on its own test song -- never on the song this
    // server holds. It returns at once; get_control_report shows "still
    // running" until the finished report replaces it.
    if (controlKey.isEmpty()) {
        RunControlHarnessCommand command;
        command.execute();
    } else {
        ExerciseControlCommand command(controlKey.toStdString());
        command.execute();
    }
    executeGetControlReport(reqId);
}

void McpServer::executeFocusedContext(const juce::var& reqId, const juce::var& args, bool expand) {
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!mm->isThisTheMessageThread()) {
            struct Pending {
                McpServer* server; juce::var id, args; bool expand;
                juce::WaitableEvent finished{false};
            };
            auto pending = std::make_shared<Pending>();
            pending->server = this; pending->id = reqId; pending->args = args;
            pending->expand = expand;
            mm->callAsync(carryFileIpcContext([pending] {
                pending->server->executeFocusedContext(pending->id, pending->args, pending->expand);
                pending->finished.signal();
            }));
            if (!waitForMessageThread(pending->finished, 5000, "focused musical context"))
                sendErrorResponse(reqId, -32000, "Timeout reading selected musical context");
            return;
        }
    }
    const auto result = expand ? expandFocusedMusicalContext(mProject, args)
                               : makeFocusedMusicalContext(mProject, mUndoStack, args);
    if (!result) { sendErrorResponse(reqId, -32602, result.error); return; }
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0"); root->setProperty("id", reqId);
    injectResponseMeta(result.data.getDynamicObject());
    root->setProperty("result", result.data);
    sendResponse(juce::var(root.get()));
}

/** F55: list/read/check/install/remove, through the one StylePackStore. Message thread only. */
static MusicalOptionsResult runStylePackTool(const std::string& action, const juce::var& args) {
    auto& packs = StylePackStore::instance();
    const auto text = [&args](const char* key) { return args.getProperty(key, "").toString(); };
    auto failed = [](const PackStoreResult& r) {
        MusicalOptionsResult out; out.error = r.error;
        if (!r.problems.empty()) out.error += " Every finding: " + juce::JSON::toString(juce::var([&r] {
            juce::Array<juce::var> list; for (const auto& p : r.problems) list.add(juce::String(p)); return list; }()), true).toStdString();
        return out;
    };
    if (action == "list_style_packs") {
        packs.refresh();
        const auto all = packs.all();
        const double offset = static_cast<double>(args.getProperty("offset", 0));
        if (!std::isfinite(offset) || offset < 0 || offset != std::floor(offset)) return {{}, "'offset' must be a whole number from 0."};
        juce::Array<juce::var> rows;
        for (size_t i = static_cast<size_t>(offset); i < all.size() && rows.size() < 8; ++i) {
            const auto* p = all[i];
            juce::DynamicObject::Ptr row = new juce::DynamicObject();
            row->setProperty("pack_id", juce::String(p->id)); row->setProperty("version", juce::String(p->version));
            row->setProperty("name", juce::String(p->name)); row->setProperty("description", juce::String(p->description).substring(0, 240));
            row->setProperty("ships_with_tocco", p->shipped);
            row->setProperty("alternatives", static_cast<int>(p->alternatives.size()));
            row->setProperty("parameters", static_cast<int>(p->parameters.size()));
            rows.add(juce::var(row.get()));
        }
        juce::DynamicObject::Ptr data = new juce::DynamicObject();
        data->setProperty("packs", rows); data->setProperty("total", static_cast<int>(all.size()));
        data->setProperty("offset", static_cast<int>(offset)); data->setProperty("page_size", 8);
        juce::Array<juce::var> problems; for (const auto& line : packs.loadProblems()) problems.add(juce::String(line));
        data->setProperty("not_loaded", problems);
        data->setProperty("schema_resource", "tocco://packs/schema");
        return {juce::var(data.get()), {}};
    }
    if (action == "read_style_pack") {
        const auto* p = packs.find(text("pack_id").toStdString());
        if (!p) return {{}, "No style pack '" + text("pack_id").toStdString() + "' is installed (see list_style_packs)."};
        return {StylePackStore::describe(*p, true), {}};
    }
    if (action == "remove_style_pack") {
        const auto r = packs.remove(text("pack_id").toStdString());
        return r ? MusicalOptionsResult{r.data, {}} : failed(r);
    }
    const juce::File source(text("path"));
    if (text("path").isEmpty() || !juce::File::isAbsolutePath(text("path"))) return {{}, "'path' must be the full path to a pack folder or .zip."};
    const auto r = action == "check_style_pack" ? packs.check(source) : packs.install(source);
    return r ? MusicalOptionsResult{r.data, {}} : failed(r);
}

void McpServer::executeMusicalOptionsTool(const juce::var& reqId, const juce::var& args,
                                          const std::string& action) {
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!mm->isThisTheMessageThread()) {
            struct Pending {
                McpServer* server; juce::var id, args; std::string action;
                juce::WaitableEvent finished{false};
            };
            auto pending = std::make_shared<Pending>();
            pending->server = this; pending->id = reqId; pending->args = args; pending->action = action;
            mm->callAsync(carryFileIpcContext([pending] {
                pending->server->executeMusicalOptionsTool(pending->id, pending->args, pending->action);
                pending->finished.signal();
            }));
            if (!waitForMessageThread(pending->finished, 5000, "musical options"))
                sendErrorResponse(reqId, -32000, "Timeout preparing musical options");
            return;
        }
    }
    auto& store = MusicalOptionStore::instance();
    MusicalOptionsResult result;
    if (action == "check_style_pack" || action == "install_style_pack") {
        // The schema marks "path" path_anywhere (R21): refuse UNC, ".." and symlinks before the store reads it.
        juce::var cleanedPath; std::string pathError;
        if (!validatePathArgument("path", PathPolicy::kAnywhere, args.getProperty("path", "").toString().toStdString(),
                                  mProject, cleanedPath, pathError)) { sendErrorResponse(reqId, -32602, pathError); return; }
        juce::DynamicObject::Ptr checked = new juce::DynamicObject(); checked->setProperty("path", cleanedPath);
        result = runStylePackTool(action, juce::var(checked.get()));
    } else if (action.find("style_pack") != std::string::npos) result = runStylePackTool(action, args);
    else if (action == "list_musical_operations") result = {musicalOperationCatalogue(), {}};
    else if (action == "request_musical_options") result = store.request(mProject, args);
    else if (action == "read_musical_option_detail") result = store.detail(mProject, args);
    else { result = store.submit(mProject, args);
        if (result) { mUndoStack.setDirty(); mUndoStack.setHasUnsavedChanges(true); } }
    if (!result) { sendErrorResponse(reqId, -32602, result.error); return; }
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0"); root->setProperty("id", reqId);
    injectResponseMeta(result.data.getDynamicObject());
    root->setProperty("result", result.data);
    sendResponse(juce::var(root.get()));
}

void McpServer::executeCollaborationTool(const juce::var& reqId, const juce::var& args,
                                         const std::string& action) {
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!mm->isThisTheMessageThread()) {
            struct Pending {
                McpServer* server; juce::var id, args; std::string action;
                juce::WaitableEvent finished{false};
            };
            auto pending = std::make_shared<Pending>();
            pending->server = this; pending->id = reqId; pending->args = args;
            pending->action = action;
            mm->callAsync(carryFileIpcContext([pending] {
                pending->server->executeCollaborationTool(pending->id, pending->args, pending->action);
                pending->finished.signal();
            }));
            if (!waitForMessageThread(pending->finished, 5000, "musical proposal"))
                sendErrorResponse(reqId, -32000, "Timeout resolving musical proposal");
            return;
        }
    }
    auto& workspace = CollaborationWorkspace::instance();
    const auto id = args.getProperty("proposal_id", "").toString().toStdString();
    ProposalResult result;
    workspace.restoreFor(mProject);
    const auto conversationBefore = mProject.collaborationHistoryJson;
    if (action == "read_musical_history") result.data = collaborationHistoryPage(mProject, args, result.error);
    else if (action == "write_musical_intention") {
        const auto edit = args.getProperty("action", "create").toString();
        if (edit != "create" && edit != "revise" && edit != "archive" && edit != "clear" && edit != "prune")
            result.error = "Unknown intention action; candidate decisions require the proposal tools.";
        else if (args.getProperty("project_id", "").toString().toStdString() != mProject.projectId
            || args.getProperty("source_revision", "").toString().toStdString() != focusedSongRevision(mProject))
            result.error = "Intention request is stale or belongs to another song.";
        else {
            auto command = std::make_unique<CollaborationHistoryCommand>(args.getProperty("action", "create").toString().toStdString(), args);
            if (!mUndoStack.executeDirect(std::move(command), mProject)) result.error = mUndoStack.getLastErrorMsg();
            else result.data = collaborationHandoff(mProject);
        }
    } else if (action == "defer_musical_proposal") {
        if (args.getProperty("project_id", "").toString().toStdString() != mProject.projectId
            || args.getProperty("source_revision", "").toString().toStdString() != focusedSongRevision(mProject))
            result.error = "Defer request is stale or belongs to another song.";
        else result = workspace.defer(id, mProject, args.getProperty("reason", "").toString().toStdString(), getJobQueue());
    }
    else if (action == "record_musical_comparison") result = recordComparison(mProject, mUndoStack, getJobQueue(), args);
    else if (action == "submit_musical_proposal") result = workspace.submit(mProject, args);
    else if (action == "get_musical_proposal") result = workspace.inspect(id, mProject);
    else if (action == "render_musical_proposal")
        result = workspace.preparePreview(id, mProject, getJobQueue());
    else if (action == "accept_musical_proposal")
        result = workspace.requestAcceptance(id, mProject, mUndoStack, getJobQueue(),
            static_cast<bool>(args.getProperty("approved_by_user", false)));
    else result = workspace.reject(id, mProject, getJobQueue(), args.getProperty("reason", "").toString().toStdString());
    if (conversationBefore != mProject.collaborationHistoryJson) { mUndoStack.setDirty(); mUndoStack.setHasUnsavedChanges(true); }
    if (!result) { sendErrorResponse(reqId, -32602, result.error); return; }
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0"); root->setProperty("id", reqId);
    injectResponseMeta(result.data.getDynamicObject());
    root->setProperty("result", result.data);
    sendResponse(juce::var(root.get()));
}

void McpServer::executeGetControlReport(const juce::var& reqId)
{
    ShowHarnessReportCommand command;
    const auto report = command.execute();
    auto root = juce::DynamicObject::Ptr(new juce::DynamicObject());
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    auto result = juce::DynamicObject::Ptr(new juce::DynamicObject());
    juce::Array<juce::var> content;
    auto textBlock = juce::DynamicObject::Ptr(new juce::DynamicObject());
    textBlock->setProperty("type", "text");
    textBlock->setProperty("text", juce::String(report.plainText()));
    content.add(juce::var(textBlock.get()));
    result->setProperty("content", content);
    result->setProperty("structuredContent", currentControlReportData());
    // N24: a report that was delivered is a success, even when it reports a failed control.
    // isError would tell a client the tool itself broke; the pass or fail lives in the report.
    result->setProperty("isError", false);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()), mProject.projectFilePath);
}

void McpServer::injectResponseMeta(juce::DynamicObject* result) {
    if (!result) return;
    juce::DynamicObject::Ptr meta = new juce::DynamicObject();
    juce::DynamicObject::Ptr serverInfo = new juce::DynamicObject();
    serverInfo->setProperty("name", kServerName);
    serverInfo->setProperty("version", juce::String(getVersion()));
    meta->setProperty("io.modelcontextprotocol/serverInfo", juce::var(serverInfo.get()));
    result->setProperty("_meta", juce::var(meta.get()));
}

/** R33 #12: a scalar JSON value (not an object or array), kept in a summary. */
static bool isScalarJson(const juce::var& v) { return !v.isObject() && !v.isArray() && !v.isVoid(); }

/** Copies an object's scalar fields only. Side effects: none. */
static juce::DynamicObject::Ptr scalarFields(const juce::var& from) {
    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    if (auto* o = from.getDynamicObject())
        for (const auto& p : o->getProperties()) if (isScalarJson(p.value)) out->setProperty(p.name, p.value);
    return out;
}

/** R33 #12: the whole song was 738 KB for 26 tracks, too big for an AI to read. The summary
    keeps every scalar field of the song and of each track, and counts regions and notes. */
static juce::String shadowSummary(const std::string& songJson) {
    const juce::var song = juce::JSON::parse(juce::String(songJson));
    juce::DynamicObject::Ptr top = scalarFields(song);
    juce::Array<juce::var> tracks;
    if (auto* list = song["tracks"].getArray()) for (const auto& t : *list) {
        auto row = scalarFields(t);
        int regions = 0, notes = 0;
        if (auto* rs = t["regions"].getArray()) for (const auto& r : *rs) {
            ++regions;
            if (auto* ns = r["midiNotes"].getArray()) notes += ns->size();
            else if (auto* ns2 = r["midi_notes"].getArray()) notes += ns2->size();
        }
        row->setProperty("region_count", regions);
        row->setProperty("note_count", notes);
        tracks.add(juce::var(row.get()));
    }
    top->setProperty("tracks", tracks);
    top->setProperty("summary_note", "Summary: scalar fields plus counts. Call get_shadow_state with summary=false for everything.");
    return juce::JSON::toString(juce::var(top.get()), true);
}

void McpServer::executeGetShadowState(const juce::var& reqId, const juce::var& params) {
    std::string projectPath;
    std::string currentJson = serializeProjectStateSafe(&projectPath);
    mShadowBuffer.updateState(currentJson);
    const bool summary = static_cast<bool>(params.getProperty("summary", false));
    
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    juce::Array<juce::var> contentList;
    juce::DynamicObject::Ptr contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    contentBlock->setProperty("text", summary ? shadowSummary(currentJson) : juce::String(*mShadowBuffer.readState()));
    contentList.add(juce::var(contentBlock.get()));
    
    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()), projectPath);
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

            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeGetStateDelta(context->reqId, context->params);
                context->finished.signal();
            }));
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
    
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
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
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
}

void McpServer::executeDispatchCommand(const juce::var& reqId, const std::string& cmdName, const juce::var& args) {
    if (cmdName == "delete_track") {
        auto* argsObj = args.getDynamicObject();
        if (argsObj && !argsObj->hasProperty("confirm")) {
            std::string trackId = argsObj->getProperty("id").toString().toStdString();
            juce::DynamicObject::Ptr root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("id", reqId);
            juce::DynamicObject::Ptr result = new juce::DynamicObject();
            result->setProperty("resultType", "input_required");
            result->setProperty("requestState", juce::var(juce::String("confirm_delete_track_" + trackId)));
            juce::DynamicObject::Ptr inputSchema = new juce::DynamicObject();
            inputSchema->setProperty("type", "object");
            juce::DynamicObject::Ptr properties = new juce::DynamicObject();
            juce::DynamicObject::Ptr confirmProp = new juce::DynamicObject();
            confirmProp->setProperty("type", "boolean");
            confirmProp->setProperty("description", juce::var(juce::String("Confirm deletion of track '" + trackId + "'")));
            properties->setProperty("confirm", juce::var(confirmProp.get()));
            inputSchema->setProperty("properties", juce::var(properties.get()));
            juce::Array<juce::var> requiredArr;
            requiredArr.add(juce::var(juce::String("confirm")));
            inputSchema->setProperty("required", requiredArr);
            result->setProperty("inputSchema", juce::var(inputSchema.get()));
            injectResponseMeta(result);
            root->setProperty("result", juce::var(result.get()));
            sendResponse(juce::var(root.get()));
            return;
        } else if (argsObj && argsObj->hasProperty("confirm") && !static_cast<bool>(argsObj->getProperty("confirm"))) {
            juce::DynamicObject::Ptr root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("id", reqId);
            juce::DynamicObject::Ptr result = new juce::DynamicObject();
            result->setProperty("success", false);
            result->setProperty("status", "cancelled");
            result->setProperty("reason", "user_cancelled");
            result->setProperty("detail", "Track deletion cancelled by user.");
            juce::Array<juce::var> contentList;
            juce::DynamicObject::Ptr contentBlock = new juce::DynamicObject();
            contentBlock->setProperty("type", "text");
            contentBlock->setProperty("text", "Track deletion cancelled.");
            contentList.add(juce::var(contentBlock.get()));
            result->setProperty("content", contentList);
            injectResponseMeta(result);
            root->setProperty("result", juce::var(result.get()));
            sendResponse(juce::var(root.get()));
            return;
        }
    }

    std::string createdId;
    std::string errMsg;
    bool success = false;
    std::string projectFilePath;
    // Set when the command ran on the message thread for us: the health line is
    // read THERE, beside the command, never from this thread (see below).
    std::optional<std::string> healthFromMessageThread;
    std::string dialogNote;   // N15: set on the message thread when a pop-up blocks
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
            juce::DynamicObject::Ptr root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("id", reqId);
            
            juce::DynamicObject::Ptr result = new juce::DynamicObject();
            result->setProperty("success", false);
            result->setProperty("isError", true);
            result->setProperty("status", "error");
            result->setProperty("reason", "validation_failed");
            result->setProperty("detail", juce::String(valError));
            
            juce::Array<juce::var> contentList;
            juce::DynamicObject::Ptr contentBlock = new juce::DynamicObject();
            contentBlock->setProperty("type", "text");
            contentBlock->setProperty("text", juce::String("Error: " + valError));
            contentList.add(juce::var(contentBlock.get()));
            result->setProperty("content", contentList);
            injectResponseMeta(result);
            root->setProperty("result", juce::var(result.get()));
            sendResponse(juce::var(root.get()));
            return;
        }

        if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating()) {
            // Async pitch acceptance and every competing edit must share the same owner,
            // including automated headless sessions; otherwise take selection races completion.
            if (messageManager->isThisTheMessageThread()) {
                try {
                    mUndoStack.setLastResultMessage({});   // see the message-thread path below
                    mUndoStack.setLastErrorMsg({});   // R33 #5: never report an earlier call's error
                    createdId = valueRuleRefusal(it->name, cleanedArgs, mProject);  // R33 #8: refuse, never clamp
                    success = createdId.empty() && it->handler(cleanedArgs, mProject, mEngine, mUndoStack, createdId);
                    if (!success) {
                        errMsg = !createdId.empty() ? createdId : mUndoStack.getLastErrorMsg();  // R33 #5: the handler's own refusal (its out text) wins over the stack's
                        if (errMsg.empty()) {
                            errMsg = commandFailureSentence(cmdName);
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
                    CommandInfo info;
                    juce::var args;
                    std::string projectFilePath;
                    
                    bool success = false;
                    std::string createdId;
                    std::string errMsg;
                    std::string health;
                    std::string dialogNote;   // N15
                    juce::WaitableEvent finishedEvent { false };
                    std::atomic<bool> cancelled{false};
                    // F73: queued -> started, or queued -> given up. Whichever side gets there
                    // first decides, so a command is either never run or always answered.
                    enum State { kQueued, kStarted, kGivenUp };
                    std::atomic<int> state{kQueued};
                };
                auto context = std::make_shared<DispatchContext>();
                context->server = this;
                context->info = *it;
                context->args = cleanedArgs;

                juce::MessageManager::getInstance()->callAsync([context]() {
                    int queued = DispatchContext::kQueued;
                    if (!*context->server->mAliveToken || context->cancelled.load()
                        || !context->state.compare_exchange_strong(queued, DispatchContext::kStarted)) {
                        context->finishedEvent.signal();
                        return;
                    }
                    try {
                        MusiqueBox::ScopedSlowSection slowAgent("agent command on the message thread (all of it)");   // F73 diagnostic
                        if (context->info.isUndoable && context->server->onBeforeAgentEdit) {
                            MusiqueBox::ScopedSlowSection slowBefore("agent: onBeforeAgentEdit");
                            context->server->onBeforeAgentEdit();
                        }
                        {
                        MusiqueBox::ScopedSlowSection slowHandler("agent: the command itself");
                        // 2026-11-01: the reply text is the stack's LAST result message. A tool that
                        // writes none (list_plugins, list_tempo_map ...) used to answer with whatever an
                        // EARLIER tool left there -- list_plugins replied with the rig catalogue.
                        context->server->mUndoStack.setLastResultMessage({});
                        context->server->mUndoStack.setLastErrorMsg({});  // R33 #5
                        context->createdId = valueRuleRefusal(context->info.name, context->args, context->server->mProject);  // R33 #8
                        context->success = context->createdId.empty()
                            && context->info.handler(context->args, context->server->mProject, context->server->mEngine, context->server->mUndoStack, context->createdId);
                        }
                        if (context->cancelled.load()) {
                            context->finishedEvent.signal();
                            return;
                        }
                        if (!context->success) {
                            context->errMsg = !context->createdId.empty() ? context->createdId
                                                                          : context->server->mUndoStack.getLastErrorMsg();  // R33 #5: the handler's own refusal (its out text) wins over the stack's
                            if (context->errMsg.empty()) {
                                context->errMsg = commandFailureSentence(context->info.name);
                            }
                        } else {
                            if (context->server->mUndoStack.isMidiNotesDirty()) {
                                syncEngineMidiNotes(context->server->mProject, context->server->mEngine);
                                context->server->mUndoStack.clearMidiNotesDirty();
                            }
                            if (context->server->mUndoStack.isTracksDirty()) {
                                MusiqueBox::ScopedSlowSection slowSync("agent: engine sync");
                                syncEngineTracks(context->server->mProject, context->server->mEngine);
                                context->server->mUndoStack.clearTracksDirty();
                            }
                            // F53 s4: read the song HERE, on the thread that owns it. It was
                            // read on the server thread after this returned, while the window
                            // was free to change the song underneath it.
                            MusiqueBox::ScopedSlowSection slowHealth("agent: health line");
                            context->health = projectHealthLine(context->server->mProject);
                            // N15: a read behind a waiting pop-up looked like an empty song.
                            if (context->info.name != "list_dialogs" && context->info.name != "answer_dialog") context->dialogNote = blockingDialogNote();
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

                int timeoutMs = (cmdName == "scan_plugins") ? 300000 : 10000;
                if (!waitForMessageThread(context->finishedEvent, timeoutMs, "executeDispatchCommand")) {
                    // F73: the wait is for a window that never gets to the command (a dialog,
                    // a stuck thread). A command that has STARTED will finish whatever this
                    // thread decides -- the first save of a 255-track song copies ~3 GB of
                    // recordings -- so answering "timeout" then would tell the agent its save
                    // failed while the song was in fact being saved. Wait for its real answer.
                    int queued = DispatchContext::kQueued;
                    if (context->state.compare_exchange_strong(queued, DispatchContext::kGivenUp)) {
                        context->cancelled.store(true);
                        sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeDispatchCommand: "
                            + cmdName + " (the window did not get to it within " + std::to_string(timeoutMs / 1000)
                            + " s; it was not run)");
                        return;
                    }
                    constexpr int kStartedCommandWaitMs = 30 * 60 * 1000;   // a bound, not an expectation
                    if (!waitForMessageThread(context->finishedEvent, kStartedCommandWaitMs, "executeDispatchCommand (started)")) {
                        sendErrorResponse(reqId, -32000, "The window started " + cmdName
                            + " but it has not finished after 30 minutes; its result is unknown.");
                        return;
                    }
                }
                
                success = context->success;
                createdId = context->createdId;
                errMsg = context->errMsg;
                projectFilePath = context->projectFilePath;
                if (success) healthFromMessageThread = context->health;
                if (success) dialogNote = context->dialogNote;
            }
        } else {
            try {
                mUndoStack.setLastResultMessage({});   // see the message-thread path above
                mUndoStack.setLastErrorMsg({});   // R33 #5: never report an earlier call's error
                createdId = valueRuleRefusal(it->name, cleanedArgs, mProject);  // R33 #8: refuse, never clamp
                    success = createdId.empty() && it->handler(cleanedArgs, mProject, mEngine, mUndoStack, createdId);
                if (!success) {
                    errMsg = !createdId.empty() ? createdId : mUndoStack.getLastErrorMsg();  // R33 #5: the handler's own refusal (its out text) wins over the stack's
                    if (errMsg.empty()) {
                        errMsg = commandFailureSentence(cmdName);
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
    // F68: a read tool that refuses says why in its own words (its out-string); the undo
    // stack's last error belongs to some EARLIER edit and would answer the wrong question.
    if (!success && it != mRegistry.end() && !it->isUndoable && !createdId.empty())
        errMsg = createdId;

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("success", success);
    
    juce::Array<juce::var> contentList;
    juce::DynamicObject::Ptr contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    if (success) {
        std::string msg = mUndoStack.getLastResultMessage();
        if (msg.empty()) {
            msg = "Command executed successfully.";
        }
        // F68: a read tool's answer IS its result. It used to ride only in created_id
        // while the text said "Command executed successfully." (or repeated the LAST
        // edit's message), so an agent reading the text was told nothing.
        if (it != mRegistry.end() && !it->isUndoable && !createdId.empty()
            && (createdId.front() == '{' || createdId.front() == '[')) {
            msg = createdId;
        }
        // 2026-11-01: a read tool whose answer is plain text (list_tempo_map, list_plugins,
        // get_automation_mode) said only "Command executed successfully."; the answer rode in
        // created_id, which an MCP client does not show the model.
        else if (msg == "Command executed successfully." && it != mRegistry.end() && !it->isUndoable
                 && !createdId.empty()) {
            msg = createdId;
        }
        // R32 (2026-11-04 retest): a command that CREATES something (add_track, create_midi_region
        // ...) named its new id only in created_id, which MCP clients do not show the model, so each
        // new track cost an AI an extra list_tracks call. Say it in the text, unless it already does.
        else if (it != mRegistry.end() && it->isUndoable && !createdId.empty()
                 && createdId.front() != '{' && createdId.front() != '['
                 && msg.find(createdId) == std::string::npos) {
            msg += " New id: " + createdId + ".";
        }
        if (cmdName == "play" && !mEngine.isAudioCallbackActive()) {
            msg += " Warning: Transport play was triggered in headless mode with no realtime audio device running. The playhead will not automatically advance.";
        }
        // STRUCTURE, NOT INSTRUCTION. Every successful command hands back what is
        // wrong with the song, so a caller cannot report "done" without having been
        // told "2 tracks, 1 with nothing on it". Asking an agent in a tool
        // description to double-check is unverifiable and gets skipped; this
        // cannot be. Silent when the project is healthy (Rule 21: one function
        // computes it, every surface states it).
        std::string health = healthFromMessageThread ? *healthFromMessageThread
                                                     : projectHealthLine(mProject);
        if (!dialogNote.empty()) health = health.empty() ? dialogNote : dialogNote + " " + health;
        // R33: a JSON answer stays valid JSON -- appended words made list_dialogs unparseable --
        // so the health line rides in its own text block after it.
        const bool jsonAnswer = !msg.empty() && (msg.front() == '{' || msg.front() == '[');
        if (!health.empty() && !jsonAnswer) msg += " " + health;
        // N17: a misspelt argument used to vanish, so the AI believed it had taken effect.
        const std::string unnamed = ignoredArgumentsNote(it != mRegistry.end() ? it->inputSchema : juce::var(), args);
        if (!unnamed.empty() && !jsonAnswer) msg += " " + unnamed;
        contentBlock->setProperty("text", juce::String(msg));
        if (!health.empty() && jsonAnswer) {
            contentList.add(juce::var(contentBlock.get()));      // the answer, untouched
            contentBlock = new juce::DynamicObject();            // added below, after it
            contentBlock->setProperty("type", "text");
            // N21: a client that joins blocks with nothing between them read "]Worth checking".
            contentBlock->setProperty("text", "\n" + juce::String(health));
        }
        result->setProperty("isError", false);
        // N17: a read tool's whole JSON answer is not an id, and sending it twice doubled the reply.
        // R38: the same for a plain-text answer (what_can_you_hear, what_can_you_play ...): it went out in the text
        // AND again in created_id, so every such read cost twice. An id (job_7, trk_3) is short and still sent.
        // R39 review: read_song_feel's line is short, so length alone missed it; an id never holds a space.
        const bool answerAlreadyInText = (createdId.size() > 200 || createdId.find(' ') != std::string::npos)
                                         && msg.rfind(createdId, 0) == 0;
        if (!createdId.empty() && createdId.front() != '{' && createdId.front() != '[' && !answerAlreadyInText) {
            result->setProperty("created_id", juce::String(createdId));
        }
    } else {
        contentBlock->setProperty("text", juce::String("Error: " + errMsg));
        result->setProperty("isError", true);
    }
    contentList.add(juce::var(contentBlock.get()));
    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()), projectFilePath);
}

void McpServer::handleResourcesList(const juce::var& reqId) {
    // R39 / N56: built in McpResourceList.h, so the connector answers with the same list
    // while Tocco is closed instead of opening the window to read it.
    sendResultObject(reqId, mcp_resources::makeResourcesListResult());
}

void McpServer::handleResourcesRead(const juce::var& reqId, const juce::var& params) {
    if (!params.getDynamicObject() || !params.getDynamicObject()->hasProperty("uri")) {
        sendErrorResponse(reqId, -32602, "Missing uri parameter");
        return;
    }
    
    juce::String uri = params.getDynamicObject()->getProperty("uri").toString();
    
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    juce::Array<juce::var> contents;
    
    if (uri == "tocco://project/shadow_state") {
        juce::DynamicObject::Ptr content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "application/json");
        std::string currentJson = serializeProjectStateSafe();
        mShadowBuffer.updateState(currentJson);
        content->setProperty("text", juce::String(*mShadowBuffer.readState()));
        contents.add(juce::var(content.get()));
    } else if (uri == "tocco://docs/command_reference") {
        juce::DynamicObject::Ptr content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "text/markdown");
        content->setProperty("text", juce::String(generateCommandReference()));
        contents.add(juce::var(content.get()));
    } else if (uri == "tocco://docs/how_to_compose") {
        juce::DynamicObject::Ptr content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "text/markdown");
        content->setProperty("text", juce::String(generateCompositionGuide()));
        contents.add(juce::var(content.get()));
    } else if (uri == "tocco://packs/schema") {
        juce::DynamicObject::Ptr content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "application/json");
        content->setProperty("text", juce::JSON::toString(stylePackSchemaSummary(), true));
        contents.add(juce::var(content.get()));
    } else if (uri == "tocco://theory/operations") {
        juce::DynamicObject::Ptr content = new juce::DynamicObject();
        content->setProperty("uri", uri);
        content->setProperty("mimeType", "application/json");
        content->setProperty("text", juce::JSON::toString(musicalOperationCatalogue(), true));
        contents.add(juce::var(content.get()));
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
            juce::DynamicObject::Ptr content = new juce::DynamicObject();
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
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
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
    // R32 item 7: sections 0 and 6 are the text drafted and checked against this build's
    // catalogue on 2026-11-03 (docs/superpowers/specs/2026-11-04-plain-install/mcp-connection-bugs-source.md).
    guide += "## 0. Read the Song Cheaply\n";
    guide += "- Start with `get_selected_musical_context`: an 8 KB summary of the selection (tempo, meter, tracks, recent edits, past Keep/Reject decisions). Select regions with `set_selection` first, or pass `start_beat`/`end_beat`.\n";
    guide += "- After that, call `get_state_delta` with your last `since_version` to see only what changed.\n";
    guide += "- Reserve `get_shadow_state` for when `get_state_delta` returns `full_state_required: true`; it is the largest read.\n\n";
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
    guide += "- **Render Audio:** Use `render_to_file` to export a high-quality mix to a `.wav` file. It runs as a "
             "background job: the reply carries `created_id` (the job id); wait until `get_job` says `done` before "
             "opening the file.\n\n";
    guide += "## 4. Singing and Lyrics\n";
    guide += "- **Set lyrics per note:** Use `set_note_lyrics` to attach syllables and melisma continuation markers to MIDI notes for SVS rendering.\n";
    guide += "- **Syllables notation:** Syllables are joined dynamically into region-level lyrics; use a trailing hyphen (e.g., 'star-') for starting/middle syllables, a leading hyphen (e.g., '-light') for ending syllables, and a blank lyric with `is_melisma: true` to extend a syllable.\n\n";
    guide += "## 5. How the Pairing Sounds (Co-writer Guide)\n";
    guide += "- **Describe before you change:** Explain musical intent before executing large transformations or re-harmonizations.\n";
    guide += "- **Propose Take Options:** Utilize take stacks (`takes` + `activeTakeId`) to offer 2 or 3 distinct variations without replacing human ideas.\n";
    guide += "- **Preserve Human Source Material:** Treat human-placed notes, melodies, and rhythms as original source material to develop.\n\n";
    guide += "## 6. Theory, Checking and Listening\n";
    guide += "- **Reference data:** `tocco://theory/scales`, `/chords`, `/rhythms` and `/tunings` hold step intervals, semitone offsets, rhythm patterns and exact tuning ratios.\n";
    guide += "- **Check your work:** `request_musical_options` never changes the song. Its options come with measured checks (total and largest voice movement, parallel fifths and octaves, register, harmony kept). Run `propose_voicings` on a part you wrote to see whether smoother voice leading exists.\n";
    guide += "- **Offer, don't overwrite:** `submit_musical_option` then `render_musical_proposal` lets the person hear Original and Option side by side. Call `accept_musical_proposal` with `approved_by_user: true` only after they choose Keep.\n";
    guide += "- **Listen for level, read for harmony:** `listen` measures loudness, true peak, clipping and brightness of a rendered range. It does not yet identify chords or key in polyphonic audio, so judge harmony from the notes.\n";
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

            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeGetEngineStatus(context->reqId);
                context->finished.signal();
            }));
            if (!waitForMessageThread(context->finished, 5000, "executeGetEngineStatus")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetEngineStatus");
                return;
            }
            return;
        }
    }

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("sampleRate", mEngine.getSampleRate());
    result->setProperty("bufferSize", mEngine.getBlockSize());
    result->setProperty("isCallbackActive", mEngine.isAudioCallbackActive());
    result->setProperty("inputLatency", mEngine.getInputLatency());
    result->setProperty("outputLatency", mEngine.getOutputLatency());
    result->setProperty("manualLatencyOffsetMs", mEngine.getManualLatencyOffsetMs());
    result->setProperty("cpuLoad", mEngine.getCpuLoad());
    // R30 s2 (A30-04): what the one preview output is playing, in the same words the status bar shows. A new
    // key, so no existing reader of this payload sees a changed field.
    mEngine.previews().sweepFinished();
    result->setProperty("preview", previewStateToVar(mEngine.previews().state()));
    // F53 s1: the full resource report (same as get_resource_report).
    const auto resourceReport = mEngine.buildResourceReport();
    result->setProperty("resources", resourceReportToVar(resourceReport));
    // F53 s4: the COMPACT verdict -- the same one the window's status bar shows when it
    // needs attention (one process-wide watch, so the two always agree). New key.
    result->setProperty("resource_health",
        resourceHealthToVar(observeAndJudgeResourceHealth(resourceReport, juce::Time::currentTimeMillis())));

    juce::Array<juce::var> peaks;
    for (int i = 0; i < AudioEngine::kMaxTracks; ++i) {
        peaks.add(mEngine.getTrackInputPeak(i));
    }
    result->setProperty("peaks", peaks);

    juce::Array<juce::var> regionBufferStatus;
    for (const auto& track : mProject.tracks) {
        for (const auto& r : track.regions) {
            if (r.type == RegionType::Audio) {
                juce::DynamicObject::Ptr info = new juce::DynamicObject();
                info->setProperty("regionId", juce::String(r.id));
                // R22 s1 rule 3: report the stored reference AND the file it
                // resolves to, and ask the engine with the resolved one -- its
                // buffer map is keyed by the path syncEngineTracks handed it.
                std::string enginePath = resolveAssetPath(r.fileReference, mProject).getFullPathName().toStdString();
                info->setProperty("filePath", juce::String(r.fileReference));
                info->setProperty("resolvedPath", juce::String(enginePath));
                // F53 s2: a long file is streamed rather than decoded; it is still loaded.
                const auto frames = mEngine.getAudioFileLengthFrames(enginePath);
                info->setProperty("loaded", frames >= 0);
                if (frames >= 0) {
                    info->setProperty("samples", static_cast<juce::int64>(frames));
                    info->setProperty("streamed", mEngine.getAudioBuffer(enginePath) == nullptr);
                } else if (auto why = mEngine.getMediaRefusal(enginePath); !why.empty()) {
                    // F53 s2: silent because memory could not afford it -- say so.
                    info->setProperty("notLoadedReason", juce::String(why));
                }
                regionBufferStatus.add(juce::var(info.get()));
            }
        }
    }
    result->setProperty("regionsLoaded", regionBufferStatus);
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
}

/** F53 s1: the one resource report, read on the message thread because it walks
    the latest published audio snapshot. Read-only: no dirty flag, no Undo. */
void McpServer::executeGetResourceReport(const juce::var& reqId) {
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
            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeGetResourceReport(context->reqId);
                context->finished.signal();
            }));
            if (!waitForMessageThread(context->finished, 5000, "executeGetResourceReport")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetResourceReport");
            }
            return;
        }
    }
    juce::var report = resourceReportToVar(mEngine.buildResourceReport());
    juce::DynamicObject::Ptr result = report.getDynamicObject();
    // F73: the Undo history is the one large memory holder the engine does not own
    // (two copies of the song per step), so the report says what it holds itself.
    juce::DynamicObject::Ptr undo = new juce::DynamicObject();
    undo->setProperty("steps", static_cast<int>(mUndoStack.getUndoSize()));
    undo->setProperty("redoSteps", static_cast<int>(mUndoStack.getRedoSize()));
    undo->setProperty("approxBytes", static_cast<juce::int64>(mUndoStack.approxHistoryBytes()));
    undo->setProperty("budgetBytes", static_cast<juce::int64>(mUndoStack.memoryBudgetBytes()));
    result->setProperty("undo", juce::var(undo.get()));
    injectResponseMeta(result);
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
}

namespace {

/** F57 s1: RecordSetup as JSON. Field names are the agent's contract. */
juce::var recordSetupTrackToVar(const RecordSetupTrack& row) {
    juce::DynamicObject::Ptr t = new juce::DynamicObject();
    t->setProperty("track_id", juce::String(row.trackId));
    t->setProperty("name", juce::String::fromUTF8(row.trackName.c_str()));
    t->setProperty("kind", row.isAudio ? "audio" : "midi");
    t->setProperty("armed", row.armed);
    t->setProperty("input", juce::String(row.inputLabel));
    if (!row.isAudio) t->setProperty("midi_channel", row.midiChannel);
    if (row.isAudio) {
        t->setProperty("stereo", row.inputWidth == 2);
        t->setProperty("monitoring", row.monitored);
        t->setProperty("activity", juce::String(row.activity));
        // null, not 0, when the level cannot be read: "silent" and "unknown" differ.
        t->setProperty("level", row.level >= 0.0f ? juce::var(row.level) : juce::var());
    }
    return juce::var(t.get());
}

juce::var recordSetupToVar(const RecordSetup& setup) {
    juce::DynamicObject::Ptr device = new juce::DynamicObject();
    device->setProperty("open", setup.device.deviceOpen);
    device->setProperty("input_device", juce::String::fromUTF8(setup.device.inputDeviceName.c_str()));
    device->setProperty("output_device", juce::String::fromUTF8(setup.device.outputDeviceName.c_str()));
    device->setProperty("inputs_on", setup.device.inputCount);
    device->setProperty("sample_rate", setup.device.sampleRate);
    device->setProperty("block_size", setup.device.blockSize);
    juce::Array<juce::var> tracks;
    for (const auto& row : setup.tracks) tracks.add(recordSetupTrackToVar(row));
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("device", juce::var(device.get()));
    result->setProperty("tracks", tracks);
    result->setProperty("can_record", setup.refusal.empty());
    result->setProperty("refusal", juce::String::fromUTF8(setup.refusal.c_str()));
    result->setProperty("feedback_warning", juce::String::fromUTF8(setup.feedbackWarning.c_str()));
    result->setProperty("start_plan", juce::String::fromUTF8(setup.startPlan.c_str()));
    return juce::var(result.get());
}

} // namespace

namespace {

const char* tunerStateWord(TunerReading::State state) {
    switch (state) {
        case TunerReading::State::Pitch: return "pitch";
        case TunerReading::State::NoPitch: return "no_pitch";
        case TunerReading::State::NoSignal: break;
    }
    return "no_signal";
}

juce::var tunerReadingToVar(const TunerReading& r, int inputNumber) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("input", inputNumber);
    o->setProperty("state", tunerStateWord(r.state));
    o->setProperty("summary", juce::String(describeTunerReading(r)));
    o->setProperty("reference_hz", r.referenceHz);
    o->setProperty("level", r.level);
    o->setProperty("confidence", r.confidence);
    const bool pitched = r.state == TunerReading::State::Pitch;
    o->setProperty("note", pitched ? juce::var(juce::String(r.noteName)) : juce::var());
    o->setProperty("cents", pitched ? juce::var(r.cents) : juce::var());
    o->setProperty("hz", pitched ? juce::var(r.hz) : juce::var());
    o->setProperty("in_tune", pitched && std::abs(r.cents) <= kTunerInTuneCents);
    return juce::var(o.get());
}

/** The device sent nothing in the wait: say so rather than report silence,
    because "no_signal" would claim the input was measured and was quiet. */
juce::var noAudioTunerResult(int inputNumber) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("input", inputNumber);
    o->setProperty("state", "no_audio");
    o->setProperty("summary", "No audio arrived from the device within one second; nothing was measured.");
    return juce::var(o.get());
}

} // namespace

/** F57 s1. Runs on the calling (agent) thread: the tap is lock-free, so this
    needs nothing from the message thread, and its one-second wait never holds
    the window up. */
void McpServer::executeGetTunerReading(const juce::var& reqId, const juce::var& params) {
    const int inputNumber = static_cast<int>(params.getProperty("input", 0));
    const int channel = inputNumber - 1;
    const int inputsOn = mEngine.getRecordDeviceFacts().inputCount;
    if (channel < 0 || channel >= inputsOn) {
        sendErrorResponse(reqId, -32602, "Input " + std::to_string(inputNumber) + " does not exist: the audio device has "
                          + std::to_string(inputsOn) + " input(s) turned on. Choose 1 to " + std::to_string(inputsOn) + ".");
        return;
    }
    const int inUse = mEngine.getTunerInput();
    if (inUse >= 0 && inUse != channel) {
        sendErrorResponse(reqId, -32000, "The tuner is already listening to input " + std::to_string(inUse + 1)
                          + " (Recording Setup window). Ask for that input, or close the window's tuner first.");
        return;
    }
    if (params.hasProperty("reference_hz")) mEngine.setTunerReferenceHz(static_cast<double>(params.getProperty("reference_hz", 440.0)));
    std::vector<float> window;
    juce::var result = noAudioTunerResult(inputNumber);
    if (listenForTunerWindow(channel, inUse < 0, window)) {
        result = tunerReadingToVar(readTuner(window.data(), static_cast<int>(window.size()),
                                             mEngine.getSampleRate(), mEngine.getTunerReferenceHz()), inputNumber);
    }
    sendResultObject(reqId, result);
}

void McpServer::sendResultObject(const juce::var& reqId, const juce::var& result) {
    juce::DynamicObject::Ptr resultObj = result.getDynamicObject();
    injectResponseMeta(resultObj);
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resultObj.get()));
    sendResponse(juce::var(root.get()));
}

bool McpServer::listenForTunerWindow(int channel, bool switchOffAfter, std::vector<float>& window) {
    mEngine.setTunerInput(channel);
    const uint64_t since = mEngine.tunerTap().totalWritten();
    // Rule 23: a fixed deadline. A window is ~0.1 s of audio; one second is
    // ten times that, and a device that sends nothing gets a sentence, not a hang.
    const auto deadline = juce::Time::getMillisecondCounter() + 1000;
    bool heard = false;
    while (!heard && juce::Time::getMillisecondCounter() < deadline) {
        heard = mEngine.tunerTap().readNewest(window, since);
        if (!heard) juce::Thread::sleep(20);
    }
    // Leave the tap as we found it: off, unless the window was already using it.
    if (switchOffAfter) mEngine.setTunerInput(-1);
    return heard;
}

void McpServer::executeGetRecordSetup(const juce::var& reqId) {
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
            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeGetRecordSetup(context->reqId);
                context->finished.signal();
            }));
            if (!waitForMessageThread(context->finished, 5000, "executeGetRecordSetup")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetRecordSetup");
            }
            return;
        }
    }
    const RecordSetup setup = describeRecordSetup(mProject, mEngine.getRecordDeviceFacts(), mEngine.getPlayheadBeats());
    sendResultObject(reqId, recordSetupToVar(setup));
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

            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeGetMidiNotes(context->reqId, context->params);
                context->finished.signal();
            }));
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
    int notesTotal = 0;   // R38 N53: every note that matches, so a cut page says it was cut

    for (const auto& region : targetTrack->regions) {
        if (region.type != RegionType::Midi) continue;

        for (const auto& note : region.midiNotes) {
            double absoluteStartBeat = region.startBeat + note.startBeat;

            if (queryStartBeat >= 0.0 && absoluteStartBeat < queryStartBeat) continue;
            if (queryEndBeat >= 0.0 && absoluteStartBeat >= queryEndBeat) continue;
            ++notesTotal;

            if (notesSkipped < offset) {
                notesSkipped++;
                continue;
            }

            if (notesCount >= limit) {
                continue;   // keep counting the total; add no more notes
            }

            juce::DynamicObject::Ptr noteObj = new juce::DynamicObject();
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
            
            noteList.add(juce::var(noteObj.get()));
            notesCount++;
        }
    }

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("notes", noteList);
    result->setProperty("count", notesCount);
    result->setProperty("total", notesTotal);
    const bool more = offset + notesCount < notesTotal;
    result->setProperty("has_more", more);
    // R38 N53: Claude2 read 100 of 494 notes as "the import lost notes". The page says it is a page.
    result->setProperty("shown", juce::String(notesCount) + " of " + juce::String(notesTotal) + " shown, from " + juce::String(offset));
    if (more) result->setProperty("next_offset", offset + notesCount);
    result->setProperty("track_id", juce::String(trackId));
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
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

            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeGetUndoHistory(context->reqId);
                context->finished.signal();
            }));
            if (!waitForMessageThread(context->finished, 5000, "executeGetUndoHistory")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGetUndoHistory");
                return;
            }
            return;
        }
    }

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("undo_history_size", static_cast<int>(mUndoStack.getUndoSize()));
    result->setProperty("redo_history_size", static_cast<int>(mUndoStack.getRedoSize()));
    result->setProperty("can_undo", mUndoStack.canUndo());
    result->setProperty("can_redo", mUndoStack.canRedo());
    // R33 #11: say WHAT Undo and Redo would do, not only how many steps there are.
    auto names = [](const std::vector<std::string>& list) {
        juce::Array<juce::var> out;
        for (const auto& n : list) out.add(juce::String(n));
        return out;
    };
    const auto undoNames = mUndoStack.recentUndoNames(10), redoNames = mUndoStack.recentRedoNames(10);
    result->setProperty("next_undo", undoNames.empty() ? juce::var() : juce::var(juce::String(undoNames.front())));
    result->setProperty("next_redo", redoNames.empty() ? juce::var() : juce::var(juce::String(redoNames.front())));
    result->setProperty("recent_undo_newest_first", names(undoNames));
    result->setProperty("recent_redo_newest_first", names(redoNames));
    result->setProperty("history_limit_steps", static_cast<int>(mUndoStack.getMaxDepth()));
    result->setProperty("history_note", "Older steps are dropped past the limit, or sooner if the history's memory budget is reached.");
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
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

            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeAnalyzeAudioFile(context->reqId, context->params);
                context->finished.signal();
            }));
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
    MusiqueBox::registerToccoFormats(fm);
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
    
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("file_path", juce::String(relativePath));
    result->setProperty("duration_seconds", duration);
    result->setProperty("sample_rate", reader->sampleRate);
    result->setProperty("channels", numChannels);
    result->setProperty("length_samples", lengthInSamples);
    result->setProperty("peak_amplitude", maxPeak);
    result->setProperty("rms_value", rms);
    
    injectResponseMeta(result);
    
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
}

void McpServer::executeGenerateAudioStub(const juce::var& reqId, const juce::var& params) {
    auto* client = GuestServiceClient::getActiveInstance();
    if (!client) {
        sendErrorResponse(reqId, -32603, "GuestServiceClient is not instantiated");
        return;
    }
    client->addListener(this);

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

            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeGenerateAudioStub(context->reqId, context->params);
                context->finished.signal();
            }));
            if (!waitForMessageThread(context->finished, 10000, "executeGenerateAudioStub")) {
                sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeGenerateAudioStub");
            }
            return;
        }
    }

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

    if (mProject.projectId.empty()) mProject.projectId = juce::Uuid().toString().toStdString();
    ProjectJobContext jobContext{mProject.projectId, 0, mUndoStack.getVersion(),
        {trackId, midiTrack->id, midiRegion->id}, juce::Uuid().toString().toStdString()};
    GuestServiceClient::QuietFailures quiet(*client);   // R36 N2: the reply says why, no pop-up
    std::string jobId = client->submitJob(trackId, startBeat, lengthBeats, pitch, "",
        midiTrack->id, midiRegion->id, jobContext);
    if (jobId.empty()) {
        sendErrorResponse(reqId, -32603, quiet.reason().empty() ? "Failed to submit job to guest" : quiet.reason());
        return;
    }
    client->markAgentJob(jobId);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    juce::Array<juce::var> contentList;
    juce::DynamicObject::Ptr contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    
    std::string resultText = "Job submitted successfully. Job ID: " + jobId;
    if (excludedCount > 0) {
        resultText += "\n" + std::to_string(excludedCount) + " notes (and their lyrics) outside the requested range will not be sung.";
    }
    if (clippedCount > 0) {
        resultText += "\n" + std::to_string(clippedCount) + " notes will be clipped to fit the requested range.";
    }
    contentBlock->setProperty("text", juce::String(resultText));
    contentList.add(juce::var(contentBlock.get()));

    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));
    
    sendResponse(juce::var(root.get()));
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

            messageManager->callAsync(carryFileIpcContext([context]() {
                context->server->executeRegenerateVocalTake(context->reqId, context->params);
                context->finished.signal();
            }));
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

    if (mProject.projectId.empty()) mProject.projectId = juce::Uuid().toString().toStdString();
    ProjectJobContext jobContext{mProject.projectId, 0, mUndoStack.getVersion(),
        {track->id, regionId}, juce::Uuid().toString().toStdString()};
    GuestServiceClient::QuietFailures quiet(*client);   // R36 N2: the reply says why, no pop-up
    std::string jobId = client->submitRegenerateJob(regionId, track->id, region->startBeat,
        region->lengthBeats, voice, payloadJson, jobContext);
    if (jobId.empty()) {
        sendErrorResponse(reqId, -32603, quiet.reason().empty() ? "Failed to submit regeneration job to guest" : quiet.reason());
        return;
    }
    client->markAgentJob(jobId);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    juce::Array<juce::var> contentList;
    juce::DynamicObject::Ptr contentBlock = new juce::DynamicObject();
    contentBlock->setProperty("type", "text");
    contentBlock->setProperty("text", "Job submitted successfully. Job ID: " + juce::String(jobId));
    contentList.add(juce::var(contentBlock.get()));

    result->setProperty("content", contentList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));
    
    sendResponse(juce::var(root.get()));
}

void McpServer::executeGetJobStatus(const juce::var& reqId, const juce::var& params) {
    std::string targetJobId;
    if (auto* obj = params.getDynamicObject()) {
        if (obj->hasProperty("job_id")) {
            targetJobId = obj->getProperty("job_id").toString().toStdString();
        }
    }

    // R34 (0.1.2 retest #6): this older tool lists only singing-voice jobs, so freeze_track's
    // job_16 came back as {"jobs": []} -- "no such job" -- while get_job said done. A job id it
    // does not know is asked of the shared job queue, where every other job lives.
    if (!targetJobId.empty()) {
        bool singingJob = false;
        if (auto* client = GuestServiceClient::getActiveInstance())
            for (const auto& job : client->getJobs()) singingJob = singingJob || job.jobId == targetJobId;
        if (!singingJob) { executeGetJob(reqId, params); return; }
    }

    juce::Array<juce::var> jobList;
    if (auto* client = GuestServiceClient::getActiveInstance()) {
        for (const auto& job : client->getJobs()) {
            if (!targetJobId.empty() && job.jobId != targetJobId) continue;

            juce::DynamicObject::Ptr jobObj = new juce::DynamicObject();
            jobObj->setProperty("job_id", juce::String(job.jobId));
            jobObj->setProperty("type", juce::String(job.type));
            jobObj->setProperty("track_id", juce::String(job.trackId));
            jobObj->setProperty("status", juce::String(job.status));
            jobObj->setProperty("progress", job.progress);
            jobObj->setProperty("audio_file", juce::String(job.audioFile));
            jobObj->setProperty("error_reason", juce::String(job.errorReason));
            jobObj->setProperty("latency_seconds", job.latencySeconds);
            jobObj->setProperty("voice", juce::String(job.voice));
            jobList.add(juce::var(jobObj.get()));
        }
    }

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("jobs", jobList);
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));

    sendResponse(juce::var(root.get()));
}

void McpServer::executeAssetLicenceReport(const juce::var& reqId) {
    AssetLicenceReportCommand cmd;
    cmd.execute(mProject);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("report", cmd.toVar());
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));

    sendResponse(juce::var(root.get()));
}

void McpServer::executeVerifyLoopPack(const juce::var& reqId) {
    VerifyLoopPackCommand cmd;
    const bool ran = cmd.execute(mProject);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    // The report carries `ran` and, when it is false, why. An agent that gets a
    // report back must be able to tell "nothing is wrong" from "nothing was
    // measured"; a bare empty report cannot say which.
    result->setProperty("ran", ran);
    result->setProperty("report", cmd.toVar());
    injectResponseMeta(result);
    root->setProperty("result", juce::var(result.get()));

    sendResponse(juce::var(root.get()));
}

void McpServer::executeListTimingAnchors(const juce::var& reqId, const juce::var& args) {
    // The project and the engine's timing status belong to the message thread.
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating(); mm && !mm->isThisTheMessageThread()) {
        struct Context { McpServer* server; juce::var reqId; juce::var args; juce::WaitableEvent finished{false}; };
        auto context = std::make_shared<Context>();
        context->server = this;
        context->reqId = reqId;
        context->args = args;
        mm->callAsync(carryFileIpcContext([context]() {
            context->server->executeListTimingAnchors(context->reqId, context->args);
            context->finished.signal();
        }));
        if (!waitForMessageThread(context->finished, 5000, "executeListTimingAnchors"))
            sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeListTimingAnchors");
        return;
    }
    auto* argsObj = args.getDynamicObject();
    if (!argsObj || !argsObj->hasProperty("region_id")) {
        sendErrorResponse(reqId, -32602, "Missing region_id parameter");
        return;
    }
    const TimingReport report = describeTiming(mProject, &mEngine, argsObj->getProperty("region_id").toString().toStdString(),
                                               argsObj->getProperty("take_id").toString().toStdString());
    if (!report.ok) {
        sendErrorResponse(reqId, -32602, report.error);
        return;
    }
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    auto* result = report.json.getDynamicObject();
    injectResponseMeta(result);
    root->setProperty("result", report.json);
    sendResponse(juce::var(root.get()));
}

void McpServer::executeDetectTransients(const juce::var& reqId, const juce::var& args) {
    // The project belongs to the message thread; the detection itself runs on the JobQueue.
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating(); mm && !mm->isThisTheMessageThread()) {
        struct Context { McpServer* server; juce::var reqId; juce::var args; juce::WaitableEvent finished{false}; };
        auto context = std::make_shared<Context>();
        context->server = this;
        context->reqId = reqId;
        context->args = args;
        mm->callAsync(carryFileIpcContext([context]() {
            context->server->executeDetectTransients(context->reqId, context->args);
            context->finished.signal();
        }));
        if (!waitForMessageThread(context->finished, 5000, "executeDetectTransients"))
            sendErrorResponse(reqId, -32000, "Timeout waiting for message thread in executeDetectTransients");
        return;
    }
    auto* argsObj = args.getDynamicObject();
    const juce::var sensitivityArg = argsObj ? argsObj->getProperty("sensitivity") : juce::var();
    const double sensitivity = sensitivityArg.isVoid() ? 0.5 : static_cast<double>(sensitivityArg);
    if (argsObj == nullptr || !argsObj->hasProperty("region_id") || !std::isfinite(sensitivity) || sensitivity < 0.0 || sensitivity > 1.0) {
        sendErrorResponse(reqId, -32602, "detect_transients needs region_id, and sensitivity (if given) between 0 and 1");
        return;
    }
    const TimingEditorTarget target = resolveTimingEditorTarget(mProject, argsObj->getProperty("region_id").toString().toStdString(),
                                                                argsObj->getProperty("take_id").toString().toStdString());
    if (!target.ok) { sendErrorResponse(reqId, -32602, target.error); return; }
    TransientJobInput input{target.regionId, target.takeId, target.filePath, target.frame.sourceStartSeconds,
                            target.frame.sourceEndSeconds, sensitivity, {}};
    if (auto [track, region] = findRegion(mProject, target.regionId); region) input.reversed = region->reversed;
    input.context = ProjectJobContext{mProject.projectId, 0, mUndoStack.getVersion(), {target.regionId}, {}};
    const std::string jobId = enqueueTransientAnalysis(input, nullptr);
    if (jobId.empty()) { sendErrorResponse(reqId, -32000, "Transient detection could not be queued"); return; }
    sendDetectTransientsQueued(reqId, target, jobId, sensitivity);
}

void McpServer::sendDetectTransientsQueued(const juce::var& reqId, const TimingEditorTarget& target,
                                           const std::string& jobId, double sensitivity) {
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    if (auto [track, region] = findRegion(mProject, target.regionId); region)
        result->setProperty("source_window_reversed", region->reversed);
    result->setProperty("job_id", juce::String(jobId));
    result->setProperty("region_id", juce::String(target.regionId));
    result->setProperty("take_id", juce::String(target.takeId));
    result->setProperty("source_start_seconds", target.frame.sourceStartSeconds);
    result->setProperty("source_end_seconds", target.frame.sourceEndSeconds);
    result->setProperty("sensitivity", sensitivity);
    injectResponseMeta(result.get());
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(root.get()));
}

/** One row, shared by the explicit-folder and the aggregate path (Rule 21):
    an asset_id an agent stores must mean the same thing wherever it came from. */
juce::var McpServer::buildLoopRow(const LoopAsset& e) const {
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    row->setProperty("asset_id", juce::String(e.assetId));
    row->setProperty("name", juce::String(e.name));
    row->setProperty("file", juce::String(e.filename));
    row->setProperty("absolute_path", juce::String(e.absolutePath));
    row->setProperty("role", juce::String(e.role));
    row->setProperty("genre", juce::String(e.genre));
    // 0 and "" mean the pack claims nothing. They are passed through as they are,
    // because an agent that substitutes 120 BPM for "unknown" is the filename
    // guess this whole sitting exists to stop.
    row->setProperty("bpm", e.bpm);
    row->setProperty("key", juce::String(e.key));
    row->setProperty("mode", juce::String(e.mode));
    row->setProperty("duration_beats", e.durationBeats);
    row->setProperty("pickup_beats", e.pickupBeats);
    row->setProperty("tail_beats", e.tailBeats);
    row->setProperty("audition_trim_db", e.auditionTrimDb);
    row->setProperty("bpm_confidence", juce::String(e.bpmConfidence));
    row->setProperty("key_confidence", juce::String(e.keyConfidence));
    row->setProperty("provenance", juce::String(provenanceCategoryLabel(e.provenance)));
    row->setProperty("provenance_source", juce::String(e.provenanceSource));
    row->setProperty("licence", juce::String(e.licence));
    row->setProperty("author", juce::String(e.author));
    row->setProperty("free_time", e.freeTime); row->setProperty("fixed_pitch", e.fixedPitch);
    // The difference between "we do not ship this pack" and "this loop does not
    // exist" (F47 s2.5). A row that is listed and marked is the only way to say
    // the first; a hidden row says neither.
    row->setProperty("available", e.available);
    // F52 s2: "label them My folders separately from the installed starter pack",
    // for the agent as well as the browser.
    row->setProperty("source_folder", juce::String(e.sourceFolder));
    row->setProperty("is_user_folder", e.isUserFolder);
    return juce::var(row.get());
}

/** The shared result shape (folder/problem/loops/paging) for a library that has
    already been scanned -- one folder or the whole aggregate. Never a misleading
    empty-success result: paging and fixtures_hidden always describe exactly what
    was filtered, and problem() carries the library's own honest reason. */
juce::var McpServer::buildListLoopsResult(const LoopLibrary& lib, bool includeFixtures,
                                          int offset, int limit, const juce::String& view, const juce::String& query) const {
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    juce::Array<juce::var> rows;
    int fixturesHidden = 0;
    int availableRows = 0;
    const auto choices = LoopShelfChoices::read();
    auto entries = lib.entries();
    const auto starter = LoopFolderRegistry::starterFolder();
    auto choiceKey = [&lib, &starter](const LoopAsset& e) {
        const auto folder = e.sourceFolder.empty() ? lib.folder() : juce::File(e.sourceFolder);
        return LoopShelfChoices::keyForFile(folder.getChildFile(e.filename), folder == starter);
    };
    if (view == "recent")
        std::stable_sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) {
            return choices.recent.indexOf(choiceKey(a)) < choices.recent.indexOf(choiceKey(b));
        });
    for (const auto& e : entries) {
        if (!loopMatchesSearch(e, query)) continue;
        if (!includeFixtures && e.provenance == ProvenanceCategory::GeneratedFixture) {
            ++fixturesHidden;
            continue;
        }
        const auto key = choiceKey(e);
        if (!choices.matches(key, view)) continue;
        const int visibleIndex = availableRows++;
        if (visibleIndex < offset || rows.size() >= limit) continue;
        auto row = buildLoopRow(e);
        row.getDynamicObject()->setProperty("favorite", choices.error.isEmpty()
            ? juce::var(choices.favorites.contains(key)) : juce::var());
        row.getDynamicObject()->setProperty("recent_rank", choices.error.isEmpty()
            ? juce::var(choices.recent.indexOf(key)) : juce::var());
        rows.add(row);
    }

    result->setProperty("folder", lib.folder().getFullPathName());
    result->setProperty("problem", juce::String(lib.problem()));
    result->setProperty("choices_problem", choices.error);
    result->setProperty("view", view);
    result->setProperty("loops", juce::var(rows));
    result->setProperty("offset", offset);
    result->setProperty("limit", limit);
    result->setProperty("total", availableRows);
    result->setProperty("next_offset", offset + rows.size() < availableRows
                                           ? juce::var(offset + rows.size()) : juce::var());
    result->setProperty("fixtures_hidden", fixturesHidden);
    juce::Array<juce::var> folderProblems;
    for (const auto& issue : lib.folderProblems()) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("folder", issue.folder.getFullPathName());
        row->setProperty("problem", juce::String(issue.problem));
        folderProblems.add(juce::var(row.get()));
    }
    result->setProperty("folder_problems", juce::var(folderProblems));
    return juce::var(result.get());
}

/** An explicit `folder` argument inspects exactly that one folder -- agent
    diagnostics, unchanged from before F52 s2. Named, not empty, when missing:
    an empty list would say "there are no loops", a different fact from
    "I could not find the folder to look in". */
juce::var McpServer::listLoopsForExplicitFolder(const juce::File& folder, bool includeFixtures,
                                                int offset, int limit, const juce::String& view, const juce::String& query) const {
    if (!folder.isDirectory()) {
        juce::DynamicObject::Ptr result = new juce::DynamicObject();
        result->setProperty("folder", folder.getFullPathName());
        result->setProperty("folder_found", false);
        result->setProperty("problem", "Missing folder: " + folder.getFullPathName());
        result->setProperty("loops", juce::var(juce::Array<juce::var>{}));
        result->setProperty("fixtures_hidden", 0);
        return juce::var(result.get());
    }
    const juce::var result = buildListLoopsResult(LoopLibrary::scanUserFolder(folder),
                                                   includeFixtures, offset, limit, view, query);
    result.getDynamicObject()->setProperty("folder_found", true);
    return result;
}

/** THE SAME LIBRARY THE BROWSER IS SHOWING: starter shelf + every registered
    My folder, through the one function that decides that (LoopFolderRegistry,
    LoopLibrary::scanAggregate). Before F52 s2 this read `loop_folder.txt` --
    one folder -- independently of the browser's own resolution, which is
    exactly the drift Rule 21 forbids. */
juce::var McpServer::listLoopsAggregate(bool includeFixtures, int offset, int limit, const juce::String& view, const juce::String& query) const {
    const auto starter = LoopFolderRegistry::starterFolder();
    const auto userFolders = LoopFolderRegistry::libraryFolders();
    const auto library = LoopLibrary::scanAggregate(starter, userFolders);
    const juce::var result = buildListLoopsResult(library, includeFixtures, offset, limit, view, query);
    const bool anyFolderFound = starter.isDirectory()
        || std::any_of(userFolders.begin(), userFolders.end(), [](const juce::File& folder) {
               return folder.isDirectory();
           });
    result.getDynamicObject()->setProperty("folder_found", anyFolderFound);
    result.getDynamicObject()->setProperty("user_folder_count", static_cast<int>(userFolders.size()));
    return result;
}

/** Resolve exact registered identity before mutating the shared personal shelf. */
void McpServer::executeSetLoopFavorite(const juce::var& reqId, const juce::var& args) {
    const auto id = args.getProperty("asset_id", {}).toString();
    const auto enabled = args.getProperty("favorite", {});
    if (id.isEmpty() || !enabled.isBool()) {
        sendErrorResponse(reqId, -32602, "asset_id and boolean favorite are required");
        return;
    }
    const auto library = LoopLibrary::scanAggregate(LoopFolderRegistry::starterFolder(), LoopFolderRegistry::libraryFolders());
    const auto* asset = library.findByAssetId(id.toStdString());
    if (!asset) { sendErrorResponse(reqId, -32602, "Unknown registered loop asset_id: " + id.toStdString()); return; }
    SetLoopFavoriteCommand command(LoopShelfChoices::keyForFile(juce::File(asset->sourceFolder).getChildFile(asset->filename)), static_cast<bool>(enabled));
    ProjectState unused; // The preference command never reads the live project from the MCP thread.
    if (!command.execute(unused)) { sendErrorResponse(reqId, -32603, command.getErrorMessage()); return; }
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("status", "ok"); result->setProperty("asset_id", id);
    result->setProperty("favorite", enabled);
    juce::DynamicObject::Ptr response = new juce::DynamicObject();
    response->setProperty("jsonrpc", "2.0"); response->setProperty("id", reqId);
    response->setProperty("result", juce::var(result.get()));
    sendResponse(juce::var(response.get()));
}

void McpServer::executeListLoops(const juce::var& reqId, const juce::var& args) {
    auto* argsObj = args.getDynamicObject();
    const bool includeFixtures = argsObj != nullptr && argsObj->hasProperty("include_fixtures")
                                     ? static_cast<bool>(argsObj->getProperty("include_fixtures"))
                                     : false;
    const int offset = argsObj != nullptr && argsObj->hasProperty("offset")
                           ? juce::jmax(0, static_cast<int>(argsObj->getProperty("offset"))) : 0;
    const int limit = argsObj != nullptr && argsObj->hasProperty("limit")
                          ? juce::jlimit(1, 100, static_cast<int>(argsObj->getProperty("limit"))) : 24;
    const juce::String explicitFolder = argsObj != nullptr
        ? argsObj->getProperty("folder").toString() : juce::String();
    const auto view = args.getProperty("view", "all").toString();
    if (view != "all" && view != "favorites" && view != "recent") {
        sendErrorResponse(reqId, -32602, "view must be all, favorites, or recent");
        return;
    }

    const juce::var result = explicitFolder.isNotEmpty()
        ? listLoopsForExplicitFolder(juce::File(explicitFolder), includeFixtures, offset, limit, view, args["query"].toString())
        : listLoopsAggregate(includeFixtures, offset, limit, view, args["query"].toString());

    injectResponseMeta(result.getDynamicObject());
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", result);
    sendResponse(juce::var(root.get()));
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
        ProjectJobContext jobContext;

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
                    jobContext.projectId = job.projectId;
                    jobContext.sessionGeneration = job.sessionGeneration;
                    jobContext.sourceRevision = job.sourceRevision;
                    jobContext.affectedIds = job.affectedIds;
                    jobContext.outputGeneration = job.outputGeneration;
                    break;
                }
            }
            // Positive generations belong to the interactive window listener.
            if (jobContext.sessionGeneration != 0) return;
            ProjectJobContext current = jobContext;
            current.projectId = mProject.projectId;
            current.sourceRevision = mUndoStack.getVersion();
            std::string claimError;
            if (!client->claimJobImport(jobId, current, claimError)) return;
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
            juce::DynamicObject::Ptr root = new juce::DynamicObject();
            root->setProperty("jsonrpc", "2.0");
            root->setProperty("method", "notifications/job_finished");
            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("job_id", juce::String(jobId));
            params->setProperty("audio_file", juce::String(audioFile));
            params->setProperty("track_id", juce::String(trackId));
            params->setProperty("start_beat", startBeat);
            params->setProperty("length_beats", lengthBeats);
            root->setProperty("params", juce::var(params.get()));
            sendNotification(juce::var(root.get()));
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
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("method", "notifications/job_failed");
    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("job_id", juce::String(jobId));
    params->setProperty("reason", juce::String(reason));
    root->setProperty("params", juce::var(params.get()));
    sendNotification(juce::var(root.get()));
}

void McpServer::onGuestStatusChanged(bool isAlive) {
    juce::Logger::writeToLog("McpServer: Guest status changed: " + juce::String(isAlive ? "alive" : "dead"));
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("method", "notifications/guest_status");
    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("is_alive", isAlive);
    root->setProperty("params", juce::var(params.get()));
    sendNotification(juce::var(root.get()));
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
    sweepAbandonedConnectionFolders();
}

/** R32: remove connection folders left by an AI app that was killed instead of closing.
    Only folders untouched for a day, only the connector's own files, never a recursive
    delete; a connector that is still alive simply recreates its folder on its next write. */
void McpServer::sweepAbandonedConnectionFolders() {
    const juce::File connRoot = mIpcDir.getChildFile("conn");
    if (!connRoot.isDirectory() || connRoot.isSymbolicLink()) return;
    const auto dayAgo = juce::Time::getCurrentTime() - juce::RelativeTime::days(1.0);
    for (const auto& folder : connRoot.findChildFiles(juce::File::findDirectories, false)) {
        if (folder.isSymbolicLink() || !isConnectionFolderName(folder.getFileName())
            || folder.getLastModificationTime() > dayAgo) continue;
        for (const char* own : {"request.json", "request.json.tmp", "response.json", "response.json.tmp"})
            folder.getChildFile(own).deleteFile();
        folder.deleteFile();  // only succeeds if the folder is now empty: anything else stays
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
                    minimized = (IsIconic(hwnd) != 0);
                    visible = top->isShowing() && !minimized;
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
    obj->setProperty("busy_jobs", getJobQueue().getBusyCount());

    juce::Array<juce::var> boundsArr;
    boundsArr.add(boundsX); boundsArr.add(boundsY);
    boundsArr.add(boundsW); boundsArr.add(boundsH);
    obj->setProperty("bounds", boundsArr);

    obj->setProperty("project_root", juce::String(mProject.sandboxProjectRoot));
    obj->setProperty("started_at", juce::String(mStartedAtIso));
    obj->setProperty("timestamp", juce::Time::getCurrentTime().toString(true, true));
    obj->setProperty("timestamp_unix", juce::Time::currentTimeMillis() / 1000.0);

    juce::String jsonStr = juce::JSON::toString(juce::var(obj.get()), false);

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
    // R22 follow-up: since every stored reference is now RELATIVE to the song's
    // folder, an agent that cannot see that folder cannot turn "audio/vocal.wav"
    // into a file. Nothing in the shadow state said where the song lives, so the
    // one surface that reports the app's own situation says it here. It stays out
    // of the saved project file on purpose: a .tocco recording where it was last
    // saved is exactly the machine-specific poison this milestone removed.
    result->setProperty("project_file_path", juce::String(mProject.projectFilePath));
    result->setProperty("project_folder", juce::String(projectRootDir(mProject).getFullPathName()));
    result->setProperty("started_at", juce::String(mStartedAtIso));
    result->setProperty("timestamp", juce::Time::getCurrentTime().toString(true, true));
    result->setProperty("timestamp_unix", juce::Time::currentTimeMillis() / 1000.0);
    result->setProperty("ipc_dir", mIpcDir.getFullPathName());
    result->setProperty("busy_jobs", getJobQueue().getBusyCount());
    // R33 #3: open pop-ups, read on the message thread (the only place JUCE allows it).
    // A bounded wait: if the window cannot answer within a second, say so instead of hanging.
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating(); mm != nullptr && !mm->isThisTheMessageThread()) {
        auto box = std::make_shared<std::pair<juce::WaitableEvent, juce::var>>();
        mm->callAsync([box] { box->second = listOpenDialogs(); box->first.signal(); });
        if (box->first.wait(1000)) {
            result->setProperty("open_dialogs", box->second["dialogs"]);
        } else {
            result->setProperty("open_dialogs_note", "The window did not answer within 1 s (busy); call list_dialogs to retry.");
        }
    }

    injectResponseMeta(result.get());

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(result.get()), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj.get()));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj.get()));

    sendResponse(juce::var(root.get()));
}

void McpServer::executeListJobs(const juce::var& reqId, const juce::var& args) {
    auto jobs = getJobQueue().listJobs();
    juce::Array<juce::var> jobsArr;
    // N13: a long sitting made 316 KB of jobs. Show the latest by default; offset walks back.
    const int total = static_cast<int>(jobs.size());
    const int limit = juce::jlimit(1, 200, static_cast<int>(args.getProperty("limit", 50)));
    const int offset = juce::jmax(0, static_cast<int>(args.getProperty("offset", 0)));
    const int last = juce::jmax(0, total - offset);

    for (int i = juce::jmax(0, last - limit); i < last; ++i) {
        const auto& j = jobs[static_cast<size_t>(i)];
        juce::DynamicObject::Ptr jobObj = new juce::DynamicObject();
        jobObj->setProperty("job_id", juce::String(j.jobId));
        jobObj->setProperty("kind", juce::String(j.kind));
        jobObj->setProperty("title", juce::String(j.title));
        jobObj->setProperty("status", juce::String(jobStatusToString(j.status)));
        jobObj->setProperty("progress", j.progress);
        jobObj->setProperty("cost_estimate_sec", j.costEstimateSec);
        jobreply::addListResult(*jobObj, j);   // R38 N39: a status list never pastes a long answer
        if (!j.error.empty()) jobObj->setProperty("error", juce::String(j.error));
        // F53 s3: the same words the Jobs drawer shows while a job waits for memory.
        if (!j.waitingFor.empty()) jobObj->setProperty("waiting_for", juce::String(j.waitingFor));
        jobsArr.add(juce::var(jobObj.get()));
    }

    juce::DynamicObject::Ptr resultObj = new juce::DynamicObject();
    resultObj->setProperty("jobs", jobsArr);
    resultObj->setProperty("total", total);
    resultObj->setProperty("busy_count", getJobQueue().getBusyCount());
    injectResponseMeta(resultObj);

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(resultObj.get()), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj.get()));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj.get()));

    sendResponse(juce::var(root.get()));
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
                    juce::DynamicObject::Ptr jobObj = new juce::DynamicObject();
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
                    contentObj->setProperty("text", juce::JSON::toString(juce::var(jobObj.get()), false));

                    juce::Array<juce::var> contentArray;
                    contentArray.add(juce::var(contentObj.get()));

                    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
                    resObj->setProperty("content", contentArray);
                    resObj->setProperty("isError", false);

                    juce::DynamicObject::Ptr root = new juce::DynamicObject();
                    root->setProperty("jsonrpc", "2.0");
                    root->setProperty("id", reqId);
                    root->setProperty("result", juce::var(resObj.get()));

                    sendResponse(juce::var(root.get()));
                    return;
                }
            }
        }
        sendErrorResponse(reqId, -32602, "Job not found: " + jobId);
        return;
    }

    Job jobSnap;
    if (!getJobQueue().getJob(jobId, jobSnap)) {
        sendErrorResponse(reqId, -32602, "Job not found: " + jobId);
        return;
    }
    const auto page = jobreply::readRequest(params);   // R38 N38: how much of the answer to send
    if (!page.error.empty()) { sendErrorResponse(reqId, -32602, page.error); return; }

    juce::DynamicObject::Ptr jobObj = new juce::DynamicObject();
    jobObj->setProperty("job_id", juce::String(jobSnap.jobId));
    jobObj->setProperty("kind", juce::String(jobSnap.kind));
    jobObj->setProperty("title", juce::String(jobSnap.title));
    jobObj->setProperty("status", juce::String(jobStatusToString(jobSnap.status)));
    jobObj->setProperty("progress", jobSnap.progress);
    jobObj->setProperty("cost_estimate_sec", jobSnap.costEstimateSec);
    std::string pageError;
    jobreply::addResult(*jobObj, jobSnap, page, pageError);
    if (!pageError.empty()) { sendErrorResponse(reqId, -32602, pageError); return; }
    if (!jobSnap.error.empty()) jobObj->setProperty("error", juce::String(jobSnap.error));
    // F53 s3: the same words the Jobs drawer shows while a job waits for memory.
    if (!jobSnap.waitingFor.empty()) jobObj->setProperty("waiting_for", juce::String(jobSnap.waitingFor));

    injectResponseMeta(jobObj);

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(jobObj.get()), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj.get()));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj.get()));

    sendResponse(juce::var(root.get()));
}

void McpServer::executeCancelJob(const juce::var& reqId, const juce::var& params) {
    std::string jobId;
    if (auto* obj = params.getDynamicObject()) {
        jobId = obj->getProperty("job_id").toString().toStdString();
    }

    CancelJobCommand command(jobId, &getJobQueue(), GuestServiceClient::getActiveInstance());
    bool cancelled = command.execute(mProject);

    juce::DynamicObject::Ptr resultObj = new juce::DynamicObject();
    resultObj->setProperty("job_id", juce::String(jobId));
    resultObj->setProperty("cancelled", cancelled);
    injectResponseMeta(resultObj);

    juce::DynamicObject::Ptr contentObj = new juce::DynamicObject();
    contentObj->setProperty("type", "text");
    contentObj->setProperty("text", juce::JSON::toString(juce::var(resultObj.get()), false));

    juce::Array<juce::var> contentArray;
    contentArray.add(juce::var(contentObj.get()));

    juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
    resObj->setProperty("content", contentArray);
    resObj->setProperty("isError", false);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", reqId);
    root->setProperty("result", juce::var(resObj.get()));

    sendResponse(juce::var(root.get()));
}

} // namespace MusiqueBox
