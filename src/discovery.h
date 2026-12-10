// LAN discovery of PlayStation consoles + wake from rest mode.
#pragma once

#include <chiaki/discoveryservice.h>

#include <mutex>
#include <string>
#include <vector>

namespace fp {

enum class HostState { Unknown, Ready, Standby };

struct FoundHost
{
	std::string mac;        // host_id (12 hex)
	std::string ip;
	std::string name;
	std::string running_app;
	std::string running_titleid;   // e.g. "PPSA01234" (empty on the home screen)
	HostState state = HostState::Unknown;
	bool ps5 = true;
	int target = 0;         // ChiakiTarget from system version
	double seen_ms = 0;
};

class Discovery
{
public:
	~Discovery();
	bool Start();
	void Stop();
	std::vector<FoundHost> Hosts();
	bool Find(const std::string &mac, FoundHost *out);
	bool Wake(const std::string &ip, uint64_t credential, bool ps5);
	bool Active() const { return active; }

private:
	static void Callback(ChiakiDiscoveryHost *hosts, size_t count, void *user);
	ChiakiDiscoveryService service{};
	bool active = false;
	std::mutex mutex;
	std::vector<FoundHost> hosts;
};

} // namespace fp
