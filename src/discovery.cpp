#include "discovery.h"
#include "applog.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <chiaki/discovery.h>

#include <cstring>

namespace fp {

Discovery::~Discovery() { Stop(); }

static std::vector<uint32_t> BroadcastAddrs()
{
	std::vector<uint32_t> r;
	ULONG len = 16 * 1024;
	std::vector<uint8_t> buf(len);
	auto *info = (IP_ADAPTER_INFO *)buf.data();
	if(GetAdaptersInfo(info, &len) == ERROR_BUFFER_OVERFLOW)
	{
		buf.resize(len);
		info = (IP_ADAPTER_INFO *)buf.data();
	}
	if(GetAdaptersInfo(info, &len) != NO_ERROR)
		return r;
	for(auto *a = info; a; a = a->Next)
	{
		if(a->Type != IF_TYPE_IEEE80211 && a->Type != MIB_IF_TYPE_ETHERNET)
			continue;
		for(IP_ADDR_STRING *s = &a->IpAddressList; s; s = s->Next)
		{
			if(!s->IpAddress.String[0] || strcmp(s->IpAddress.String, "0.0.0.0") == 0)
				continue;
			uint32_t addr = 0, mask = 0;
			inet_pton(AF_INET, s->IpAddress.String, &addr);
			inet_pton(AF_INET, s->IpMask.String, &mask);
			uint32_t b = addr | ~mask;
			bool dup = false;
			for(auto x : r)
				dup |= x == b;
			if(!dup)
				r.push_back(b);
		}
	}
	return r;
}

bool Discovery::Start()
{
	if(active)
		return true;
	ChiakiDiscoveryServiceOptions o = {};
	o.ping_ms = 500;
	o.ping_initial_ms = 50;
	o.hosts_max = 16;
	o.host_drop_pings = 3;
	o.cb = Callback;
	o.cb_user = this;
	sockaddr_in in = {};
	in.sin_family = AF_INET;
	in.sin_addr.s_addr = 0xffffffff;
	sockaddr_storage send{};
	memcpy(&send, &in, sizeof(in));
	o.send_addr = &send;
	o.send_addr_size = sizeof(in);
	auto bcast = BroadcastAddrs();
	std::vector<sockaddr_storage> baddrs(bcast.size());
	for(size_t i = 0; i < bcast.size(); i++)
	{
		sockaddr_in b = {};
		b.sin_family = AF_INET;
		b.sin_addr.s_addr = bcast[i];
		memcpy(&baddrs[i], &b, sizeof(b));
	}
	o.broadcast_addrs = baddrs.empty() ? nullptr : baddrs.data();
	o.broadcast_num = baddrs.size();
	ChiakiErrorCode err = chiaki_discovery_service_init(&service, &o, ChiakiLogger());
	if(err != CHIAKI_ERR_SUCCESS)
	{
		Log("Discovery failed to start: %s", chiaki_error_string(err));
		return false;
	}
	active = true;
	Log("Discovery started (%zu broadcast networks)", bcast.size());
	return true;
}

void Discovery::Stop()
{
	if(!active)
		return;
	chiaki_discovery_service_fini(&service);
	active = false;
}

void Discovery::Callback(ChiakiDiscoveryHost *list, size_t count, void *user)
{
	auto *self = (Discovery *)user;
	std::vector<FoundHost> r;
	for(size_t i = 0; i < count; i++)
	{
		ChiakiDiscoveryHost *h = &list[i];
		FoundHost f;
		f.mac = h->host_id ? h->host_id : "";
		f.ip = h->host_addr ? h->host_addr : "";
		f.name = h->host_name ? h->host_name : "";
		f.running_app = h->running_app_name ? h->running_app_name : "";
		f.running_titleid = h->running_app_titleid ? h->running_app_titleid : "";
		f.state = h->state == CHIAKI_DISCOVERY_HOST_STATE_READY ? HostState::Ready
			: h->state == CHIAKI_DISCOVERY_HOST_STATE_STANDBY ? HostState::Standby : HostState::Unknown;
		f.ps5 = chiaki_discovery_host_is_ps5(h);
		f.target = (int)chiaki_discovery_host_system_version_target(h);
		f.seen_ms = NowMs();
		r.push_back(f);
	}
	std::lock_guard<std::mutex> lock(self->mutex);
	self->hosts = std::move(r);
}

std::vector<FoundHost> Discovery::Hosts()
{
	std::lock_guard<std::mutex> lock(mutex);
	return hosts;
}

bool Discovery::Find(const std::string &mac, FoundHost *out)
{
	std::lock_guard<std::mutex> lock(mutex);
	for(auto &h : hosts)
		if(_stricmp(h.mac.c_str(), mac.c_str()) == 0)
		{
			*out = h;
			return true;
		}
	return false;
}

bool Discovery::Wake(const std::string &ip, uint64_t credential, bool ps5)
{
	ChiakiErrorCode err = chiaki_discovery_wakeup(ChiakiLogger(), active ? &service.discovery : nullptr, ip.c_str(), credential, ps5);
	if(err != CHIAKI_ERR_SUCCESS)
		Log("Wake-up packet failed: %s", chiaki_error_string(err));
	return err == CHIAKI_ERR_SUCCESS;
}

} // namespace fp
