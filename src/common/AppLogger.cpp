#include <common/AppLogger.h>
#include <juce_core/juce_core.h>
#include <mutex>
#include <iostream>
#include <cstdio>

static std::recursive_mutex gAppLogMutex;
static FILE* gLogFileHandle = nullptr;

void writeGlobalAppLog(const std::string& tag, const std::string& msg) {
    std::lock_guard<std::recursive_mutex> lock(gAppLogMutex);
    std::string timeStr = juce::Time::getCurrentTime().toString(true, true).toStdString();
    std::string line = timeStr + " [" + tag + "] " + msg + "\n";
    std::cout << "[" << tag << "] " << msg << std::endl;
    
    if (!gLogFileHandle) {
        juce::File userLog = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Tocco").getChildFile("logs").getChildFile("tocco_app.log");
        userLog.getParentDirectory().createDirectory();
#if JUCE_WINDOWS
        _wfopen_s(&gLogFileHandle, userLog.getFullPathName().toWideCharPointer(), L"a");
#else
        gLogFileHandle = fopen(userLog.getFullPathName().toRawUTF8(), "a");
#endif
    }

    if (gLogFileHandle) {
        fputs(line.c_str(), gLogFileHandle);
        fflush(gLogFileHandle);
    }
}
