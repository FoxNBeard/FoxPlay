// Logging to %LOCALAPPDATA%\FoxPlay\foxplay.log plus a small in-memory tail for the UI.
#pragma once

#include <chiaki/log.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace fp {

void LogInit();
void Log(const char *fmt, ...);
std::vector<std::string> LogTail(size_t n);
ChiakiLog *ChiakiLogger();
void ChiakiDetailedLog(bool on);   // Settings > Detailed log: every connection step (no passwords or sign-in tokens)

std::wstring AppDataDir();      // %APPDATA%\FoxPlay (settings)
std::wstring LocalDataDir();    // %LOCALAPPDATA%\FoxPlay (logs)
std::wstring ExeDir();
std::string Utf8(const std::wstring &w);
std::wstring Wide(const std::string &s);
double NowMs();                 // QPC milliseconds

// Developer test hooks (FOXPLAY_TEST_VIDEO, FOXPLAY_SCREEN, ...). Release builds (FOXPLAY_TEST_HOOKS=0, used
// for the installer) compile every hook out: this returns nullptr, so the hook code and its names disappear.
#ifndef FOXPLAY_TEST_HOOKS
#define FOXPLAY_TEST_HOOKS 1
#endif
inline const char *TestEnv(const char *name)
{
#if FOXPLAY_TEST_HOOKS
	return getenv(name);
#else
	(void)name;
	return nullptr;
#endif
}

} // namespace fp
