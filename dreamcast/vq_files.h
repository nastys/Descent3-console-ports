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

// Finds the compressed version of a texture (see vq.h). Those of the game are made together with the disc, and are in
// "<library>.vq" next to each HOG file. Missions on an SD card get theirs while they load for the first time.

#include <cstdint>
#include "vq.h"

struct DC_CompressedTexture {
  int file;        // number of the library's file
  uint32_t offset; // in it
};

enum DC_VqResult {
  VQ_FOUND,
  VQ_UNSUITABLE, // stays uncompressed
  VQ_MISSING,    // nobody has tried yet
};

// Looks for a texture by the file it comes from, and where in this it is. This doesn't read from the disc, but for the first
// time a library is used.
DC_VqResult DC_FindCompressed(const char *file, int offset, DC_CompressedTexture *found);

// Reads all of it, header included. Null if that fails. It is valid until the next call.
const vq_texture_header *DC_ReadCompressed(const DC_CompressedTexture &texture);

// Whether a texture that is missing should be compressed now, which is so for missions on an SD card.
bool DC_ShouldCompress(const char *file);
// Keeps the result for the next time. Null data means that it is better off without.
void DC_AddCompressed(const char *file, int offset, const void *data, size_t size);
// Completes the files. To be called when a level has been loaded.
void DC_FinishCompressed();
