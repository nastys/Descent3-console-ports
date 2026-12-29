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

#ifdef __DREAMCAST__

#include <cstring>
#include <utility>

#include <SDL3/SDL.h>

#include "config.h"
#include "controls.h"
#include "damage.h"
#include "game.h"
#include "gameloop.h"
#include "gamesequence.h"
#include "hud.h"
#include "log.h"
#include "ddio.h"
#include "multi.h"
#include "multi_server.h"
#include "networking.h"
#include "object.h"
#include "pilot.h"
#include "player.h"
#include "ship.h"
#include "pvr_extras.h"

int Split_direction = SPLIT_LEFT_RIGHT;
int Second_player = NO_PLAYER;
int View_origin_x = 0, View_origin_y = 0;

extern float Zoom_fov_time;
void SwapShake(float &magnitude, matrix &old_orient); // damage.cpp
void SwapHudState(tHUDMode &mode, tStatMask &mask);   // hud.cpp
void HudEnterSplit();
void HudLeaveSplit();
void MultiSendMyInfo();
void MultiSendEnteringGame();
void MultiDoMyInfo(uint8_t *data);
void MultiDoEnteringGame(uint8_t *data);

namespace {

bool Active = false, Join_soon = false;
int Seat = 0;      // who is played as at the moment
int Audience = -1; // see MessageAudience()

// What the game has once, of the player who isn't being played as
struct {
  int slot;
  object *ship, *viewer;
  float fov, zoom_time, dead_time, shake;
  matrix old_orient;
  gameController *controller;
  tHUDMode hud_mode;
  tStatMask hud_mask;
} Other;

void TakeSeat(int seat) {
  if (seat == Seat)
    return;
  Seat = seat;
  std::swap(Player_num, Other.slot);
  std::swap(Player_object, Other.ship);
  std::swap(Viewer_object, Other.viewer);
  std::swap(Render_FOV, Other.fov);
  std::swap(Zoom_fov_time, Other.zoom_time);
  std::swap(Total_time_dead, Other.dead_time);
  std::swap(Controller, Other.controller);
  SwapShake(Other.shake, Other.old_orient);
  SwapHudState(Other.hud_mode, Other.hud_mask);
  DC_Current_pad = seat;
}

int FirstPlayer() { return Seat ? Other.slot : Player_num; }

// The same as what a console which joins over the network does, but what it would send comes here
void EnterGame() {
  const int slot = Second_player;
  nw_Local_player_sends = [](uint8_t *data, int) {
    AsPlayer as(NO_PLAYER);
    if (data[0] == MP_MY_INFO)
      MultiDoMyInfo(data);
    else if (data[0] == MP_ENTERING_GAME)
      MultiDoEnteringGame(data);
  };
  Players[slot].start_index = PlayerGetRandomStartPosition(slot);
  {
    AsPlayer as(slot);
    Total_time_dead = 0;
    Zoom_fov_time = 0;
    Render_FOV = Render_FOV_setting;
    MultiSendMyInfo();
    MultiSendEnteringGame();
  }
  nw_Local_player_sends = nullptr;
  NetPlayers[slot].sequence = NETSEQ_PLAYING;
  if (Active)
    return;
  Active = true;
  DC_Controllers_by_port = true;
  DC_SetStereo(STEREO_OFF, Stereo_depth); // there would be four views
  HudEnterSplit();
}

void StopViews() {
  if (!Active)
    return;
  Active = false;
  DC_Controllers_by_port = false;
  HudLeaveSplit();
  DC_SetStereo(Stereo_picture, Stereo_depth);
}

bool Join() {
  int slot = 0;
  while (slot < MAX_NET_PLAYERS &&
         (slot == Player_num || (NetPlayers[slot].flags & NPF_CONNECTED) || Players[slot].start_roomnum == -1))
    slot++;
  if (slot == MAX_NET_PLAYERS)
    return false;

  // See MultiSendConnectionAccepted()
  netplayer &np = NetPlayers[slot];
  np = {};
  np.reliable_socket = NW_LOCAL_PLAYER;
  np.flags = NPF_CONNECTED;
  np.sequence = NETSEQ_WAITING_FOR_LEVEL;
  np.last_packet_time = timer_GetTime();
  np.pilot_pic_id = PPIC_INVALID_ID;
  np.custom_file_seq = NETFILE_ID_NOFILE;
  NetPlayers[Player_num].reliable_socket = NW_LOCAL_PLAYER;
  Players[slot].flags = 0;
  Players[slot].rank = -1;
  Players[slot].kills = Players[slot].deaths = Players[slot].suicides = 0;
  strcpy(Players[slot].callsign, "Player 2");

  if (!Other.controller) {
    Other.controller = CreateController(NUM_CONTROLLER_FUNCTIONS, Controller_needs);
    if (!Other.controller)
      return false;
  }
  Other.slot = slot;
  Other.ship = Other.viewer = &Objects[Players[slot].objnum];
  Other.fov = Render_FOV_setting;
  Other.zoom_time = Other.dead_time = Other.shake = 0;
  Other.old_orient = Other.ship->orient;
  Other.hud_mode = HUD_FULLSCREEN;
  Other.hud_mask = 0;
  Second_player = slot;
  SplitCopyControls();
  LOG_INFO.printf("The second player is number %d", slot);
  return true;
}

} // namespace

bool IsSecondPlayer(const object *obj) {
  return obj && (obj->type == OBJ_PLAYER || obj->type == OBJ_OBSERVER || obj->type == OBJ_GHOST) && IsSecondPlayer(obj->id);
}

bool SplitActive() { return Active; }
bool PlayingAsSecond() { return Seat == 1; }
int MessageAudience() { return Active ? Audience : 0; }
int SplitViewWidth() { return Split_direction == SPLIT_LEFT_RIGHT ? FIXED_SCREEN_WIDTH / 2 : FIXED_SCREEN_WIDTH; }

AsPlayer::AsPlayer(int slot) : m_old_seat(Seat), m_old_audience(Audience) {
  if (Second_player == NO_PLAYER)
    return;
  if (slot == NO_PLAYER) {
    TakeSeat(0);
    Audience = -1;
  } else if (slot == Second_player) {
    TakeSeat(1);
    Audience = 1;
  } else if (slot == FirstPlayer()) {
    TakeSeat(0);
    Audience = 0;
  }
}

// An object which isn't a ship doesn't change anything
AsPlayer::AsPlayer(const object *obj)
    : AsPlayer(obj && (obj->type == OBJ_PLAYER || obj->type == OBJ_OBSERVER || obj->type == OBJ_GHOST) ? obj->id
                                                                                                       : MAX_PLAYERS) {}

AsPlayer::~AsPlayer() {
  if (Second_player != NO_PLAYER)
    TakeSeat(m_old_seat);
  Audience = m_old_audience;
}

SplitView::SplitView(int which)
    : m_old{Max_window_w, Max_window_h, Game_window_x, Game_window_y, Game_window_w, Game_window_h},
      m_as(which ? Second_player : FirstPlayer()) {
  const bool beside = Split_direction == SPLIT_LEFT_RIGHT;
  View_origin_x = which && beside ? Max_window_w / 2 : 0;
  View_origin_y = which && !beside ? Max_window_h / 2 : 0;
  Game_window_x = Game_window_y = 0;
  (beside ? Max_window_w : Max_window_h) /= 2;
  Game_window_w = Max_window_w;
  Game_window_h = Max_window_h;
}

SplitView::~SplitView() {
  View_origin_x = View_origin_y = 0;
  Max_window_w = m_old[0], Max_window_h = m_old[1];
  Game_window_x = m_old[2], Game_window_y = m_old[3];
  Game_window_w = m_old[4], Game_window_h = m_old[5];
}

void SplitCopyControls() {
  gameController *const first = Seat ? Other.controller : Controller, *const second = Seat ? Controller : Other.controller;
  if (!first || !second)
    return;
  for (const ct_function &need : Controller_needs) {
    ct_type types[CTLBINDS_PER_FUNC];
    uint8_t flags[CTLBINDS_PER_FUNC];
    ct_config_data value;
    first->get_controller_function(need.id, types, &value, flags);
    second->set_controller_function(need.id, types, value, flags);
  }
  second->mask_controllers(Current_pilot.read_controller & READF_JOY, Current_pilot.read_controller & READF_MOUSE);
  for (int axis = CT_X_AXIS; axis <= CT_Z_AXIS; axis++)
    second->set_axis_sensitivity(ctMouseAxis, axis, first->get_axis_sensitivity(ctMouseAxis, axis));
  for (int axis = CT_X_AXIS; axis <= CT_V_AXIS; axis++)
    second->set_axis_sensitivity(ctAxis, axis, first->get_axis_sensitivity(ctAxis, axis));
  second->set_controller_deadzone(0, first->get_controller_deadzone(0));
}

bool SplitCanJoin() {
  return (Game_mode & GM_MULTI) && Netgame.local_role == LR_SERVER && Second_player == NO_PLAYER &&
         NetPlayers[Player_num].sequence == NETSEQ_PLAYING;
}

void SplitJoinSoon() { Join_soon = true; }

void SplitFrame() {
  if (Netgame.local_role != LR_SERVER)
    return;
  const bool start = DC_TakeSecondStart();
  if (NetPlayers[Player_num].sequence != NETSEQ_PLAYING)
    return;
  if (Second_player == NO_PLAYER) {
    if (!start && !Join_soon)
      return;
    Join_soon = false;
    if (!Join()) {
      AddHUDMessage("There is no room for a second player");
      return;
    }
  }
  if (!(NetPlayers[Second_player].flags & NPF_CONNECTED)) { // the game mode has thrown them out
    SplitEndGame();
    return;
  }
  NetPlayers[Second_player].last_packet_time = timer_GetTime();
  if (NetPlayers[Second_player].sequence != NETSEQ_PLAYING)
    EnterGame();
}

void SplitEndLevel() {
  Join_soon = false;
  if (!Active)
    return;
  if (Players[Second_player].flags & (PLAYER_FLAGS_DYING | PLAYER_FLAGS_DEAD))
    EndPlayerDeath(Second_player);
  StopViews();
  NetPlayers[Second_player].sequence = NETSEQ_WAITING_FOR_LEVEL;
}

void SplitLeave() {
  if (Second_player == NO_PLAYER)
    return;
  const int slot = Second_player;
  if (Active && (Players[slot].flags & (PLAYER_FLAGS_DYING | PLAYER_FLAGS_DEAD)))
    EndPlayerDeath(slot);
  if (NetPlayers[slot].flags & NPF_CONNECTED)
    MultiDisconnectPlayer(slot);
  SplitEndGame();
}

void SplitEndGame() {
  Join_soon = false;
  if (Second_player == NO_PLAYER)
    return;
  TakeSeat(0);
  StopViews();
  Second_player = NO_PLAYER;
}

#endif
