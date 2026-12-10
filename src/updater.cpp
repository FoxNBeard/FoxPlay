#include "updater.h"
#include "applog.h"
#include "settings.h"

#include <json.hpp>

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>

#include <cstdio>
#include <sstream>
#include <vector>

using nlohmann::json;

namespace fp {

static const wchar_t *kLatestUrl = L"https://api.github.com/repos/FoxNBeard/FoxPlay/releases/latest";
static const double kRecheckMs = 6.0 * 3600 * 1000;

static std::wstring Widen(const std::string &s)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	std::wstring w(n, 0);
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
	return w;
}

static std::vector<int> Parts(std::string v)
{
	if(!v.empty() && (v[0] == 'v' || v[0] == 'V'))
		v.erase(0, 1);
	std::vector<int> p;
	std::stringstream ss(v);
	std::string x;
	while(std::getline(ss, x, '.'))
		p.push_back(atoi(x.c_str()));
	while(p.size() < 3)
		p.push_back(0);
	return p;
}

bool VersionNewer(const std::string &a, const std::string &b)
{
	return Parts(a) > Parts(b);
}

// GET over WinHTTP (follows GitHub's redirect to its download host). With sink, the body streams into it
// and progress is reported; otherwise it's returned in *out. Returns the HTTP status (0 = no connection).
static int HttpGet(const std::wstring &url, std::string *out, FILE *sink, std::atomic<float> *prog, uint64_t expect)
{
	URL_COMPONENTS uc = { sizeof(uc) };
	wchar_t host[256] = {}, path[2048] = {};
	uc.lpszHostName = host;
	uc.dwHostNameLength = 256;
	uc.lpszUrlPath = path;
	uc.dwUrlPathLength = 2048;
	if(!WinHttpCrackUrl(url.c_str(), 0, 0, &uc))
		return 0;
	bool secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
	std::wstring agent = L"FoxPlay/" + Widen(FOXPLAY_VERSION);
	HINTERNET s = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if(s)
		WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
	HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
	HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0) : nullptr;
	int status = 0;
	if(r)
	{
		const wchar_t *hdr = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
		if(WinHttpSendRequest(r, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr))
		{
			DWORD st = 0, sz = sizeof(st);
			WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &st, &sz, nullptr);
			status = (int)st;
			uint64_t got_total = 0;
			std::vector<char> buf(256 * 1024);
			DWORD avail = 0;
			while(status == 200 && WinHttpQueryDataAvailable(r, &avail) && avail)
			{
				DWORD want = std::min<DWORD>(avail, (DWORD)buf.size()), got = 0;
				if(!WinHttpReadData(r, buf.data(), want, &got) || !got)
					break;
				got_total += got;
				if(sink)
				{
					if(fwrite(buf.data(), 1, got, sink) != got)
					{
						status = -1;
						break;
					}
					if(prog && expect)
						prog->store(std::min(1.0f, (float)((double)got_total / (double)expect)));
				}
				else
					out->append(buf.data(), got);
			}
		}
	}
	if(r) WinHttpCloseHandle(r);
	if(c) WinHttpCloseHandle(c);
	if(s) WinHttpCloseHandle(s);
	return status;
}

static std::string Sha256File(const std::wstring &path)
{
	FILE *f = _wfopen(path.c_str(), L"rb");
	if(!f)
		return "";
	BCRYPT_ALG_HANDLE alg = nullptr;
	BCRYPT_HASH_HANDLE h = nullptr;
	std::string hex;
	if(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0)
	{
		std::vector<unsigned char> buf(1 << 20);
		size_t n;
		while((n = fread(buf.data(), 1, buf.size(), f)) > 0)
			BCryptHashData(h, buf.data(), (ULONG)n, 0);
		unsigned char d[32];
		if(BCryptFinishHash(h, d, sizeof(d), 0) == 0)
		{
			char x[3];
			for(unsigned char b : d)
			{
				snprintf(x, sizeof(x), "%02x", b);
				hex += x;
			}
		}
	}
	if(h) BCryptDestroyHash(h);
	if(alg) BCryptCloseAlgorithmProvider(alg, 0);
	fclose(f);
	return hex;
}

static std::wstring UpdateDir() { return LocalDataDir() + L"\\updates"; }

Updater::~Updater() { Join(); }

void Updater::Join()
{
	if(worker.joinable())
		worker.join();
}

void Updater::Fail(const std::string &e)
{
	{
		std::lock_guard<std::mutex> l(mutex);
		error = e;
	}
	Log("Update: %s", e.c_str());
	state = State::Failed;
}

std::string Updater::Version()
{
	std::lock_guard<std::mutex> l(mutex);
	return version;
}

std::string Updater::Error()
{
	std::lock_guard<std::mutex> l(mutex);
	return error;
}

void Updater::Tick()
{
	double now = NowMs();
	if(started_ms < 0)
		started_ms = now;
	State st = state.load();
	if(st == State::Checking || st == State::Downloading || st == State::Ready || st == State::Available)
		return;
	if(!GetSettings().auto_update)
		return;
	double last = last_check_ms.load();
	// first check a few seconds after start (don't slow the launch), then every 6 hours
	if((last < 0 && now - started_ms > 4000) || (last >= 0 && now - last > kRecheckMs))
		Check(false);
}

void Updater::Check(bool is_manual)
{
	State st = state.load();
	if(st == State::Checking || st == State::Downloading)
		return;
	Join();
	manual = is_manual;
	state = State::Checking;
	last_check_ms = NowMs();
	worker = std::thread([this] { CheckThread(); });
}

void Updater::CheckThread()
{
	std::wstring api = kLatestUrl;
	if(const char *t = TestEnv("FOXPLAY_TEST_UPDATE_URL"))
		api = Widen(t);
	std::string body;
	int st = HttpGet(api, &body, nullptr, nullptr, 0);
	if(st != 200)
	{
		Fail(st ? "GitHub answered " + std::to_string(st) + "." : "Couldn't reach GitHub. Check the internet connection.");
		return;
	}
	try
	{
		json j = json::parse(body);
		std::string tag = j.value("tag_name", "");
		if(tag.empty())
			throw std::runtime_error("no tag");
		if(!VersionNewer(tag, FOXPLAY_VERSION))
		{
			Log("Update: up to date (latest %s)", tag.c_str());
			state = State::UpToDate;
			return;
		}
		for(auto &a : j.at("assets"))
		{
			std::string name = a.value("name", "");
			if(name.rfind("FoxPlay-Setup", 0) != 0 || name.size() < 4 || name.substr(name.size() - 4) != ".exe")
				continue;
			std::lock_guard<std::mutex> l(mutex);
			version = tag[0] == 'v' ? tag.substr(1) : tag;
			url = a.value("browser_download_url", "");
			size = a.value("size", (uint64_t)0);
			std::string dg = a.contains("digest") && a["digest"].is_string() ? a["digest"].get<std::string>() : "";
			sha256 = dg.rfind("sha256:", 0) == 0 ? dg.substr(7) : "";
			error.clear();
		}
		if(url.empty())
		{
			Fail("The new version has no installer attached yet.");
			return;
		}
		Log("Update: %s available (%llu bytes)", version.c_str(), (unsigned long long)size);
		state = State::Available;
	}
	catch(...)
	{
		Fail("GitHub's answer couldn't be read.");
	}
}

void Updater::Download()
{
	if(state.load() != State::Available)
		return;
	Join();
	progress = 0;
	state = State::Downloading;
	worker = std::thread([this] { DownloadThread(); });
}

void Updater::DownloadThread()
{
	std::string u, ver, hash;
	uint64_t sz;
	{
		std::lock_guard<std::mutex> l(mutex);
		u = url;
		ver = version;
		hash = sha256;
		sz = size;
	}
	CreateDirectoryW(LocalDataDir().c_str(), nullptr);
	CreateDirectoryW(UpdateDir().c_str(), nullptr);
	std::wstring path = UpdateDir() + L"\\FoxPlay-Setup-" + Widen(ver) + L".exe";
	std::wstring part = path + L".part";
	FILE *f = _wfopen(part.c_str(), L"wb");
	if(!f)
	{
		Fail("Couldn't save the update.");
		return;
	}
	int st = HttpGet(Widen(u), nullptr, f, &progress, sz);
	fclose(f);
	auto bad = [&](const std::string &e) { DeleteFileW(part.c_str()); Fail(e); };
	if(st != 200)
		return bad(st ? "Download failed (" + std::to_string(st) + ")." : "Download failed. Check the internet connection.");
	WIN32_FILE_ATTRIBUTE_DATA fa;
	uint64_t got = GetFileAttributesExW(part.c_str(), GetFileExInfoStandard, &fa) ? ((uint64_t)fa.nFileSizeHigh << 32 | fa.nFileSizeLow) : 0;
	if(sz && got != sz)
		return bad("The download was incomplete. Try again.");
	if(!hash.empty())
	{
		std::string h = Sha256File(part);
		if(_stricmp(h.c_str(), hash.c_str()) != 0)
			return bad("The download didn't match the release (checksum). Try again.");
	}
	DeleteFileW(path.c_str());
	if(!MoveFileW(part.c_str(), path.c_str()))
		return bad("Couldn't save the update.");
	Log("Update: downloaded %s%s", ver.c_str(), hash.empty() ? "" : " (checksum OK)");
	progress = 1;
	state = State::Ready;
}

bool Updater::StartInstaller()
{
	if(state.load() != State::Ready)
		return false;
	std::wstring path = UpdateDir() + L"\\FoxPlay-Setup-" + Widen(Version()) + L".exe";
	std::wstring args = L"--update --wait " + std::to_wstring(GetCurrentProcessId());
	HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
	if((INT_PTR)r <= 32)
	{
		Fail("The installer couldn't be started.");
		return false;
	}
	Log("Update: installer started, FoxPlay closes");
	return true;
}

void Updater::CleanOldDownloads()
{
	// installers from earlier updates (the one that just ran can't delete itself)
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW((UpdateDir() + L"\\*").c_str(), &fd);
	if(h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if(!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			DeleteFileW((UpdateDir() + L"\\" + fd.cFileName).c_str());
	} while(FindNextFileW(h, &fd));
	FindClose(h);
	RemoveDirectoryW(UpdateDir().c_str());
}

} // namespace fp
