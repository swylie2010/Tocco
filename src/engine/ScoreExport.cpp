/** A score export renders in a short private workspace, then stages a sibling PDF
    for same-volume atomic replacement, including long Windows destinations.
    Windows Job Objects contain descendants, including Chromium helper processes. */
#include "ScoreExport.h"
#include <vrv/toolkit.h>
#include <chrono>
#include <engine/JobQueue.h>
#include <state/CommandVocabulary.h>
#include <agent/SongSwitch.h>
#if JUCE_WINDOWS
#include <windows.h>
#endif

namespace MusiqueBox {
namespace {
/** Owned handles close on all exits, killing only this export's process tree. */
struct RendererProcess {
#if JUCE_WINDOWS
    HANDLE job{nullptr}, process{nullptr};
    ~RendererProcess() {
        if (job) {
            TerminateJobObject(job, 1);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
            while (std::chrono::steady_clock::now() < deadline) {
                if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &accounting,
                    sizeof(accounting), nullptr) || accounting.ActiveProcesses == 0) break;
                juce::Thread::sleep(10);
            }
            CloseHandle(job);
        }
        if (process) CloseHandle(process);
    }
#endif
};
/** Quote one Windows argv entry, including quotes and trailing backslashes. */
juce::String quoteArgument(const juce::String& argument) {
    juce::String quoted("\""); int slashes = 0;
    for (auto c : argument) {
        if (c == '\\') { ++slashes; continue; }
        quoted += juce::String::repeatedString("\\", c == '"' ? slashes * 2 + 1 : slashes);
        slashes = 0; quoted += juce::String::charToString(c);
    }
    return quoted + juce::String::repeatedString("\\", slashes * 2) + "\"";
}
/** Start suspended so no child can escape before assignment to the owned job. */
bool startRenderer(RendererProcess& owned, const juce::StringArray& args) {
#if JUCE_WINDOWS
    owned.job = CreateJobObjectW(nullptr, nullptr);
    if (!owned.job) return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(owned.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return false;
    juce::StringArray quoted; for (const auto& arg : args) quoted.add(quoteArgument(arg));
    const auto commandLine = quoted.joinIntoString(" ");
    auto command = commandLine.toWideCharPointer();
    std::vector<wchar_t> buffer(command, command + wcslen(command) + 1);
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION child{};
    if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &child)) return false;
    owned.process = child.hProcess;
    if (!AssignProcessToJobObject(owned.job, child.hProcess)) {
        TerminateProcess(child.hProcess, 1); CloseHandle(child.hThread); return false;
    }
    const bool resumed = ResumeThread(child.hThread) != static_cast<DWORD>(-1);
    CloseHandle(child.hThread); return resumed;
#else
    juce::ignoreUnused(owned, args); return false;
#endif
}
/** A successful launcher may leave owned Chromium descendants rendering. */
int rendererFamilyState(RendererProcess& owned) {
#if JUCE_WINDOWS
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
    if (!QueryInformationJobObject(owned.job, JobObjectBasicAccountingInformation,
        &accounting, sizeof(accounting), nullptr)) return -1;
    return accounting.ActiveProcesses == 0 ? 1 : 0;
#else
    juce::ignoreUnused(owned); return -1;
#endif
}
/** Poll against one monotonic deadline, never resetting it after a finite wait. */
bool awaitRenderer(RendererProcess& owned, int deadlineMs,
                   const std::function<bool()>& cancelled, std::string& error) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadlineMs);
#if JUCE_WINDOWS
    while (std::chrono::steady_clock::now() < deadline) {
        if (cancelled()) { error = "cancelled: Score export cancelled"; return false; }
        const auto state = WaitForSingleObject(owned.process, 0);
        if (state == WAIT_OBJECT_0) {
            DWORD code = 1;
            if (!GetExitCodeProcess(owned.process, &code) || code != 0) {
                error = "renderer_failed: Renderer exited with code " + std::to_string(code); return false;
            }
            const int family = rendererFamilyState(owned);
            if (family > 0) return true;
            if (family < 0) { error = "renderer_failed: Could not observe renderer family"; return false; }
        }
        if (state == WAIT_FAILED) { error = "renderer_failed: Could not observe renderer"; return false; }
        juce::Thread::sleep(20);
    }
#endif
    error = "timeout: Score renderer exceeded its fixed deadline"; return false;
}
/** PDF cross-reference location is an independent structural integrity check. */
bool hasValidXref(const std::string& bytes) {
    const auto marker = bytes.rfind("startxref");
    bool xrefValid = false;
    if (marker != std::string::npos) {
        try {
            const auto offset = std::stoull(bytes.substr(marker + 9));
            xrefValid = offset < bytes.size() && (bytes.compare(offset, 4, "xref") == 0
                || bytes.substr(offset, marker - offset).find("/Type /XRef") != std::string::npos);
        } catch (...) { xrefValid = false; }
    }
    return xrefValid;
}
/** Refuse absent, empty, oversized or structurally incomplete renderer output. */
bool validatePdf(const juce::File& file, std::string& error) {
    if (!file.existsAsFile() || file.getSize() == 0) { error = "empty_output: Renderer produced no PDF"; return false; }
    if (file.getSize() > 64 * 1024 * 1024) { error = "malformed_output: PDF exceeds 64 MiB"; return false; }
    juce::MemoryBlock data;
    if (!file.loadFileAsData(data)) { error = "malformed_output: PDF could not be read"; return false; }
    const std::string bytes(static_cast<const char*>(data.getData()), data.getSize());
    if (bytes.compare(0, 5, "%PDF-") != 0 || bytes.find("%%EOF") == std::string::npos
        || bytes.find("/Type /Page") == std::string::npos || !hasValidXref(bytes)) {
        error = "malformed_output: Renderer produced an incomplete PDF"; return false;
    }
    return true;
}
/** Directory RAII confines cleanup to the unique workspace we created. */
struct Workspace {
    juce::File directory;
    ~Workspace() { if (directory.exists()) directory.deleteRecursively(); }
};
/** Assemble arguments with a private Chromium profile to avoid a live user's browser. */
juce::StringArray rendererArguments(const ScoreExportRequest& request, const Workspace& work) {
    auto args = request.renderer;
    args.add("--headless"); args.add("--disable-gpu"); args.add("--no-pdf-header-footer");
    args.add("--user-data-dir=" + work.directory.getChildFile("profile").getFullPathName());
    args.add("--print-to-pdf=" + work.directory.getChildFile("score.pdf").getFullPathName());
    args.add(work.directory.getChildFile("score.html").getFullPathName()); return args;
}
/** Process lifetime ends before staging cleanup or destination replacement. */
bool renderStagedPdf(const ScoreExportRequest& request, const Workspace& work,
                     const std::function<bool()>& cancelled, std::string& error, int processDeadlineMs) {
    RendererProcess process;
    if (!startRenderer(process, rendererArguments(request, work))) { error = "start_failure: Could not launch PDF renderer"; return false; }
    const int deadlineMs = juce::jlimit(1, 60000, processDeadlineMs);
    if (!awaitRenderer(process, deadlineMs, cancelled, error)) return false;
    const auto staged = work.directory.getChildFile("score.pdf");
    if (!validatePdf(staged, error)) return false;
    return true;
}
/** Extended absolute paths bypass MAX_PATH without changing canonical admission. */
juce::String extendedPath(const juce::File& file) {
    auto path = file.getFullPathName();
    if (path.startsWith("\\\\?\\")) return path;
    if (path.startsWith("\\\\")) return "\\\\?\\UNC\\" + path.substring(2);
    return "\\\\?\\" + path;
}

/** Copy into the destination volume before atomic replacement; never delete the
 * previous score on failure. Native wide paths also work beyond MAX_PATH. */
bool commitPdf(const juce::File& staged, const juce::File& destination, std::string& error) {
#if JUCE_WINDOWS
    const auto sibling = extendedPath(destination.getSiblingFile(".tocco-pdf-" + juce::Uuid().toString() + ".tmp"));
    if (!CopyFileW(extendedPath(staged).toWideCharPointer(), sibling.toWideCharPointer(), TRUE)) {
        error = "failed_write: Could not stage PDF beside destination"; return false;
    }
    const bool committed = MoveFileExW(sibling.toWideCharPointer(), extendedPath(destination).toWideCharPointer(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!committed) DeleteFileW(sibling.toWideCharPointer());
    if (committed) return true;
#endif
    error = "failed_write: Could not atomically replace destination"; return false;
}
}

juce::StringArray scorePdfRenderer() {
    juce::StringArray paths;
#if JUCE_WINDOWS
    paths.add(juce::WindowsRegistry::getValue("HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe\\"));
    paths.add("C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe");
    paths.add("C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe");
    paths.add(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("../Local/Microsoft/Edge/Application/msedge.exe").getFullPathName());
#endif
    for (const auto& path : paths) if (path.isNotEmpty() && juce::File(path).existsAsFile()) return {path};
    return {};
}

/** The HTML header uses escaped UTF-8 instead of renderer-generated page labels. */
static juce::String scoreTitleHtml(const std::string& xml) {
    const auto document = juce::parseXML(juce::String(xml)); juce::String title("Tocco Score");
    if (document) if (auto* work = document->getChildByName("work"))
        if (auto* name = work->getChildByName("work-title")) title = name->getAllSubText();
    return "<div class=\"title\">" + title.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;") + "</div>";
}

/** Render bounded A4 pages, reserving 1 mm against browser pixel rounding. */
juce::String scoreExportHtml(const std::string& xml, int scale) {
    vrv::Toolkit toolkit(false);
    const auto resources = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("data");
    if (!toolkit.SetResourcePath(resources.getFullPathName().toStdString())) return {};
    toolkit.SetOptions("{\"pageHeight\":2970,\"pageWidth\":2100,\"pageMarginTop\":150,\"pageMarginBottom\":150,"
        "\"pageMarginLeft\":150,\"pageMarginRight\":150,\"header\":\"none\",\"footer\":\"none\",\"scale\":" + std::to_string(juce::jlimit(20, 100, scale)) + "}");
    if (!toolkit.LoadData(xml) || toolkit.GetPageCount() < 1 || toolkit.GetPageCount() > 256) return {};
    juce::String html("<!doctype html><html><head><meta charset=\"utf-8\"><style>@page{size:A4;margin:0}body{margin:0}");
    html += ".page{position:relative;width:210mm;height:296mm;overflow:hidden;break-after:page}.page:last-child{break-after:auto}"
        "svg{display:block;width:100%;height:100%}.title{position:absolute;top:4mm;width:100%;text-align:center;font:16pt serif}"
        ".number{position:absolute;bottom:5mm;width:100%;text-align:center;font:10pt sans-serif}"
        "</style></head><body>";
    const auto title = scoreTitleHtml(xml);
    for (int page = 1; page <= toolkit.GetPageCount(); ++page) {
        html += "<div class=\"page\">" + title + juce::String(toolkit.RenderToSVG(page)) + "<div class=\"number\">"
            + juce::String(page) + " / " + juce::String(toolkit.GetPageCount()) + "</div></div>";
        if (html.getNumBytesAsUTF8() > 32 * 1024 * 1024) return {};
    }
    return html + "</body></html>";
}

bool exportScorePdf(const ScoreExportRequest& request, const std::function<bool()>& cancelled,
                    std::string& error, std::string& result, int processDeadlineMs) {
    try {
        if (cancelled()) { error = "cancelled: Score export cancelled"; return false; }
        if (request.renderer.isEmpty()) { error = "missing_renderer: Install Microsoft Edge from https://www.microsoft.com/edge and retry"; return false; }
        Workspace work{juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile(".tocco-score-" + juce::Uuid().toString())};
        if (!work.directory.createDirectory() || request.html.isEmpty() || request.html.getNumBytesAsUTF8() > 32 * 1024 * 1024
            || !work.directory.getChildFile("score.html").replaceWithText(request.html)) {
            error = "failed_write: Could not stage score HTML"; return false;
        }
        if (!renderStagedPdf(request, work, cancelled, error, processDeadlineMs)) return false;
        const auto staged = work.directory.getChildFile("score.pdf");
        if (cancelled()) { error = "cancelled: Score export cancelled"; return false; }
        if (!commitPdf(staged, request.destination, error)) return false;
        result = request.destination.getFullPathName().toStdString(); return true;
    } catch (const std::exception& e) { error = std::string("failed_write: ") + e.what(); return false; }
    catch (...) { error = "renderer_failed: Unexpected score export failure"; return false; }
}

namespace {
/** Admit at most four immutable snapshots; bound queued memory and destination races. */
bool admitScoreExport(JobQueue& queue, const juce::File& destination, std::string& error) {
    int active = 0;
    for (const auto& job : queue.listJobs()) {
        if (job.kind != "score_export" || (job.status != JobStatus::Queued && job.status != JobStatus::Running)) continue;
        ++active;
        if (job.payloadJson == destination.getFullPathName().toStdString()) {
            error = "destination_busy: A score export already owns this destination"; return false;
        }
    }
    if (active >= 4) { error = "queue_full: At most four score exports may be active"; return false; }
    return true;
}
}

std::string enqueueScoreExport(const ProjectState& project, const std::string& trackId,
    const juce::File& destination, int scale, JobQueue& queue, std::string& error) {
    if (!admitScoreExport(queue, destination, error)) return {};
    const auto xml = ExportMusicXmlCommand::generateMusicXml(project, trackId, error);
    if (xml.empty() || xml.size() > 16 * 1024 * 1024) { error = "empty_or_oversized_score: " + error; return {}; }
    ScoreExportRequest request; request.destination = destination; request.renderer = scorePdfRenderer();
    ProjectJobContext context; context.projectId = project.projectId; context.sessionGeneration = currentSongSession();
    const auto id = queue.enqueue("score_export", "Export score PDF", 60,
        [request, xml, scale, session = context.sessionGeneration](auto cancelled, auto progress, auto& reason, auto& result) mutable {
            try {
                const auto stopped = [cancelled, session] { return cancelled() || currentSongSession() != session; };
                if (stopped()) { reason = "cancelled: Score export cancelled"; return false; }
                if (request.renderer.isEmpty()) { reason = "missing_renderer: Install Microsoft Edge from https://www.microsoft.com/edge and retry"; return false; }
                request.html = scoreExportHtml(xml, scale); progress(0.25f);
                if (request.html.isEmpty()) { reason = "malformed_score: Notation resources or score are unavailable"; return false; }
                return exportScorePdf(request, stopped, reason, result);
            } catch (...) { reason = "malformed_score: Notation rendering failed"; return false; }
        }, nullptr, destination.getFullPathName().toStdString(), nullptr, context);
    if (id.empty()) error = "queue_unavailable: Export could not start";
    return id;
}
}
