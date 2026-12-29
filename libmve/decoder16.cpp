/*
 * Copyright (C) 2002-2024 D2X Project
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

/* 16 bit decoding routines */

#include <cstdint>
#include <cstring>

#include "decoders.h"

namespace {

// The data isn't always aligned
inline uint16_t Read16(const uint8_t *p) { return p[0] | p[1] << 8; }

inline void ReadColors(const uint8_t *&data, uint16_t *colors, int count) {
  for (int i = 0; i < count; i++, data += 2)
    colors[i] = Read16(data);
}

constexpr uint16_t FLAG = 0x8000; // on some colors, which says how the block is divided

void CopyBlock(uint16_t *dest, const uint16_t *src, int stride) {
  // The size being constant, this doesn't become a call
  for (int y = 0; y < 8; y++, dest += stride, src += stride) {
    if ((reinterpret_cast<uintptr_t>(src) & 3) == 0) {
      memcpy(__builtin_assume_aligned(dest, 4), __builtin_assume_aligned(src, 4), 16);
    } else {
      for (int x = 0; x < 8; x++)
        dest[x] = src[x];
    }
  }
}

// One bit for each pixel
inline void Row2(uint16_t *dest, uint32_t bits, const uint16_t *colors, int count) {
  for (int x = 0; x < count; x++, bits >>= 1)
    dest[x] = colors[bits & 1];
}

// Two bits for each pixel
inline void Row4(uint16_t *dest, uint32_t bits, const uint16_t *colors, int count) {
  for (int x = 0; x < count; x++, bits >>= 2)
    dest[x] = colors[bits & 3];
}

// 4x4 pixels
inline void Quadrant2(uint16_t *dest, const uint8_t *&data, const uint16_t *colors, int stride) {
  uint32_t bits = Read16(data);
  data += 2;
  for (int y = 0; y < 4; y++, dest += stride, bits >>= 4)
    Row2(dest, bits, colors, 4);
}

inline void Quadrant4(uint16_t *dest, const uint8_t *&data, const uint16_t *colors, int stride) {
  for (int y = 0; y < 4; y++, dest += stride)
    Row4(dest, *data++, colors, 4);
}

// The quadrants of a block are stored in columns
inline uint16_t *QuadrantStart(uint16_t *dest, int i, int stride) {
  return dest + (i & 2) * 2 + (i & 1) * 4 * stride;
}

void Decode2Colors(uint16_t *dest, const uint8_t *&data, int stride) {
  uint16_t c[2];
  ReadColors(data, c, 2);
  if (!(c[0] & FLAG)) {
    for (int y = 0; y < 8; y++, dest += stride)
      Row2(dest, *data++, c, 8);
    return;
  }
  // 2x2 pixels at a time
  uint32_t bits = Read16(data);
  data += 2;
  for (int y = 0; y < 4; y++, dest += 2 * stride) {
    for (int x = 0; x < 8; x += 2, bits >>= 1)
      dest[x] = dest[x + 1] = dest[x + stride] = dest[x + stride + 1] = c[bits & 1];
  }
}

void DecodeSplit2Colors(uint16_t *dest, const uint8_t *&data, int stride) {
  uint16_t c[2];
  const bool halves = Read16(data) & FLAG;
  if (halves && (Read16(data + 8) & FLAG)) { // top and bottom
    for (int y = 0; y < 8; y++, dest += stride) {
      if ((y & 3) == 0)
        ReadColors(data, c, 2);
      Row2(dest, *data++, c, 8);
    }
    return;
  }
  for (int i = 0; i < 4; i++) { // quadrants, or left and right
    if (!halves || (i & 1) == 0)
      ReadColors(data, c, 2);
    Quadrant2(QuadrantStart(dest, i, stride), data, c, stride);
  }
}

void Decode4Colors(uint16_t *dest, const uint8_t *&data, int stride) {
  uint16_t c[4];
  ReadColors(data, c, 4);
  const bool wide = c[0] & FLAG, tall = c[2] & FLAG;
  if (!wide && !tall) {
    for (int y = 0; y < 8; y++, dest += stride, data += 2)
      Row4(dest, Read16(data), c, 8);
  } else if (!wide) { // 2x2 pixels at a time
    for (int y = 0; y < 4; y++, dest += 2 * stride) {
      uint32_t bits = *data++;
      for (int x = 0; x < 8; x += 2, bits >>= 2)
        dest[x] = dest[x + 1] = dest[x + stride] = dest[x + stride + 1] = c[bits & 3];
    }
  } else if (!tall) { // 2x1
    for (int y = 0; y < 8; y++, dest += stride) {
      uint32_t bits = *data++;
      for (int x = 0; x < 8; x += 2, bits >>= 2)
        dest[x] = dest[x + 1] = c[bits & 3];
    }
  } else { // 1x2
    for (int y = 0; y < 4; y++, dest += 2 * stride, data += 2) {
      const uint32_t bits = Read16(data);
      Row4(dest, bits, c, 8);
      Row4(dest + stride, bits, c, 8);
    }
  }
}

void DecodeSplit4Colors(uint16_t *dest, const uint8_t *&data, int stride) {
  uint16_t c[4];
  const bool halves = Read16(data) & FLAG;
  if (halves && (Read16(data + 16) & FLAG)) { // top and bottom
    for (int y = 0; y < 8; y++, dest += stride, data += 2) {
      if ((y & 3) == 0)
        ReadColors(data, c, 4);
      Row4(dest, Read16(data), c, 8);
    }
    return;
  }
  for (int i = 0; i < 4; i++) { // quadrants, or left and right
    if (!halves || (i & 1) == 0)
      ReadColors(data, c, 4);
    Quadrant4(QuadrantStart(dest, i, stride), data, c, stride);
  }
}

} // namespace

void decodeFrame16(unsigned char *pFrame, unsigned char *pMap, int mapRemain, unsigned char *pData, int dataRemain) {
  const int stride = g_width;
  auto *frame = reinterpret_cast<uint16_t *>(pFrame);
  const auto *previous = static_cast<const uint16_t *>(g_vBackBuf2);
  const int last_start = (g_height - 8) * stride + stride - 8; // of a block, within the frame

  const uint8_t *data = pData + 2;
  const uint8_t *offsets = pData + Read16(pData); // the movements which take one byte have their own list

  auto copy_from = [=](uint16_t *dest, const uint16_t *from, int x, int y) {
    const int start = (dest - frame) + x + y * stride;
    if (start >= 0 && start <= last_start)
      CopyBlock(dest, from + start, stride);
  };

  const int blocks_x = g_width / 8, blocks_y = g_height / 8;
  int block = 0;
  for (int by = 0; by < blocks_y; by++) {
    uint16_t *dest = frame + by * 8 * stride;
    for (int bx = 0; bx < blocks_x; bx++, block++, dest += 8) {
      if (block / 2 >= mapRemain)
        return;
      const int op = (block & 1) ? pMap[block / 2] >> 4 : pMap[block / 2] & 0xF;
      switch (op) {
      case 0x0:
        copy_from(dest, previous, 0, 0);
        break;
      case 0x2:
      case 0x3: { // from a part of this frame which is done
        const int i = *offsets++;
        const int sign = op == 0x2 ? 1 : -1;
        if (i < 56)
          copy_from(dest, frame, sign * (8 + i % 7), sign * (i / 7));
        else
          copy_from(dest, frame, sign * (-14 + (i - 56) % 29), sign * (8 + (i - 56) / 29));
        break;
      }
      case 0x4: {
        const int i = *offsets++;
        copy_from(dest, previous, (i & 0xF) - 8, (i >> 4) - 8);
        break;
      }
      case 0x5: {
        const int x = static_cast<int8_t>(data[0]), y = static_cast<int8_t>(data[1]);
        data += 2;
        copy_from(dest, previous, x, y);
        break;
      }
      case 0x7:
        Decode2Colors(dest, data, stride);
        break;
      case 0x8:
        DecodeSplit2Colors(dest, data, stride);
        break;
      case 0x9:
        Decode4Colors(dest, data, stride);
        break;
      case 0xA:
        DecodeSplit4Colors(dest, data, stride);
        break;
      case 0xB: // every pixel
        for (int y = 0; y < 8; y++)
          ReadColors(data, dest + y * stride, 8);
        break;
      case 0xC: // 2x2 pixels at a time
        for (int y = 0; y < 8; y += 2) {
          uint16_t *row = dest + y * stride;
          for (int x = 0; x < 8; x += 2, data += 2)
            row[x] = row[x + 1] = row[x + stride] = row[x + stride + 1] = Read16(data);
        }
        break;
      case 0xD: // 4x4
        for (int y = 0; y < 8; y += 4, data += 4) {
          const uint16_t left = Read16(data), right = Read16(data + 2);
          for (int i = 0; i < 4; i++) {
            uint16_t *row = dest + (y + i) * stride;
            row[0] = row[1] = row[2] = row[3] = left;
            row[4] = row[5] = row[6] = row[7] = right;
          }
        }
        break;
      case 0xE: {
        const uint16_t color = Read16(data);
        data += 2;
        for (int y = 0; y < 8; y++) {
          for (int x = 0; x < 8; x++)
            dest[y * stride + x] = color;
        }
        break;
      }
      case 0xF: { // dithered
        const uint16_t c[2] = {Read16(data), Read16(data + 2)};
        data += 4;
        for (int y = 0; y < 8; y++) {
          for (int x = 0; x < 8; x++)
            dest[y * stride + x] = c[(x + y) & 1];
        }
        break;
      }
      default: // 1 leaves the block as it was two frames ago. 6 doesn't seem to be used.
        break;
      }
    }
  }
}
