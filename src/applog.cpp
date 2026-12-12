#include "applog.h"
#include <cctype>
#include <cstring>

#include <windows.h>
#include <shlobj.h>

#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>

namespace fp {

namespace {
std::mutex g_mutex;
FILE *g_file = nullptr;
std::deque<std::string> g_tail;
ChiakiLog g_chiaki_log;

std::wstring KnownFolder(REFKNOWNFOLDERID id, const wchar_t *sub)
{
	PWSTR p = nullptr;
	std::wstring r;
	if(SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)))
		r = p;
	CoTaskMemFree(p);
	r += L"\\";
	r += sub;
	CreateDirectoryW(r.c_str(), nullptr);
	return r;
}

// detailed messages that repeat for every frame or packet while streaming: never written
static const char *kNoisy[] = { "Added reference", "Skipping P-frame", "Takion received data ack", "Sending Congestion Control",
	"StreamConnection received data with msg.type", "StreamConnection measured bitrate", "StreamConnection sent heartbeat", "GMAC",
	"Pad info packet", "Received notification of type", "PING", "PONG" };
// repeat every few seconds or for every network packet, at any level
static const char *kRepeat[] = { "Sending Message:", "Receiving message:", "Pushed seq num", "Acked seq num",
	"Ctrl sending message type 1fe", "Ctrl received message of type 0xfe", "Ctrl received Heartbeat", "received connection quality",
	"WebSocket frame of length 0 " };
static long long g_detail_bytes = 0;

// raw byte dumps ("offset 0  1  2 ..." and the rows under it, or long hex strings): noise, and they can
// contain the PS5 pairing key, so they are never written
bool IsHexDump(const char *m)
{
	if(!strncmp(m, "offset 0  1", 11))
		return true;
	const char *p = m;
	while(*p == ' ')
		p++;
	const char *d = p;
	while(isxdigit((unsigned char)*p))
		p++;
	if(p > d && p - m >= 6 && p[0] == ' ' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2]) && p[3] == ' ')
		return true;
	size_t n = strlen(m);
	if(n >= 32)
	{
		for(size_t i = 0; i < n; i++)
			if(!isxdigit((unsigned char)m[i]))
				return false;
		return true;
	}
	return false;
}

void ChiakiCb(ChiakiLogLevel level, const char *msg, void *)
{
	if(IsHexDump(msg))
		return;
	for(const char *n : kRepeat)
		if(strstr(msg, n))
			return;
	if(level == CHIAKI_LOG_VERBOSE || level == CHIAKI_LOG_DEBUG)
	{
		for(const char *n : kNoisy)
			if(strstr(msg, n))
				return;
		g_detail_bytes += (long long)strlen(msg);
		if(g_detail_bytes > 20ll * 1024 * 1024)
			return;   // safety cap: at most ~20 MB of detail per run
	}
	Log("[chiaki %c] %s", chiaki_log_level_char(level), msg);
}
} // namespace

std::wstring AppDataDir() { static std::wstring d = KnownFolder(FOLDERID_RoamingAppData, L"FoxPlay"); return d; }
std::wstring LocalDataDir() { static std::wstring d = KnownFolder(FOLDERID_LocalAppData, L"FoxPlay"); return d; }

std::wstring ExeDir()
{
	wchar_t buf[MAX_PATH];
	DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
	std::wstring p(buf, n);
	return p.substr(0, p.find_last_of(L"\\/"));
}

std::string Utf8(const std::wstring &w)
{
	if(w.empty())
		return {};
	int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
	return s;
}

std::wstring Wide(const std::string &s)
{
	if(s.empty())
		return {};
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w(n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}

double NowMs()
{
	static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

void LogInit()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	// test instances (env hooks) keep their own log so they never rotate away a real session's log
	bool test = TestEnv("FOXPLAY_TEST_VIDEO") || TestEnv("FOXPLAY_SCREEN");
	std::wstring path = LocalDataDir() + (test ? L"\\foxplay-test.log" : L"\\foxplay.log");
	std::wstring old = LocalDataDir() + (test ? L"\\foxplay-test.prev.log" : L"\\foxplay.prev.log");
	MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
	g_file = _wfopen(path.c_str(), L"w");
	chiaki_log_init(&g_chiaki_log, TestEnv("FOXPLAY_VERBOSE") ? CHIAKI_LOG_ALL : (CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO), ChiakiCb, nullptr);
}

ChiakiLog *ChiakiLogger() { return &g_chiaki_log; }

void ChiakiDetailedLog(bool on)
{
	if(TestEnv("FOXPLAY_VERBOSE"))
		on = true;
	chiaki_log_set_level(&g_chiaki_log, on ? (CHIAKI_LOG_VERBOSE | CHIAKI_LOG_INFO | CHIAKI_LOG_WARNING | CHIAKI_LOG_ERROR)
		: (CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO));
}

void Log(const char *fmt, ...)
{
	char buf[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	SYSTEMTIME t;
	GetLocalTime(&t);
	char line[2200];
	snprintf(line, sizeof(line), "%02d:%02d:%02d.%03d %s", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, buf);
	std::lock_guard<std::mutex> lock(g_mutex);
	if(g_file)
	{
		fputs(line, g_file);
		fputc('\n', g_file);
		fflush(g_file);
	}
	g_tail.emplace_back(line);
	while(g_tail.size() > 200)
		g_tail.pop_front();
}

std::vector<std::string> LogTail(size_t n)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	size_t start = g_tail.size() > n ? g_tail.size() - n : 0;
	return std::vector<std::string>(g_tail.begin() + start, g_tail.end());
}

} // namespace fp
