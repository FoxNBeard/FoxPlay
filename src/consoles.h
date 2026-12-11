// Registered consoles (pairing keys). Stored DPAPI-encrypted in %APPDATA%\FoxPlay\consoles.dat.
#pragma once

#include <chiaki/regist.h>

#include <cstdint>
#include <string>
#include <vector>

namespace fp {

struct Console
{
	std::string nickname;           // e.g. "PS5-123"
	std::string mac;                // 12 upper-case hex digits, matches discovery host_id
	int target = 0;                 // ChiakiTarget
	uint8_t regist_key[CHIAKI_SESSION_AUTH_SIZE] = {};
	uint8_t rp_key[0x10] = {};
	uint32_t rp_key_type = 0;
	std::string last_ip;
	std::string psn_uid;            // PlayStation Network device id (hex), for playing over the internet
};

std::vector<Console> &Consoles();
void LoadConsoles();
void SaveConsoles();
Console *FindConsole(const std::string &mac);

Console ConsoleFromRegistered(const ChiakiRegisteredHost &h);
// Adds or replaces (same MAC). Returns true if it was new.
bool AddConsole(const Console &c);
void RemoveConsole(const std::string &mac);

// Wake-up credential: the regist key read as a hex number. Returns false if the key isn't usable.
bool WakeCredential(const Console &c, uint64_t *out);

std::string MacToString(const uint8_t mac[6]);

} // namespace fp
