/*
 * Descent 3
 * Copyright (C) 2024 Descent Developers
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
// The rumble pack ("Jump Pack", "Puru Puru Pack"), for the force feedback effects of the game. See lnxforcefeedback.cpp for what
// each function is for.

#include <algorithm>
#include <cmath>
#include <filesystem>

#include <dc/maple.h>
#include <dc/maple/purupuru.h>
#include <arch/timer.h>

#include <SDL3/SDL.h>

#include "forcefeedback.h"
#include "log.h"

bool ddForce_found;
bool ddForce_enabled;

namespace {

struct {
  tFFB_Effect effect;
  bool used;
} Effects[DDIO_FF_MAXEFFECTS];

float Gain = 1.0f;
uint64_t Busy_until[2]; // ms, for the pack of each player
int Busy_power[2];

// The one in a controller
maple_device_t *FindPack(const maple_device_t *controller) {
  for (int unit = 1; unit < MAPLE_UNIT_COUNT; unit++) {
    maple_device_t *dev = maple_enum_dev(controller->port, unit);
    if (dev && (dev->info.functions & MAPLE_FUNC_PURUPURU))
      return dev;
  }
  return nullptr;
}

float Magnitude(const tFFB_Effect &e) {
  const float mag = e.Type == kConstant ? std::abs(e.TypeInfo.Constant.Mag) : e.TypeInfo.Wave.Mag;
  return mag / FF_NOMINALMAX * e.Gain / FF_NOMINALMAX;
}

// It gets weaker until it stops. That is up to the pack, so it also stops while the game is busy with something else.
void Rumble(float strength, float seconds) {
  const int power = std::min(7, static_cast<int>(std::ceil(strength * Gain * 7)));
  if (power <= 0 || seconds <= 0)
    return;
  // A new effect replaces the last one, and a weak one shouldn't do that to a strong one
  const uint64_t now = timer_ms_gettime64();
  const int pad = DC_Current_pad;
  if (now < Busy_until[pad] && power <= Busy_power[pad])
    return;
  // After every "inc" swings the power goes down by one, and there are "freq" swings a second. The pack can do 4 to 59.
  constexpr float BEST_FREQUENCY = 30;
  const int inc = std::clamp(static_cast<int>(std::lround(BEST_FREQUENCY * seconds / power)), 1, 255);
  const int frequency = std::clamp(static_cast<int>(std::lround(power * inc / seconds)), 10, 59);
  purupuru_effect_t effect = {};
  effect.motor = 1;
  effect.fpow = power;
  effect.conv = true;
  effect.freq = frequency;
  effect.inc = inc;
  bool shaking = false;
  for (int n = 0; const maple_device_t *controller = DC_Controller(pad, n); n++) {
    maple_device_t *pack = FindPack(controller);
    if (pack && purupuru_rumble(pack, &effect) == MAPLE_EOK)
      shaking = true;
  }
  if (!shaking)
    return; // there is none, or it is still getting the last one
  Busy_until[pad] = now + power * inc * 1000 / frequency;
  Busy_power[pad] = power;
  LOG_DEBUG.printf("Rumble: power %d, %d swings a second for %d ms", power, frequency, power * inc * 1000 / frequency);
}

} // namespace

void ddio_ff_AttachForce() {}
void ddio_ff_DetachForce() {}
int ddio_ff_Init() { return 1; }
int ddio_ffjoy_Init() { return 1; }
int ddio_ff_Acquire(tDevice) { return 0; }
int ddio_ff_Unacquire(tDevice) { return 0; }
int ddio_ff_SetCoopLevel(tDevice, int) { return 0; }
int ddio_ffjoy_Query(int, int *, int *) { return 0; }

void ddio_ff_GetInfo(bool *ff_found, bool *ff_enabled) {
  // A pack can be plugged in at any time
  if (ff_found)
    *ff_found = true;
  if (ff_enabled)
    *ff_enabled = true;
}

void ddio_ffb_Pause(tDevice) {}
void ddio_ffb_Continue(tDevice) {}
void ddio_ffb_Enable(tDevice) {}
void ddio_ffb_Disable(tDevice) {}

int ddio_ffb_effectCreate(tDevice, tFFB_Effect *effect) {
  for (int i = 0; i < DDIO_FF_MAXEFFECTS; i++) {
    if (!Effects[i].used) {
      Effects[i] = {*effect, true};
      return i;
    }
  }
  return -1;
}

void ddio_ffb_DestroyAll() {
  for (auto &e : Effects)
    e.used = false;
}

void ddio_ffb_effectPlay(int16_t id) {
  if (id < 0 || id >= DDIO_FF_MAXEFFECTS || !Effects[id].used)
    return;
  // The motor takes a moment to get going, so what is shorter can't be felt
  const tFFB_Effect &e = Effects[id].effect;
  Rumble(Magnitude(e), std::max(0.15f, static_cast<float>(e.Duration) / FF_SECONDS));
}

void ddio_ffb_effectStop(int16_t) {}
void ddio_ffb_effectStopAll(tDevice) {}

void ddio_ffb_effectUnload(int16_t id) {
  if (id >= 0 && id < DDIO_FF_MAXEFFECTS)
    Effects[id].used = false;
}

void ddio_ffb_effectModify(int16_t id, int *direction, uint32_t *duration, uint32_t *gain, uint32_t *period, tEffInfo *info,
                           tEffEnvelope *envelope) {
  if (id < 0 || id >= DDIO_FF_MAXEFFECTS || !Effects[id].used)
    return;
  tFFB_Effect &e = Effects[id].effect;
  if (direction)
    e.Direction = *direction;
  if (duration)
    e.Duration = *duration;
  if (gain)
    e.Gain = *gain;
  if (period)
    e.Period = *period;
  if (info)
    e.TypeInfo = *info;
  if (envelope)
    e.Envelope = *envelope;
}

void ddio_ffb_GetEffectData(int16_t, int *, uint32_t *, uint32_t *, uint32_t *, tEffInfo *, tEffEnvelope *) {}
void ddio_ffjoy_EnableAutoCenter(tDevice, bool) {}
void ddio_ffjoy_SetGain(tDevice, float gain) { Gain = gain; }
bool ddio_ffjoy_IsAutoCentered(tDevice) { return true; }
bool ddio_ffjoy_SupportAutoCenter(tDevice) { return false; }
FORCEPROJECT ddio_ForceLoadProject(std::filesystem::path &, tDevice) { return nullptr; }
void ddio_ForceUnloadProject(FORCEPROJECT) {}
int ddio_CreateForceFromProject(FORCEPROJECT, const char *) { return -1; }
