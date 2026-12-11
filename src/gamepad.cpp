#include "gamepad.h"
#include "settings.h"
#include "applog.h"

#include <cmath>
#include <cstring>
#include <string>

namespace fp {

static constexpr float kTouchMaxX = 1919.0f, kTouchMaxY = 1079.0f;   // PS5 touchpad coordinate space

// DualSense output report body (SDL passes it through with SDL_SendGamepadEffect)
struct DS5Effects
{
	uint8_t enable1, enable2, rumble_right, rumble_left, headphone_vol, speaker_vol, mic_vol, audio_enable;
	uint8_t mic_light, audio_mute;
	uint8_t right_trigger[11];
	uint8_t left_trigger[11];
	uint8_t unknown1[6];
	uint8_t enable3;
	uint8_t unknown2[2];
	uint8_t led_anim, led_brightness, pad_lights, led_r, led_g, led_b;
};

Gamepads::~Gamepads()
{
	for(auto &p : pads)
		SDL_CloseGamepad(p->gp);
}

Gamepads::Pad *Gamepads::Find(SDL_JoystickID id)
{
	for(auto &p : pads)
		if(p->id == id)
			return p.get();
	return nullptr;
}

void Gamepads::Open(SDL_JoystickID id)
{
	if(Find(id))
		return;
	SDL_Gamepad *gp = SDL_OpenGamepad(id);
	if(!gp)
		return;
	auto p = std::make_unique<Pad>();
	p->gp = gp;
	p->id = id;
	p->ds5 = SDL_GetGamepadType(gp) == SDL_GAMEPAD_TYPE_PS5;
	p->ps = p->ds5 || SDL_GetGamepadType(gp) == SDL_GAMEPAD_TYPE_PS4 || SDL_GetGamepadType(gp) == SDL_GAMEPAD_TYPE_PS3;
	const char *n = SDL_GetGamepadName(gp);
	p->name = n ? n : "Controller";
	chiaki_controller_state_set_idle(&p->state);
	chiaki_orientation_tracker_init(&p->orient);
	chiaki_accel_new_zero_set_inactive(&p->accel_zero, false);
	chiaki_accel_new_zero_set_inactive(&p->real_accel, true);
	if(SDL_GamepadHasSensor(gp, SDL_SENSOR_ACCEL))
		SDL_SetGamepadSensorEnabled(gp, SDL_SENSOR_ACCEL, true);
	if(SDL_GamepadHasSensor(gp, SDL_SENSOR_GYRO))
		SDL_SetGamepadSensorEnabled(gp, SDL_SENSOR_GYRO, true);
	int pct = -1;
	SDL_PowerState ps = SDL_GetGamepadPowerInfo(gp, &pct);
	Log("Controller connected: %s (%s, battery %s%s)", p->name.c_str(),
		SDL_GetGamepadConnectionState(gp) == SDL_JOYSTICK_CONNECTION_WIRED ? "USB" : "wireless",
		pct >= 0 ? (std::to_string(pct) + "%").c_str() : "unknown",
		ps == SDL_POWERSTATE_CHARGING ? ", charging" : ps == SDL_POWERSTATE_CHARGED ? ", full" : "");
	pads.push_back(std::move(p));
	changed = true;
}

void Gamepads::Close(SDL_JoystickID id)
{
	for(auto it = pads.begin(); it != pads.end(); ++it)
		if((*it)->id == id)
		{
			Log("Controller disconnected: %s", (*it)->name.c_str());
			SDL_CloseGamepad((*it)->gp);
			pads.erase(it);
			changed = true;
			return;
		}
}

static uint32_t ButtonBit(Uint8 b)
{
	switch(b)
	{
		case SDL_GAMEPAD_BUTTON_SOUTH: return CHIAKI_CONTROLLER_BUTTON_CROSS;
		case SDL_GAMEPAD_BUTTON_EAST: return CHIAKI_CONTROLLER_BUTTON_MOON;
		case SDL_GAMEPAD_BUTTON_WEST: return CHIAKI_CONTROLLER_BUTTON_BOX;
		case SDL_GAMEPAD_BUTTON_NORTH: return CHIAKI_CONTROLLER_BUTTON_PYRAMID;
		case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT;
		case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT;
		case SDL_GAMEPAD_BUTTON_DPAD_UP: return CHIAKI_CONTROLLER_BUTTON_DPAD_UP;
		case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN;
		case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return CHIAKI_CONTROLLER_BUTTON_L1;
		case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return CHIAKI_CONTROLLER_BUTTON_R1;
		case SDL_GAMEPAD_BUTTON_LEFT_STICK: return CHIAKI_CONTROLLER_BUTTON_L3;
		case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return CHIAKI_CONTROLLER_BUTTON_R3;
		case SDL_GAMEPAD_BUTTON_START: return CHIAKI_CONTROLLER_BUTTON_OPTIONS;
		case SDL_GAMEPAD_BUTTON_BACK: return CHIAKI_CONTROLLER_BUTTON_SHARE;
		case SDL_GAMEPAD_BUTTON_TOUCHPAD: return CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
		case SDL_GAMEPAD_BUTTON_GUIDE: return CHIAKI_CONTROLLER_BUTTON_PS;
		default: return 0;
	}
}

// SDL buttons -> PS5 buttons. PlayStation pads map 1:1. Other pads (Xbox, Switch, ...) have no touchpad,
// PS or Create button, so: View (Back) = touchpad click or Create (setting), View + Menu together = PS,
// the pad's own home button (Xbox / Home) = PS, Share / Capture = Create.
// A View press waits ~120 ms before it counts, so starting the View + Menu combo never clicks the touchpad.
void Gamepads::Remap(Pad *p, double now)
{
	auto held = [&](SDL_GamepadButton b) { return (p->raw >> b) & 1; };
	uint32_t out = 0;
	for(int b = 0; b < 32; b++)
		if((p->raw >> b) & 1)
		{
			bool special = !p->ps && (b == SDL_GAMEPAD_BUTTON_BACK || b == SDL_GAMEPAD_BUTTON_START);
			if(!special)
				out |= ButtonBit((SDL_GamepadButton)b);
		}
	if(!p->ps)
	{
		if(held(SDL_GAMEPAD_BUTTON_MISC1))
			out |= CHIAKI_CONTROLLER_BUTTON_SHARE;   // Xbox Series Share / Switch Capture
		bool back = held(SDL_GAMEPAD_BUTTON_BACK), start = held(SDL_GAMEPAD_BUTTON_START);
		uint32_t view_bit = GetSettings().view_button == 1 ? CHIAKI_CONTROLLER_BUTTON_SHARE : CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
		if(back && start)
			p->combo = true;
		if(p->combo)
		{
			if(back || start)
				out |= CHIAKI_CONTROLLER_BUTTON_PS;
			else
				p->combo = false;   // both released
			p->back_at = -1;
		}
		else
		{
			if(back && p->back_at < 0)
				p->back_at = now;
			if(!back && p->back_at >= 0)
			{
				if(now - p->back_at < 120)
					p->tap_until = now + 60;   // released before it counted: still send a short tap
				p->back_at = -1;
			}
			if((back && now - p->back_at >= 120) || now < p->tap_until)
				out |= view_bit;
			if(start)
				out |= CHIAKI_CONTROLLER_BUTTON_OPTIONS;
		}
	}
	if(out != p->state.buttons)
	{
		p->state.buttons = out;
		changed = true;
	}
}

void Gamepads::Tick(double now)
{
	for(auto &p : pads)
		if(!p->ps && (p->back_at >= 0 || p->tap_until >= 0))
		{
			Remap(p.get(), now);   // a held View starts counting, or a short tap ends
			if(p->tap_until >= 0 && now >= p->tap_until)
				p->tap_until = -1;
		}
}

void Gamepads::HandleEvent(const SDL_Event &e)
{
	switch(e.type)
	{
		case SDL_EVENT_GAMEPAD_ADDED:
			Open(e.gdevice.which);
			return;
		case SDL_EVENT_GAMEPAD_REMOVED:
			Close(e.gdevice.which);
			return;
		case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
		case SDL_EVENT_GAMEPAD_BUTTON_UP:
		{
			Pad *p = Find(e.gbutton.which);
			if(!p)
				return;
			if(e.gbutton.down && e.gbutton.button < 32)
				pressed_frame |= 1u << e.gbutton.button;
			if(e.gbutton.down)
				MarkInput(p);
			if(e.gbutton.button >= 32)
				return;
			if(e.gbutton.down)
				p->raw |= 1u << e.gbutton.button;
			else
				p->raw &= ~(1u << e.gbutton.button);
			Remap(p, NowMs());
			return;
		}
		case SDL_EVENT_GAMEPAD_AXIS_MOTION:
		{
			Pad *p = Find(e.gaxis.which);
			if(!p)
				return;
			int16_t v = e.gaxis.value;
			switch(e.gaxis.axis)
			{
				case SDL_GAMEPAD_AXIS_LEFTX: p->state.left_x = v; break;
				case SDL_GAMEPAD_AXIS_LEFTY: p->state.left_y = v; break;
				case SDL_GAMEPAD_AXIS_RIGHTX: p->state.right_x = v; break;
				case SDL_GAMEPAD_AXIS_RIGHTY: p->state.right_y = v; break;
				case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: p->state.l2_state = (uint8_t)(v < 0 ? 0 : v >> 7); break;
				case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: p->state.r2_state = (uint8_t)(v < 0 ? 0 : v >> 7); break;
				default: return;
			}
			if(v > 10000 || v < -10000)   // a real push, not stick drift
				MarkInput(p);
			changed = true;
			return;
		}
		case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
		case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
		case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
		{
			Pad *p = Find(e.gtouchpad.which);
			if(!p)
				return;
			if(e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN)
				MarkInput(p);
			auto key = std::make_pair((int)e.gtouchpad.touchpad, (int)e.gtouchpad.finger);
			auto it = p->touches.find(key);
			uint16_t x = (uint16_t)(e.gtouchpad.x * kTouchMaxX), y = (uint16_t)(e.gtouchpad.y * kTouchMaxY);
			if(e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN)
			{
				if(it != p->touches.end() || p->touches.size() >= CHIAKI_CONTROLLER_TOUCHES_MAX)
					return;
				int8_t id = chiaki_controller_state_start_touch(&p->state, x, y);
				if(id >= 0)
					p->touches[key] = (uint8_t)id;
			}
			else if(e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION)
			{
				if(it == p->touches.end())
					return;
				chiaki_controller_state_set_touch_pos(&p->state, it->second, x, y);
			}
			else
			{
				if(it == p->touches.end())
					return;
				chiaki_controller_state_stop_touch(&p->state, it->second);
				p->touches.erase(it);
			}
			changed = true;
			return;
		}
		case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
		{
			Pad *p = Find(e.gsensor.which);
			if(!p)
				return;
			uint32_t ts = (uint32_t)(e.gsensor.sensor_timestamp / 1000);
			if(e.gsensor.sensor == SDL_SENSOR_ACCEL)
			{
				float ax = e.gsensor.data[0] / SDL_STANDARD_GRAVITY, ay = e.gsensor.data[1] / SDL_STANDARD_GRAVITY,
					az = e.gsensor.data[2] / SDL_STANDARD_GRAVITY;
				chiaki_accel_new_zero_set_active(&p->real_accel, ax, ay, az, true);
				chiaki_orientation_tracker_update(&p->orient, p->state.gyro_x, p->state.gyro_y, p->state.gyro_z,
					ax, ay, az, &p->accel_zero, false, ts);
			}
			else if(e.gsensor.sensor == SDL_SENSOR_GYRO)
			{
				chiaki_orientation_tracker_update(&p->orient, e.gsensor.data[0], e.gsensor.data[1], e.gsensor.data[2],
					p->state.accel_x, p->state.accel_y, p->state.accel_z, &p->accel_zero, true, ts);
			}
			else
				return;
			p->last_motion_us = ts;
			chiaki_orientation_tracker_apply_to_controller_state(&p->orient, &p->state);
			changed = true;
			return;
		}
		default:
			return;
	}
}

ChiakiControllerState Gamepads::State() const
{
	ChiakiControllerState s;
	chiaki_controller_state_set_idle(&s);
	if(suppressed)
		return s;
	for(auto &p : pads)
	{
		ChiakiControllerState ps = p->state;
		chiaki_controller_state_or(&s, &s, &ps);
	}
	return s;
}

bool Gamepads::TakeChanged()
{
	bool c = changed;
	changed = false;
	return c;
}

void Gamepads::SetSuppressed(bool s)
{
	if(s != suppressed)
		changed = true;
	suppressed = s;
}

bool Gamepads::TakeMenuChord(double now)
{
	const uint32_t chord = CHIAKI_CONTROLLER_BUTTON_L1 | CHIAKI_CONTROLLER_BUTTON_R1 | CHIAKI_CONTROLLER_BUTTON_L3 | CHIAKI_CONTROLLER_BUTTON_R3;
	bool held = false;
	for(auto &p : pads)
		held |= (p->state.buttons & chord) == chord;
	if(!held)
	{
		chord_since = -1;
		chord_fired = false;
		return false;
	}
	if(chord_since < 0)
		chord_since = now;
	if(!chord_fired && now - chord_since > 800)
	{
		chord_fired = true;
		return true;
	}
	return false;
}

void Gamepads::Rumble(uint8_t left, uint8_t right)
{
	for(auto &p : pads)
		SDL_RumbleGamepad(p->gp, (Uint16)(left << 8), (Uint16)(right << 8), 5000);
}

void Gamepads::HapticRumble(uint16_t strength)
{
	for(auto &p : pads)
		SDL_RumbleGamepad(p->gp, strength, strength, 200);
}

void Gamepads::TriggerEffects(uint8_t type_l, const uint8_t *data_l, uint8_t type_r, const uint8_t *data_r)
{
	for(auto &p : pads)
	{
		if(!p->ds5)
			continue;
		DS5Effects fx = {};
		fx.enable1 = 0x04 | 0x08;   // left + right trigger effects
		fx.left_trigger[0] = type_l;
		memcpy(fx.left_trigger + 1, data_l, 10);
		fx.right_trigger[0] = type_r;
		memcpy(fx.right_trigger + 1, data_r, 10);
		SDL_SendGamepadEffect(p->gp, &fx, sizeof(fx));
	}
}

void Gamepads::ClearTriggerEffects()
{
	const uint8_t zero[10] = {};
	TriggerEffects(0, zero, 0, zero);
}

void Gamepads::Led(const uint8_t rgb[3])
{
	for(auto &p : pads)
		SDL_SetGamepadLED(p->gp, rgb[0], rgb[1], rgb[2]);
}

void Gamepads::PlayerIndex(int idx)
{
	for(auto &p : pads)
		SDL_SetGamepadPlayerIndex(p->gp, idx);
}

void Gamepads::ResetMotion()
{
	for(auto &p : pads)
	{
		chiaki_accel_new_zero_set_active(&p->accel_zero, p->real_accel.accel_x, p->real_accel.accel_y, p->real_accel.accel_z, false);
		chiaki_orientation_tracker_init(&p->orient);
		chiaki_orientation_tracker_update(&p->orient, p->state.gyro_x, p->state.gyro_y, p->state.gyro_z,
			p->real_accel.accel_x, p->real_accel.accel_y, p->real_accel.accel_z, &p->accel_zero, false, p->last_motion_us);
		chiaki_orientation_tracker_apply_to_controller_state(&p->orient, &p->state);
	}
}

bool Gamepads::AnyDualSense() const
{
	for(auto &p : pads)
		if(p->ds5)
			return true;
	return false;
}

void Gamepads::MarkInput(Pad *p)
{
	p->last_input_ms = last_input_any = NowMs();
}

std::string Gamepads::PadName(const Pad *p)
{
	switch(SDL_GetGamepadType(p->gp))
	{
		case SDL_GAMEPAD_TYPE_PS5: return "DualSense";
		case SDL_GAMEPAD_TYPE_PS4: return "DualShock 4";
		case SDL_GAMEPAD_TYPE_XBOX360:
		case SDL_GAMEPAD_TYPE_XBOXONE: return "Xbox controller";
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: return "Switch Pro Controller";
		default: return p->name.empty() ? "Controller" : p->name;
	}
}

std::vector<Gamepads::Status> Gamepads::GetStatus() const
{
	std::vector<Status> out;
	if(const char *fake = TestEnv("FOXPLAY_TEST_PADS"))
	{
		// developer hook: two fake pads so the status UI can be checked without hardware
		double pulse = NowMs() - std::fmod(NowMs(), 1500.0);
		out.push_back({ "DualSense", true, true, 64, SDL_POWERSTATE_CHARGING, pulse });
		if(fake[0] == '2')
			out.push_back({ "DualShock 4", false, false, 12, SDL_POWERSTATE_ON_BATTERY, -1 });
		return out;
	}
	for(auto &p : pads)
	{
		Status s;
		SDL_GamepadType t = SDL_GetGamepadType(p->gp);
		s.ds5 = p->ds5;
		s.name = PadName(p.get());
		s.wired = SDL_GetGamepadConnectionState(p->gp) == SDL_JOYSTICK_CONNECTION_WIRED;
		int pct = -1;
		s.power = SDL_GetGamepadPowerInfo(p->gp, &pct);
		s.battery = pct;
		s.last_input_ms = p->last_input_ms;
		out.push_back(s);
	}
	return out;
}

std::string Gamepads::Summary() const
{
	if(pads.empty())
		return "No controller";
	auto &p = pads.front();
	std::string s = PadName(p.get());
	s += SDL_GetGamepadConnectionState(p->gp) == SDL_JOYSTICK_CONNECTION_WIRED ? " (USB)" : " (wireless)";
	if(pads.size() > 1)
		s += " +" + std::to_string(pads.size() - 1);
	return s;
}

bool Gamepads::PressedThisFrame(SDL_GamepadButton b)
{
	return (pressed_frame >> b) & 1;
}

void Gamepads::EndFrame() { pressed_frame = 0; }

} // namespace fp
