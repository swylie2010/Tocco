/*
 * ServiceRegistry.cpp
 * ==============================================================================
 * Purpose: Implements ServiceRegistry for data-driven service registration and security verification.
 * ==============================================================================
 */

#include "ServiceRegistry.h"
#include <common/AppLogger.h>
#include <algorithm>

namespace MusiqueBox {

ServiceRegistry& ServiceRegistry::getInstance() {
    static ServiceRegistry instance;
    return instance;
}

void ServiceRegistry::clearForTesting() {
    const juce::ScopedLock sl(mLock);
    mServices.clear();
}

void ServiceRegistry::scanServicesDirectory(const juce::File& servicesDir) {
    if (!servicesDir.isDirectory())
        return;

    const auto jsonFiles = servicesDir.findChildFiles(juce::File::TypesOfFileToFind::findFiles, false, "*.json");
    for (const auto& file : jsonFiles) {
        const auto jsonVar = juce::JSON::parse(file);
        if (!jsonVar.isVoid()) {
            registerServiceFromJson(jsonVar, file);
        }
    }
}

bool ServiceRegistry::scanDefaultServicesDirectory() {
    juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File servicesDir = exeDir.getChildFile("assets").getChildFile("services");
    if (!servicesDir.isDirectory()) {
        servicesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("services");
    }
    if (servicesDir.isDirectory()) {
        scanServicesDirectory(servicesDir);
    }
    bool hasServices = !getServices().empty();
    if (!hasServices) {
        writeGlobalAppLog("ServiceRegistry", "ERROR: Mandatory assets/services directory empty or unreadable!");
    }
    return hasServices;
}

static std::vector<std::string> parseCapabilities(const juce::var& json) {
    std::vector<std::string> caps;
    const auto* capsArray = json["capabilities"].getArray();
    if (capsArray != nullptr) {
        for (const auto& cap : *capsArray) {
            caps.push_back(cap.toString().toStdString());
        }
    }
    return caps;
}

bool ServiceRegistry::registerServiceFromJson(const juce::var& json, const juce::File& sourceFile) {
    if (!json.isObject())
        return false;

    const std::string sId = json["service"].toString().toStdString();
    if (sId.empty())
        return false;

    ServiceDefinition def;
    def.serviceId = sId;
    def.name = json["name"].toString().toStdString();
    def.capabilities = parseCapabilities(json);
    def.executable = json["executable"].toString().toStdString();
    def.protocolVersion = json.hasProperty("protocol_version") ? json["protocol_version"].toString().toStdString() : "1.0";
    def.timeoutMs = json.hasProperty("timeout_ms") ? static_cast<int>(json["timeout_ms"]) : 30000;
    def.license = json["license"].toString().toStdString();
    def.sourceFile = sourceFile;

    const juce::ScopedLock sl(mLock);
    mServices[sId] = def;
    return true;
}

std::vector<ServiceDefinition> ServiceRegistry::getServices() const {
    const juce::ScopedLock sl(mLock);
    std::vector<ServiceDefinition> list;
    list.reserve(mServices.size());
    for (const auto& kv : mServices) {
        list.push_back(kv.second);
    }
    return list;
}

bool ServiceRegistry::findService(const std::string& serviceId, ServiceDefinition& outDef) const {
    const juce::ScopedLock sl(mLock);
    const auto it = mServices.find(serviceId);
    if (it == mServices.end())
        return false;
    outDef = it->second;
    return true;
}

bool ServiceRegistry::hasCapability(const std::string& serviceId, const std::string& capability) const {
    ServiceDefinition def;
    if (!findService(serviceId, def))
        return false;
    const auto it = std::find(def.capabilities.begin(), def.capabilities.end(), capability);
    return it != def.capabilities.end();
}

std::string ServiceRegistry::resolveServiceExecutable(const std::string& serviceId,
                                                       juce::File& outExecutable) const {
    ServiceDefinition def;
    if (!findService(serviceId, def))
        return "Capability refusal: service '" + serviceId + "' is not registered";
    if (def.executable.empty())
        return "Capability refusal: service '" + serviceId + "' manifest has no executable";

    const juce::File executable(def.executable);
    if (juce::File::isAbsolutePath(juce::String(def.executable))) {
        outExecutable = executable;
    } else {
        const juce::File installRoot = def.sourceFile.existsAsFile()
            ? def.sourceFile.getParentDirectory().getParentDirectory().getParentDirectory()
            : juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        outExecutable = installRoot.getChildFile(def.executable);
    }
    if (!outExecutable.existsAsFile())
        return "Capability refusal: service '" + serviceId + "' executable is missing: "
            + outExecutable.getFullPathName().toStdString();
    return {};
}

std::string ServiceRegistry::validateCapabilityRequest(const std::string& serviceId, const std::string& capability, const std::string& expectedVersion) const {
    ServiceDefinition def;
    if (!findService(serviceId, def)) {
        return "Capability refusal: service '" + serviceId + "' is not registered";
    }
    if (!hasCapability(serviceId, capability)) {
        return "Capability refusal: service '" + serviceId + "' does not declare capability '" + capability + "' (expected version " + expectedVersion + ")";
    }
    if (def.protocolVersion != expectedVersion) {
        return "Capability refusal: service '" + serviceId + "' protocol version mismatch (has " + def.protocolVersion + ", expected " + expectedVersion + ")";
    }
    return ""; // Empty string indicates valid request.
}

bool ServiceRegistry::isPathAllowedToLaunch(const juce::File& execPath, const juce::File& allowedInstallDir) {
    if (execPath == juce::File() || allowedInstallDir == juce::File()) {
        return false;
    }
    // Compare path COMPONENTS, never the first N characters of a string.
    // "C:\Program Files\Tocco-evil\python.exe" starts with "C:\Program Files\Tocco"
    // and is not inside it (R21 s3).
    return execPath.isAChildOf(allowedInstallDir);
}

} // namespace MusiqueBox
