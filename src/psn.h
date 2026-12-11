// PlayStation sign-in + code-free pairing ("PSN registration"), like Sony's own Remote Play app.
//
//  1. SignIn(): Sony's login page in a small Edge WebView2 window. After the user signs in, Sony redirects
//     with a one-time code; FoxPlay swaps it for an access token and reads the PSN account ID.
//     Then it asks PSN which PS5s are linked to the account.
//  2. Pair(): asks the chosen PS5 (through Sony's servers) to register this PC. No 8-digit code needed.
//
// Everything runs on worker threads; the UI polls State(). Tokens stay in memory only (never written to disk).
#pragma once

#include <chiaki/regist.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fp {

struct PsnDevice
{
	std::string name;        // console name as set on the PS5
	uint8_t uid[32] = {};    // PSN device id
	bool remote_play = false;
};

// Remembered PlayStation sign-in, for playing over the internet. Only Sony's renewable sign-in token is
// kept (never the password), DPAPI-encrypted for this Windows account in %APPDATA%\FoxPlay\psn.dat.
bool PsnSignedIn();
std::string PsnOnlineId();                  // account name to show (may be empty)
std::string PsnAccountIdB64();
// A fresh access token (renews it with Sony when needed). Blocking network call: worker threads only.
bool PsnAccessToken(std::string *token, std::string *error);
void PsnSignOut();
bool PsnListDevices(const std::string &token, std::vector<PsnDevice> *out);
std::string PsnUidHex(const uint8_t uid[32]);

class Psn
{
public:
	enum class State { Idle, SigningIn, Checking, SignedIn, Pairing, Paired, Failed };

	~Psn();
	void SignIn(HWND owner);
	void Pair(const PsnDevice &device, const std::string &local_ip);
	void Reset();                     // back to Idle (keeps nothing)

	State GetState() const { return state.load(); }
	std::string Error();
	std::string AccountId();          // base64, 8 bytes (what the PIN pairing also needs)
	std::vector<PsnDevice> Devices();
	bool TakeResult(ChiakiRegisteredHost *out, std::string *ip, std::string *psn_uid = nullptr);   // Paired: the new pairing (once)

private:
	void SignInThread(HWND owner);
	void PairThread(PsnDevice device, std::string ip);
	void Fail(const std::string &msg);
	void Join();

	std::atomic<State> state{State::Idle};
	std::mutex mutex;
	std::thread worker;
	std::string error, account, token, pair_ip;
	std::vector<PsnDevice> devices;
	ChiakiRegisteredHost result{};
	std::string result_uid;
	bool result_ready = false;
};

} // namespace fp
