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

// Not SDL. This declares the few SDL3 functions the engine calls, implemented on top of KallistiOS in
// sdl3_dreamcast.cpp, so the engine's SDL input, sound and network code builds unmodified for the Dreamcast.
// Names and semantics follow SDL3; anything the engine doesn't use is left out.

#pragma once

#include <alloca.h>
#include <cstddef>
#include <cstdint>

using Uint8 = uint8_t;
using Uint32 = uint32_t;

#define SDL_FLT_EPSILON 1.1920928955078125e-07F

// Asserts
[[noreturn]] void DC_AssertFailed(const char *expr, const char *file, int line);
#define SDL_assert(x) ((x) ? (void)0 : DC_AssertFailed(#x, __FILE__, __LINE__))
#define SDL_TriggerBreakpoint() DC_AssertFailed("breakpoint", __FILE__, __LINE__)

// Startup
using SDL_InitFlags = uint32_t;
#define SDL_INIT_AUDIO 0x10u
#define SDL_INIT_VIDEO 0x20u
#define SDL_INIT_JOYSTICK 0x200u
bool SDL_Init(SDL_InitFlags flags);
bool SDL_InitSubSystem(SDL_InitFlags flags);
void SDL_QuitSubSystem(SDL_InitFlags flags);
void SDL_Quit();
const char *SDL_GetError();
void SDL_free(void *mem);
#define SDL_stack_alloc(type, count) (type *)alloca(sizeof(type) * (count))
#define SDL_stack_free(data)

// Paths
char *SDL_GetPrefPath(const char *org, const char *app);
const char *SDL_GetBasePath();

// Windows
struct SDL_Window;
inline bool SDL_SetWindowRelativeMouseMode(SDL_Window *, bool) { return true; }

// Keys. Printable keys are their unshifted ASCII code, the rest are USB scancodes with a flag. The Maple keyboard
// reports USB scancodes as well.
using SDL_Keycode = uint32_t;
#define SDLK_SCANCODE_MASK (1u << 30)
enum : uint32_t {
  SDLK_BACKSPACE = 8,
  SDLK_TAB = 9,
  SDLK_RETURN = 13,
  SDLK_ESCAPE = 27,
  SDLK_SPACE = ' ',
  SDLK_APOSTROPHE = '\'',
  SDLK_COMMA = ',',
  SDLK_MINUS = '-',
  SDLK_PERIOD = '.',
  SDLK_SLASH = '/',
  SDLK_0 = '0', SDLK_1, SDLK_2, SDLK_3, SDLK_4, SDLK_5, SDLK_6, SDLK_7, SDLK_8, SDLK_9,
  SDLK_SEMICOLON = ';',
  SDLK_EQUALS = '=',
  SDLK_LEFTBRACKET = '[',
  SDLK_BACKSLASH = '\\',
  SDLK_RIGHTBRACKET = ']',
  SDLK_GRAVE = '`',
  SDLK_A = 'a',
  SDLK_G = 'g',
  SDLK_Z = 'z',
  SDLK_DELETE = 127,
  SDLK_CAPSLOCK = SDLK_SCANCODE_MASK | 0x39,
  SDLK_F1 = SDLK_SCANCODE_MASK | 0x3a, SDLK_F2, SDLK_F3, SDLK_F4, SDLK_F5, SDLK_F6, SDLK_F7, SDLK_F8, SDLK_F9,
  SDLK_F10, SDLK_F11, SDLK_F12, SDLK_PRINTSCREEN, SDLK_SCROLLLOCK, SDLK_PAUSE, SDLK_INSERT, SDLK_HOME, SDLK_PAGEUP,
  SDLK_END = SDLK_SCANCODE_MASK | 0x4d,
  SDLK_PAGEDOWN, SDLK_RIGHT, SDLK_LEFT, SDLK_DOWN, SDLK_UP, SDLK_NUMLOCKCLEAR, SDLK_KP_DIVIDE, SDLK_KP_MULTIPLY,
  SDLK_KP_MINUS, SDLK_KP_PLUS, SDLK_KP_ENTER, SDLK_KP_1, SDLK_KP_2, SDLK_KP_3, SDLK_KP_4, SDLK_KP_5, SDLK_KP_6,
  SDLK_KP_7, SDLK_KP_8, SDLK_KP_9, SDLK_KP_0, SDLK_KP_PERIOD,
  SDLK_LCTRL = SDLK_SCANCODE_MASK | 0xe0, SDLK_LSHIFT, SDLK_LALT, SDLK_LGUI, SDLK_RCTRL, SDLK_RSHIFT, SDLK_RALT,
  SDLK_RGUI,
};
#define SDL_KMOD_CTRL 0x00c0u
#define SDL_KMOD_ALT 0x0300u

// Events
enum SDL_EventType : uint32_t {
  SDL_EVENT_QUIT = 0x100,
  SDL_EVENT_KEY_DOWN = 0x300,
  SDL_EVENT_KEY_UP,
  SDL_EVENT_MOUSE_MOTION = 0x400,
  SDL_EVENT_MOUSE_BUTTON_DOWN,
  SDL_EVENT_MOUSE_BUTTON_UP,
  SDL_EVENT_MOUSE_WHEEL,
  SDL_EVENT_JOYSTICK_BALL_MOTION = 0x601,
};
// "which" is the player it is for, 0 or 1
struct SDL_KeyboardEvent { uint32_t type; uint32_t which; SDL_Keycode key; uint16_t mod; bool down; bool repeat; };
struct SDL_MouseMotionEvent { uint32_t type; uint32_t which; float xrel, yrel; };
struct SDL_MouseButtonEvent { uint32_t type; uint32_t which; uint8_t button; bool down; };
struct SDL_MouseWheelEvent { uint32_t type; uint32_t which; float x, y; };
struct SDL_JoyBallEvent { uint32_t type; uint32_t which; int16_t xrel, yrel; };
union SDL_Event {
  uint32_t type;
  SDL_KeyboardEvent key;
  SDL_MouseMotionEvent motion;
  SDL_MouseButtonEvent button;
  SDL_MouseWheelEvent wheel;
  SDL_JoyBallEvent jball;
};
bool SDL_PollEvent(SDL_Event *event);

// Joysticks. IDs are the engine's own joystick numbers, because the engine passes those to SDL_OpenJoystick().
struct SDL_Joystick;
using SDL_JoystickID = uint32_t;
#define SDL_HAT_CENTERED 0x00u
#define SDL_HAT_UP 0x01u
#define SDL_HAT_RIGHT 0x02u
#define SDL_HAT_DOWN 0x04u
#define SDL_HAT_LEFT 0x08u
SDL_JoystickID *SDL_GetJoysticks(int *count);
SDL_Joystick *SDL_OpenJoystick(SDL_JoystickID id);
void SDL_CloseJoystick(SDL_Joystick *stick);
const char *SDL_GetJoystickNameForID(SDL_JoystickID id);
int SDL_GetNumJoystickAxes(SDL_Joystick *stick);
int SDL_GetNumJoystickButtons(SDL_Joystick *stick);
int SDL_GetNumJoystickHats(SDL_Joystick *stick);
int16_t SDL_GetJoystickAxis(SDL_Joystick *stick, int axis);
bool SDL_GetJoystickButton(SDL_Joystick *stick, int button);
Uint8 SDL_GetJoystickHat(SDL_Joystick *stick, int hat);

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_thread.h>

// Dreamcast addition: while this returns true, the controller works the menus (stick moves the pointer, A clicks)
// instead of being a joystick. Set by the game.
extern bool (*DC_ControllerDrivesMenus)();

// The joystick, keyboard and mouse are those of this player, 0 or 1. Only those of the first one are ever used in menus.
extern int DC_Current_pad;

// While the screen is split, ports A and C are for the first player and B and D for the second. Whatever is in the two ports
// of a player works together. Otherwise everything is for the first player, except that with a controller in port A or C,
// those in the other two are only for joining as the second player.
extern bool DC_Controllers_by_port;
struct maple_device;
struct maple_device *DC_Controller(int pad, int number); // the controllers of a player from 0 on, or null
bool DC_HasInput(int pad); // whether they have a controller, keyboard or mouse
bool DC_TakeSecondStart(); // whether Start has been pressed on the controller of the second one
