#include "consoles.h"
#include "applog.h"

#include <json.hpp>

#include <windows.h>
#include <dpapi.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

using nlohmann::json;

namespace fp {

static std::vector<Console> g_consoles;
std::vector<Console> &Consoles() { return g_consoles; }

static std::wstring ConsolesPath() { return AppDataDir() + L"\\consoles.dat"; }

static std::string Hex(const uint8_t *p, size_t n)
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

static bool Unhex(const std::string &s, uint8_t *out, size_t n)
{
	if(s.size() != n * 2)
		return false;
	for(size_t i = 0; i < n; i++)
	{
		unsigned v;
		if(sscanf(s.c_str() + i * 2, "%2x", &v) != 1)
			return false;
		out[i] = (uint8_t)v;
	}
	return true;
}

std::string MacToString(const uint8_t mac[6])
{
	char b[16];
	snprintf(b, sizeof(b), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	return b;
}

Console *FindConsole(const std::string &mac)
{
	for(auto &c : g_consoles)
		if(_stricmp(c.mac.c_str(), mac.c_str()) == 0)
			return &c;
	return nullptr;
}

void LoadConsoles()
{
	g_consoles.clear();
	std::ifstream f{std::filesystem::path(ConsolesPath()), std::ios::binary};
	if(!f)
		return;
	std::string blob((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	DATA_BLOB in{(DWORD)blob.size(), (BYTE *)blob.data()}, out{};
	if(!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, 0, &out))
	{
		Log("consoles.dat could not be decrypted (other Windows user?)");
		return;
	}
	std::string text((char *)out.pbData, out.cbData);
	LocalFree(out.pbData);
	try
	{
		for(auto &j : json::parse(text))
		{
			Console c;
			c.nickname = j.value("nickname", "");
			c.mac = j.value("mac", "");
			c.target = j.value("target", 0);
			Unhex(j.value("regist_key", ""), c.regist_key, sizeof(c.regist_key));
			Unhex(j.value("rp_key", ""), c.rp_key, sizeof(c.rp_key));
			c.rp_key_type = j.value("rp_key_type", 0u);
			c.last_ip = j.value("last_ip", "");
			c.psn_uid = j.value("psn_uid", "");
			if(!c.mac.empty())
				g_consoles.push_back(c);
		}
	}
	catch(...)
	{
		Log("consoles.dat has invalid content");
	}
}

void SaveConsoles()
{
	json arr = json::array();
	for(auto &c : g_consoles)
		arr.push_back({{"nickname", c.nickname}, {"mac", c.mac}, {"target", c.target},
			{"regist_key", Hex(c.regist_key, sizeof(c.regist_key))}, {"rp_key", Hex(c.rp_key, sizeof(c.rp_key))},
			{"rp_key_type", c.rp_key_type}, {"last_ip", c.last_ip}, {"psn_uid", c.psn_uid}});
	std::string text = arr.dump();
	DATA_BLOB in{(DWORD)text.size(), (BYTE *)text.data()}, out{};
	if(!CryptProtectData(&in, L"FoxPlay consoles", nullptr, nullptr, nullptr, 0, &out))
	{
		Log("CryptProtectData failed: %lu", GetLastError());
		return;
	}
	std::wstring tmp = ConsolesPath() + L".tmp";
	{
		std::ofstream f(std::filesystem::path(tmp), std::ios::binary | std::ios::trunc);
		f.write((const char *)out.pbData, out.cbData);
	}
	LocalFree(out.pbData);
	MoveFileExW(tmp.c_str(), ConsolesPath().c_str(), MOVEFILE_REPLACE_EXISTING);
}

Console ConsoleFromRegistered(const ChiakiRegisteredHost &h)
{
	Console c;
	c.nickname = std::string(h.server_nickname, strnlen(h.server_nickname, sizeof(h.server_nickname)));
	c.mac = MacToString(h.server_mac);
	c.target = (int)h.target;
	memcpy(c.regist_key, h.rp_regist_key, sizeof(c.regist_key));
	memcpy(c.rp_key, h.rp_key, sizeof(c.rp_key));
	c.rp_key_type = h.rp_key_type;
	return c;
}

bool AddConsole(const Console &c)
{
	if(Console *e = FindConsole(c.mac))
	{
		std::string ip = e->last_ip, uid = e->psn_uid;
		*e = c;
		if(e->last_ip.empty())
			e->last_ip = ip;
		if(e->psn_uid.empty())
			e->psn_uid = uid;
		return false;
	}
	g_consoles.push_back(c);
	return true;
}

void RemoveConsole(const std::string &mac)
{
	for(auto it = g_consoles.begin(); it != g_consoles.end(); ++it)
		if(_stricmp(it->mac.c_str(), mac.c_str()) == 0)
		{
			g_consoles.erase(it);
			return;
		}
}

bool WakeCredential(const Console &c, uint64_t *out)
{
	size_t n = strnlen((const char *)c.regist_key, sizeof(c.regist_key));
	if(n == 0 || n > 8)
		return false;
	std::string s((const char *)c.regist_key, n);
	char *end = nullptr;
	unsigned long long v = strtoull(s.c_str(), &end, 16);
	if(!end || *end)
		return false;
	*out = v;
	return true;
}

} // namespace fp
