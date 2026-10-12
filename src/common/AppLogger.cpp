#include <common/AppLogger.h>
#include <common/AppPaths.h>
#include <juce_core/juce_core.h>
#include <mutex>
#include <iostream>
#include <cstdio>
#if JUCE_WINDOWS
#include <share.h>
#endif

static std::recursive_mutex gAppLogMutex;
static FILE* gLogFileHandle = nullptr;
static GlobalLogListener gLogListener = nullptr;
static constexpr int64_t kMaxLogBytes = 8LL * 1024LL * 1024LL;
static constexpr int kRetainedLogFiles = 4;

static juce::File appLogFile() {
    return MusiqueBox::toccoApplicationDataDirectory().getChildFile("logs").getChildFile("tocco_app.log");
}

static void rotateLogs(const juce::File& active) {
    if (!active.existsAsFile() || active.getSize() < kMaxLogBytes) return;
    for (int i = kRetainedLogFiles - 2; i >= 1; --i) {
        auto from = juce::File(active.getFullPathName() + "." + juce::String(i));
        auto to = juce::File(active.getFullPathName() + "." + juce::String(i + 1));
        if (to.exists()) to.deleteFile();
        if (from.existsAsFile()) from.moveFileTo(to);
    }
    auto first = juce::File(active.getFullPathName() + ".1");
    if (first.exists()) first.deleteFile();
    active.moveFileTo(first);
}

static void openLogForSharedReading(const juce::File& file) {
    file.getParentDirectory().createDirectory();
#if JUCE_WINDOWS
    gLogFileHandle = _wfsopen(file.getFullPathName().toWideCharPointer(), L"a", _SH_DENYNO);
#else
    gLogFileHandle = fopen(file.getFullPathName().toRawUTF8(), "a");
#endif
}

static int64_t currentLogSize() {
    if (!gLogFileHandle) return 0;
#if JUCE_WINDOWS
    return _ftelli64(gLogFileHandle);
#else
    return static_cast<int64_t>(ftell(gLogFileHandle));
#endif
}

void setGlobalLogListener(GlobalLogListener listener) {
    std::lock_guard<std::recursive_mutex> lock(gAppLogMutex);
    gLogListener = std::move(listener);
}

void writeGlobalAppLog(const std::string& tag, const std::string& msg) {
    std::lock_guard<std::recursive_mutex> lock(gAppLogMutex);
    std::string timeStr = juce::Time::getCurrentTime().toString(true, true).toStdString();
    std::string line = timeStr + " [" + tag + "] " + msg + "\n";
    std::cerr << "[" << tag << "] " << msg << std::endl;
    
    if (gLogListener) {
        gLogListener(tag, msg);
    }
    
    auto userLog = appLogFile();
    if (gLogFileHandle && currentLogSize() >= kMaxLogBytes) {
        fclose(gLogFileHandle);
        gLogFileHandle = nullptr;
        rotateLogs(userLog);
    }
    if (!gLogFileHandle) {
        rotateLogs(userLog);
        openLogForSharedReading(userLog);
    }

    if (gLogFileHandle) {
        fputs(line.c_str(), gLogFileHandle);
        fflush(gLogFileHandle);
    }
}

void closeGlobalAppLog() {
    std::lock_guard<std::recursive_mutex> lock(gAppLogMutex);
    if (!gLogFileHandle) return;
    fclose(gLogFileHandle);
    gLogFileHandle = nullptr;
}
