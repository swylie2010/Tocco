#include "RealTimeTripwire.h"
#include <cstdlib>
#include <new>
#include <iostream>

#if JUCE_DEBUG
thread_local bool gRealTimeTripwireActive = false;

void* operator new(std::size_t size) {
    if (gRealTimeTripwireActive) {
        gRealTimeTripwireActive = false;
        std::cerr << "Real-Time Violation: operator new called on the audio thread!\n";
        std::cerr << "Stack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n";
        std::abort();
    }
    void* p = std::malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
}

void operator delete(void* p) noexcept {
    if (gRealTimeTripwireActive) {
        gRealTimeTripwireActive = false;
        std::cerr << "Real-Time Violation: operator delete called on the audio thread!\n";
        std::cerr << "Stack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n";
        std::abort();
    }
    std::free(p);
}

void* operator new[](std::size_t size) {
    if (gRealTimeTripwireActive) {
        gRealTimeTripwireActive = false;
        std::cerr << "Real-Time Violation: operator new[] called on the audio thread!\n";
        std::cerr << "Stack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n";
        std::abort();
    }
    void* p = std::malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
}

void operator delete[](void* p) noexcept {
    if (gRealTimeTripwireActive) {
        gRealTimeTripwireActive = false;
        std::cerr << "Real-Time Violation: operator delete[] called on the audio thread!\n";
        std::cerr << "Stack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n";
        std::abort();
    }
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    if (gRealTimeTripwireActive) {
        gRealTimeTripwireActive = false;
        std::cerr << "Real-Time Violation: operator delete called on the audio thread!\n";
        std::cerr << "Stack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n";
        std::abort();
    }
    std::free(p);
}

void operator delete[](void* p, std::size_t) noexcept {
    if (gRealTimeTripwireActive) {
        gRealTimeTripwireActive = false;
        std::cerr << "Real-Time Violation: operator delete[] called on the audio thread!\n";
        std::cerr << "Stack Backtrace:\n" << juce::SystemStats::getStackBacktrace().toStdString() << "\n";
        std::abort();
    }
    std::free(p);
}
#endif
