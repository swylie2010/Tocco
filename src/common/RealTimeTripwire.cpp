#include "RealTimeTripwire.h"
#include <cstdlib>
#include <new>
#include <iostream>
#include <fstream>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

#if JUCE_DEBUG
thread_local bool gRealTimeTripwireActive = false;
static std::atomic<TripwireViolationHandler> gViolationHandler{nullptr};

void setTripwireViolationHandler(TripwireViolationHandler handler) {
    gViolationHandler.store(handler, std::memory_order_relaxed);
}

TripwireViolationHandler getTripwireViolationHandler() {
    return gViolationHandler.load(std::memory_order_relaxed);
}

static void logTripwireViolation(const char* msg, std::size_t size = 0) {
    juce::File logDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Tocco").getChildFile("logs");
    logDir.createDirectory();
    juce::File logFile = logDir.getChildFile("tripwire_error.log");
    std::ofstream out(logFile.getFullPathName().toStdString(), std::ios::app);
    if (out.is_open()) {
        out << "Real-Time Violation: " << msg;
        if (size > 0) out << " (" << size << " bytes)";
        out << "\nStack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n\n";
    } else {
        std::cerr << "Real-Time Violation: " << msg;
        if (size > 0) std::cerr << " (" << size << " bytes)";
        std::cerr << "\nStack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n\n";
    }
}

static void triggerTripwireViolation(const char* msg, std::size_t size = 0) {
    gRealTimeTripwireActive = false;
    logTripwireViolation(msg, size);
    auto handler = gViolationHandler.load(std::memory_order_relaxed);
    if (handler != nullptr) {
        handler(msg, size);
    } else {
        _exit(1);
    }
}

#if defined(_MSC_VER) && defined(_DEBUG)
#include <exception>
static int TripwireCrtAllocHook(int allocType, void* pvData, size_t nSize, int nBlockUse, long lRequest, const unsigned char* szFileName, int nLine) {
    if (nBlockUse == _CRT_BLOCK) return 1;
    if (std::uncaught_exceptions() > 0) return 1;
    if (allocType == _HOOK_ALLOC || allocType == _HOOK_REALLOC || allocType == _HOOK_FREE) {
        if (gRealTimeTripwireActive) {
            const char* typeName = (allocType == _HOOK_ALLOC) ? "malloc/CRT alloc" : ((allocType == _HOOK_REALLOC) ? "realloc/CRT realloc" : "free/CRT free");
            triggerTripwireViolation(typeName, nSize);
        }
    }
    return 1;
}

struct TripwireCrtHookInstaller {
    TripwireCrtHookInstaller() {
        _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
        _CrtSetAllocHook(TripwireCrtAllocHook);
    }
};

static TripwireCrtHookInstaller gTripwireInstaller;
#endif

void* operator new(std::size_t size) {
    if (gRealTimeTripwireActive && std::uncaught_exceptions() == 0) {
        triggerTripwireViolation("operator new", size);
    }
    void* p = std::malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
}

void operator delete(void* p) noexcept {
    if (gRealTimeTripwireActive && std::uncaught_exceptions() == 0) {
        triggerTripwireViolation("operator delete");
    }
    std::free(p);
}

void* operator new[](std::size_t size) {
    if (gRealTimeTripwireActive && std::uncaught_exceptions() == 0) {
        triggerTripwireViolation("operator new[]", size);
    }
    void* p = std::malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
}

void operator delete[](void* p) noexcept {
    if (gRealTimeTripwireActive && std::uncaught_exceptions() == 0) {
        triggerTripwireViolation("operator delete[]");
    }
    std::free(p);
}

void operator delete(void* p, std::size_t size) noexcept {
    if (gRealTimeTripwireActive && std::uncaught_exceptions() == 0) {
        triggerTripwireViolation("operator delete", size);
    }
    std::free(p);
}

void operator delete[](void* p, std::size_t size) noexcept {
    if (gRealTimeTripwireActive && std::uncaught_exceptions() == 0) {
        triggerTripwireViolation("operator delete[]", size);
    }
    std::free(p);
}
#endif

