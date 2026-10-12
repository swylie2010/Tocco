#pragma once

/*
 * ServiceRegistry.h
 * ==============================================================================
 * Purpose: Manages registered guest services loaded dynamically from assets/services/*.json.
 *          Provides capability checking, version negotiation, and secure executable path validation.
 * Thread Safety: Thread-safe read/write using CriticalSection locks.
 * ==============================================================================
 */

#include <juce_core/juce_core.h>
#include <string>
#include <vector>
#include <map>

namespace MusiqueBox {

struct ServiceDefinition {
    std::string serviceId;
    std::string name;
    std::vector<std::string> capabilities;
    std::string executable;
    std::string protocolVersion{"1.0"};
    int timeoutMs{30000};
    std::string license;
    juce::File sourceFile;
};

class ServiceRegistry {
public:
    static ServiceRegistry& getInstance();

    void scanServicesDirectory(const juce::File& servicesDir);
    bool scanDefaultServicesDirectory();
    bool registerServiceFromJson(const juce::var& json, const juce::File& sourceFile = juce::File());
    
    std::vector<ServiceDefinition> getServices() const;
    bool findService(const std::string& serviceId, ServiceDefinition& outDef) const;
    bool hasCapability(const std::string& serviceId, const std::string& capability) const;
    // Resolves a manifest executable relative to the install root. The returned
    // refusal names the missing service, manifest field, or exact missing file.
    std::string resolveServiceExecutable(const std::string& serviceId,
                                         juce::File& outExecutable) const;

    // Returns empty string if capability is supported; otherwise returns human/machine-readable refusal.
    std::string validateCapabilityRequest(const std::string& serviceId, const std::string& capability, const std::string& expectedVersion = "1.0") const;

    // Security check: strictly enforces execution path boundaries (P4 s3 constraint).
    static bool isPathAllowedToLaunch(const juce::File& execPath, const juce::File& allowedInstallDir);

    void clearForTesting();

private:
    ServiceRegistry() = default;
    mutable juce::CriticalSection mLock;
    std::map<std::string, ServiceDefinition> mServices;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ServiceRegistry)
};

} // namespace MusiqueBox
