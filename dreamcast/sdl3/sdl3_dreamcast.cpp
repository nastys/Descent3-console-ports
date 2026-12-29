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

// The parts of SDL3 the engine uses, implemented with KallistiOS. See SDL3/SDL.h.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <utility>

#include <sys/stat.h>

#include <arch/arch.h>
#include <arch/irq.h>
#include <arch/stack.h>
#include <dc/maple.h>
#include <arch/timer.h>
#include <dc/maple/controller.h>
#include <dc/maple/keyboard.h>
#include <dc/maple/mouse.h>
#include <dc/sound/aica_comm.h>
#include <dc/sound/sfxmgr.h>
#include <dc/sound/sound.h>
#include <kos/dbglog.h>
#include <dc/g2bus.h>
#include <dc/spu.h>
#include <dc/vblank.h>
#include <kos/mutex.h>
#include <kos/thread.h>

#include <SDL3/SDL.h>

#include "debug.h"
#include "sd_card.h"

bool (*DC_ControllerDrivesMenus)() = nullptr;
bool DC_ControllerIsForMap = false;
int DC_Current_pad = 0;
bool DC_Controllers_by_port = false;

namespace {

constexpr int FIRST_PORTS = 0b0101, SECOND_PORTS = 0b1010, ALL_PORTS = 0b1111; // as bits, port A is the lowest

// The one after the first "number" devices with that function in those ports, or null
maple_device_t *DeviceInPorts(int ports, uint32_t function, int number) {
  for (int port = 0; port < MAPLE_PORT_COUNT; port++) {
    maple_device_t *dev = (ports & (1 << port)) ? maple_enum_dev(port, 0) : nullptr;
    if (dev && (dev->info.functions & function) && number-- == 0)
      return dev;
  }
  return nullptr;
}

// A keyboard or mouse. Until there is a second player, all of them are for the first one.
maple_device_t *Device(int pad, uint32_t function, int number) {
  if (!DC_Controllers_by_port)
    return pad == 0 ? DeviceInPorts(ALL_PORTS, function, number) : nullptr;
  return DeviceInPorts(pad ? SECOND_PORTS : FIRST_PORTS, function, number);
}

} // namespace

maple_device_t *DC_Controller(int pad, int number) {
  // Until there is a second player, those in their ports are only theirs if the first player has another one
  if (!DC_Controllers_by_port && !DeviceInPorts(FIRST_PORTS, MAPLE_FUNC_CONTROLLER, 0))
    return pad == 0 && number == 0 ? DeviceInPorts(ALL_PORTS, MAPLE_FUNC_CONTROLLER, 0) : nullptr;
  return DeviceInPorts(pad ? SECOND_PORTS : FIRST_PORTS, MAPLE_FUNC_CONTROLLER, number);
}

bool DC_HasInput(int pad) {
  return DC_Controller(pad, 0) || Device(pad, MAPLE_FUNC_KEYBOARD, 0) || Device(pad, MAPLE_FUNC_MOUSE, 0);
}

// Menus only show a pointer once there is a mouse that has moved
static bool Mouse_moved = false;
bool DC_MouseInUse() { return Mouse_moved; }

void DC_AssertFailed(const char *expr, const char *file, int line) {
  dbglog(DBG_CRITICAL, "%s:%d: assertion failed: %s\n", file, line, expr);
  arch_stk_trace(1);
  char message[256];
  snprintf(message, sizeof(message), "%s:%d\n%s", file, line, expr);
  Debug_ErrorBox(0, message, "Assertion failed", "");
  DC_Restart();
}

// Startup

bool SDL_Init(SDL_InitFlags) { return true; }
bool SDL_InitSubSystem(SDL_InitFlags) { return true; }
void SDL_QuitSubSystem(SDL_InitFlags) {}
void SDL_Quit() {}
const char *SDL_GetError() { return "unavailable on this system"; }
void SDL_free(void *mem) { free(mem); }

// Paths

char *SDL_GetPrefPath(const char *, const char *) { return strdup(DC_WritableDirectory()); }

const char *SDL_GetBasePath() {
  DC_WritableDirectory(); // makes sure any SD card is mounted
  // Prefer data on the development PC when running through dcload.
  static const char *const candidates[] = {"/pc/descent3/", "/sd/descent3/", "/cd/"};
  for (const char *path : candidates) {
    char hog[64];
    snprintf(hog, sizeof(hog), "%sd3.hog", path);
    if (FILE *f = fopen(hog, "rb")) {
      fclose(f);
      return path;
    }
  }
  return "/cd/";
}

// ---------------------------------------------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------------------------------------------

namespace {

constexpr int QUEUE_SIZE = 128;

SDL_Event Event_queue[QUEUE_SIZE];
unsigned Queue_head = 0, Queue_tail = 0;

void PushEvent(const SDL_Event &e) {
  if (Queue_tail - Queue_head < QUEUE_SIZE)
    Event_queue[Queue_tail++ % QUEUE_SIZE] = e;
}

void PushKey(SDL_Keycode key, bool down, uint16_t mod, int pad = 0) {
  SDL_Event e{};
  e.key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
  e.key.which = pad;
  e.key.key = key;
  e.key.mod = mod;
  e.key.down = down;
  PushEvent(e);
}

void PushMouseButton(uint8_t button, bool down, int pad) {
  SDL_Event e{};
  e.button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
  e.button.which = pad;
  e.button.button = button;
  e.button.down = down;
  PushEvent(e);
}

void PushMotion(float dx, float dy, int pad) {
  if (dx == 0 && dy == 0)
    return;
  SDL_Event e{};
  e.motion.type = SDL_EVENT_MOUSE_MOTION;
  e.motion.which = pad;
  e.motion.xrel = dx;
  e.motion.yrel = dy;
  PushEvent(e);
}

SDL_Keycode KeycodeFromUsb(int usb) {
  if (usb >= 0x04 && usb <= 0x1d)
    return 'a' + (usb - 0x04);
  if (usb >= 0x1e && usb <= 0x26)
    return '1' + (usb - 0x1e);
  switch (usb) {
  case 0x27: return '0';
  case 0x28: return SDLK_RETURN;
  case 0x29: return SDLK_ESCAPE;
  case 0x2a: return SDLK_BACKSPACE;
  case 0x2b: return SDLK_TAB;
  case 0x2c: return SDLK_SPACE;
  case 0x2d: return SDLK_MINUS;
  case 0x2e: return SDLK_EQUALS;
  case 0x2f: return SDLK_LEFTBRACKET;
  case 0x30: return SDLK_RIGHTBRACKET;
  case 0x31: return SDLK_BACKSLASH;
  case 0x33: return SDLK_SEMICOLON;
  case 0x34: return SDLK_APOSTROPHE;
  case 0x35: return SDLK_GRAVE;
  case 0x36: return SDLK_COMMA;
  case 0x37: return SDLK_PERIOD;
  case 0x38: return SDLK_SLASH;
  case 0x4c: return SDLK_DELETE;
  default: return SDLK_SCANCODE_MASK | usb;
  }
}

// What the devices have reported since the last frame. The game looks once per frame, and a quick press can be over before a
// slow one is. A mouse only tells how far it moved since it was last asked.
struct SeenInput {
  uint32_t pad_buttons, mouse_buttons;
  int mouse_x, mouse_y, wheel;
  uint8_t mods;
  bool keys[256];
};
SeenInput Seen[2]; // for each player, changed in an interrupt

template <class T> const T *StateOf(maple_device_t *dev) {
  return dev->valid ? static_cast<const T *>(dev->status) : nullptr;
}

// Runs in an interrupt, 60 times a second
void NoteInput(uint32_t, void *) {
  for (int pad = 0; pad < 2; pad++) {
    SeenInput &seen = Seen[pad];
    for (int n = 0; maple_device_t *dev = DC_Controller(pad, n); n++) {
      if (const auto *state = StateOf<cont_state_t>(dev))
        seen.pad_buttons |= state->buttons;
    }
    for (int n = 0; maple_device_t *dev = Device(pad, MAPLE_FUNC_MOUSE, n); n++) {
      if (!dev->valid)
        continue;
      auto *mouse = static_cast<mouse_state_t *>(dev->status);
      seen.mouse_buttons |= mouse->buttons;
      seen.mouse_x += std::exchange(mouse->dx, 0); // so it isn't counted again if the next answer is late
      seen.mouse_y += std::exchange(mouse->dy, 0);
      seen.wheel += std::exchange(mouse->dz, 0);
    }
    for (int n = 0; maple_device_t *dev = Device(pad, MAPLE_FUNC_KEYBOARD, n); n++) {
      const auto *keyboard = StateOf<kbd_state_t>(dev);
      if (!keyboard)
        continue;
      seen.mods |= keyboard->cond.modifiers.raw;
      for (const auto key : keyboard->cond.keys)
        seen.keys[static_cast<uint8_t>(key)] = true;
    }
  }
}

SeenInput TakeSeenInput(int pad) {
  static const vblhnd_t *const handler = vblank_handler_add(NoteInput, nullptr);
  (void)handler;
  const int irqs = irq_disable();
  const SeenInput seen = std::exchange(Seen[pad], {});
  irq_restore(irqs);
  return seen;
}

void PollKeyboard(int pad, const SeenInput &seen) {
  static bool was_down_of[2][0x68];
  static uint8_t old_mods_of[2];
  bool(&was_down)[0x68] = was_down_of[pad];
  uint8_t &old_mods = old_mods_of[pad];

  uint8_t mods = seen.mods;
  bool keys[0x68];
  std::copy_n(seen.keys, std::size(keys), keys);
  for (int n = 0; maple_device_t *dev = Device(pad, MAPLE_FUNC_KEYBOARD, n); n++) {
    const kbd_state_t *state = kbd_get_state(dev);
    if (!state)
      continue;
    mods |= state->cond.modifiers.raw;
    for (size_t key = 0; key < std::size(keys); key++)
      keys[key] |= state->key_states[key].is_down;
  }
  const uint16_t sdl_mods = ((mods & 0x11) ? SDL_KMOD_CTRL : 0) | ((mods & 0x44) ? SDL_KMOD_ALT : 0);
  // The modifier bits are in the same order as the USB scancodes from 0xe0.
  for (int i = 0; i < 8; i++) {
    if ((mods ^ old_mods) & (1 << i))
      PushKey(SDLK_LCTRL + i, mods & (1 << i), sdl_mods, pad);
  }
  old_mods = mods;

  for (int key = 0x04; key < 0x68; key++) {
    if (keys[key] != was_down[key]) {
      was_down[key] = keys[key];
      PushKey(KeycodeFromUsb(key), keys[key], sdl_mods, pad);
    }
  }
}

void PollMouse(int pad, const SeenInput &seen) {
  static uint32_t old_buttons_of[2];
  uint32_t &old_buttons = old_buttons_of[pad];
  uint32_t buttons = seen.mouse_buttons;
  for (int n = 0; maple_device_t *dev = Device(pad, MAPLE_FUNC_MOUSE, n); n++) {
    if (const auto *state = StateOf<mouse_state_t>(dev))
      buttons |= state->buttons;
  }
  if (pad == 0)
    Mouse_moved = Mouse_moved || seen.mouse_x || seen.mouse_y;
  PushMotion(seen.mouse_x, seen.mouse_y, pad);
  if (seen.wheel) {
    SDL_Event e{};
    e.wheel.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.which = pad;
    e.wheel.y = -seen.wheel;
    PushEvent(e);
  }
  const struct { uint32_t mask; uint8_t button; } map[] = {
      {MOUSE_LEFTBUTTON, 1}, {MOUSE_RIGHTBUTTON, 2}, {MOUSE_MIDDLEBUTTON, 3}, {MOUSE_SIDEBUTTON, 4}};
  for (const auto &m : map) {
    if ((buttons ^ old_buttons) & m.mask)
      PushMouseButton(m.button, buttons & m.mask, pad);
  }
  old_buttons = buttons;
}

// All controllers of a player as one. Of two sticks, the one that is held further counts.
cont_state_t CombinePads(int pad) {
  cont_state_t all = {};
  const auto further = [](int a, int b) { return std::abs(a) >= std::abs(b) ? a : b; };
  for (int n = 0; maple_device_t *dev = DC_Controller(pad, n); n++) {
    const auto *state = static_cast<const cont_state_t *>(maple_dev_status(dev));
    if (!state)
      continue;
    all.buttons |= state->buttons;
    all.ltrig = std::max(all.ltrig, state->ltrig);
    all.rtrig = std::max(all.rtrig, state->rtrig);
    all.joyx = further(all.joyx, state->joyx);
    all.joyy = further(all.joyy, state->joyy);
    all.joy2x = further(all.joy2x, state->joy2x);
    all.joy2y = further(all.joy2y, state->joy2y);
  }
  return all;
}

cont_state_t Pads[2]; // for each player, since the last frame. The game asks for each button on its own.

bool PadDrivesMenus() { return DC_ControllerDrivesMenus && DC_ControllerDrivesMenus(); }

// Holding Y gives the other buttons a second meaning, like Select did in the PlayStation games.
// Those are joystick buttons of their own. Y itself counts as a button when it's tapped, and another when it's held.
struct {
  uint32_t plain, with_y, ignored; // the buttons which are down
  bool y_down, y_used;
  uint64_t y_time, tap_end;
  bool trigger_down[2], trigger_used[2]; // left and right
  int views; // whose triggers have been pressed with Y and not been asked for yet, as bits
} Combos[2]; // for each player
constexpr uint32_t COMBO_BUTTONS = CONT_A | CONT_B | CONT_X | CONT_DPAD_LEFT | CONT_DPAD_RIGHT | CONT_DPAD_UP | CONT_DPAD_DOWN;
constexpr int TAP_MS = 250;

void PollCombos(int pad, uint32_t buttons, const int (&triggers)[2], bool menus) {
  auto &combo = Combos[pad];
  const uint64_t now = timer_ms_gettime64();
  const bool y = buttons & CONT_Y;
  if (y && !combo.y_down) {
    combo.y_time = now;
    combo.y_used = false;
  } else if (!y && combo.y_down && !combo.y_used && !menus && now - combo.y_time < TAP_MS) {
    combo.tap_end = now + 120;
  }
  combo.y_down = y;
  // With Y, the triggers change the small views, and don't move the ship until they are released
  for (int i = 0; i < 2; i++) {
    const bool down = triggers[i] > (combo.trigger_down[i] ? 32 : 64);
    if (down && !combo.trigger_down[i] && y && !menus) {
      combo.y_used = combo.trigger_used[i] = true;
      combo.views |= 1 << i;
    } else if (!down) {
      combo.trigger_used[i] = false;
    }
    combo.trigger_down[i] = down;
  }
  if (menus) {
    // What is still held on leaving a menu does nothing until it's released
    combo.y_used = true;
    combo.tap_end = 0;
    combo.plain = combo.with_y = 0;
    combo.ignored = buttons;
    return;
  }
  // A button keeps the meaning which it had when it was pressed
  combo.ignored &= buttons;
  const uint32_t down = buttons & ~combo.ignored;
  const uint32_t pressed = down & ~(combo.plain | combo.with_y);
  combo.plain &= down;
  combo.with_y &= down;
  if (y && (pressed & (COMBO_BUTTONS | CONT_START)))
    combo.y_used = true;
  (y ? combo.with_y : combo.plain) |= pressed & COMBO_BUTTONS;
  combo.plain |= pressed & ~COMBO_BUTTONS;
}

// The direction in which the stick is held, as a D-pad button. It has to go most of the way, and come back most of it.
uint32_t StickAsPad(int x, int y) {
  static uint32_t direction = 0;
  const int limit = direction ? 40 : 80;
  if (std::max(std::abs(x), std::abs(y)) < limit)
    return direction = 0;
  if (!direction) {
    if (std::abs(x) > std::abs(y))
      direction = x < 0 ? CONT_DPAD_LEFT : CONT_DPAD_RIGHT;
    else
      direction = y < 0 ? CONT_DPAD_UP : CONT_DPAD_DOWN;
  }
  return direction;
}

bool Chosen_with_start = false;

// In menus, Start only counts once it is released, and only if nothing else was pressed with it, as holding it gives the
// button that chooses something another meaning. Returns the buttons with that applied.
uint32_t FilterStart(uint32_t buttons, bool menus, bool start_sent) {
  static uint32_t old_buttons = 0;
  static bool waiting = false, used = false;
  const uint32_t pressed = buttons & ~old_buttons;
  old_buttons = buttons;
  if (pressed & (CONT_A | CONT_X))
    Chosen_with_start = menus && (buttons & CONT_START);
  if ((pressed & CONT_START) && menus && !start_sent) {
    waiting = true;
    used = false;
  }
  if (!waiting)
    return buttons;
  if (buttons & ~CONT_START)
    used = true;
  if (buttons & CONT_START)
    return buttons & ~CONT_START;
  waiting = false;
  return menus && !used ? buttons | CONT_START : buttons;
}

// Lets the controllers of the first player work the menus, which are made for a mouse and keyboard. The stick does what the D-pad does.
void PollMenuPad(const SeenInput &seen) {
  static uint32_t held = 0; // buttons for which a press has been sent
  const cont_state_t &state = Pads[0];
  const bool menus = PadDrivesMenus();
  const uint32_t buttons = FilterStart(seen.pad_buttons | state.buttons, menus, held & CONT_START);
  const int triggers[2] = {state.ltrig, state.rtrig};
  PollCombos(0, buttons, triggers, menus);

  // With Y, Start opens the menu of the Guide-Bot
  static bool guide_bot = false;
  if ((buttons & CONT_START) && !(held & CONT_START) && !menus && (buttons & CONT_Y)) {
    held |= CONT_START;
    guide_bot = true;
    PushKey(SDLK_F4, true, 0);
  } else if (guide_bot && !(buttons & CONT_START)) {
    held &= ~CONT_START;
    guide_bot = false;
    PushKey(SDLK_F4, false, 0);
  }

  // The map is flown through like the level, so there the D-pad and stick aren't keys
  uint32_t menu_buttons = buttons;
  if (DC_ControllerIsForMap)
    menu_buttons &= ~(CONT_DPAD_UP | CONT_DPAD_DOWN | CONT_DPAD_LEFT | CONT_DPAD_RIGHT);
  else
    menu_buttons |= StickAsPad(state.joyx, state.joyy);

  static const struct { uint32_t mask; SDL_Keycode key, map_key; } keys[] = {
      {CONT_DPAD_UP, SDLK_UP, 0},       {CONT_DPAD_DOWN, SDLK_DOWN, 0},   {CONT_DPAD_LEFT, SDLK_LEFT, 0},
      {CONT_DPAD_RIGHT, SDLK_RIGHT, 0}, {CONT_B, SDLK_ESCAPE, SDLK_ESCAPE}, {CONT_START, SDLK_ESCAPE, SDLK_ESCAPE},
      {CONT_A, SDLK_RETURN, SDLK_F1},   {CONT_X, SDLK_RETURN, SDLK_F2},   {CONT_Y, SDLK_TAB, SDLK_TAB}};
  static SDL_Keycode sent[std::size(keys)]; // what to release
  for (size_t i = 0; i < std::size(keys); i++) {
    // Start always opens the menu. The rest are only keys while in one, but releases always have to get through.
    const uint32_t mask = keys[i].mask;
    const bool down = (menu_buttons & mask) && (menus || (held & mask) || mask == CONT_START);
    if (down != !!(held & mask)) {
      held ^= mask;
      if (down)
        sent[i] = DC_ControllerIsForMap ? keys[i].map_key : keys[i].key;
      PushKey(sent[i], down, 0);
    }
  }

  // The triggers go through long lists
  static bool page_down[2] = {};
  for (int i = 0; i < 2; i++) {
    const bool down = triggers[i] > (page_down[i] ? 32 : 64) && ((menus && !DC_ControllerIsForMap) || page_down[i]);
    if (down != page_down[i]) {
      page_down[i] = down;
      PushKey(i == 0 ? SDLK_PAGEUP : SDLK_PAGEDOWN, down, 0);
    }
  }
}

bool Second_start = false;

void PollSecondPad(const SeenInput &seen) {
  const cont_state_t &state = Pads[1];
  const uint32_t buttons = seen.pad_buttons | state.buttons;
  static bool was_down = false;
  const bool down = buttons & CONT_START;
  Second_start = Second_start || (down && !was_down);
  was_down = down;
  PollCombos(1, buttons, {state.ltrig, state.rtrig}, false);
}

} // namespace

bool DC_TakeSecondStart() { return std::exchange(Second_start, false); }

bool DC_ChosenWithStart() { return Chosen_with_start; }

int DC_TakeViewButtons() { return std::exchange(Combos[0].views, 0); }

bool SDL_PollEvent(SDL_Event *event) {
  static bool polled = false;
  if (Queue_head == Queue_tail) {
    // The engine drains the queue once per frame, so read the devices once each time it does.
    if (polled) {
      polled = false;
      return false;
    }
    polled = true;
    for (int pad = 0; pad < 2; pad++) {
      const SeenInput seen = TakeSeenInput(pad);
      Pads[pad] = CombinePads(pad);
      PollKeyboard(pad, seen);
      PollMouse(pad, seen);
      if (pad == 0)
        PollMenuPad(seen);
      else
        PollSecondPad(seen);
    }
    if (Queue_head == Queue_tail) {
      polled = false;
      return false;
    }
  }
  *event = Event_queue[Queue_head++ % QUEUE_SIZE];
  return true;
}

// Joysticks. Six axes: stick X/Y, triggers combined, second stick X/Y, unused. The D-pad is the hat.

// The game only gets one, which is the controllers of whoever is being played as.

struct SDL_Joystick {};
static SDL_Joystick Joystick;

SDL_JoystickID *SDL_GetJoysticks(int *count) {
  *count = maple_enum_type(0, MAPLE_FUNC_CONTROLLER) ? 1 : 0;
  return static_cast<SDL_JoystickID *>(calloc(2, sizeof(SDL_JoystickID)));
}

SDL_Joystick *SDL_OpenJoystick(SDL_JoystickID) { return &Joystick; }
void SDL_CloseJoystick(SDL_Joystick *) {}
const char *SDL_GetJoystickNameForID(SDL_JoystickID) { return "Dreamcast Controller"; }
int SDL_GetNumJoystickAxes(SDL_Joystick *) { return 5; }
int SDL_GetNumJoystickButtons(SDL_Joystick *) { return 17; }
int SDL_GetNumJoystickHats(SDL_Joystick *) { return 1; }

int16_t SDL_GetJoystickAxis(SDL_Joystick *, int axis) {
  const cont_state_t &s = Pads[DC_Current_pad];
  const auto &combo = Combos[DC_Current_pad];
  if (DC_Current_pad == 0 && PadDrivesMenus())
    return 0;
  const int ltrig = combo.trigger_used[0] ? 0 : s.ltrig;
  const int rtrig = combo.trigger_used[1] ? 0 : s.rtrig;
  int v = 0;
  switch (axis) {
  case 0: v = s.joyx * 256; break;
  case 1: v = s.joyy * 256; break;
  case 2: v = (ltrig - rtrig) * 128; break;
  case 3: v = s.joy2x * 256; break;
  case 4: v = s.joy2y * 256; break;
  }
  return std::clamp(v, -32768, 32767);
}

bool SDL_GetJoystickButton(SDL_Joystick *, int button) {
  static const uint32_t masks[] = {CONT_A, CONT_B, CONT_X, CONT_Y, CONT_C, CONT_Z, CONT_D};
  const cont_state_t &s = Pads[DC_Current_pad];
  const auto &combo = Combos[DC_Current_pad];
  if (DC_Current_pad == 0 && PadDrivesMenus())
    return false;
  // Y with these, and then Y held
  static const uint32_t with_y[] = {CONT_A,          CONT_B,        CONT_X,        CONT_DPAD_LEFT,
                                    CONT_DPAD_RIGHT, CONT_DPAD_UP, CONT_DPAD_DOWN};
  const uint64_t now = timer_ms_gettime64();
  if ((button == 7 || button == 8) && combo.trigger_used[button - 7])
    return false;
  if (button == 3)
    return now < combo.tap_end;
  if (button < 7)
    return combo.plain & masks[button];
  if (button >= 9 && button < 16)
    return combo.with_y & with_y[button - 9];
  if (button == 16)
    return combo.y_down && now - combo.y_time >= TAP_MS;
  // The triggers are buttons too, for firing
  return button == 7 ? s.ltrig > 64 : button == 8 ? s.rtrig > 64 : false;
}

Uint8 SDL_GetJoystickHat(SDL_Joystick *, int) {
  const cont_state_t &s = Pads[DC_Current_pad];
  const auto &combo = Combos[DC_Current_pad];
  if (DC_Current_pad == 0 && PadDrivesMenus())
    return SDL_HAT_CENTERED;
  const uint32_t buttons = (DC_Current_pad == 1 || !DC_ControllerIsForMap) ? combo.plain : s.buttons;
  return ((buttons & CONT_DPAD_UP) ? SDL_HAT_UP : 0) | ((buttons & CONT_DPAD_RIGHT) ? SDL_HAT_RIGHT : 0) |
         ((buttons & CONT_DPAD_DOWN) ? SDL_HAT_DOWN : 0) | ((buttons & CONT_DPAD_LEFT) ? SDL_HAT_LEFT : 0);
}

// ---------------------------------------------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------------------------------------------

// Every SDL stream is a pair of looping AICA channels fed by one thread. The FIFO holds converted 16-bit samples.
struct SDL_AudioStream {
  bool open;
  bool playing;
  uint32_t buffers; // in sound memory
  int channel[2];
  int next_half; // of the buffers, to replace
  int volume;
  SDL_AudioSpec spec;
  SDL_AudioStreamCallback callback;
  void *userdata;
  uint8_t *fifo;
  size_t fifo_size, fifo_read, fifo_used;
};

namespace {

constexpr int MAX_AUDIO_STREAMS = 2; // the game's mixer, and movies
constexpr int AICA_BUFFER = 16384;   // bytes per channel, or 0.37 s. Half of it is replaced at a time.
// At the end of a loop the AICA also reads the sample after the buffer. The streams of KallistiOS have other data there,
// which makes a click each time around, so these have a copy of the first samples.
constexpr int GUARD = 32;
constexpr size_t CALLBACK_FIFO = 32 * 1024;
constexpr size_t PUSH_FIFO = 256 * 1024; // movies start with a second in the queue, which is 176 KB

SDL_AudioStream Streams[MAX_AUDIO_STREAMS];
mutex_t Audio_mutex = RECURSIVE_MUTEX_INITIALIZER;
kthread_t *Audio_thread = nullptr;
int Stream_channels[MAX_AUDIO_STREAMS][2];

struct AudioLock {
  AudioLock() { mutex_lock(&Audio_mutex); }
  ~AudioLock() { mutex_unlock(&Audio_mutex); }
};

// The engine calls these with the device, so device IDs are stream numbers plus one.
SDL_AudioStream *StreamFromDevice(SDL_AudioDeviceID id) {
  return id >= 1 && id <= MAX_AUDIO_STREAMS && Streams[id - 1].open ? &Streams[id - 1] : nullptr;
}

// Copies what is next in the FIFO to one half of the buffers in sound memory, or silence if it runs dry. The processor does
// it, as DMA depends on interrupts, and the store queues are locked by the renderer for most of a frame.
void FillHalf(SDL_AudioStream &s, int half) {
  const bool stereo = s.spec.channels == 2;
  const size_t wanted = AICA_BUFFER / 2 * (stereo ? 2 : 1);
  const uint32_t left = (s.buffers + half * AICA_BUFFER / 2) | SPU_RAM_UNCACHED_BASE;
  const uint32_t right = left + AICA_BUFFER + GUARD;
  // The callback mixes on the stack, so ask for a piece at a time
  for (size_t done = 0; done < wanted;) {
    constexpr size_t PIECE = 256;
    if (s.callback && s.fifo_used < PIECE) {
      const size_t more = std::min<size_t>(wanted - done, 8192) - s.fifo_used;
      s.callback(s.userdata, &s, more, more);
    }
    uint32_t in[PIECE / 4] = {};
    const size_t have = std::min(s.fifo_used, PIECE);
    const size_t first = std::min(have, s.fifo_size - s.fifo_read);
    memcpy(in, s.fifo + s.fifo_read, first);
    memcpy(reinterpret_cast<uint8_t *>(in) + first, s.fifo, have - first);
    s.fifo_read = (s.fifo_read + have) % s.fifo_size;
    s.fifo_used -= have;

    // At the start, also write what comes next after the end of the buffer
    const bool guard = half == 0 && done == 0;
    if (stereo) {
      uint32_t l[PIECE / 8], r[PIECE / 8];
      for (size_t i = 0; i < PIECE / 8; i++) {
        l[i] = (in[2 * i] & 0xFFFF) | in[2 * i + 1] << 16;
        r[i] = in[2 * i] >> 16 | (in[2 * i + 1] & 0xFFFF0000);
      }
      g2_write_block_32(l, left + done / 2, PIECE / 8);
      g2_write_block_32(r, right + done / 2, PIECE / 8);
      if (guard) {
        g2_write_block_32(l, left + AICA_BUFFER, GUARD / 4);
        g2_write_block_32(r, right + AICA_BUFFER, GUARD / 4);
      }
    } else {
      g2_write_block_32(in, left + done, PIECE / 4);
      if (guard)
        g2_write_block_32(in, left + AICA_BUFFER, GUARD / 4);
    }
    done += PIECE;
  }
}

void SendChannel(int channel, uint32_t command, SDL_AudioStream &s, bool right) {
  AICA_CMDSTR_CHANNEL(packet, cmd, chan);
  memset(packet, 0, sizeof(packet));
  cmd->cmd = AICA_CMD_CHAN;
  cmd->size = AICA_CMDSTR_CHANNEL_SIZE;
  cmd->cmd_id = channel;
  chan->cmd = command;
  chan->base = s.buffers + (right ? AICA_BUFFER + GUARD : 0);
  chan->type = AICA_SM_16BIT;
  chan->length = AICA_BUFFER / 2;
  chan->loop = 1;
  chan->loopend = AICA_BUFFER / 2;
  chan->freq = s.spec.freq;
  chan->vol = s.volume;
  chan->pan = s.spec.channels == 2 ? (right ? 255 : 0) : 128;
  snd_sh4_to_aica(packet, cmd->size);
}

void StartStream(SDL_AudioStream &s) {
  FillHalf(s, 0);
  FillHalf(s, 1);
  s.next_half = 0;
  uint32_t both = 1u << s.channel[0];
  snd_sh4_to_aica_stop();
  SendChannel(s.channel[0], AICA_CH_CMD_START | AICA_CH_START_DELAY, s, false);
  if (s.spec.channels == 2) {
    SendChannel(s.channel[1], AICA_CH_CMD_START | AICA_CH_START_DELAY, s, true);
    both |= 1u << s.channel[1];
  }
  SendChannel(both, AICA_CH_CMD_START | AICA_CH_START_SYNC, s, false); // here the channel is a set of them
  snd_sh4_to_aica_start();
}

void StopStream(SDL_AudioStream &s) {
  for (int channel : s.channel)
    SendChannel(channel, AICA_CH_CMD_STOP, s, false);
}

void *AudioThread(void *) {
  for (;;) {
    {
      AudioLock lock;
      for (auto &s : Streams) {
        // Replace each half once the other one is playing
        if (s.open && s.playing && (snd_get_pos(s.channel[0]) >= AICA_BUFFER / 4) != (s.next_half == 1)) {
          FillHalf(s, s.next_half);
          s.next_half ^= 1;
        }
      }
    }
    thd_sleep(20);
  }
  return nullptr;
}

} // namespace

SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID, const SDL_AudioSpec *spec,
                                           SDL_AudioStreamCallback callback, void *userdata) {
  AudioLock lock;
  if (!Audio_thread) {
    if (snd_init() < 0)
      return nullptr;
    // Starting two channels together only works for the first 32, so take them before the sound effects do
    for (auto &pair : Stream_channels) {
      for (int &channel : pair)
        channel = snd_sfx_chn_alloc();
    }
    spu_cdda_volume(0, 0); // there is no CD audio, and drive replacements can add noise to it
    Audio_thread = thd_create(true, AudioThread, nullptr);
    if (!Audio_thread)
      return nullptr;
    thd_set_label(Audio_thread, "audio");
    thd_set_prio(Audio_thread, PRIO_DEFAULT - 2); // ahead of the game, as it has deadlines
  }
  for (auto &s : Streams) {
    if (s.open)
      continue;
    s = SDL_AudioStream{};
    s.fifo_size = callback ? CALLBACK_FIFO : PUSH_FIFO;
    s.fifo = static_cast<uint8_t *>(malloc(s.fifo_size));
    s.buffers = s.fifo ? snd_mem_malloc(2 * (AICA_BUFFER + GUARD)) : 0;
    if (!s.buffers) {
      free(s.fifo);
      return nullptr;
    }
    std::copy_n(Stream_channels[&s - Streams], 2, s.channel);
    s.volume = 255;
    s.spec = *spec;
    s.callback = callback;
    s.userdata = userdata;
    s.open = true;
    return &s;
  }
  return nullptr;
}

SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream) { return stream ? stream - Streams + 1 : 0; }

void SDL_CloseAudioDevice(SDL_AudioDeviceID device) {
  AudioLock lock;
  if (SDL_AudioStream *s = StreamFromDevice(device)) {
    StopStream(*s);
    snd_mem_free(s->buffers);
    free(s->fifo);
    *s = SDL_AudioStream{};
  }
}

bool SDL_ResumeAudioDevice(SDL_AudioDeviceID device) {
  AudioLock lock;
  SDL_AudioStream *s = StreamFromDevice(device);
  if (!s)
    return false;
  if (!s->playing) {
    s->playing = true;
    StartStream(*s);
  }
  return true;
}

bool SDL_PauseAudioDevice(SDL_AudioDeviceID device) {
  AudioLock lock;
  SDL_AudioStream *s = StreamFromDevice(device);
  if (!s)
    return false;
  if (s->playing) {
    s->playing = false;
    StopStream(*s);
  }
  return true;
}

bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *buf, int len) {
  AudioLock lock;
  if (!stream || !stream->open || len < 0)
    return false;
  auto put = [stream](uint8_t byte) {
    stream->fifo[(stream->fifo_read + stream->fifo_used++) % stream->fifo_size] = byte;
  };
  const auto *src = static_cast<const uint8_t *>(buf);
  const size_t space = stream->fifo_size - stream->fifo_used;
  if (stream->spec.format == SDL_AUDIO_U8) {
    const size_t samples = std::min<size_t>(len, space / 2);
    for (size_t i = 0; i < samples; i++) {
      put(0);
      put(src[i] ^ 0x80);
    }
    return samples == static_cast<size_t>(len);
  }
  const size_t bytes = std::min<size_t>(len, space);
  const size_t write = (stream->fifo_read + stream->fifo_used) % stream->fifo_size;
  const size_t first = std::min(bytes, stream->fifo_size - write);
  memcpy(stream->fifo + write, src, first);
  memcpy(stream->fifo, src + first, bytes - first);
  stream->fifo_used += bytes;
  return bytes == static_cast<size_t>(len);
}

bool SDL_SetAudioStreamGain(SDL_AudioStream *stream, float gain) {
  AudioLock lock;
  if (!stream || !stream->open)
    return false;
  stream->volume = std::clamp(static_cast<int>(gain * 255.0f), 0, 255);
  for (int channel : stream->channel)
    SendChannel(channel, AICA_CH_CMD_UPDATE | AICA_CH_UPDATE_SET_VOL, *stream, false);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------------------------------------------

struct SDL_Thread {
  kthread_t *thread;
  SDL_ThreadFunction fn;
  void *data;
  int status;
};

SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data) {
  auto *t = new SDL_Thread{nullptr, fn, data, 0};
  t->thread = thd_create(
      false,
      [](void *arg) -> void * {
        auto *self = static_cast<SDL_Thread *>(arg);
        self->status = self->fn(self->data);
        return nullptr;
      },
      t);
  if (!t->thread) {
    delete t;
    return nullptr;
  }
  thd_set_label(t->thread, name);
  return t;
}

void SDL_WaitThread(SDL_Thread *thread, int *status) {
  if (!thread)
    return;
  thd_join(thread->thread, nullptr);
  if (status)
    *status = thread->status;
  delete thread;
}
