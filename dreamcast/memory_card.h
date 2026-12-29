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


// Keeps the files the game writes safe. With an SD card (see sd_card.h) they are written there to begin with, and only
// need syncing. Without one they are written to the RAM disk, which is lost at power off, so are copied to a memory
// card.

#pragma once

#include <filesystem>

// Copies the files on the memory cards to where the game looks for them. Call before the game reads any. Files which
// are on the SD card already are left alone, so this also moves a player's settings over to a new SD card.
void DC_RestoreFiles();

// Makes sure a file the game has written is kept. Returns false if there is no card, or none with enough room.
bool DC_SaveFile(const std::filesystem::path &path);

// With an SD card, saved games on memory cards are not among the files above. These copy them to the RAM disk, where the
// game can read them, and free the memory again. Without one they do nothing, as all files are there.
void DC_FetchSavedGames();
void DC_DropSavedGames();

// Removes a file from the memory cards, so it isn't restored. The caller deletes the original.
void DC_DeleteFile(const std::filesystem::path &path);
