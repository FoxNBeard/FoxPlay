#ifdef _WIN32_WINNT
#undef _WIN32_WINNT
#endif
#define _WIN32_WINNT 0x0A00   // GetDpiForWindow
#include "psn.h"
#include "applog.h"

#include <chiaki/base64.h>
#include <chiaki/remote/holepunch.h>
#include <chiaki/session.h>

#include <WebView2.h>
#include <dwmapi.h>
#include <dpapi.h>
#include <winhttp.h>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <algorithm>

namespace fp {

// Sony's Remote Play login (the same public client the official PC app and chiaki-ng use)
static const char *kClientId = "ba495a24-818c-472b-b12d-ff231c1b5745";
static const char *kClientSecret = "mvaiZkRsAsI1IBkY";
static const char *kScope = "psn:clientapp referenceDataService:countryConfig.read pushNotification:webSocket.desktop.connect "
	"sessionManager:remotePlaySession.system.update";
static const wchar_t *kRedirect = L"https://remoteplay.dl.playstation.net/remoteplay/redirect";
static const wchar_t *kTokenUrl = L"https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token";

static std::wstring Widen(const std::string &s)
{
	std::wstring w(s.size(), L'\0');
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
	w.resize(n > 0 ? n : 0);
	return w;
}

static std::string Narrow(const wchar_t *w)
{
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, '\0');
	if(n > 1)
		WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
	return s;
}

static std::string UrlEncode(const std::string &s)
{
	std::string o;
	char b[4];
	for(unsigned char c : s)
	{
		if(isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
			o += (char)c;
		else
		{
			snprintf(b, sizeof(b), "%%%02X", c);
			o += b;
		}
	}
	return o;
}

// Minimal JSON field reader: "key": "string" or "key": 123
static std::string JsonField(const std::string &j, const std::string &key)
{
	size_t p = j.find("\"" + key + "\"");
	if(p == std::string::npos)
		return {};
	p = j.find(':', p);
	if(p == std::string::npos)
		return {};
	p++;
	while(p < j.size() && isspace((unsigned char)j[p]))
		p++;
	if(p < j.size() && j[p] == '"')
	{
		size_t e = j.find('"', p + 1);
		return e == std::string::npos ? std::string() : j.substr(p + 1, e - p - 1);
	}
	size_t e = p;
	while(e < j.size() && (isalnum((unsigned char)j[e]) || j[e] == '-' || j[e] == '.'))
		e++;
	return j.substr(p, e - p);
}

// One HTTPS request with WinHTTP. Returns the HTTP status (0 on network failure).
static int Https(const wchar_t *method, const std::wstring &url, const std::string &headers, const std::string &body, std::string *out)
{
	URL_COMPONENTS uc = {};
	uc.dwStructSize = sizeof(uc);
	wchar_t hostbuf[256], pathbuf[2048];
	uc.lpszHostName = hostbuf;
	uc.dwHostNameLength = 256;
	uc.lpszUrlPath = pathbuf;
	uc.dwUrlPathLength = 2048;
	if(!WinHttpCrackUrl(url.c_str(), 0, 0, &uc))
		return 0;
	int status = 0;
	HINTERNET s = WinHttpOpen(L"FoxPlay", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	HINTERNET c = s ? WinHttpConnect(s, hostbuf, uc.nPort, 0) : nullptr;
	HINTERNET r = c ? WinHttpOpenRequest(c, method, pathbuf, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
	if(r)
	{
		std::wstring h = Widen(headers);
		if(WinHttpSendRequest(r, h.c_str(), (DWORD)h.size(), (void *)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0)
			&& WinHttpReceiveResponse(r, nullptr))
		{
			DWORD st = 0, sz = sizeof(st);
			WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &st, &sz, nullptr);
			status = (int)st;
			DWORD avail = 0;
			while(WinHttpQueryDataAvailable(r, &avail) && avail)
			{
				std::string chunk(avail, '\0');
				DWORD got = 0;
				if(!WinHttpReadData(r, chunk.data(), avail, &got) || !got)
					break;
				out->append(chunk.data(), got);
			}
		}
	}
	if(r) WinHttpCloseHandle(r);
	if(c) WinHttpCloseHandle(c);
	if(s) WinHttpCloseHandle(s);
	return status;
}

static std::string BasicAuth()
{
	std::string up = std::string(kClientId) + ":" + kClientSecret;
	char b64[128];
	chiaki_base64_encode((const uint8_t *)up.data(), up.size(), b64, sizeof(b64));
	return std::string("Authorization: Basic ") + b64 + "\r\n";
}

// ---------------------------------------------------------------- remembered sign-in

static std::mutex g_login_mutex;
static std::string g_refresh, g_account, g_online_id, g_access;
static double g_access_until = 0;   // GetTickCount64 ms
static bool g_loaded = false;

static std::wstring LoginPath() { return AppDataDir() + L"\\psn.dat"; }

static std::string HexOf(const uint8_t *p, size_t n)
{
	static const char *d = "0123456789abcdef";
	std::string s;
	for(size_t i = 0; i < n; i++)
	{
		s += d[p[i] >> 4];
		s += d[p[i] & 15];
	}
	return s;
}

static void LoadLoginLocked()
{
	if(g_loaded)
		return;
	g_loaded = true;
	FILE *f = _wfopen(LoginPath().c_str(), L"rb");
	if(!f)
		return;
	std::string blob;
	char buf[4096];
	size_t n;
	while((n = fread(buf, 1, sizeof(buf), f)) > 0)
		blob.append(buf, n);
	fclose(f);
	DATA_BLOB in{(DWORD)blob.size(), (BYTE *)blob.data()}, out{};
	if(!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, 0, &out))
	{
		Log("PSN: the saved sign-in can't be read (other Windows user?)");
		return;
	}
	std::string text((char *)out.pbData, out.cbData);
	SecureZeroMemory(out.pbData, out.cbData);
	LocalFree(out.pbData);
	g_refresh = JsonField(text, "refresh");
	g_account = JsonField(text, "account");
	g_online_id = JsonField(text, "online_id");
	SecureZeroMemory(text.data(), text.size());
}

static void SaveLoginLocked()
{
	auto esc = [](const std::string &v) {
		std::string o;
		for(char c : v)
			if(c != '"' && c != '\\')
				o += c;
		return o;
	};
	std::string text = "{\"refresh\": \"" + esc(g_refresh) + "\", \"account\": \"" + esc(g_account) + "\", \"online_id\": \"" + esc(g_online_id) + "\"}";
	DATA_BLOB in{(DWORD)text.size(), (BYTE *)text.data()}, out{};
	BOOL ok = CryptProtectData(&in, L"FoxPlay PlayStation sign-in", nullptr, nullptr, nullptr, 0, &out);
	SecureZeroMemory(text.data(), text.size());
	if(!ok)
	{
		Log("PSN: couldn't encrypt the sign-in (%lu)", GetLastError());
		return;
	}
	std::wstring tmp = LoginPath() + L".tmp";
	FILE *f = _wfopen(tmp.c_str(), L"wb");
	if(f)
	{
		fwrite(out.pbData, 1, out.cbData, f);
		fclose(f);
		MoveFileExW(tmp.c_str(), LoginPath().c_str(), MOVEFILE_REPLACE_EXISTING);
	}
	LocalFree(out.pbData);
}

// sign-in finished (or renewed): remember it
static void StoreLogin(const std::string &refresh, const std::string &access, int expires_s, const std::string *account, const std::string *online_id)
{
	std::lock_guard<std::mutex> g(g_login_mutex);
	LoadLoginLocked();
	if(!refresh.empty())
		g_refresh = refresh;
	if(account)
		g_account = *account;
	if(online_id)
		g_online_id = *online_id;
	g_access = access;
	g_access_until = (double)GetTickCount64() + std::max(0, expires_s - 120) * 1000.0;
	SaveLoginLocked();
}

bool PsnSignedIn()
{
	if(TestEnv("FOXPLAY_TEST_SIGNEDIN"))
		return true;   // test hook: looks signed in (nothing is read or written)
	std::lock_guard<std::mutex> g(g_login_mutex);
	LoadLoginLocked();
	return !g_refresh.empty();
}

std::string PsnOnlineId()
{
	if(TestEnv("FOXPLAY_TEST_SIGNEDIN"))
		return "TestPlayer";
	std::lock_guard<std::mutex> g(g_login_mutex);
	LoadLoginLocked();
	return g_online_id;
}

std::string PsnAccountIdB64()
{
	std::lock_guard<std::mutex> g(g_login_mutex);
	LoadLoginLocked();
	return g_account;
}

void PsnSignOut()
{
	std::lock_guard<std::mutex> g(g_login_mutex);
	SecureZeroMemory(g_refresh.data(), g_refresh.size());
	SecureZeroMemory(g_access.data(), g_access.size());
	g_refresh.clear();
	g_access.clear();
	g_account.clear();
	g_online_id.clear();
	g_access_until = 0;
	g_loaded = true;
	DeleteFileW(LoginPath().c_str());
	DeleteFileW((LoginPath() + L".tmp").c_str());
	Log("PSN: signed out");
}

bool PsnAccessToken(std::string *token, std::string *error)
{
	std::string refresh;
	{
		std::lock_guard<std::mutex> g(g_login_mutex);
		LoadLoginLocked();
		if(g_refresh.empty())
		{
			*error = "Sign in with PlayStation first (Settings \xE2\x86\x92 Play away from home).";
			return false;
		}
		if(!g_access.empty() && (double)GetTickCount64() < g_access_until)
		{
			*token = g_access;
			return true;
		}
		refresh = g_refresh;
	}
	std::string body = "grant_type=refresh_token&refresh_token=" + UrlEncode(refresh) + "&scope=" + UrlEncode(kScope)
		+ "&redirect_uri=" + UrlEncode(Narrow(kRedirect));
	std::string resp;
	int st = Https(L"POST", kTokenUrl, BasicAuth() + "Content-Type: application/x-www-form-urlencoded\r\n", body, &resp);
	std::string tok = JsonField(resp, "access_token");
	if(st == 0)
	{
		*error = "Can't reach PlayStation Network. Check this PC's internet connection.";
		return false;
	}
	if(st != 200 || tok.empty())
	{
		Log("PSN: renewing the sign-in failed (HTTP %d)", st);
		*error = "Sony asks you to sign in again (Settings \xE2\x86\x92 Play away from home).";
		return false;
	}
	int exp = atoi(JsonField(resp, "expires_in").c_str());
	StoreLogin(JsonField(resp, "refresh_token"), tok, exp > 0 ? exp : 3600, nullptr, nullptr);
	*token = tok;
	return true;
}

bool PsnListDevices(const std::string &token, std::vector<PsnDevice> *out)
{
	ChiakiHolepunchDeviceInfo *list = nullptr;
	size_t n = 0;
	ChiakiErrorCode e = chiaki_holepunch_list_devices(token.c_str(), CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5, &list, &n, ChiakiLogger());
	if(e != CHIAKI_ERR_SUCCESS)
	{
		Log("PSN: listing consoles failed: %s", chiaki_error_string(e));
		return false;
	}
	for(size_t i = 0; i < n; i++)
	{
		PsnDevice d;
		d.name = std::string(list[i].device_name, strnlen(list[i].device_name, sizeof(list[i].device_name)));
		memcpy(d.uid, list[i].device_uid, sizeof(d.uid));
		d.remote_play = list[i].remoteplay_enabled;
		out->push_back(d);
	}
	chiaki_holepunch_free_device_list(&list);
	return true;
}

std::string PsnUidHex(const uint8_t uid[32]) { return HexOf(uid, 32); }

// ---------------------------------------------------------------- WebView2 sign-in window

template<class I, class... A>
class Callback : public I
{
public:
	Callback(const IID &id, std::function<HRESULT(A...)> f) : fn(std::move(f)), iid(id) {}
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void **p) override
	{
		if(IsEqualIID(r, IID_IUnknown) || IsEqualIID(r, iid))
		{
			*p = static_cast<I *>(this);
			AddRef();
			return S_OK;
		}
		*p = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
	ULONG STDMETHODCALLTYPE Release() override
	{
		LONG n = InterlockedDecrement(&ref);
		if(!n)
			delete this;
		return (ULONG)n;
	}
	HRESULT STDMETHODCALLTYPE Invoke(A... a) override { return fn(a...); }

private:
	std::function<HRESULT(A...)> fn;
	const IID &iid;
	LONG ref = 1;
};

struct LoginWindow
{
	HWND hwnd = nullptr;
	ICoreWebView2Controller *controller = nullptr;
	ICoreWebView2 *web = nullptr;
	std::string code, error;
	bool init_failed = false;
};

static LRESULT CALLBACK LoginProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
	auto *lw = (LoginWindow *)GetWindowLongPtrW(h, GWLP_USERDATA);
	switch(m)
	{
		case WM_SIZE:
			if(lw && lw->controller)
			{
				RECT rc;
				GetClientRect(h, &rc);
				lw->controller->put_Bounds(rc);
			}
			return 0;
		case WM_CLOSE:
			DestroyWindow(h);
			return 0;
		case WM_DESTROY:
			PostQuitMessage(0);
			return 0;
	}
	return DefWindowProcW(h, m, w, l);
}

// Runs a modal-ish sign-in window on the calling thread (STA). Returns the redirect code, or "" (error set).
static std::string RunLoginWindow(HWND owner, std::string *error)
{
	HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
	auto create_env = loader ? (HRESULT(STDAPICALLTYPE *)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
		ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *))GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions") : nullptr;
	if(!create_env)
	{
		*error = "The sign-in window needs Microsoft Edge WebView2 (WebView2Loader.dll missing).";
		return {};
	}

	WNDCLASSW wc = {};
	wc.lpfnWndProc = LoginProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = L"FoxPlayPsnLogin";
	wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
	wc.hbrBackground = CreateSolidBrush(RGB(9, 9, 15));
	RegisterClassW(&wc);

	UINT dpi = owner ? GetDpiForWindow(owner) : 96;
	int w = MulDiv(520, dpi, 96), h = MulDiv(760, dpi, 96);
	RECT orc = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
	if(owner)
		GetWindowRect(owner, &orc);
	int x = (orc.left + orc.right - w) / 2, y = std::max<int>(orc.top, (orc.top + orc.bottom - h) / 2);

	LoginWindow lw;
	lw.hwnd = CreateWindowExW(0, wc.lpszClassName, L"Sign in with PlayStation", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX,
		x, y, w, h, owner, nullptr, wc.hInstance, nullptr);
	SetWindowLongPtrW(lw.hwnd, GWLP_USERDATA, (LONG_PTR)&lw);
	BOOL dark = TRUE;
	DwmSetWindowAttribute(lw.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
	ShowWindow(lw.hwnd, SW_SHOW);
	SetForegroundWindow(lw.hwnd);

	wchar_t local[MAX_PATH];
	GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
	std::wstring data_dir = std::wstring(local) + L"\\FoxPlay\\WebView2";

	// the login is tied to a device id for this PC; PSN's Remote Play push channel refuses tokens without one
	char duid[CHIAKI_DUID_STR_SIZE] = {};
	size_t duid_size = sizeof(duid);
	chiaki_holepunch_generate_client_device_uid(duid, &duid_size);
	std::wstring login = Widen(std::string(
		"https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize?service_entity=urn:service-entity:psn&response_type=code"
		"&client_id=") + kClientId + "&redirect_uri=" + UrlEncode(Narrow(kRedirect)) + "&scope=" + UrlEncode(kScope)
		+ "&request_locale=en_US&ui=pr&service_logo=ps&layout_type=popup&smcid=remoteplay&prompt=always&PlatformPrivacyWs1=minimal&"
		+ "duid=" + duid + "&");

	HRESULT hr = create_env(nullptr, data_dir.c_str(), nullptr,
		new Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment *>(
			IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, [&](HRESULT r, ICoreWebView2Environment *env) -> HRESULT {
				if(FAILED(r) || !env)
				{
					lw.init_failed = true;
					PostMessageW(lw.hwnd, WM_CLOSE, 0, 0);
					return S_OK;
				}
				return env->CreateCoreWebView2Controller(lw.hwnd,
					new Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller *>(
						IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, [&](HRESULT r2, ICoreWebView2Controller *ctl) -> HRESULT {
							if(FAILED(r2) || !ctl)
							{
								lw.init_failed = true;
								PostMessageW(lw.hwnd, WM_CLOSE, 0, 0);
								return S_OK;
							}
							lw.controller = ctl;
							ctl->AddRef();
							ctl->get_CoreWebView2(&lw.web);
							RECT rc;
							GetClientRect(lw.hwnd, &rc);
							ctl->put_Bounds(rc);
							EventRegistrationToken tok;
							lw.web->add_NavigationStarting(
								new Callback<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *>(
									IID_ICoreWebView2NavigationStartingEventHandler, [&](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) -> HRESULT {
										LPWSTR uri = nullptr;
										args->get_Uri(&uri);
										std::wstring u = uri ? uri : L"";
										CoTaskMemFree(uri);
										if(u.rfind(kRedirect, 0) == 0)
										{
											// Sony hands back the one-time code here: grab it and close the window
											args->put_Cancel(TRUE);
											auto param = [&](const wchar_t *k) {
												size_t p = u.find(std::wstring(k) + L"=");
												if(p == std::wstring::npos)
													return std::string();
												p += wcslen(k) + 1;
												size_t e = u.find_first_of(L"&#", p);
												return Narrow(u.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p).c_str());
											};
											lw.code = param(L"code");
											if(lw.code.empty())
												lw.error = "Sign-in was not completed (" + param(L"error") + ").";
											PostMessageW(lw.hwnd, WM_CLOSE, 0, 0);
										}
										return S_OK;
									}),
								&tok);
							lw.web->Navigate(login.c_str());
							return S_OK;
						}));
			}));
	if(FAILED(hr))
		lw.init_failed = true;

	MSG msg;
	while(!lw.init_failed && GetMessageW(&msg, nullptr, 0, 0) > 0)
	{
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	if(lw.init_failed && IsWindow(lw.hwnd))
		DestroyWindow(lw.hwnd);
	if(lw.controller)
	{
		lw.controller->Close();
		lw.controller->Release();
	}
	if(lw.web)
		lw.web->Release();
	if(lw.init_failed)
		*error = "The sign-in window could not start (Microsoft Edge WebView2 runtime).";
	else if(lw.code.empty())
		*error = lw.error.empty() ? "Sign-in was closed." : lw.error;
	return lw.code;
}

// ---------------------------------------------------------------- Psn

Psn::~Psn() { Join(); }

void Psn::Join()
{
	if(worker.joinable())
		worker.join();
}

void Psn::Fail(const std::string &msg)
{
	Log("PSN: %s", msg.c_str());
	{
		std::lock_guard<std::mutex> g(mutex);
		error = msg;
	}
	state = State::Failed;
}

std::string Psn::Error()
{
	std::lock_guard<std::mutex> g(mutex);
	return error;
}

std::string Psn::AccountId()
{
	std::lock_guard<std::mutex> g(mutex);
	return account;
}

std::vector<PsnDevice> Psn::Devices()
{
	std::lock_guard<std::mutex> g(mutex);
	return devices;
}

bool Psn::TakeResult(ChiakiRegisteredHost *out, std::string *ip, std::string *psn_uid)
{
	std::lock_guard<std::mutex> g(mutex);
	if(!result_ready)
		return false;
	*out = result;
	*ip = pair_ip;
	if(psn_uid)
		*psn_uid = result_uid;
	result_ready = false;
	return true;
}

void Psn::Reset()
{
	State s = state;
	if(s == State::SigningIn || s == State::Checking || s == State::Pairing)
		return;
	Join();
	std::lock_guard<std::mutex> g(mutex);
	error.clear();
	token.clear();
	devices.clear();
	result_ready = false;
	state = State::Idle;
}

void Psn::SignIn(HWND owner)
{
	State s = state;
	if(s == State::SigningIn || s == State::Checking || s == State::Pairing)
		return;
	Join();
	state = State::SigningIn;
	worker = std::thread(&Psn::SignInThread, this, owner);
}

void Psn::SignInThread(HWND owner)
{
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	std::string err;
	std::string code = RunLoginWindow(owner, &err);
	CoUninitialize();
	if(code.empty())
	{
		Fail(err);
		return;
	}
	state = State::Checking;

	// one-time code -> access token
	std::string body = "grant_type=authorization_code&code=" + UrlEncode(code) + "&scope=" + UrlEncode(kScope)
		+ "&redirect_uri=" + UrlEncode(Narrow(kRedirect));
	std::string resp;
	int st = Https(L"POST", kTokenUrl, BasicAuth() + "Content-Type: application/x-www-form-urlencoded\r\n", body, &resp);
	std::string tok = JsonField(resp, "access_token");
	std::string refresh = JsonField(resp, "refresh_token");
	int expires = atoi(JsonField(resp, "expires_in").c_str());
	if(st != 200 || tok.empty())
	{
		Fail("Sony didn't accept the sign-in (HTTP " + std::to_string(st) + "). Try again.");
		return;
	}
	// token -> account id (decimal user id, sent to the PS5 as 8 little-endian bytes)
	resp.clear();
	st = Https(L"GET", std::wstring(kTokenUrl) + L"/" + Widen(tok), BasicAuth(), "", &resp);
	std::string uid = JsonField(resp, "user_id");
	std::string online_id = JsonField(resp, "online_id");
	if(st != 200 || uid.empty())
	{
		Fail("Couldn't read your PSN account (HTTP " + std::to_string(st) + ").");
		return;
	}
	uint64_t id = strtoull(uid.c_str(), nullptr, 10);
	uint8_t le[8];
	for(int i = 0; i < 8; i++)
		le[i] = (uint8_t)(id >> (8 * i));
	char b64[32];
	chiaki_base64_encode(le, 8, b64, sizeof(b64));

	// which PS5s are linked to this account
	ChiakiHolepunchDeviceInfo *list = nullptr;
	size_t n = 0;
	std::vector<PsnDevice> found;
	ChiakiErrorCode e = chiaki_holepunch_list_devices(tok.c_str(), CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5, &list, &n, ChiakiLogger());
	if(e == CHIAKI_ERR_SUCCESS)
	{
		for(size_t i = 0; i < n; i++)
		{
			PsnDevice d;
			d.name = std::string(list[i].device_name, strnlen(list[i].device_name, sizeof(list[i].device_name)));
			memcpy(d.uid, list[i].device_uid, sizeof(d.uid));
			d.remote_play = list[i].remoteplay_enabled;
			found.push_back(d);
		}
		chiaki_holepunch_free_device_list(&list);
	}
	else
		Log("PSN: listing consoles failed: %s", chiaki_error_string(e));
	Log("PSN: signed in, %zu PS5 linked to the account", found.size());
	{
		std::string acc_b64 = b64;
		StoreLogin(refresh, tok, expires > 0 ? expires : 3600, &acc_b64, &online_id);   // stay signed in (encrypted)
	}
	{
		std::lock_guard<std::mutex> g(mutex);
		account = b64;
		token = tok;
		devices = found;
	}
	state = State::SignedIn;
}

void Psn::Pair(const PsnDevice &device, const std::string &local_ip)
{
	if(state != State::SignedIn && state != State::Failed)
		return;
	Join();
	state = State::Pairing;
	worker = std::thread(&Psn::PairThread, this, device, local_ip);
}

struct AutoRegistWait
{
	std::mutex m;
	std::condition_variable cv;
	bool done = false, ok = false;
	ChiakiRegisteredHost host{};
	std::string quit;
};

static void AutoRegistEvent(ChiakiEvent *e, void *user)
{
	auto *w = (AutoRegistWait *)user;
	std::lock_guard<std::mutex> g(w->m);
	if(e->type == CHIAKI_EVENT_REGIST)
	{
		w->host = e->host;
		w->ok = true;
		w->done = true;
		w->cv.notify_all();
	}
	else if(e->type == CHIAKI_EVENT_QUIT)
	{
		if(!w->ok)
			w->quit = chiaki_quit_reason_string(e->quit.reason);
		w->done = true;
		w->cv.notify_all();
	}
}

void Psn::PairThread(PsnDevice device, std::string ip)
{
	std::string tok, acc;
	{
		std::lock_guard<std::mutex> g(mutex);
		tok = token;
		acc = account;
	}
	uint8_t acc_bytes[16];
	size_t acc_size = sizeof(acc_bytes);
	if(chiaki_base64_decode(acc.c_str(), acc.size(), acc_bytes, &acc_size) != CHIAKI_ERR_SUCCESS || acc_size != CHIAKI_PSN_ACCOUNT_ID_SIZE)
	{
		Fail("Sign in again: the account ID is missing.");
		return;
	}
	ChiakiLog *log = ChiakiLogger();
	ChiakiHolepunchSession hp = chiaki_holepunch_session_init(tok.c_str(), log);
	if(!hp)
	{
		Fail("Couldn't start pairing through PlayStation Network.");
		return;
	}

	// a session that only registers: Sony's servers connect us to the PS5, it hands over the pairing keys,
	// then the session ends by itself
	ChiakiConnectInfo info = {};
	info.ps5 = true;
	info.host = ip.empty() ? "0.0.0.0" : ip.c_str();
	chiaki_connect_video_profile_preset(&info.video_profile, CHIAKI_VIDEO_RESOLUTION_PRESET_720p, CHIAKI_VIDEO_FPS_PRESET_60);
	info.audio_video_disabled = CHIAKI_AUDIO_VIDEO_DISABLED;
	info.auto_regist = true;
	info.holepunch_session = hp;
	memcpy(info.psn_account_id, acc_bytes, CHIAKI_PSN_ACCOUNT_ID_SIZE);
	info.packet_loss_max = 0.05;

	auto *session = new ChiakiSession();
	if(chiaki_session_init(session, &info, log) != CHIAKI_ERR_SUCCESS)
	{
		chiaki_holepunch_session_fini(hp);
		delete session;
		Fail("Couldn't start pairing.");
		return;
	}
	AutoRegistWait wait;
	chiaki_session_set_event_cb(session, AutoRegistEvent, &wait);

	const char *step = "finding the PS5 on PlayStation Network";
	ChiakiErrorCode e = chiaki_holepunch_upnp_discover(hp);
	if(e == CHIAKI_ERR_SUCCESS)
	{
		step = "creating the Remote Play session";
		e = chiaki_holepunch_session_create(hp);
	}
	if(e == CHIAKI_ERR_SUCCESS)
		e = holepunch_session_create_offer(hp);
	if(e == CHIAKI_ERR_SUCCESS)
	{
		step = "reaching the PS5 (is it on or in rest mode, with Remote Play enabled?)";
		e = chiaki_holepunch_session_start(hp, device.uid, CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5);
	}
	if(e == CHIAKI_ERR_SUCCESS)
	{
		step = "connecting to the PS5";
		e = chiaki_holepunch_session_punch_hole(hp, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL);
	}
	bool ok = false;
	std::string why;
	if(e == CHIAKI_ERR_SUCCESS && chiaki_session_start(session) == CHIAKI_ERR_SUCCESS)
	{
		std::unique_lock<std::mutex> lk(wait.m);
		wait.cv.wait_for(lk, std::chrono::seconds(30), [&] { return wait.done; });
		ok = wait.ok;
		why = wait.quit;
		lk.unlock();
		chiaki_session_stop(session);
		chiaki_session_join(session);
	}
	else
		why = std::string(step) + ": " + chiaki_error_string(e);
	chiaki_session_fini(session);   // also frees the holepunch session
	delete session;

	if(!ok)
	{
		Fail("Pairing didn't finish while " + (why.empty() ? std::string("waiting for the PS5") : why) + ".");
		return;
	}
	Log("PSN: paired with %s without a code", wait.host.server_nickname);
	{
		std::lock_guard<std::mutex> g(mutex);
		result = wait.host;
		result_uid = HexOf(device.uid, sizeof(device.uid));
		pair_ip = ip;
		result_ready = true;
		token.clear();   // not needed anymore
	}
	state = State::Paired;
}

} // namespace fp
