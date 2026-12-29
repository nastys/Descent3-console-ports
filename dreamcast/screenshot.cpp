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

// Writes what is on the screen to a PNG file, a row at a time. The usual way needs 1.2 MB for the picture and more to
// compress it, which there isn't.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include <dc/video.h>
#include <zlib.h>

#include "screenshot.h"

namespace {

constexpr int WIDTH = 640, HEIGHT = 480, OUT_SIZE = 8192;

struct Buffers {
  uint8_t row[1 + WIDTH * 3]; // starts with the filter
  uint8_t previous[WIDTH * 3], current[WIDTH * 3];
  uint8_t out[OUT_SIZE];
};

void PutInt(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++)
    p[i] = v >> (24 - 8 * i);
}

bool WriteChunk(FILE *f, const char *type, const uint8_t *data, uint32_t size) {
  uint8_t head[8], tail[4];
  PutInt(head, size);
  memcpy(head + 4, type, 4);
  uint32_t crc = crc32(0, head + 4, 4);
  if (size)
    crc = crc32(crc, data, size);
  PutInt(tail, crc);
  return fwrite(head, 1, 8, f) == 8 && fwrite(data, 1, size, f) == size && fwrite(tail, 1, 4, f) == 4;
}

bool WritePixels(FILE *f, z_stream &z, Buffers &b) {
  memset(b.previous, 0, sizeof(b.previous));
  z.next_out = b.out;
  z.avail_out = OUT_SIZE;
  for (int y = 0; y < HEIGHT; y++) {
    const uint16_t *src = vram_s + y * WIDTH;
    uint8_t *p = b.current;
    for (int x = 0; x < WIDTH; x++) {
      const uint16_t c = *src++;
      const int r = c >> 11, g = c >> 5 & 63, bl = c & 31;
      *p++ = r << 3 | r >> 2;
      *p++ = g << 2 | g >> 4;
      *p++ = bl << 3 | bl >> 2;
    }
    b.row[0] = 2; // the difference to the row above, which is mostly small
    for (int i = 0; i < WIDTH * 3; i++)
      b.row[1 + i] = b.current[i] - b.previous[i];
    memcpy(b.previous, b.current, sizeof(b.current));

    z.next_in = b.row;
    z.avail_in = sizeof(b.row);
    const int flush = y == HEIGHT - 1 ? Z_FINISH : Z_NO_FLUSH;
    for (;;) {
      const int result = deflate(&z, flush);
      if (result != Z_OK && result != Z_STREAM_END && result != Z_BUF_ERROR)
        return false;
      if (z.avail_out == 0 || result == Z_STREAM_END) {
        if (!WriteChunk(f, "IDAT", b.out, OUT_SIZE - z.avail_out))
          return false;
        z.next_out = b.out;
        z.avail_out = OUT_SIZE;
        if (result == Z_STREAM_END)
          break;
        continue;
      }
      if (z.avail_in == 0 && flush == Z_NO_FLUSH)
        break;
    }
  }
  return true;
}

} // namespace

bool DC_SaveScreenshot(const char *path) {
  const std::unique_ptr<Buffers> buffers(new (std::nothrow) Buffers);
  if (!buffers)
    return false;
  z_stream z{};
  if (deflateInit2(&z, Z_BEST_SPEED, Z_DEFLATED, 13, 6, Z_DEFAULT_STRATEGY) != Z_OK)
    return false;
  FILE *f = fopen(path, "wb");
  bool ok = f != nullptr;
  if (f) {
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    uint8_t header[13] = {};
    PutInt(header, WIDTH);
    PutInt(header + 4, HEIGHT);
    header[8] = 8; // bits
    header[9] = 2; // RGB
    // The last frame may not be shown yet
    for (int i = 0; i < 3; i++)
      vid_waitvbl();
    ok = fwrite(signature, 1, 8, f) == 8 && WriteChunk(f, "IHDR", header, sizeof(header)) &&
         WritePixels(f, z, *buffers) && WriteChunk(f, "IEND", nullptr, 0);
    ok = fclose(f) == 0 && ok;
    if (!ok)
      remove(path); // the card is full
  }
  deflateEnd(&z);
  return ok;
}
