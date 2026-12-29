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

// Makes the game's movies smaller, for make_disc.sh, so that all of them fit on a CD-R. This runs on the computer that makes
// the disc.
//
//   movie_tool <bytes> <output directory> <movie.mve>...
//
// The results have the names of the originals and take up to that many bytes together, counted in sectors of 2048 bytes. They
// are movies of the same kind, with every frame, the size of the picture and the sound unchanged. The originals spend the same
// on each frame, even if nothing moves. This spends it where it can be seen the most.
//
// web/disc_maker.js has the same thing in JavaScript, with the same results to the byte. Calculations are done with integers
// and doubles, in the same order, for that reason.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

// What a chunk is made of. See mveplay.cpp.
constexpr int END_OF_CHUNK = 1, INIT_VIDEO = 5, SOUND_OF_OTHER_LANGUAGE = 9, MAP = 15, VIDEO = 17, UNKNOWN_20 = 20, UNKNOWN_21 = 21;
constexpr size_t FILE_HEADER = 26, VIDEO_HEADER = 14;
constexpr int SECTOR = 2048;

constexpr int WEIGHTS[3] = {3, 5, 2}; // how well the eye sees differences in red, green and blue
constexpr int AVERAGE_WEIGHT = 3;     // of a difference in a block's average color, which is what makes bands on a smooth wall
constexpr int FAR = 1 << 30;
constexpr double COARSE = 400, FINE = 2; // limits for the price of a byte
constexpr double SAMPLED[2] = {40, 110};
constexpr size_t LARGEST_PICTURE = 40000; // as a chunk can't have more than 65535 bytes

int Read16(const uint8_t *p) { return p[0] | p[1] << 8; }
void Write16(Bytes &out, int v) {
  out.push_back(v & 0xFF);
  out.push_back(v >> 8 & 0xFF);
}

// Red, green and blue of each pixel, from 0 to 31
struct Picture {
  std::vector<int16_t> c[3];
  explicit Picture(int pixels) {
    for (auto &v : c)
      v.assign(pixels, 0);
  }
};

struct Segment { // from one cut to the next
  size_t begin, end;  // in the file
  int frames;
  std::vector<uint16_t> buffers[2]; // of the decoder, before the first frame
};

struct Movie {
  std::string name;
  Bytes data;
  int width = 0, height = 0;
  std::vector<Segment> segments;
};

// ---- Reading a movie

// Like decodeFrame16() in libmve. previous is the last frame, and frame has the one before that.
void Decode(uint16_t *frame, const uint16_t *previous, int width, int height, const uint8_t *map, const uint8_t *data,
            size_t size) {
  Bytes copy(data, data + size); // with room for reading past the end of a damaged file
  copy.resize(size + 128);
  const uint8_t *d = copy.data() + 2, *limit = copy.data() + size;
  const uint8_t *offsets = copy.data() + std::min<size_t>(Read16(copy.data()), size);
  const int last = (height - 8) * width + width - 8;
  auto color = [&] {
    const int v = Read16(d);
    d += 2;
    return v;
  };
  for (int block = 0; block < width / 8 * (height / 8); block++) {
    const int start = block / (width / 8) * 8 * width + block % (width / 8) * 8;
    uint16_t *dest = frame + start;
    const int op = block & 1 ? map[block / 2] >> 4 : map[block / 2] & 15;
    if (d > limit || offsets > limit)
      return;
    auto copy_from = [&](const uint16_t *from, int x, int y) {
      const int at = start + x + y * width;
      if (at < 0 || at > last)
        return;
      for (int row = 0; row < 8; row++)
        for (int i = 0; i < 8; i++)
          dest[row * width + i] = from[at + row * width + i];
    };
    // Areas of w * h pixels, each with cells of cw * ch pixels
    auto fill = [&](int x0, int y0, int w, int h, int cw, int ch, const int *colors, int bits) {
      int value = 0, have = 0;
      for (int y = 0; y < h; y += ch) {
        for (int x = 0; x < w; x += cw, value >>= bits, have -= bits) {
          if (!have)
            value = *d++, have = 8;
          for (int j = 0; j < ch; j++)
            for (int i = 0; i < cw; i++)
              dest[(y0 + y + j) * width + x0 + x + i] = colors[value & ((1 << bits) - 1)] & 0x7FFF;
        }
      }
    };
    int c[4];
    switch (op) {
    case 0:
      copy_from(previous, 0, 0);
      break;
    case 2:
    case 3: {
      const int i = *offsets++, sign = op == 2 ? 1 : -1;
      if (i < 56)
        copy_from(frame, sign * (8 + i % 7), sign * (i / 7));
      else
        copy_from(frame, sign * (-14 + (i - 56) % 29), sign * (8 + (i - 56) / 29));
      break;
    }
    case 4: {
      const int i = *offsets++;
      copy_from(previous, (i & 15) - 8, (i >> 4) - 8);
      break;
    }
    case 5: {
      const int x = static_cast<int8_t>(d[0]), y = static_cast<int8_t>(d[1]);
      d += 2;
      copy_from(previous, x, y);
      break;
    }
    case 7:
    case 9: {
      const int count = op == 7 ? 2 : 4;
      for (int i = 0; i < count; i++)
        c[i] = color();
      const bool first = c[0] & 0x8000, third = count == 4 && c[2] & 0x8000;
      if (op == 7)
        fill(0, 0, 8, 8, first ? 2 : 1, first ? 2 : 1, c, 1);
      else
        fill(0, 0, 8, 8, first != third ? 2 : 1, third ? 2 : 1, c, 2);
      break;
    }
    case 8:
    case 10: {
      const int bits = op == 8 ? 1 : 2, count = 2 * bits;
      const bool halves = Read16(d) & 0x8000, rows = halves && Read16(d + 8 * bits) & 0x8000;
      for (int i = 0; i < 4; i++) {
        if (!halves || !(i & 1)) {
          for (int k = 0; k < count; k++)
            c[k] = color();
        }
        if (!rows)
          fill((i & 2) * 2, (i & 1) * 4, 4, 4, 1, 1, c, bits);
        else if (!(i & 1))
          fill(0, i * 2, 8, 4, 1, 1, c, bits);
      }
      break;
    }
    case 11:
    case 12:
    case 13:
    case 14: {
      const int cell = 1 << (op - 11);
      for (int y = 0; y < 8; y += cell)
        for (int x = 0; x < 8; x += cell) {
          const int v = color() & 0x7FFF;
          for (int j = 0; j < cell; j++)
            for (int i = 0; i < cell; i++)
              dest[(y + j) * width + x + i] = v;
        }
      break;
    }
    case 15:
      c[0] = color() & 0x7FFF, c[1] = color() & 0x7FFF;
      for (int i = 0; i < 64; i++)
        dest[(i >> 3) * width + (i & 7)] = c[(i + (i >> 3)) & 1];
      break;
    default: // 1 leaves what was there two frames ago
      break;
    }
  }
}

// Calls each(op, version, data, size) for the parts of a chunk
template <typename F> void ForParts(const uint8_t *chunk, size_t size, F each) {
  for (size_t p = 0; p + 4 <= size;) {
    const size_t n = Read16(chunk + p);
    if (p + 4 + n > size)
      return;
    each(chunk[p + 2], chunk[p + 3], chunk + p + 4, n);
    p += 4 + n;
  }
}

// Finds the cuts. Returns false if this isn't a movie this program knows, which then stays as it is.
bool Scan(Movie &m) {
  const Bytes &f = m.data;
  if (f.size() < FILE_HEADER || memcmp(f.data(), "Interplay MVE File", 18) != 0)
    return false;
  std::vector<uint16_t> buffers[2];
  const uint8_t *map = nullptr;
  bool good = true;
  size_t at = FILE_HEADER;
  std::vector<uint16_t> old; // the last frame
  while (at + 4 <= f.size() && good) {
    const size_t size = Read16(&f[at]), next = at + 4 + size;
    if (next > f.size())
      return false;
    int pictures = 0;
    ForParts(&f[at + 4], size, [&](int op, int version, const uint8_t *d, size_t n) {
      if (op == INIT_VIDEO) {
        good = good && version >= 2 && n >= 8 && Read16(d + 6) == 1;
        if (good && m.width) { // the long movies are several in a row
          good = m.width == Read16(d) * 8 && m.height == Read16(d + 2) * 8;
          return;
        }
        if (!good)
          return;
        m.width = Read16(d) * 8, m.height = Read16(d + 2) * 8;
        good = m.width >= 16 && m.height >= 16 && m.width <= 1024 && m.height <= 1024 && m.width % 16 == 0;
        for (auto &b : buffers)
          b.assign(good ? m.width * m.height : 0, 0);
      } else if (op == MAP) {
        good = good && n == size_t(m.width * m.height / 128);
        map = d;
      } else if (op == VIDEO) {
        good = good && m.width && map && n >= VIDEO_HEADER + 2 && ++pictures == 1;
        if (!good)
          return;
        std::vector<uint16_t> before[2];
        const bool first = m.segments.empty();
        if (first || m.segments.back().frames >= 24)
          before[0] = buffers[0], before[1] = buffers[1];
        if (d[12] & 1)
          buffers[0].swap(buffers[1]);
        Decode(buffers[0].data(), buffers[1].data(), m.width, m.height, map, d + VIDEO_HEADER, n - VIDEO_HEADER);
        // It is a cut if most of the picture changed a lot
        int changed = 0, count = 0;
        if (!before[0].empty() && !first) {
          for (int i = 5; i < m.width * m.height; i += 37, count++) {
            const int a = buffers[0][i], b = buffers[1][i];
            changed += abs((a >> 10) - (b >> 10)) + abs((a >> 5 & 31) - (b >> 5 & 31)) + abs((a & 31) - (b & 31)) > 6;
          }
        }
        if (first || (count && changed * 2 > count)) {
          if (!first)
            m.segments.back().end = at;
          m.segments.push_back({first ? FILE_HEADER : at, 0, 0, {std::move(before[0]), std::move(before[1])}});
        }
        m.segments.back().frames++;
      }
    });
    at = next;
  }
  if (!good || m.segments.empty())
    return false;
  m.segments.back().end = at;
  return true;
}

// ---- Compressing

struct Choice {
  double cost = 1e30;
  int op = 0, offset = -1, size = 0;
  uint8_t data[128];
};

class Encoder {
public:
  Encoder(int width, int height)
      : W(width), H(height), source(width * height), result{Picture(width * height), Picture(width * height)},
        motion(width / 8 * (height / 8) * 2) {}

  // Appends the map and the picture. known: how many of the last two frames can be used.
  void Frame(const uint16_t *frame, int known, double price, const uint8_t *header, int version, Bytes &out) {
    for (int i = 0; i < W * H; i++) {
      source.c[0][i] = frame[i] >> 10 & 31;
      source.c[1][i] = frame[i] >> 5 & 31;
      source.c[2][i] = frame[i] & 31;
    }
    current ^= 1;
    const int blocks = W / 8 * (H / 8);
    const std::vector<int16_t> motion_before = motion;
    std::vector<Choice> choices(blocks);
    size_t size;
    for (;; price *= 1.5) {
      size = VIDEO_HEADER + 2;
      motion = motion_before;
      for (int i = 0; i < blocks; i++) {
        choices[i] = Choice();
        Block(i, known, price, choices[i]);
        size += choices[i].size + (choices[i].offset >= 0);
      }
      if (size <= LARGEST_PICTURE)
        break;
    }
    // As the blocks only refer to finished frames, all can be drawn at the end
    Bytes offsets;
    Write16(out, blocks / 2);
    out.push_back(MAP);
    out.push_back(0);
    for (int i = 0; i < blocks; i += 2)
      out.push_back(choices[i].op | choices[i + 1].op << 4);
    Write16(out, size);
    out.push_back(VIDEO);
    out.push_back(version);
    out.insert(out.end(), header, header + VIDEO_HEADER);
    out[out.size() - 2] |= 1; // goes to the other buffer than the last frame, which the first one of a movie doesn't
    const size_t start = out.size();
    Write16(out, 0);
    for (const Choice &c : choices) {
      if (c.offset >= 0)
        offsets.push_back(c.offset);
      out.insert(out.end(), c.data, c.data + c.size);
    }
    const size_t length = out.size() - start;
    out[start] = length & 0xFF;
    out[start + 1] = length >> 8;
    out.insert(out.end(), offsets.begin(), offsets.end());

    std::vector<uint16_t> pixels[2];
    for (int k = 0; k < 2; k++) {
      const Picture &p = result[current ^ k];
      pixels[k].resize(W * H);
      for (int i = 0; i < W * H; i++)
        pixels[k][i] = p.c[0][i] << 10 | p.c[1][i] << 5 | p.c[2][i];
    }
    Decode(pixels[0].data(), pixels[1].data(), W, H, &out[start - VIDEO_HEADER - 4 - blocks / 2], &out[start],
           out.size() - start);
    Picture &p = result[current];
    for (int i = 0; i < W * H; i++) {
      p.c[0][i] = pixels[0][i] >> 10;
      p.c[1][i] = pixels[0][i] >> 5 & 31;
      p.c[2][i] = pixels[0][i] & 31;
    }
  }

  // For starting in the middle, where the frames before would be about like the originals
  void Assume(const std::vector<uint16_t> &last, const std::vector<uint16_t> &before) {
    for (int k = 0; k < 2; k++) {
      const auto &from = k ? before : last;
      Picture &p = result[current ^ k];
      for (int i = 0; i < W * H; i++) {
        p.c[0][i] = from[i] >> 10 & 31;
        p.c[1][i] = from[i] >> 5 & 31;
        p.c[2][i] = from[i] & 31;
      }
    }
  }

private:
  int W, H;
  Picture source, result[2];
  int current = 0;
  std::vector<int16_t> motion; // of the blocks of the last frame, and of this one as far as it's done
  int16_t px[64][3];           // the block
  int sums[3];                 // of the result minus the block
  int16_t colors[4][3];
  uint8_t which[64];

  // Stops when it isn't the best anymore
  int Distance(int at, const Picture &p, int from, int best) const {
    int total = 0;
    for (int y = 0; y < 8; y++, at += W, from += W) {
      for (int k = 0; k < 3; k++) {
        const int16_t *a = &source.c[k][at], *b = &p.c[k][from];
        int sum = 0;
        for (int x = 0; x < 8; x++)
          sum += (a[x] - b[x]) * (a[x] - b[x]);
        total += sum * WEIGHTS[k];
      }
      if (total >= best)
        return total;
    }
    return total;
  }

  int AverageError() const {
    int total = 0;
    for (int k = 0; k < 3; k++)
      total += WEIGHTS[k] * sums[k] * sums[k];
    return AVERAGE_WEIGHT * total >> 6;
  }

  // Finds the best colors for the pixels. Returns the difference, and adds to sums.
  int Colors(const int16_t (*p)[3], int n, int count) {
    int total[3] = {};
    for (int i = 0; i < n; i++)
      for (int k = 0; k < 3; k++)
        total[k] += p[i][k];
    if (count == 1) {
      int error = 0;
      for (int k = 0; k < 3; k++) {
        colors[0][k] = (total[k] + n / 2) / n;
        for (int i = 0; i < n; i++)
          error += WEIGHTS[k] * (p[i][k] - colors[0][k]) * (p[i][k] - colors[0][k]);
        sums[k] += colors[0][k] * n - total[k];
      }
      return error;
    }
    // Start with equal parts of the direction in which they differ the most
    double c[6] = {};
    for (int i = 0; i < n; i++) {
      const double r = p[i][0] * n - total[0], g = p[i][1] * n - total[1], b = p[i][2] * n - total[2];
      c[0] += r * r, c[1] += r * g, c[2] += r * b, c[3] += g * g, c[4] += g * b, c[5] += b * b;
    }
    double x = 0.6, y = 0.7, z = 0.4;
    for (int i = 0; i < 4; i++) {
      const double a = c[0] * x + c[1] * y + c[2] * z, b = c[1] * x + c[3] * y + c[4] * z, d = c[2] * x + c[4] * y + c[5] * z;
      const double length = std::sqrt(a * a + b * b + d * d);
      if (length < 1e-6)
        break;
      x = a / length, y = b / length, z = d / length;
    }
    double t[64], low = 1e9, high = -1e9;
    for (int i = 0; i < n; i++) {
      t[i] = p[i][0] * x + p[i][1] * y + p[i][2] * z;
      low = std::min(low, t[i]);
      high = std::max(high, t[i]);
    }
    for (int i = 0; i < n; i++)
      which[i] = high - low < 1e-3 ? 0 : std::min(count - 1, static_cast<int>((t[i] - low) / (high - low) * count));

    int best = FAR, best_sums[3] = {};
    int16_t best_colors[4][3];
    uint8_t best_which[64];
    for (int pass = 0; pass < 4; pass++) {
      int s[4][4] = {};
      for (int i = 0; i < n; i++) {
        int *to = s[which[i]];
        to[0] += p[i][0], to[1] += p[i][1], to[2] += p[i][2], to[3]++;
      }
      for (int k = 0; k < count; k++) {
        const int m = s[k][3];
        for (int j = 0; j < 3; j++)
          colors[k][j] = m ? (s[k][j] + m / 2) / m : p[k * n / count][j];
      }
      int error = 0, got[3] = {};
      for (int i = 0; i < n; i++) {
        int nearest = FAR, w = 0;
        for (int k = 0; k < count; k++) {
          const int d = Difference(p[i], colors[k]);
          if (d < nearest)
            nearest = d, w = k;
        }
        which[i] = w;
        error += nearest;
        for (int j = 0; j < 3; j++)
          got[j] += colors[w][j];
      }
      if (error >= best)
        break;
      best = error;
      memcpy(best_sums, got, sizeof(got));
      memcpy(best_colors, colors, sizeof(colors));
      memcpy(best_which, which, n);
    }
    memcpy(colors, best_colors, sizeof(colors));
    memcpy(which, best_which, n);
    for (int k = 0; k < 3; k++)
      sums[k] += best_sums[k] - total[k];
    return best;
  }

  static int Difference(const int16_t *a, const int16_t *b) {
    const int r = a[0] - b[0], g = a[1] - b[1], bl = a[2] - b[2];
    return WEIGHTS[0] * r * r + WEIGHTS[1] * g * g + WEIGHTS[2] * bl * bl;
  }

  static uint8_t *Put16(uint8_t *to, int v) {
    to[0] = v & 0xFF;
    to[1] = v >> 8;
    return to + 2;
  }

  uint8_t *PutColors(uint8_t *to, int count, bool first = false, bool third = false) const {
    for (int k = 0; k < count; k++) {
      const int flag = (k == 0 && first) || (k == 2 && third) ? 0x8000 : 0;
      to = Put16(to, colors[k][0] << 10 | colors[k][1] << 5 | colors[k][2] | flag);
    }
    return to;
  }

  uint8_t *PutWhich(uint8_t *to, int n, int bits) const {
    for (int i = 0; i < n; i += 8 / bits) {
      int v = 0;
      for (int k = 0; k < 8 / bits; k++)
        v |= which[i + k] << (k * bits);
      *to++ = v;
    }
    return to;
  }

  // Colors the block from the four it has, in cells
  int Cells(int w, int h, int count, uint8_t *to) {
    const int bits = count / 2;
    int total = 0, value = 0, have = 0;
    for (int y = 0; y < 8; y += h) {
      for (int x = 0; x < 8; x += w) {
        int nearest = FAR, best = 0;
        for (int k = 0; k < count; k++) {
          int d = 0;
          for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++)
              d += Difference(px[(y + j) * 8 + x + i], colors[k]);
          if (d < nearest)
            nearest = d, best = k;
        }
        total += nearest;
        for (int j = 0; j < 3; j++) {
          sums[j] += colors[best][j] * w * h;
          for (int i = 0; i < w * h; i++)
            sums[j] -= px[(y + i / w) * 8 + x + i % w][j];
        }
        value |= best << have;
        have += bits;
        if (have == 8) {
          *to++ = value;
          value = have = 0;
        }
      }
    }
    return total;
  }

  void Offer(Choice &c, double price, int op, int error, const uint8_t *data, int size, int offset = -1) const {
    const double cost = error + AverageError() + price * (size + (offset >= 0));
    if (cost >= c.cost)
      return;
    c.cost = cost;
    c.op = op;
    c.offset = offset;
    c.size = size;
    if (size)
      memcpy(c.data, data, size);
  }

  void OfferCopy(Choice &c, double price, int op, int at, const Picture &p, int from, const uint8_t *data, int size,
                 int offset = -1) {
    const int error = Distance(at, p, from, FAR);
    for (int k = 0; k < 3; k++) {
      sums[k] = 0;
      for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
          sums[k] += p.c[k][from + y * W + x] - source.c[k][at + y * W + x];
    }
    Offer(c, price, op, error, data, size, offset);
  }

  void Search(int index, int at, int bx, int by, int *mx, int *my, double price) {
    const Picture &last = result[current ^ 1];
    int best = FAR, x = 0, y = 0;
    auto attempt = [&](int tx, int ty) {
      if (abs(tx) > 127 || abs(ty) > 127 || bx + tx < 0 || by + ty < 0 || bx + tx + 8 > W || by + ty + 8 > H)
        return;
      const int d = Distance(at, last, at + tx + ty * W, best);
      if (d < best)
        best = d, x = tx, y = ty;
    };
    auto refine = [&](int step) {
      for (; step; step >>= 1) {
        for (int i = 0; i < 4; i++) {
          const int cx = x, cy = y;
          for (int k = 0; k < 9; k++)
            attempt(cx + (k % 3 - 1) * step, cy + (k / 3 - 1) * step);
          if (cx == x && cy == y)
            break;
        }
      }
    };
    const int across = W / 8;
    attempt(motion[index * 2], motion[index * 2 + 1]); // the last frame's
    if (bx)
      attempt(motion[index * 2 - 2], motion[index * 2 - 1]);
    if (by) {
      attempt(motion[(index - across) * 2], motion[(index - across) * 2 + 1]);
      if (bx + 8 < W)
        attempt(motion[(index - across) * 2 + 2], motion[(index - across) * 2 + 3]);
    }
    refine(1);
    if (best > price * 6) {
      for (int ty = -8; ty <= 8; ty += 4)
        for (int tx = -8; tx <= 8; tx += 4)
          attempt(tx, ty);
      refine(2);
    }
    if (best > price * 16) {
      for (int ty = -24; ty <= 24; ty += 8)
        for (int tx = -40; tx <= 40; tx += 8)
          attempt(tx, ty);
      refine(4);
    }
    *mx = x, *my = y;
  }

  void Block(int index, int known, double price, Choice &c) {
    const int across = W / 8, bx = index % across * 8, by = index / across * 8, at = by * W + bx;
    int total[3] = {}, squares = 0;
    for (int k = 0; k < 3; k++) {
      const int16_t *from = &source.c[k][at];
      int sum = 0;
      for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
          const int v = from[y * W + x];
          px[y * 8 + x][k] = v;
          total[k] += v;
          sum += v * v;
        }
      squares += WEIGHTS[k] * (sum * 64 - total[k] * total[k]);
    }
    // Flaws show in smooth areas, but not where there is a lot of detail
    const double detail = squares / 64;
    price *= 0.3 + 1.1 * std::min(1.0, std::sqrt(detail / 25600));

    motion[index * 2] = motion[index * 2 + 1] = 0;
    if (known >= 1)
      OfferCopy(c, price, 0, at, result[current ^ 1], at, nullptr, 0);
    if (known >= 2)
      OfferCopy(c, price, 1, at, result[current], at, nullptr, 0);
    if (c.cost <= price)
      return;
    if (known >= 1) {
      int x, y;
      Search(index, at, bx, by, &x, &y, price);
      if (x || y) {
        motion[index * 2] = x, motion[index * 2 + 1] = y;
        const int from = at + x + y * W;
        if (x >= -8 && x < 8 && y >= -8 && y < 8) {
          OfferCopy(c, price, 4, at, result[current ^ 1], from, nullptr, 0, (y + 8) << 4 | (x + 8));
        } else {
          const uint8_t d[2] = {static_cast<uint8_t>(x & 0xFF), static_cast<uint8_t>(y & 0xFF)};
          OfferCopy(c, price, 5, at, result[current ^ 1], from, d, 2);
        }
      }
    }
    if (c.cost <= price * 2)
      return;

    uint8_t data[128], *to;
    int error;
    auto start = [&] { sums[0] = sums[1] = sums[2] = 0; };
    int16_t part[32][3];
    auto take = [&](int x0, int y0, int w, int h) {
      for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
          memcpy(part[y * w + x], px[(y0 + y) * 8 + x0 + x], sizeof(part[0]));
    };

    start();
    error = Colors(px, 64, 1);
    Offer(c, price, 14, error, data, PutColors(data, 1) - data);
    // Two colors like on a chess board, for what is between them
    {
      uint8_t *next = data;
      int one[3], two[3];
      start();
      for (int k = 0; k < 3; k++) {
        const int twice = (total[k] + 16) >> 5; // of the average
        one[k] = twice >> 1, two[k] = std::min(31, twice - one[k]);
        sums[k] = (one[k] + two[k]) * 32 - total[k];
      }
      error = 0;
      for (int i = 0; i < 64; i++) {
        const int *v = (i + (i >> 3)) & 1 ? two : one;
        for (int k = 0; k < 3; k++)
          error += WEIGHTS[k] * (px[i][k] - v[k]) * (px[i][k] - v[k]);
      }
      next = Put16(next, one[0] << 10 | one[1] << 5 | one[2]);
      Put16(next, two[0] << 10 | two[1] << 5 | two[2]);
      Offer(c, price, 15, error, data, 4);
    }
    start();
    error = 0;
    to = data;
    for (int i = 0; i < 4; i++) {
      take((i & 1) * 4, (i & 2) * 2, 4, 4);
      error += Colors(part, 16, 1);
      to = PutColors(to, 1);
    }
    Offer(c, price, 13, error, data, 8);

    start();
    error = Colors(px, 64, 2);
    to = PutColors(data, 2);
    PutWhich(to, 64, 1);
    Offer(c, price, 7, error, data, 12);
    start();
    error = Cells(2, 2, 2, PutColors(data, 2, true));
    Offer(c, price, 7, error, data, 6);
    if (c.cost <= price * 10)
      return;

    // Two or four colors, in halves or quarters
    auto parts = [&](int op, int count, int layout) {
      start();
      int sum = 0;
      uint8_t *p = data;
      const int bits = count / 2;
      for (int i = 0; i < (layout == 2 ? 4 : 2); i++) {
        if (layout == 0)
          take(0, i * 4, 8, 4);
        else if (layout == 1)
          take(i * 4, 0, 4, 8);
        else
          take((i & 2) * 2, (i & 1) * 4, 4, 4);
        const int n = layout == 2 ? 16 : 32;
        sum += Colors(part, n, count);
        p = PutColors(p, count, layout == 0 || (layout == 1 && i == 0));
        p = PutWhich(p, n, bits);
      }
      Offer(c, price, op, sum, data, p - data);
    };
    for (int layout = 0; layout < 3; layout++)
      parts(8, 2, layout);

    start();
    error = Colors(px, 64, 4);
    to = PutColors(data, 4);
    PutWhich(to, 64, 2);
    Offer(c, price, 9, error, data, 24);
    start();
    error = Cells(2, 2, 4, PutColors(data, 4, false, true));
    Offer(c, price, 9, error, data, 12);
    start();
    error = Cells(2, 1, 4, PutColors(data, 4, true, false));
    Offer(c, price, 9, error, data, 16);
    start();
    error = Cells(1, 2, 4, PutColors(data, 4, true, true));
    Offer(c, price, 9, error, data, 16);
    if (c.cost <= price * 26)
      return;
    for (int layout = 0; layout < 3; layout++)
      parts(10, 4, layout);
    start();
    to = data;
    for (int i = 0; i < 64; i++)
      to = Put16(to, px[i][0] << 10 | px[i][1] << 5 | px[i][2]);
    Offer(c, price, 11, 0, data, 128);
  }
};

// Compresses a segment, or if sample is set, only some frames of it. Returns the size of the pictures then, for all frames.
double Compress(const Movie &m, const Segment &s, double price, bool sample, Bytes *result) {
  Encoder encoder(m.width, m.height);
  std::vector<uint16_t> buffers[2] = {s.buffers[0], s.buffers[1]};
  const uint8_t *map = nullptr;
  const Bytes &f = m.data;
  int frame = 0;
  Bytes out;
  double first = 0, others = 0;
  int count = 0;
  for (size_t at = s.begin; at < s.end;) {
    const size_t size = Read16(&f[at]), start = out.size();
    if (result)
      out.insert(out.end(), &f[at], &f[at + 4]);
    ForParts(&f[at + 4], size, [&](int op, int version, const uint8_t *d, size_t n) {
      if (op == MAP) {
        map = d;
      } else if (op == VIDEO) {
        if (d[12] & 1)
          buffers[0].swap(buffers[1]);
        std::vector<uint16_t> before;
        const int phase = frame % 48;
        if (sample && frame && phase == 24)
          before = buffers[0];
        Decode(buffers[0].data(), buffers[1].data(), m.width, m.height, map, d + VIDEO_HEADER, n - VIDEO_HEADER);
        if (!sample) {
          encoder.Frame(buffers[0].data(), std::min(frame, 2), price, d, version, out);
        } else if (frame == 0 || (phase >= 24 && phase < 35)) {
          if (phase == 24)
            encoder.Assume(buffers[1], before);
          Bytes one;
          encoder.Frame(buffers[0].data(), frame ? 2 : 0, price, d, version, one);
          const double video = one.size() - 8.0 - m.width * m.height / 128;
          if (frame == 0)
            first = video;
          else if (phase > 26) // the first ones repair what the start left
            others += video, count++;
        }
        frame++;
      } else if (result && op != SOUND_OF_OTHER_LANGUAGE && op != UNKNOWN_20 && op != UNKNOWN_21) {
        Write16(out, n);
        out.push_back(op);
        out.push_back(version);
        out.insert(out.end(), d, d + n);
      }
    });
    if (result) {
      const size_t length = out.size() - start - 4;
      out[start] = length & 0xFF;
      out[start + 1] = length >> 8;
    }
    at += 4 + size;
  }
  if (result)
    result->swap(out);
  return first + (count ? others / count : first / 8) * (frame - 1);
}

// Everything but the pictures
size_t FixedSize(const Movie &m, const Segment &s) {
  size_t total = 0;
  for (size_t at = s.begin; at < s.end;) {
    const size_t size = Read16(&m.data[at]);
    total += 4;
    ForParts(&m.data[at + 4], size, [&](int op, int, const uint8_t *, size_t n) {
      if (op == VIDEO)
        total += 4;
      else if (op != SOUND_OF_OTHER_LANGUAGE && op != UNKNOWN_20 && op != UNKNOWN_21)
        total += 4 + n;
    });
    at += 4 + size;
  }
  return total;
}

template <typename F> void Parallel(size_t count, const char *what, F run) {
  std::atomic<size_t> next{0}, done{0};
  std::vector<std::thread> threads;
  for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); t++)
    threads.emplace_back([&] {
      for (size_t i; (i = next++) < count;) {
        run(i);
        fprintf(stderr, "\r%s: %zu%%  ", what, ++done * 100 / count);
      }
    });
  for (auto &t : threads)
    t.join();
  fputc('\n', stderr);
}

struct Job {
  const Movie *movie;
  const Segment *segment;
  double sampled[2]; // sizes of the pictures
  Bytes out;
  double price;
};

} // namespace

int main(int argc, char **argv) {
  if (argc < 4) {
    fprintf(stderr, "usage: movie_tool <bytes> <output directory> <movie.mve>...\n");
    return 1;
  }
  double budget = atof(argv[1]);
  std::vector<std::unique_ptr<Movie>> movies;
  for (int i = 3; i < argc; i++) {
    auto m = std::make_unique<Movie>();
    m->name = argv[i];
    FILE *f = fopen(argv[i], "rb");
    if (!f) {
      perror(argv[i]);
      return 1;
    }
    fseek(f, 0, SEEK_END);
    m->data.resize(ftell(f));
    rewind(f);
    const bool ok = fread(m->data.data(), 1, m->data.size(), f) == m->data.size();
    fclose(f);
    if (!ok) {
      fprintf(stderr, "%s: can't be read\n", argv[i]);
      return 1;
    }
    movies.push_back(std::move(m));
  }
  Parallel(movies.size(), "Looking for cuts", [&](size_t i) {
    if (!Scan(*movies[i]))
      movies[i]->segments.clear();
  });

  std::vector<Job> jobs;
  double fixed = 0;
  for (const auto &m : movies) {
    budget -= SECTOR; // the last sector of each isn't full
    if (m->segments.empty())
      fixed += m->data.size();
    else
      fixed += FILE_HEADER;
    for (const Segment &s : m->segments) {
      fixed += FixedSize(*m, s);
      jobs.push_back({m.get(), &s, {}, {}, 0});
    }
  }
  std::vector<size_t> order(jobs.size());
  for (size_t i = 0; i < order.size(); i++)
    order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return jobs[a].segment->frames > jobs[b].segment->frames; });

  Parallel(jobs.size() * 2, "Measuring", [&](size_t i) {
    Job &j = jobs[order[i / 2]];
    j.sampled[i % 2] = Compress(*j.movie, *j.segment, SAMPLED[i % 2], true, nullptr);
  });
  double sizes[2] = {};
  for (const Job &j : jobs)
    for (int k = 0; k < 2; k++)
      sizes[k] += j.sampled[k];
  // The size goes down with a power of the price
  const double power = std::log(sizes[0] / sizes[1]) / std::log(SAMPLED[1] / SAMPLED[0]);
  const double room = std::max(1.0, (budget - fixed) * 0.99);
  double price = std::min(COARSE, std::max(FINE, SAMPLED[0] * std::pow(sizes[0] / room, 1 / power)));
  price = std::round(price * 8) / 8;
  Parallel(jobs.size(), "Compressing", [&](size_t i) {
    Job &j = jobs[order[i]];
    j.price = price;
    Compress(*j.movie, *j.segment, price, false, &j.out);
  });
  double total = 0;
  for (const auto &m : movies)
    total += m->segments.empty() ? m->data.size() : FILE_HEADER;
  for (const Job &j : jobs)
    total += j.out.size();
  fprintf(stderr, "price %.3f, power %.3f: %.0f of %.0f bytes\n", price, power, total, budget);

  // The estimate isn't exact, so do some again to use the rest or to save what is too much
  for (int round = 0; round < 12; round++) {
    const bool over = total > budget;
    double want = over ? (total - budget) * 1.15 : (budget - total) * 0.9;
    if (!over && want < budget * 0.004)
      break;
    const double factor = over ? 1.3 : 1 / 1.3, change = std::abs(1 - std::pow(factor, -power));
    std::vector<size_t> again;
    double lowest = 1e9;
    for (const Job &j : jobs)
      lowest = std::min(lowest, j.price);
    for (int pass = 0; pass < 2 && again.empty(); pass++) {
      for (size_t i : order) {
        const Job &j = jobs[i];
        const double gain = std::max(0.0, j.out.size() - double(FixedSize(*j.movie, *j.segment))) * change;
        // If all parts would save too much, take one
        if (j.price > lowest * 1.01 || (gain > want && !(over && pass && again.empty())))
          continue;
        want -= gain;
        again.push_back(i);
      }
    }
    if (again.empty())
      break;
    std::vector<Bytes> outs(again.size());
    Parallel(again.size(), "Adjusting", [&](size_t i) {
      const Job &j = jobs[again[i]];
      Compress(*j.movie, *j.segment, j.price * factor, false, &outs[i]);
    });
    for (size_t i = 0; i < again.size(); i++) {
      Job &j = jobs[again[i]];
      const double now = total - j.out.size() + outs[i].size();
      if (!over && now > budget)
        continue;
      total = now;
      j.price *= factor;
      j.out.swap(outs[i]);
    }
    fprintf(stderr, "now %.0f of %.0f bytes\n", total, budget);
    if (!over)
      break;
  }
  if (total > budget) {
    fprintf(stderr, "The movies don't fit in %s bytes\n", argv[1]);
    return 2;
  }

  size_t next = 0;
  for (const auto &m : movies) {
    const std::string path = std::string(argv[2]) + "/" + m->name.substr(m->name.find_last_of('/') + 1);
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) {
      perror(path.c_str());
      return 1;
    }
    bool ok = m->segments.empty() ? fwrite(m->data.data(), 1, m->data.size(), f) == m->data.size()
                                  : fwrite(m->data.data(), 1, FILE_HEADER, f) == FILE_HEADER;
    for (size_t i = 0; i < m->segments.size(); i++, next++)
      ok = fwrite(jobs[next].out.data(), 1, jobs[next].out.size(), f) == jobs[next].out.size() && ok;
    if (fclose(f) != 0 || !ok) {
      fprintf(stderr, "%s: can't be written\n", path.c_str());
      return 1;
    }
  }
  fprintf(stderr, "%.0f of %.0f bytes used\n", total, budget);
  return 0;
}
