// SDL3 gamepads -> ChiakiControllerState (buttons, sticks, triggers, touchpad, motion) and console
// feedback back to the pads (rumble, DualSense adaptive triggers, lightbar, player LEDs).
#pragma once

#include <SDL3/SDL.h>
#include <chiaki/controller.h>
#include <chiaki/orientation.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fp {

class Gamepads
{
public:
	~Gamepads();
	void HandleEvent(const SDL_Event &e);
	ChiakiControllerState State() const;     // all pads combined
	bool TakeChanged();                      // true once after any input change
	bool TakeMenuChord(double now_ms);       // L1+R1+L3+R3 held 0.8 s: open the stream menu
	void SetSuppressed(bool s);              // menu open: send idle state to the console
	void Tick(double now_ms);                // timed button mapping (View tap vs View + Menu)

	void Rumble(uint8_t left, uint8_t right);
	void HapticRumble(uint16_t strength);
	void TriggerEffects(uint8_t type_l, const uint8_t *data_l, uint8_t type_r, const uint8_t *data_r);
	void ClearTriggerEffects();
	void Led(const uint8_t rgb[3]);
	void PlayerIndex(int idx);
	void ResetMotion();

	int Count() const { return (int)pads.size(); }
	bool AnyDualSense() const;
	std::string Summary() const;             // e.g. "DualSense (USB)"

	// Live status for the UI: one entry per connected controller
	struct Status
	{
		std::string name;          // "DualSense", "DualShock 4", or the pad's own name
		bool ds5 = false;
		bool wired = false;        // USB (false: Bluetooth / wireless)
		int battery = -1;          // 0-100, -1 unknown
		SDL_PowerState power = SDL_POWERSTATE_UNKNOWN;
		double last_input_ms = -1; // NowMs() of the last press / stick / touch, -1 never
	};
	std::vector<Status> GetStatus() const;
	double LastInputMs() const { return last_input_any; }

	// For UI navigation on the home screen
	bool PressedThisFrame(SDL_GamepadButton b);
	void EndFrame();

private:
	struct Pad
	{
		SDL_Gamepad *gp = nullptr;
		SDL_JoystickID id = 0;
		bool ds5 = false;
		bool ps = false;          // PlayStation pad (own touchpad / PS / Create buttons)
		std::string name;
		uint32_t raw = 0;         // SDL buttons held
		uint32_t fixed = 0;       // PS bits from buttons that map 1:1
		double back_at = -1;      // non-PlayStation pads: when View went down (decides tap vs combo)
		bool combo = false;       // View + Menu held together: the PS button
		double tap_until = -1;    // a quick View tap, sent for a moment after release
		ChiakiControllerState state{};
		std::map<std::pair<int, int>, uint8_t> touches;   // (touchpad, finger) -> chiaki touch id
		ChiakiOrientationTracker orient{};
		ChiakiAccelNewZero accel_zero{}, real_accel{};
		uint32_t last_motion_us = 0;
		double last_input_ms = -1;
	};
	void MarkInput(Pad *p);
	void Remap(Pad *p, double now);
	static std::string PadName(const Pad *p);
	Pad *Find(SDL_JoystickID id);
	void Open(SDL_JoystickID id);
	void Close(SDL_JoystickID id);

	std::vector<std::unique_ptr<Pad>> pads;
	bool changed = false;
	bool suppressed = false;
	double chord_since = -1;
	bool chord_fired = false;
	uint32_t pressed_frame = 0;
	double last_input_any = -1;   // SDL_GamepadButton bits pressed since EndFrame()
};

} // namespace fp
