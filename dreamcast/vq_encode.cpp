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

#include "vq.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr int DIMS = 16; // 4 texels of red, green, blue and alpha
constexpr int MAX_CODES = 256;
// How much the eye minds an error, by color. The alpha of a texture that is on or off comes before everything else.
constexpr int WEIGHT[3] = {3, 6, 1};
constexpr int WEIGHT_ALPHA = 4;
constexpr int WEIGHT_CUTOUT = 60;

struct Block {
  uint8_t c[DIMS];
};

struct Cluster {
  uint32_t first, count;
  float error; // of all of its blocks
  int axis;    // where they differ most
  float middle;
};

// Too large for the stack of the console
struct Tables {
  Cluster clusters[MAX_CODES];
  uint8_t book[MAX_CODES][DIMS]; // what the colors are rounded to
  uint32_t sums[MAX_CODES][DIMS], members[MAX_CODES];
};

struct Work {
  const Block *blocks;
  uint16_t *order; // the blocks of each cluster follow each other
  int weight[DIMS];
};

void Measure(const Work &w, Cluster *cl) {
  uint32_t sum[DIMS] = {}, squares[DIMS] = {};
  const uint16_t *order = w.order + cl->first;
  for (uint32_t i = 0; i < cl->count; i++) {
    const uint8_t *c = w.blocks[order[i]].c;
    for (int d = 0; d < DIMS; d++) {
      const uint32_t v = c[d];
      sum[d] += v;
      squares[d] += v * v;
    }
  }
  const float scale = 1.0f / cl->count;
  float most = -1;
  cl->error = 0;
  for (int d = 0; d < DIMS; d++) {
    const float mean = sum[d] * scale;
    const float error = (squares[d] - mean * sum[d]) * w.weight[d];
    cl->error += error;
    if (error > most)
      most = error, cl->axis = d, cl->middle = mean;
  }
}

inline uint32_t Spread(uint32_t v) {
  v = (v | v << 8) & 0x00FF00FF;
  v = (v | v << 4) & 0x0F0F0F0F;
  v = (v | v << 2) & 0x33333333;
  return (v | v << 1) & 0x55555555;
}

void ReadTexel(uint16_t pixel, bool is_4444, uint8_t *c) {
  if (is_4444) {
    c[0] = pixel >> 8 & 15, c[1] = pixel >> 4 & 15, c[2] = pixel & 15, c[3] = pixel >> 12;
  } else if (pixel & 0x8000) {
    c[0] = pixel >> 10 & 31, c[1] = pixel >> 5 & 31, c[2] = pixel & 31, c[3] = 31;
  } else {
    c[0] = c[1] = c[2] = c[3] = 0;
  }
}

int CodesFor(int size) { return size >= 128 ? 256 : size >= 64 ? 128 : 48; }

} // namespace

uint32_t VQ_Key(const char *name, uint32_t file_size, uint32_t offset) {
  uint32_t hash = 2166136261u;
  auto add = [&hash](uint32_t v) { hash = (hash ^ v) * 16777619u; };
  for (; *name; name++)
    add(*name >= 'A' && *name <= 'Z' ? *name + 32 : static_cast<uint8_t>(*name));
  for (uint32_t v : {file_size, offset}) {
    for (int i = 0; i < 4; i++)
      add(v >> (i * 8) & 255);
  }
  return hash;
}

void VQ_MakeLevel(const uint16_t *src, int src_size, uint16_t *dest, bool is_4444) {
  for (int y = 0; y < src_size / 2; y++) {
    for (int x = 0; x < src_size / 2; x++) {
      const uint16_t *p = src + y * 2 * src_size + x * 2;
      const uint16_t from[4] = {p[0], p[1], p[src_size], p[src_size + 1]};
      int r = 0, g = 0, b = 0, a = 0;
      for (uint16_t pixel : from) {
        if (is_4444) {
          a += pixel >> 12, r += pixel >> 8 & 15, g += pixel >> 4 & 15, b += pixel & 15;
        } else if (pixel & 0x8000) {
          r += pixel >> 10 & 31, g += pixel >> 5 & 31, b += pixel & 31;
        } else {
          a++;
        }
      }
      if (is_4444)
        *dest++ = a / 4 << 12 | r / 4 << 8 | g / 4 << 4 | b / 4;
      else
        *dest++ = a > 2 ? 0 : 0x8000 | r / 4 << 10 | g / 4 << 5 | b / 4;
    }
  }
}

size_t VQ_TempSize(int size) {
  const size_t blocks = VQ_CodesSize(size) - 1;
  return sizeof(Tables) + blocks * (sizeof(Block) + 2 * sizeof(uint16_t));
}

float VQ_Compress(const uint16_t *const *levels, int size, bool is_4444, bool file_mips, int passes, void *temp,
                  std::vector<uint8_t> *out) {
  // All blocks of all levels but the 1x1 one, in the order in which their codes are
  const int count = VQ_CodesSize(size) - 1, in_largest = size * size / 4;
  auto *tables = static_cast<Tables *>(temp);
  auto *blocks = reinterpret_cast<Block *>(tables + 1);
  auto *order = reinterpret_cast<uint16_t *>(blocks + count), *code_of = order + count;
  bool has_alpha = false;
  int level = 0;
  for (int s = size; s >= 2; s /= 2, level++) {
    Block *dest = blocks + VQ_LevelOffset(s) - 1;
    const uint16_t *src = levels[level];
    for (int y = 0; y < s / 2; y++) {
      for (int x = 0; x < s / 2; x++) {
        const uint16_t *p = src + y * 2 * s + x * 2;
        uint8_t *c = dest[Spread(x) << 1 | Spread(y)].c;
        ReadTexel(p[0], is_4444, c);
        ReadTexel(p[s], is_4444, c + 4);
        ReadTexel(p[1], is_4444, c + 8);
        ReadTexel(p[s + 1], is_4444, c + 12);
        if (s == size)
          has_alpha |= !(p[0] & p[1] & p[s] & p[s + 1] & 0x8000);
      }
    }
  }

  Work w;
  w.blocks = blocks;
  w.order = order;
  for (int d = 0; d < DIMS; d++)
    w.weight[d] = (d & 3) == 3 ? (is_4444 ? WEIGHT_ALPHA : WEIGHT_CUTOUT) : WEIGHT[d & 3];
  for (int i = 0; i < count; i++)
    order[i] = i;

  // Split the group with the largest error until there are enough
  Cluster *clusters = tables->clusters;
  const int max_codes = CodesFor(size);
  int codes = 1;
  clusters[0] = {0, static_cast<uint32_t>(count), 0, 0, 0};
  Measure(w, &clusters[0]);
  while (codes < max_codes) {
    int worst = 0;
    for (int i = 1; i < codes; i++) {
      if (clusters[i].error > clusters[worst].error)
        worst = i;
    }
    Cluster &a = clusters[worst];
    if (a.error <= 0.01f)
      break; // no loss at all
    uint16_t *begin = order + a.first, *end = begin + a.count;
    const int axis = a.axis;
    const float middle = a.middle;
    uint16_t *cut = std::partition(begin, end, [&](uint16_t b) { return blocks[b].c[axis] <= middle; });
    if (cut == begin || cut == end)
      break;
    Cluster &b = clusters[codes++];
    b.first = cut - order;
    b.count = end - cut;
    a.count = cut - begin;
    Measure(w, &a);
    Measure(w, &b);
  }
  for (int i = 0; i < codes; i++) {
    for (uint32_t k = 0; k < clusters[i].count; k++)
      code_of[order[clusters[i].first + k]] = i;
  }

  auto &book = tables->book;
  auto &sums = tables->sums;
  auto &members = tables->members;
  auto average = [&]() {
    memset(sums, 0, sizeof(sums));
    memset(members, 0, sizeof(members));
    for (int i = 0; i < count; i++) {
      uint32_t *sum = sums[code_of[i]];
      members[code_of[i]]++;
      for (int d = 0; d < DIMS; d++)
        sum[d] += blocks[i].c[d];
    }
    for (int k = 0; k < codes; k++) {
      const uint32_t n = members[k];
      if (!n)
        continue; // stays as it was
      for (int t = 0; t < DIMS; t += 4) {
        const uint32_t *sum = &sums[k][t];
        if (is_4444) {
          for (int d = 0; d < 4; d++)
            book[k][t + d] = (sum[d] + n / 2) / n;
        } else {
          // Texels which aren't there have no color, so they don't count
          const uint32_t there = sum[3] / 31;
          const bool visible = there * 2 >= n;
          for (int d = 0; d < 3; d++)
            book[k][t + d] = visible ? (sum[d] + there / 2) / there : 0;
          book[k][t + 3] = visible ? 31 : 0;
        }
      }
    }
  };
  auto distance = [&](const uint8_t *a, const uint8_t *b, int limit) {
    int sum = 0;
    for (int t = 0; t < DIMS; t += 4) {
      for (int d = t; d < t + 4; d++) {
        const int e = a[d] - b[d];
        sum += e * e * w.weight[d];
      }
      if (sum >= limit)
        break;
    }
    return sum;
  };
  average();
  for (int pass = 0; pass < passes; pass++) {
    int changed = 0, farthest = 0, farthest_distance = 0;
    for (int i = 0; i < count; i++) {
      int best = code_of[i], best_distance = distance(blocks[i].c, book[best], 1 << 30);
      for (int k = 0; k < codes && best_distance; k++) {
        const int d = distance(blocks[i].c, book[k], best_distance);
        if (d < best_distance)
          best_distance = d, best = k;
      }
      changed += best != code_of[i];
      code_of[i] = best;
      if (best_distance > farthest_distance)
        farthest_distance = best_distance, farthest = i;
    }
    if (pass == passes - 1 || !changed)
      break;
    average();
    // A code which nothing uses anymore is better spent on the block that is worst off
    for (int k = 0; k < codes; k++) {
      if (!members[k] && farthest_distance) {
        memcpy(book[k], blocks[farthest].c, DIMS);
        break;
      }
    }
  }

  // Write it
  const vq_texture_header header = {static_cast<uint16_t>(size), static_cast<uint16_t>(codes), file_mips,
                                    static_cast<uint16_t>((is_4444 ? VQ_4444 : 0) | (has_alpha ? VQ_HAS_ALPHA : 0))};
  out->assign(VQ_TotalSize(header), 0);
  uint8_t *to = out->data();
  memcpy(to, &header, sizeof(header));
  to += sizeof(header);
  for (int k = 0; k < codes; k++) {
    for (int t = 0; t < DIMS; t += 4) {
      const uint8_t *c = &book[k][t];
      const uint16_t pixel = is_4444 ? c[3] << 12 | c[0] << 8 | c[1] << 4 | c[2]
                             : c[3]  ? 0x8000 | c[0] << 10 | c[1] << 5 | c[2]
                                     : 0;
      memcpy(to, &pixel, 2);
      to += 2;
    }
  }
  to[0] = code_of[0]; // the 1x1 level uses a part of the 2x2 one
  float error = 0;
  const float scale = is_4444 ? 17.0f : 255.0f / 31;
  for (int i = 0; i < count; i++) {
    to[i + 1] = code_of[i];
    if (i < count - in_largest)
      continue;
    for (int d = 0; d < DIMS; d++) {
      const float e = (blocks[i].c[d] - book[code_of[i]][d]) * scale;
      error += (d & 3) == 3 && !is_4444 ? 0 : e * e;
    }
  }
  return error / (in_largest * (is_4444 ? 16 : 12));
}
