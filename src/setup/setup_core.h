// FoxPlay Setup: the work behind the screens (install, update, uninstall). Runs on a worker thread; the UI
// polls Progress()/Status(). Per-user only, no admin rights. Uninstall removes everything FoxPlay ever wrote.
#pragma once

#include <atomic>
#include <mutex>
#include <string>

namespace setup {

struct Paths
{
	std::wstring app;          // %LOCALAPPDATA%\Programs\FoxPlay
	std::wstring exe;          // ...\FoxPlay.exe
	std::wstring uninstaller;  // ...\Uninstall FoxPlay.exe
	std::wstring start_menu;   // Start menu shortcut (.lnk)
	std::wstring desktop;      // desktop shortcut (.lnk)
	std::wstring roaming;      // %APPDATA%\FoxPlay (settings, PS5 pairing)
	std::wstring local;        // %LOCALAPPDATA%\FoxPlay (logs, sign-in browser data)
};
const Paths &GetPaths();

bool HasPayload();                 // false in the installed uninstaller (no app inside)
std::string PayloadVersion();      // version of the app inside this setup
std::string InstalledVersion();    // "" if FoxPlay isn't installed
bool AppRunning();                 // FoxPlay is open (never closed for you: it could be streaming)
bool NeedsWebView2();
uint64_t PayloadSize();            // installed size in bytes

class Job
{
public:
	void Install(bool desktop_shortcut);
	void Uninstall();
	float Progress() const { return progress.load(); }
	bool Done() const { return done.load(); }
	bool Failed() const { return failed.load(); }
	std::string Status();
	std::string Error();

private:
	void Set(float p, const std::string &s);
	void Fail(const std::string &e);
	bool DoInstall(bool desktop_shortcut);
	bool DoUninstall();
	std::atomic<float> progress{0};
	std::atomic<bool> done{false}, failed{false};
	std::mutex mutex;
	std::string status, error;
};

// Uninstall from the installed copy: re-run from a temp copy (an exe can't delete its own folder) and exit.
// Returns true if the caller should exit now.
bool RelaunchFromTemp(int argc, wchar_t **argv);
void ScheduleSelfDelete();         // the temp copy removes itself after it exits
void LaunchApp();

} // namespace setup
