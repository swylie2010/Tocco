/**
 * AppPaths.cpp -- implementation of Tocco's injectable writable-data root.
 *
 * This code runs only during setup or ordinary filesystem work. It is never
 * called from the real-time audio callback.
 */
#include "AppPaths.h"

#include <cstdlib>

namespace MusiqueBox {
namespace {
constexpr const char* kDataRootVariable = "TOCCO_APP_DATA_ROOT";

bool setDataRootVariable(const std::string& value)
{
#if JUCE_WINDOWS
    return _putenv_s(kDataRootVariable, value.c_str()) == 0;
#else
    return setenv(kDataRootVariable, value.c_str(), 1) == 0;
#endif
}
} // namespace

bool hasToccoApplicationDataOverride()
{
    const char* value = std::getenv(kDataRootVariable);
    return value != nullptr && *value != '\0';
}

juce::File toccoApplicationDataDirectory()
{
    if (const char* value = std::getenv(kDataRootVariable); value != nullptr && *value != '\0')
        return juce::File(juce::String::fromUTF8(value));
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("Tocco");
}

bool ensureToccoApplicationDataDirectory(std::string& outError)
{
    const juce::File root = toccoApplicationDataDirectory();
    if ((!root.exists() && !root.createDirectory()) || !root.isDirectory()) {
        outError = "Tocco data root is unavailable: " + root.getFullPathName().toStdString();
        return false;
    }
    const juce::File probe = root.getNonexistentChildFile(".write-probe", ".tmp", false);
    if (!probe.replaceWithText("tocco-write-probe") || !probe.deleteFile()) {
        outError = "Tocco data root is not writable: " + root.getFullPathName().toStdString();
        return false;
    }
    outError.clear();
    return true;
}

juce::File configureIsolatedTestDataRoot(const std::string& label)
{
    if (hasToccoApplicationDataOverride()) return toccoApplicationDataDirectory();
    const auto nonce = juce::Random::getSystemRandom().nextInt64();
    const auto leaf = juce::String(label) + "-" + juce::String(juce::Time::currentTimeMillis())
        + "-" + juce::String(nonce);
    const juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoTests").getChildFile(leaf);
    setDataRootVariable(root.getFullPathName().toStdString());
    return root;
}

} // namespace MusiqueBox
