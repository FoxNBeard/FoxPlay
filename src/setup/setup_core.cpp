#include "setup_core.h"

#include <windows.h>
#include <compressapi.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace setup {

static const int kPayloadId = 201;      // packed app (FoxPlayPack)
static const int kWebView2Id = 202;     // Microsoft's WebView2 bootstrapper
static const wchar_t *kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\FoxPlay";
// earlier test builds were installed with Inno Setup under this id: cleaned up on install/uninstall
static const wchar_t *kOldInnoKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{6F0B8C52-3D7A-4E1B-9C55-F0C5A1B2D7E4}_is1";

static std::wstring Known(REFKNOWNFOLDERID id)
{
	PWSTR p = nullptr;
	std::wstring s;
	if(SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)))
		s = p;
	CoTaskMemFree(p);
	return s;
}

static std::wstring Widen(const std::string &s)
{
	std::wstring w(s.size(), L'\0');
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
	w.resize(n > 0 ? n : 0);
	return w;
}

static std::string Narrow(const std::wstring &w)
{
	int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n : 0, '\0');
	if(n > 0)
		WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
	return s;
}

static std::wstring SelfPath()
{
	wchar_t buf[MAX_PATH * 2];
	DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
	return std::wstring(buf, n);
}

const Paths &GetPaths()
{
	static Paths p = [] {
		Paths r;
		std::wstring progs = Known(FOLDERID_UserProgramFiles);
		if(progs.empty())
			progs = Known(FOLDERID_LocalAppData) + L"\\Programs";
		r.app = progs + L"\\FoxPlay";
		r.exe = r.app + L"\\FoxPlay.exe";
		r.uninstaller = r.app + L"\\Uninstall FoxPlay.exe";
		r.start_menu = Known(FOLDERID_Programs) + L"\\FoxPlay.lnk";
		r.desktop = Known(FOLDERID_Desktop) + L"\\FoxPlay.lnk";
		r.roaming = Known(FOLDERID_RoamingAppData) + L"\\FoxPlay";
		r.local = Known(FOLDERID_LocalAppData) + L"\\FoxPlay";
		return r;
	}();
	return p;
}

// ---------------------------------------------------------------- payload

static bool Resource(int id, const uint8_t **data, size_t *size)
{
	HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
	if(!r)
		return false;
	*data = (const uint8_t *)LockResource(LoadResource(nullptr, r));
	*size = SizeofResource(nullptr, r);
	return *data && *size;
}

struct PackEntry { std::string name; uint64_t size, off; };
struct Pack
{
	std::vector<PackEntry> files;
	uint64_t raw_size = 0, packed_size = 0;
	const uint8_t *packed = nullptr;
};

static bool ReadPack(Pack *pk)
{
	const uint8_t *d;
	size_t n;
	if(!Resource(kPayloadId, &d, &n) || n < 12 || memcmp(d, "FPPK", 4))
		return false;
	size_t p = 12;
	uint32_t count;
	memcpy(&count, d + 8, 4);
	for(uint32_t i = 0; i < count; i++)
	{
		if(p + 2 > n)
			return false;
		uint16_t len;
		memcpy(&len, d + p, 2);
		p += 2;
		if(p + len + 16 > n)
			return false;
		PackEntry e;
		e.name.assign((const char *)d + p, len);
		p += len;
		memcpy(&e.size, d + p, 8);
		memcpy(&e.off, d + p + 8, 8);
		p += 16;
		pk->files.push_back(e);
	}
	if(p + 16 > n)
		return false;
	memcpy(&pk->raw_size, d + p, 8);
	memcpy(&pk->packed_size, d + p + 8, 8);
	p += 16;
	if(p + pk->packed_size > n)
		return false;
	pk->packed = d + p;
	return true;
}

bool HasPayload()
{
	Pack pk;
	return ReadPack(&pk);
}

uint64_t PayloadSize()
{
	Pack pk;
	return ReadPack(&pk) ? pk.raw_size : 0;
}

std::string PayloadVersion() { return FOXPLAY_VERSION; }

static std::string RegString(HKEY root, const wchar_t *key, const wchar_t *name)
{
	wchar_t buf[256];
	DWORD sz = sizeof(buf);
	if(RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS)
		return {};
	return Narrow(buf);
}

std::string InstalledVersion()
{
	std::string v = RegString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion");
	if(v.empty())
		v = RegString(HKEY_CURRENT_USER, kOldInnoKey, L"DisplayVersion");
	if(v.empty() && GetFileAttributesW(GetPaths().exe.c_str()) != INVALID_FILE_ATTRIBUTES)
		v = "?";
	return v;
}

bool AppRunning()
{
	HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"FoxPlay.SingleInstance");
	if(!m)
		return false;
	CloseHandle(m);
	return true;
}

bool NeedsWebView2()
{
	const wchar_t *client = L"Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
	auto ok = [](const std::string &v) { return !v.empty() && v != "0.0.0.0"; };
	if(ok(RegString(HKEY_LOCAL_MACHINE, (std::wstring(L"SOFTWARE\\WOW6432Node\\") + client).c_str(), L"pv")))
		return false;
	if(ok(RegString(HKEY_LOCAL_MACHINE, (std::wstring(L"SOFTWARE\\") + client).c_str(), L"pv")))
		return false;
	if(ok(RegString(HKEY_CURRENT_USER, (std::wstring(L"Software\\") + client).c_str(), L"pv")))
		return false;
	return true;
}

// ---------------------------------------------------------------- helpers

// Deletes a file or folder tree; retries a few times (files can stay locked for a moment after the app closes)
static bool RemoveTree(const std::wstring &path)
{
	for(int attempt = 0; attempt < 20; attempt++)
	{
		std::error_code ec;
		if(!fs::exists(path, ec))
			return true;
		// clear read-only flags so nothing blocks the delete
		if(fs::is_directory(path, ec))
			for(auto &e : fs::recursive_directory_iterator(path, fs::directory_options::skip_permission_denied, ec))
				SetFileAttributesW(e.path().c_str(), FILE_ATTRIBUTE_NORMAL);
		SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
		fs::remove_all(path, ec);
		if(!fs::exists(path, ec))
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
	}
	return false;
}

static bool MakeShortcut(const std::wstring &lnk, const std::wstring &target, const std::wstring &dir, const std::wstring &icon)
{
	IShellLinkW *sl = nullptr;
	if(FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl))))
		return false;
	sl->SetPath(target.c_str());
	sl->SetWorkingDirectory(dir.c_str());
	sl->SetDescription(L"FoxPlay - PS5 Remote Play");
	sl->SetIconLocation(icon.c_str(), 0);
	IPersistFile *pf = nullptr;
	bool ok = SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf))) && SUCCEEDED(pf->Save(lnk.c_str(), TRUE));
	if(pf)
		pf->Release();
	sl->Release();
	return ok;
}

static void RegSet(HKEY k, const wchar_t *name, const std::wstring &v)
{
	RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

static void RegSetDword(HKEY k, const wchar_t *name, DWORD v)
{
	RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
}

// The installed uninstaller is this program without the packed app inside (a few MB instead of the whole app)
static bool WriteUninstaller(const std::wstring &dst)
{
	if(!CopyFileW(SelfPath().c_str(), dst.c_str(), FALSE))
		return false;
	SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
	HANDLE u = BeginUpdateResourceW(dst.c_str(), FALSE);
	if(!u)
		return true;   // still works as an uninstaller, just bigger
	for(int id : { kPayloadId, kWebView2Id })
	{
		WORD lang = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
		EnumResourceLanguagesW(nullptr, MAKEINTRESOURCEW(10), MAKEINTRESOURCEW(id),
			[](HMODULE, LPCWSTR, LPCWSTR, WORD l, LONG_PTR p) -> BOOL { *(WORD *)p = l; return FALSE; }, (LONG_PTR)&lang);
		UpdateResourceW(u, MAKEINTRESOURCEW(10), MAKEINTRESOURCEW(id), lang, nullptr, 0);
	}
	EndUpdateResourceW(u, FALSE);
	return true;
}

// ---------------------------------------------------------------- job

std::string Job::Status()
{
	std::lock_guard<std::mutex> g(mutex);
	return status;
}

std::string Job::Error()
{
	std::lock_guard<std::mutex> g(mutex);
	return error;
}

void Job::Set(float p, const std::string &s)
{
	std::lock_guard<std::mutex> g(mutex);
	status = s;
	progress = p;
}

void Job::Fail(const std::string &e)
{
	{
		std::lock_guard<std::mutex> g(mutex);
		error = e;
	}
	failed = true;
	done = true;
}

void Job::Install(bool desktop_shortcut)
{
	std::thread([this, desktop_shortcut] {
		CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		if(DoInstall(desktop_shortcut))
		{
			Set(1.0f, "FoxPlay is ready");
			done = true;
		}
		CoUninitialize();
	}).detach();
}

void Job::Uninstall()
{
	std::thread([this] {
		CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		if(DoUninstall())
		{
			Set(1.0f, "FoxPlay is removed");
			done = true;
		}
		CoUninitialize();
	}).detach();
}

bool Job::DoInstall(bool desktop_shortcut)
{
	const Paths &P = GetPaths();
	Set(0.02f, "Getting ready");
	while(AppRunning())
	{
		Set(0.02f, "Close FoxPlay to continue");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
	}
	Pack pk;
	if(!ReadPack(&pk))
	{
		Fail("This setup file is damaged. Download it again.");
		return false;
	}

	// a clean app folder: files from older versions don't linger (your settings live elsewhere and stay)
	Set(0.05f, "Making room");
	std::error_code ec;
	if(fs::exists(P.app, ec))
		for(auto &e : fs::directory_iterator(P.app, ec))
			if(!RemoveTree(e.path().wstring()))
			{
				Fail("A file of the old version is in use: " + Narrow(e.path().filename().wstring()) + ". Restart Windows and try again.");
				return false;
			}
	fs::create_directories(P.app, ec);

	Set(0.10f, "Unpacking FoxPlay");
	std::vector<uint8_t> raw(pk.raw_size);
	DECOMPRESSOR_HANDLE dh = nullptr;
	SIZE_T got = 0;
	bool unpacked = CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &dh)
		&& Decompress(dh, const_cast<uint8_t *>(pk.packed), pk.packed_size, raw.data(), raw.size(), &got) && got == pk.raw_size;
	if(dh)
		CloseDecompressor(dh);
	if(!unpacked)
	{
		Fail("Couldn't unpack FoxPlay (the setup file may be damaged).");
		return false;
	}

	uint64_t written = 0;
	std::wstring icon = P.exe;
	for(auto &f : pk.files)
	{
		std::wstring dst = P.app + L"\\" + Widen(f.name);
		fs::create_directories(fs::path(dst).parent_path(), ec);
		std::ofstream o(fs::path(dst), std::ios::binary | std::ios::trunc);
		o.write((const char *)raw.data() + f.off, (std::streamsize)f.size);
		o.close();
		if(!o)
		{
			Fail("Couldn't write " + f.name + ". Is the disk full?");
			return false;
		}
		if(f.name.rfind("foxplay-", 0) == 0 && f.name.size() > 4 && f.name.substr(f.name.size() - 4) == ".ico")
			icon = dst;
		written += f.size;
		Set(0.15f + 0.65f * (float)written / (float)std::max<uint64_t>(1, pk.raw_size), "Installing FoxPlay");
	}

	Set(0.82f, "Adding the uninstaller");
	WriteUninstaller(P.uninstaller);

	Set(0.86f, "Adding shortcuts");
	MakeShortcut(P.start_menu, P.exe, P.app, icon);
	if(desktop_shortcut)
		MakeShortcut(P.desktop, P.exe, P.app, icon);
	else
		DeleteFileW(P.desktop.c_str());

	// Settings > Apps entry
	HKEY k;
	if(RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS)
	{
		RegSet(k, L"DisplayName", L"FoxPlay");
		RegSet(k, L"DisplayVersion", Widen(PayloadVersion()));
		RegSet(k, L"Publisher", L"FoxPlay");
		RegSet(k, L"DisplayIcon", P.exe + L",0");
		RegSet(k, L"InstallLocation", P.app);
		RegSet(k, L"UninstallString", L"\"" + P.uninstaller + L"\" --uninstall");
		RegSet(k, L"QuietUninstallString", L"\"" + P.uninstaller + L"\" --uninstall --quiet");
		RegSetDword(k, L"EstimatedSize", (DWORD)(pk.raw_size / 1024));
		RegSetDword(k, L"NoModify", 1);
		RegSetDword(k, L"NoRepair", 1);
		RegCloseKey(k);
	}
	RegDeleteTreeW(HKEY_CURRENT_USER, kOldInnoKey);

	if(NeedsWebView2())
	{
		// the PlayStation sign-in window runs on Microsoft Edge WebView2 (built into Windows 11; this covers the rest)
		Set(0.90f, "Installing Microsoft Edge WebView2");
		const uint8_t *d;
		size_t n;
		if(Resource(kWebView2Id, &d, &n))
		{
			wchar_t tmp[MAX_PATH];
			GetTempPathW(MAX_PATH, tmp);
			std::wstring exe = std::wstring(tmp) + L"FoxPlay-WebView2Setup.exe";
			{
				std::ofstream o(fs::path(exe), std::ios::binary | std::ios::trunc);
				o.write((const char *)d, (std::streamsize)n);
			}
			std::wstring cmd = L"\"" + exe + L"\" /silent /install";
			STARTUPINFOW si = { sizeof(si) };
			PROCESS_INFORMATION pi = {};
			if(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
			{
				WaitForSingleObject(pi.hProcess, 10 * 60 * 1000);
				CloseHandle(pi.hThread);
				CloseHandle(pi.hProcess);
			}
			DeleteFileW(exe.c_str());
		}
		if(NeedsWebView2())
		{
			Fail("FoxPlay is installed, but Microsoft Edge WebView2 couldn't be installed (it needs the internet). "
				"PlayStation sign-in won't work until it is: run this setup again when you're online.");
			return false;
		}
	}
	SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
	return true;
}

bool Job::DoUninstall()
{
	const Paths &P = GetPaths();
	Set(0.02f, "Getting ready");
	while(AppRunning())
	{
		Set(0.02f, "Close FoxPlay to continue");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
	}
	struct Step { const char *what; std::wstring path; };
	Step steps[] = {
		{ "Removing the app", P.app },
		{ "Removing shortcuts", P.start_menu },
		{ "Removing shortcuts", P.desktop },
		{ "Removing your settings and PS5 pairing", P.roaming },
		{ "Removing logs and sign-in data", P.local },
	};
	std::string left;
	int i = 0;
	for(auto &s : steps)
	{
		Set(0.05f + 0.8f * (float)i++ / 5.0f, s.what);
		if(!RemoveTree(s.path))
			left += "\n" + Narrow(s.path);
		std::this_thread::sleep_for(std::chrono::milliseconds(120));   // let each step be readable
	}
	Set(0.9f, "Removing FoxPlay from Settings > Apps");
	RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
	RegDeleteTreeW(HKEY_CURRENT_USER, kOldInnoKey);
	SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
	if(!left.empty())
	{
		Fail("Some files are still in use and couldn't be removed:" + left + "\nRestart Windows and run the uninstaller again.");
		return false;
	}
	return true;
}

// ---------------------------------------------------------------- process helpers

bool RelaunchFromTemp(int argc, wchar_t **argv)
{
	for(int i = 1; i < argc; i++)
		if(!wcscmp(argv[i], L"--from-temp"))
			return false;
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	std::wstring copy = std::wstring(tmp) + L"FoxPlay-Uninstall-" + std::to_wstring(GetTickCount64()) + L".exe";
	if(!CopyFileW(SelfPath().c_str(), copy.c_str(), FALSE))
		return false;   // run from here; the uninstaller file itself then stays until the next restart
	std::wstring cmd = L"\"" + copy + L"\" --uninstall --from-temp --wait " + std::to_wstring(GetCurrentProcessId());
	for(int i = 1; i < argc; i++)
		if(!wcscmp(argv[i], L"--quiet"))
			cmd += L" --quiet";
	STARTUPINFOW si = { sizeof(si) };
	PROCESS_INFORMATION pi = {};
	if(!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
	{
		DeleteFileW(copy.c_str());
		return false;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
}

void ScheduleSelfDelete()
{
	std::wstring self = SelfPath();
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	std::wstring updates = GetPaths().local + L"\\updates\\";
	bool from_update = _wcsnicmp(self.c_str(), updates.c_str(), updates.size()) == 0;
	if(_wcsnicmp(self.c_str(), tmp, wcslen(tmp)) != 0 && !from_update)
		return;   // only the temp copy, or an installer FoxPlay downloaded, deletes itself
	wchar_t sys[MAX_PATH];
	GetSystemDirectoryW(sys, MAX_PATH);
	std::wstring cmd = L"\"" + std::wstring(sys) + L"\\cmd.exe\" /c ping 127.0.0.1 -n 3 >nul & del /f /q \"" + self + L"\"" +
		(from_update ? L" & rmdir \"" + updates.substr(0, updates.size() - 1) + L"\"" : L"");
	STARTUPINFOW si = { sizeof(si) };
	PROCESS_INFORMATION pi = {};
	if(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, tmp, &si, &pi))
	{
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	}
}

void LaunchApp()
{
	const Paths &P = GetPaths();
	STARTUPINFOW si = { sizeof(si) };
	PROCESS_INFORMATION pi = {};
	std::wstring cmd = L"\"" + P.exe + L"\"";
	if(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, P.app.c_str(), &si, &pi))
	{
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	}
}

} // namespace setup
