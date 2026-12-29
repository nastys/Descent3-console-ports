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
// The Broadband Adapter, LAN Adapter or modem

#pragma once

#include <cstdint>

// Whether the game which is being started is only for the players at this console, without a network
extern bool DC_Only_this_console;

enum class DC_NetState {
  Down,
  Starting, // takes from a few seconds to a minute, in a thread
  Up,
  Failed, // see DC_NetworkMessage()
};

// If there is no adapter, which is much better, but there is a modem
bool DC_NeedsModem();

// What the browser that came with the console was set up to dial, or nothing
const char *DC_SavedPhoneNumber();

// Starts connecting if there is no connection. The number is only for the modem.
void DC_StartNetwork(const char *phone_number);
DC_NetState DC_NetworkState();
const char *DC_NetworkMessage(); // what it is doing now, or went wrong
bool DC_NetworkIsModem();

// The console's address, as in "192.168.1.5"
const char *DC_NetworkAddress();

void DC_StopNetwork();

// What other players see. In multi_ui.cpp.
const char *DC_PlayerName();
bool DC_ChangePlayerName(); // asks for it. Returns false if it stays the same.
