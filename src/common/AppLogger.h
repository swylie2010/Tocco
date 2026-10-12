#pragma once
#include <string>
#include <functional>

using GlobalLogListener = std::function<void(const std::string& tag, const std::string& msg)>;
void setGlobalLogListener(GlobalLogListener listener);
void writeGlobalAppLog(const std::string& tag, const std::string& msg);
/** Close the process log handle. Tests use this to inspect/rotate an isolated
    TOCCO_APP_DATA_ROOT; production calls it during orderly shutdown. */
void closeGlobalAppLog();
