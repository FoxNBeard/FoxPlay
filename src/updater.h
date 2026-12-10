// Updates from this project's GitHub releases: check the latest release, download its installer, verify it,
// then hand over to the installer (it waits for FoxPlay to close, updates in place and starts FoxPlay again).
// No server of our own; nothing is sent except a normal HTTPS request to GitHub.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace fp {

class Updater
{
public:
	enum class State { Idle, Checking, UpToDate, Available, Downloading, Ready, Failed };

	~Updater();
	void Check(bool manual);         // background; manual = user pressed "Check now"
	void Download();                 // background; only from Available
	bool StartInstaller();           // Ready: runs the installer in update mode; the app should exit after true
	void Tick();                     // call every frame: automatic checks (at start, then every 6 hours)
	void CleanOldDownloads();

	State GetState() const { return state.load(); }
	float Progress() const { return progress.load(); }
	bool Manual() const { return manual.load(); }
	std::string Version();           // the newer version, e.g. "0.7.0"
	std::string Error();
	double LastCheckMs() const { return last_check_ms.load(); }

private:
	void Join();
	void CheckThread();
	void DownloadThread();
	void Fail(const std::string &e);

	std::thread worker;
	std::atomic<State> state{State::Idle};
	std::atomic<float> progress{0};
	std::atomic<bool> manual{false};
	std::atomic<double> last_check_ms{-1};
	double started_ms = -1;
	std::mutex mutex;
	std::string version, url, sha256, error;
	uint64_t size = 0;
};

// "0.10.2" > "0.9.9"; a leading "v" is ignored
bool VersionNewer(const std::string &a, const std::string &b);

} // namespace fp
