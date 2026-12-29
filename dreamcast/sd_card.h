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


// An SD card in an adapter on the serial port, or wired to the SCI pins inside the console

#pragma once

// Where the game keeps what it writes, with a slash at the end: /sd/descent3/ if there is an SD card which can be
// written to, else the RAM disk. The first call looks for the card.
const char *DC_WritableDirectory();

// True if the above is on an SD card
bool DC_HaveSdCard();

// Tells the player where saved games go: to the SD card, or if they chose otherwise or there is none, to a memory card
const char *DC_SaveLocation(bool use_sd_card);

// Writes cached data to the card, which may be switched off at any time. Returns false if that fails.
bool DC_SyncSdCard();
