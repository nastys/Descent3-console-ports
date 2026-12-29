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
#pragma once

// A second player at the same console, with a controller and half of the screen. To the rest of the game they are one more
// player of a multiplayer game, which this console has to host. The game itself only knows one local player, whose number is
// Player_num, so whatever it does for a player is wrapped in an AsPlayer, which makes that the second one if need be.

struct object;
class gameController;

constexpr int NO_PLAYER = -1;

#ifdef __DREAMCAST__

enum { SPLIT_LEFT_RIGHT, SPLIT_TOP_BOTTOM, NUM_SPLITS };
extern int Split_direction;

extern int Second_player; // their number, or NO_PLAYER

inline bool IsSecondPlayer(int slot) { return slot == Second_player && slot != NO_PLAYER; }
bool IsSecondPlayer(const object *obj);

// Whether they are flying around, so there are two views
bool SplitActive();
bool PlayingAsSecond(); // inside of an AsPlayer for them

// While this exists, everything is done for the given player. Does nothing if they are at another console. With NO_PLAYER it
// is done for the first one, but messages are for both.
class AsPlayer {
public:
  explicit AsPlayer(int slot);
  explicit AsPlayer(const object *obj);
  ~AsPlayer();
  AsPlayer(const AsPlayer &) = delete;
  AsPlayer &operator=(const AsPlayer &) = delete;

private:
  int m_old_seat, m_old_audience;
};

// Who a message is for: 0 or 1 for the first or second player, or -1 for both
int MessageAudience();

// The part of the screen for one of them. Within it the game thinks that this is the whole screen.
class SplitView {
public:
  explicit SplitView(int which);
  ~SplitView();
  SplitView(const SplitView &) = delete;
  SplitView &operator=(const SplitView &) = delete;

private:
  int m_old[6];
  AsPlayer m_as;
};
extern int View_origin_x, View_origin_y; // for StartFrame()
int SplitViewWidth();

void SplitFrame();     // once per frame, after the network
void SplitEndLevel();  // they come back in the next one
void SplitEndGame();
void SplitJoinSoon();  // as soon as the game has started
void SplitLeave();
bool SplitCanJoin();
void SplitCopyControls(); // after the settings of the controller have changed

#else

inline bool IsSecondPlayer(int) { return false; }
inline bool IsSecondPlayer(const object *) { return false; }

struct AsPlayer {
  explicit AsPlayer(int) {}
  explicit AsPlayer(const object *) {}
  ~AsPlayer() {}
};

#endif
