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

// Saved games are kept compressed. They are around half a megabyte otherwise, which is more than there is room for in
// memory while a level is loaded. The compression happens while reading and writing, so nothing else has to know.

#pragma once

#include <cstdio>
#include <filesystem>

// True for the names saved games have
bool DC_IsSavedGame(const std::filesystem::path &path);

// Creates a file that is compressed as it is written. Going back to change something is possible, but only suits small
// changes. The file only counts as complete once it is closed without errors.
FILE *DC_CreateCompressed(const char *path);

// Opens a file made by DC_CreateCompressed(). Returns null if there is none, or it isn't complete.
FILE *DC_OpenCompressed(const char *path);
