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

// Textures compressed with vector quantization, which the hardware can draw as they are: a table (the codebook) of blocks of
// 2x2 texels, and one byte for each block of the picture which says which one it is. The tool that is used while a disc is made
// and the game share this. No part of it depends on the console.

#include <cstddef>
#include <cstdint>
#include <vector>

// A file of these has this header, the textures, and then a table which is sorted by key.
struct vq_file_header {
  char magic[4]; // "DVQ1"
  uint32_t count;
  uint32_t table; // offset of vq_table_entry[count]
  uint32_t reserved;
};

struct vq_table_entry {
  uint32_t key;    // VQ_Key()
  uint32_t offset; // from the start of the file, or 0 if this one looks better or is smaller without compression
};

enum { VQ_4444 = 1, VQ_HAS_ALPHA = 2 };

// Comes before the codebook, which has 4 texels for each code, in the order of the hardware: down, then right. They are the same
// as in the original, without gamma correction. After it there are the codes of all mip levels, from 1x1 to the largest one,
// where those of each level are twiddled.
struct vq_texture_header {
  uint16_t size;       // width and height
  uint16_t codes;      // in the codebook
  uint16_t file_mips;  // whether the original has mip levels
  uint16_t flags;
};

// Names a texture by the file it is in, however the case of its letters, and where it is there
uint32_t VQ_Key(const char *name, uint32_t file_size, uint32_t offset);

// Where a level starts in the codes
inline uint32_t VQ_LevelOffset(uint32_t size) { return size == 1 ? 0 : 1 + (size * size / 4 - 1) / 3; }
inline uint32_t VQ_CodesSize(uint32_t size) { return VQ_LevelOffset(size) + size * size / 4; }
inline uint32_t VQ_TotalSize(const vq_texture_header &h) {
  return (sizeof(h) + h.codes * 8 + VQ_CodesSize(h.size) + 7) & ~7u; // keeps the next one aligned
}

inline bool VQ_CanCompress(uint32_t w, uint32_t h) { return w == h && w >= 32 && w <= 256 && (w & (w - 1)) == 0; }

// Compresses a square texture into what goes in the file, header included. levels has the pixels of each level from the largest
// to 1x1. The number of passes decides between speed (0) and quality. Returns the average error of a color, squared, on a
// scale of 0 to 255, or a negative number if there isn't enough memory. temp is only used while this runs.
size_t VQ_TempSize(int size);
float VQ_Compress(const uint16_t *const *levels, int size, bool is_4444, bool file_mips, int passes, void *temp,
                  std::vector<uint8_t> *out);

// Makes the levels which come after the first one, the way bm_GenerateMipMaps() does
void VQ_MakeLevel(const uint16_t *src, int src_size, uint16_t *dest, bool is_4444);
