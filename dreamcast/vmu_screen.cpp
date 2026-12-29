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

#include "split_screen.h"
#include "vmu_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <strings.h>

#include <arch/timer.h>
#include <dc/maple.h>
#include <dc/maple/vmu.h>
#include <dc/vmu_fb.h>

#include <SDL3/SDL.h>

#include "game.h"
#include "gamesequence.h"
#include "player.h"
#include "ship.h"
#include "weapon.h"

namespace {

constexpr int UPDATE_MS = 250;
constexpr int REPEAT_MS = 3000; // sent again even if it's the same, for a VMU which has just been plugged in

void Fill(vmufb_t &fb, int x, int y, int w, int h) {
  uint8_t ones[VMU_SCREEN_WIDTH * 2 / 8];
  memset(ones, 0xFF, sizeof(ones));
  vmufb_paint_area(&fb, x, y, w, h, ones); // up to two full lines
}

// Pictures have a string for each line, with '#' for a dark pixel
template <size_t N> void Draw(vmufb_t &fb, int x, int y, const char *const (&picture)[N]) {
  for (size_t i = 0; i < N; i++) {
    for (int j = 0; picture[i][j]; j++) {
      if (picture[i][j] == '#')
        Fill(fb, x + j, y + i, 1, 1);
    }
  }
}

// The main menu: the name in front of the sun, whose edge glows, and stars
constexpr const char *Menu[VMU_SCREEN_HEIGHT] = {
    ".#.#...#.............#.###..##.#.#.#.###########", "#.#.......#.#............#...####.##############",
    "#.......#.#.##.#.#........##..##.#.###.#########", "..........................................#.....",
    "####..#####..####..####.#####.##..#.#####.####..", "##..#.##....##....##....##....###.#...##..##....",
    "##..#.####...###..##....####..##.##...##..####..", "##..#.##.......##.##....##....##..#...##..#.....",
    "####..#####.####...####.#####.##..#...##..######", "..........................................######",
    ".##..#.#.#.#.#.#.#..#.#......#.#..##.#.#########", "#.#...#.##.##.#.#...#.........#.#.#.############",
    "#.#....#.##.#####...#.#...#...#.#.##.#.#.#######", ".#.#...##.#.#.#.##...#.##....#.#...##.##########",
    "###.##..#.##.#.#.#..#.#.#.#..#..#..#.#.###.#####", "..##.....#..#.#.....#.#.#..##.#....#############",
    "#.#.###.#.#......#.#.#.#..#.##.##..#.#.#.#######", "#.###.##.#.###.#.#.###....##.#.#...##.##########",
    "##.#.#.#.##.#.#.#.#..#.....#.#.#...#.#.###.#####", "#.#####.##.#.#.#.#.#......#.#.#.#.#.############",
    "##.#.#.#.#.#.#..#.#..........#.#..##.#.#.#######", "#.###.###...#.....................###.##########",
    "##.#.#.#.#.#......................##.#.#########", ".##.##.#.........................##.##########.#",
    "#.##.##.......##.#.....#.........#.#.#.#.#######", "#.#.#.#......#..#..#.#..#.......#.##############",
    "####.#......#.#...#.#.#.#.......##.#.#.#########", ".#..#..........#..#.#.##.#.#...#################",
    "......#.......#..#.#.#..#......#.#.#.######.####", "..##.#..#..#....#.#.#.#.......###.##############",
    ".#.##.#..##..#.#.#.#.....#...#.#.#.#############", "..#.#..#.......#..#.#..#....#################.##",
};

// The status looks like the shield gauge in the cockpit of the first Descent, with letters in the style of its numbers
constexpr int LINE_H = 5;
constexpr const char *Letters[26][LINE_H] = {
    {"###.", "#..#", "####", "#..#", "#..#"},      // A
    {"###.", "#..#", "###.", "#..#", "###."},      // B
    {"####", "#...", "#...", "#...", ".###"},      // C
    {"###.", "#..#", "#..#", "#..#", "###."},      // D
    {"###", "#..", "##.", "#..", "###"},           // E
    {"###", "#..", "##.", "#..", "#.."},           // F
    {"####", "#...", "#.##", "#..#", ".###"},      // G
    {"#..#", "#..#", "####", "#..#", "#..#"},      // H
    {"#", "#", "#", "#", "#"},                     // I
    {"..#", "..#", "..#", "#.#", ".##"},           // J
    {"#..#", "#.#.", "##..", "#.#.", "#..#"},      // K
    {"#..", "#..", "#..", "#..", "###"},           // L
    {"#...#", "##.##", "#.#.#", "#...#", "#...#"}, // M
    {"#..#", "##.#", "#.##", "#..#", "#..#"},      // N
    {"###.", "#..#", "#..#", "#..#", ".###"},      // O
    {"###.", "#..#", "###.", "#...", "#..."},      // P
    {"###.", "#..#", "#..#", "#.#.", ".#.#"},      // Q
    {"###.", "#..#", "###.", "#.#.", "#..#"},      // R
    {"####", "#...", ".##.", "...#", "####"},      // S
    {"###", ".#.", ".#.", ".#.", ".#."},           // T
    {"#..#", "#..#", "#..#", "#..#", ".###"},      // U
    {"#...#", "#...#", ".#.#.", ".#.#.", "..#.."}, // V
    {"#...#", "#...#", "#.#.#", "##.##", "#...#"}, // W
    {"#..#", "#..#", ".##.", "#..#", "#..#"},      // X
    {"#.#", "#.#", ".#.", ".#.", ".#."},           // Y
    {"####", "..#.", ".#..", "#...", "####"},      // Z
};
constexpr const char *Digits[10][LINE_H] = {
    {"###.", "#..#", "#..#", "#..#", ".###"}, {"##", ".#", ".#", ".#", ".#"},
    {"###.", "...#", ".##.", "#...", "####"}, {"###.", "...#", ".##.", "...#", "###."},
    {"#..#", "#..#", "####", "...#", "...#"}, {"####", "#...", "###.", "...#", "###."},
    {"###.", "#...", "###.", "#..#", ".###"}, {"####", "...#", "..#.", "..#.", "..#."},
    {".##.", "#..#", ".##.", "#..#", ".##."}, {"###.", "#..#", ".###", "...#", ".###"},
};

// Prints capital letters and digits, or only measures them without a picture. Returns the width.
int Write(vmufb_t *fb, int x, int y, const char *text) {
  const int start = x;
  for (; *text; text++) {
    if (*text == ' ') {
      x += 3;
      continue;
    }
    const auto &picture = *text >= '0' && *text <= '9' ? Digits[*text - '0'] : Letters[*text - 'A'];
    if (fb)
      Draw(*fb, x, y, picture);
    x += strlen(picture[0]) + 1;
  }
  return std::max(x - start - 1, 0);
}

void WriteRight(vmufb_t &fb, int right, int y, const char *text) { Write(&fb, right - Write(nullptr, 0, 0, text), y, text); }

// The ring of the gauge. The part with 'o' is lit by the shields.
constexpr int RING_W = 22, RING_H = 20;
constexpr const char *Ring[RING_H] = {
    "......##########......", "..####oooooooooo####..", ".##oooo........oooo##.", "##oo..............oo##",
    "#oo................oo#", "#o..................o#", "#o..................o#", "#o..................o#",
    "#o..................o#", "#o..................o#", "#o..................o#", "#o..................o#",
    "#o..................o#", "#o..................o#", "#o..................o#", "##o................o##",
    ".#oo..............oo#.", ".##ooo..........ooo##.", "..###oooooooooooo###..", "....##############....",
};

// The Pyro from behind, as in the first Descent, and the other ships from above, as in their cockpits
constexpr const char *Pyro[] = {
    "................", "......####......", ".....######.....", "#...########...#", "#...########...#",
    "#...###..###...#", "##..##....##..##", "##..##....##..##", "###.##.##.##.###", ".##############.",
    ".##############.", "..############..", "..############..", "...#.##..##.#...", ".....##..##.....",
};
constexpr const char *Phoenix[] = {
    "................", ".....#....#.....", "....##....##....", "...###....###...", "..####....####..",
    "..#####..#####..", ".######..######.", ".#####.##.#####.", "..####.##.####..", "#..###.##.###..#",
    "#..##.####.##..#", "##.##.#..#.##.##", "#####.#..#.#####", "#####.#..#.#####", "....###..###....",
};
constexpr const char *Magnum[] = {
    "................", ".......##.......", "......####......", "......#..#......", ".....##..##.....",
    "....###..###....", "....########....", "..####.##.####..", ".#####.##.#####.", ".####.####.####.",
    ".###.#.##.#.###.", ".###.#.##.#.###.", ".####.####.####.", "...##########...", "....########....",
};

// Narrow digits for the numbers beside the ring
constexpr const char *Small_digits[10][LINE_H] = {
    {"###", "#.#", "#.#", "#.#", "###"}, {"#", "#", "#", "#", "#"},           {"###", "..#", "###", "#..", "###"},
    {"###", "..#", ".##", "..#", "###"}, {"#.#", "#.#", "###", "..#", "..#"}, {"###", "#..", "###", "..#", "###"},
    {"###", "#..", "###", "#.#", "###"}, {"###", "..#", "..#", "..#", "..#"}, {"###", "#.#", "###", "#.#", "###"},
    {"###", "#.#", "###", "..#", "###"},
};
constexpr const char *Half_zero[LINE_H] = {"##", ".#", ".#", ".#", "##"}; // for 100 and 200, which wouldn't fit
constexpr const char *Energy_sign[LINE_H] = {"###", "#..", "###", "#..", "###"};
constexpr const char *Shield_sign[LINE_H] = {".##", "#..", ".#.", "..#", "##."}; // not like a 5

// Prints up to three digits that end before 'right', or only measures them without a picture. Returns the width.
int WriteSmall(vmufb_t *fb, int right, int y, int value) {
  value = std::clamp(value, 0, 999);
  const bool hundreds = value && value % 100 == 0;
  int x = right;
  do {
    const auto &picture = hundreds && value >= 10 ? Half_zero : Small_digits[value % 10];
    x -= strlen(picture[0]);
    if (fb)
      Draw(*fb, x, y, picture);
    x--;
    value /= 10;
  } while (value);
  return right - x - 1;
}

// Prints them around the middle column. All the widths are odd.
void WriteSmallCentered(vmufb_t &fb, int middle, int y, int value) {
  WriteSmall(&fb, middle + WriteSmall(nullptr, 0, 0, value) / 2 + 1, y, value);
}

constexpr int RING_X = (VMU_SCREEN_WIDTH - RING_W) / 2;
constexpr int NUMBER_Y = 14, NUMBER_W = 7; // the numbers of the energy and the shields, and the space beside the bars

// The ship in its ring. The weaker the shields are, the fainter is the ring.
void DrawShip(vmufb_t &fb, const player &plr, float shields) {
  const char *name = Ships[plr.ship_index].name;
  if (!strncasecmp(name, "phoenix", 7))
    Draw(fb, RING_X + 3, 2, Phoenix);
  else if (!strncasecmp(name, "magnum", 6))
    Draw(fb, RING_X + 3, 2, Magnum);
  else
    Draw(fb, RING_X + 3, 2, Pyro);
  Draw(fb, RING_X, 0, Ring);

  const float part = shields / INITIAL_SHIELDS;
  for (int y = 0; y < RING_H; y++) {
    for (int x = 0; x < RING_W; x++) {
      const bool lit = part >= 0.75f || (part >= 0.5f && (x + y) % 4) || (part >= 0.25f && (x + y) % 2);
      if (Ring[y][x] == 'o' && lit)
        Fill(fb, RING_X + x, y, 1, 1);
    }
  }
}

// The bars at the edges of the screen are as high as the ring. These are the widths of their lines.
constexpr int BAR_H = RING_H;
constexpr uint8_t Energy_bar[BAR_H] = {10, 10, 9, 9, 8, 8, 7, 7, 6, 6, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4};
constexpr uint8_t Burner_bar[BAR_H] = {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};

// Whether there are three digits, for which the bar beside them gets narrower
bool IsWide(int number) { return WriteSmall(nullptr, 0, 0, number) > NUMBER_W; }

// Draws a bar with the number beside its lower part
void DrawBar(vmufb_t &fb, const uint8_t (&widths)[BAR_H], bool right, float value, int number) {
  const bool narrow = IsWide(number);
  const auto width = [&](int y) { return narrow ? std::min<int>(widths[y], std::max(NUMBER_Y + 2 - y, 2)) : widths[y]; };
  const int filled = std::clamp(static_cast<int>(ceilf(value * BAR_H)), 0, BAR_H);
  for (int y = 0; y < BAR_H; y++) {
    const int w = width(y);
    const auto fill = [&](int x, int length) { Fill(fb, right ? VMU_SCREEN_WIDTH - x - length : x, y, length, 1); };
    if (y == 0 || y == BAR_H - 1 || y >= BAR_H - filled) {
      fill(0, w);
      continue;
    }
    // Only the outline, which has to reach the next line
    const int inside = std::min(w - 1, width(y + 1));
    fill(0, 1);
    fill(inside, w - inside);
  }
}

// Short enough to share a line with their ammunition
constexpr const char *Weapon_names[MAX_PRIMARY_WEAPONS + MAX_SECONDARY_WEAPONS] = {
    "LASER",  "VAUSS",  "MICRO",  "PLSMA", "FUSION", "SUPER", "MASS",   "NAPLM",  "EMD",     "OMEGA",
    "CONCSN", "HOMING", "MORTAR", "SMART", "MEGA",   "FRAG",  "GUIDED", "NAPALM", "CYCLONE", "SHARK",
};

// Returns the name of the selected weapon, or nullptr, and its ammunition, which is empty if it doesn't use any
const char *GetWeapon(const player &plr, int slot, char (&ammo)[12]) {
  ammo[0] = 0;
  const int index = plr.weapon[slot].index;
  if (index < 0 || index >= MAX_PRIMARY_WEAPONS + MAX_SECONDARY_WEAPONS)
    return nullptr;
  const ship &shp = Ships[plr.ship_index];
  if (shp.static_wb[index].ammo_usage)
    snprintf(ammo, sizeof(ammo), "%d", plr.weapon_ammo[index] / ((shp.fire_flags[index] & SFF_TENTHS) ? 10 : 1));
  return Weapon_names[index];
}

void DrawStatus(vmufb_t &fb, const player &plr, bool blink) {
  const float shields = std::max(Objects[plr.objnum].shields, 0.0f), energy = std::max(plr.energy, 0.0f);
  const float burner = std::clamp(plr.afterburn_time_left / static_cast<float>(AFTERBURN_TIME), 0.0f, 1.0f);
  // Without the fraction, like on the main screen
  const int shield_number = static_cast<int>(shields), energy_number = static_cast<int>(energy);
  DrawShip(fb, plr, shields);

  // The middles of the spaces between the bars and the ring
  constexpr int LEFT = 8, RIGHT = VMU_SCREEN_WIDTH - 1 - LEFT;
  DrawBar(fb, Energy_bar, false, energy / INITIAL_ENERGY, energy_number);
  Draw(fb, LEFT - 1, NUMBER_Y - LINE_H - 1, Energy_sign);
  WriteSmallCentered(fb, IsWide(energy_number) ? LEFT - 1 : LEFT, NUMBER_Y, energy_number);

  DrawBar(fb, Burner_bar, true, burner, shield_number);
  WriteSmallCentered(fb, RIGHT, 1, static_cast<int>(burner * 100));
  Draw(fb, RIGHT - 1, NUMBER_Y - LINE_H - 1, Shield_sign);
  if (shields >= INITIAL_SHIELDS * 0.25f || !blink)
    WriteSmallCentered(fb, IsWide(shield_number) ? RIGHT + 1 : RIGHT, NUMBER_Y, shield_number);

  char ammo[12];
  if (const char *name = GetWeapon(plr, PW_PRIMARY, ammo)) {
    constexpr int Y = VMU_SCREEN_HEIGHT - 2 * LINE_H - 1;
    Write(&fb, 0, Y, name);
    WriteRight(fb, VMU_SCREEN_WIDTH, Y, ammo);
  }
  if (const char *name = GetWeapon(plr, PW_SECONDARY, ammo)) {
    Write(&fb, 0, VMU_SCREEN_HEIGHT - LINE_H, name);
    WriteRight(fb, VMU_SCREEN_WIDTH, VMU_SCREEN_HEIGHT - LINE_H, ammo);
  }
}

} // namespace

void DC_UpdateVmuScreens() {
  static uint64_t last_update = 0, last_sent[2];
  static vmufb_t shown[2]; // for each player
  static bool blink = false;
  const uint64_t now = timer_ms_gettime64();
  if (last_update && now - last_update < UPDATE_MS)
    return;
  last_update = now;
  blink = !blink;

  // A second player has the cards in their controller
  const maple_device_t *second = SplitActive() ? DC_Controller(1) : nullptr;
  for (int i = 0; i < (second ? 2 : 1); i++) {
    AsPlayer as(i ? Second_player : NO_PLAYER);
    vmufb_t fb;
    vmufb_clear(&fb);
    if (GetFunctionMode() == GAME_MODE && GetGameState() == GAMESTATE_LVLPLAYING && Player_num >= 0 &&
        Players[Player_num].objnum >= 0)
      DrawStatus(fb, Players[Player_num], blink);
    else
      Draw(fb, 0, 0, Menu);
    if (!memcmp(&fb, &shown[i], sizeof(fb)) && last_sent[i] && now - last_sent[i] < REPEAT_MS)
      continue;
    shown[i] = fb;
    last_sent[i] = now;
    // This only queues the picture. While the card is busy with a file it does nothing, and the next one gets through.
    for (int n = 0; maple_device_t *dev = maple_enum_type(n, MAPLE_FUNC_LCD); n++) {
      if (i == (second && dev->port == second->port))
        vmufb_present(&fb, dev);
    }
  }
}
