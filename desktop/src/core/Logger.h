#pragma once

#include <string>

namespace riglog {

enum class Level { Info, Warn, Error };

void init(const std::wstring& path = {});
void setPath(const std::wstring& path);
std::wstring path();
void log(Level level, const std::string& message);
void info(const std::string& message);
void warn(const std::string& message);
void error(const std::string& message);

// Installs a process-wide SEH unhandled-exception filter that logs the
// exception code/address and flushes before continuing to previous handler.
void installCrashHandler();

void setLastStage(const std::string& stage);
std::string lastStage();

}  // namespace riglog
