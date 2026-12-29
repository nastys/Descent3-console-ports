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

#include "page_pack.h"

#include <algorithm>
#include <cstring>

// The page becomes a list of symbols: single bytes, copies from an earlier place in the page, and copies from the same
// distance as last time, as most data are arrays of structures. Each symbol has a code of up to MAX_BITS bits. The codes
// depend on the page. Their lengths come first.
//
// The processor can't read words that aren't aligned, so the search only does so for bytes. The larger arrays are static,
// as this runs in exception handlers, which have a small stack.

namespace {

constexpr int MAX_BITS = 10;
constexpr int LENGTH_CODES = 16;
constexpr int MATCH = 256, AGAIN = MATCH + LENGTH_CODES, SYMBOLS = AGAIN + LENGTH_CODES;
constexpr int MIN_MATCH = 4, MIN_AGAIN = 2;
constexpr int DISTANCE_BUCKETS = 12; // by the highest bit
constexpr int DISTANCE_BITS = 7;
constexpr int HASH_BITS = 10;

// Lengths, less the shortest one: 0 to 7 have a code each, and then two for each power of two, with extra bits
constexpr uint8_t Length_extra[LENGTH_CODES] = {0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 3, 4, 5, 6, 8, 12};
constexpr uint16_t Length_base[LENGTH_CODES] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 24, 40, 72, 136, 392};

int LengthCode(uint32_t n) {
  if (n < 8)
    return n;
  int c = 8;
  while (c < LENGTH_CODES - 1 && n >= Length_base[c + 1])
    c++;
  return c;
}

// Bits are written and read from the highest one on, 16 at a time
struct Writer {
  uint16_t *p;
  uint32_t bits = 0;
  int used = 0; // always less than 16 between calls

  void Put(uint32_t value, int n) { // up to 16 bits
    used += n;
    bits |= value << (32 - used);
    if (used >= 16) {
      *p++ = bits >> 16;
      bits <<= 16;
      used -= 16;
    }
  }
};

struct Reader {
  const uint16_t *p;
  uint32_t bits;
  int spare = 0; // how many there are beyond the 16 which there always are

  explicit Reader(const uint8_t *in) : p(reinterpret_cast<const uint16_t *>(in)) { bits = *p++ << 16; }
  void Skip(int n) { // up to 16
    bits <<= n;
    spare -= n;
    if (spare < 0) {
      bits |= *p++ << -spare;
      spare += 16;
    }
  }
  uint32_t Get(int n) {
    if (!n)
      return 0;
    const uint32_t v = bits >> (32 - n);
    Skip(n);
    return v;
  }
};

// Finds the lengths of the codes for these numbers of uses, with at most "limit" bits
void MakeLengths(const uint16_t *count, int n, int limit, uint8_t *length) {
  // Sorted by use, with the symbol in the lower half
  static uint32_t order[SYMBOLS];
  int used = 0;
  memset(length, 0, n);
  // Two passes, as few counts are large
  uint16_t start[33] = {};
  auto bucket = [](uint32_t c) { return c < 32 ? c : 32; };
  for (int i = 0; i < n; i++)
    if (count[i])
      start[bucket(count[i])]++, used++;
  if (used <= 1) {
    for (int i = 0; i < n; i++)
      if (count[i])
        length[i] = 1;
    return;
  }
  for (int i = 0, sum = 0; i <= 32; i++) {
    const int c = start[i];
    start[i] = sum;
    sum += c;
  }
  const int large = start[32];
  for (int i = 0; i < n; i++)
    if (count[i])
      order[start[bucket(count[i])]++] = count[i] << 16 | i;
  std::sort(order + large, order + used);

  // Joins the two rarest until one is left. Joined ones come out in order too.
  static uint16_t weight[SYMBOLS], parent[SYMBOLS * 2];
  int leaf = 0, node = 0, nodes = 0;
  for (; nodes < used - 1; nodes++) {
    uint32_t sum = 0;
    for (int k = 0; k < 2; k++) {
      if (leaf < used && (node >= nodes || (order[leaf] >> 16) <= weight[node])) {
        sum += order[leaf] >> 16;
        parent[leaf++] = nodes;
      } else {
        sum += weight[node];
        parent[SYMBOLS + node++] = nodes;
      }
    }
    weight[nodes] = sum;
  }
  static uint8_t depth[SYMBOLS];
  int per_length[MAX_BITS + 1] = {};
  depth[nodes - 1] = 0;
  for (int i = nodes - 2; i >= 0; i--)
    depth[i] = depth[parent[SYMBOLS + i]] + 1;
  for (int i = 0; i < used; i++)
    per_length[std::min(depth[parent[i]] + 1, limit)]++;
  // Those that were cut short take up too much room, which others make by getting longer
  int total = 0;
  for (int i = 1; i <= limit; i++)
    total += per_length[i] << (limit - i);
  while (total > 1 << limit) {
    int i = limit - 1;
    while (!per_length[i])
      i--;
    per_length[i]--;
    per_length[i + 1] += 2;
    per_length[limit]--;
    total--;
  }
  for (int bits = limit, i = 0; bits > 0; bits--)
    for (int k = per_length[bits]; k > 0; k--)
      length[order[i++] & 0xFFFF] = bits;
}

// The codes with n bits follow each other in the order of their symbols, after the shorter ones
void MakeCodes(const uint8_t *length, int n, uint16_t *code) {
  int per_length[MAX_BITS + 2] = {};
  for (int i = 0; i < n; i++)
    per_length[length[i] + 1]++;
  per_length[1] = 0;
  uint32_t next[MAX_BITS + 2] = {};
  for (int bits = 1, c = 0; bits <= MAX_BITS; bits++) {
    c = (c + per_length[bits]) << 1;
    next[bits] = c;
  }
  for (int i = 0; i < n; i++)
    if (length[i])
      code[i] = next[length[i]]++;
}

// Fills in the symbol and length for all numbers that start with a code
bool MakeTable(const uint8_t *length, int n, int limit, uint16_t *table) {
  uint16_t start[MAX_BITS + 2] = {};
  for (int i = 0; i < n; i++)
    start[length[i]]++;
  uint32_t sum = 0;
  for (int bits = 1; bits <= limit; bits++) {
    const uint32_t c = start[bits];
    start[bits] = sum;
    sum += c << (limit - bits);
  }
  if (sum > 1u << limit)
    return false;
  for (uint32_t i = sum; i < 1u << limit; i++)
    table[i] = 1;
  for (int i = 0; i < n; i++) {
    if (const int bits = length[i]) {
      const uint16_t value = i << 4 | bits;
      uint16_t *t = table + start[bits];
      int k = 1 << (limit - bits);
      start[bits] += k;
      do
        *t++ = value;
      while (--k);
    }
  }
  return true;
}

// The lengths, each as the difference to the last one that wasn't 0. The codes for those are always the same:
// 0: 1 bit, +1 -1: 3, a 0: 3, +2 -2: 5, up to 18 zeroes: 5 and 4, up to 146: 5 and 7, any other length: 5 and 4
void PutLengths(Writer &w, const uint8_t *length, int n) {
  int last = 8;
  for (int i = 0; i < n;) {
    if (!length[i]) {
      int run = 1;
      while (i + run < n && !length[i + run] && run < 146)
        run++;
      i += run;
      if (run >= 19)
        w.Put(0b11101, 5), w.Put(run - 19, 7);
      else if (run >= 3)
        w.Put(0b11100, 5), w.Put(run - 3, 4);
      else
        for (; run > 0; run--)
          w.Put(0b110, 3);
      continue;
    }
    const int d = length[i] - last;
    last = length[i++];
    if (d == 0)
      w.Put(0, 1);
    else if (d == 1)
      w.Put(0b100, 3);
    else if (d == -1)
      w.Put(0b101, 3);
    else
      w.Put(0b1111, 4), w.Put(last, 4);
  }
}

bool GetLengths(Reader &r, uint8_t *length, int n, int limit) {
  int last = 8;
  for (int i = 0; i < n;) {
    int run = 0;
    if (!r.Get(1)) {
    } else if (const int c = r.Get(2); c == 0) {
      last++;
    } else if (c == 1) {
      last--;
    } else if (c == 2) {
      run = 1;
    } else if (r.Get(1)) {
      last = r.Get(4);
    } else {
      run = r.Get(1) ? 19 + r.Get(7) : 3 + r.Get(4);
    }
    if (run) {
      if (i + run > n)
        return false;
      memset(length + i, 0, run);
      i += run;
    } else {
      if (last < 1 || last > limit)
        return false;
      length[i++] = last;
    }
  }
  return true;
}

// The symbols of the page, as first found. A copy, of at least two bytes, has its length and distance after it.
uint16_t Symbols[PACK_PAGE / 2 * 3 + 8];
uint16_t Last_place[1 << HASH_BITS]; // where four bytes with this hash were last seen, plus Place_base
uint32_t Place_base = 0;

} // namespace

// What is left from other pages is below the number this returns, which the places in this page are added to
static uint32_t NextPlaceBase() {
  Place_base += PACK_PAGE;
  if (Place_base + PACK_PAGE > 0xFFFF) {
    memset(Last_place, 0, sizeof(Last_place));
    Place_base = PACK_PAGE;
  }
  return Place_base;
}

uint32_t PackPage(const uint8_t *page, uint8_t *out, uint32_t room) {
  static uint16_t count[SYMBOLS];
  uint16_t distances[DISTANCE_BUCKETS] = {};
  memset(count, 0, sizeof(count));

  const uint32_t base = NextPlaceBase();

  uint16_t *s = Symbols;
  uint32_t i = 0, last = 4, extra_bits = 0;
  auto window = [page](uint32_t at) {
    return page[at] | page[at + 1] << 8 | page[at + 2] << 16 | static_cast<uint32_t>(page[at + 3]) << 24;
  };
  auto hash = [](uint32_t v) { return v * 2654435761u >> (32 - HASH_BITS); };
  uint32_t v = window(0);
  while (i < PACK_PAGE - 4) {
    uint32_t n = 0, distance = last;
    uint16_t &place = Last_place[hash(v)];
    const uint32_t from = place - base; // huge if it's from another page
    place = base + i;
    if (i >= last && page[i - last] == page[i] && page[i + 1 - last] == page[i + 1]) {
      n = 2;
    } else if (from < i && page[from] == static_cast<uint8_t>(v) && page[from + 1] == page[i + 1] &&
               page[from + 2] == page[i + 2] && page[from + 3] == page[i + 3]) {
      n = 4;
      distance = i - from;
    }
    if (!n) {
      const uint8_t c = v;
      count[c]++;
      *s++ = c;
      i++;
      v = v >> 8 | static_cast<uint32_t>(page[i + 3]) << 24;
      continue;
    }
    const uint8_t *a = page + i + n, *b = a - distance, *end = page + PACK_PAGE;
    while (a < end && *a == *b)
      a++, b++;
    n = a - (page + i);
    int symbol;
    if (distance == last) {
      const int c = LengthCode(n - MIN_AGAIN);
      symbol = AGAIN + c;
      extra_bits += Length_extra[c];
    } else {
      const int c = LengthCode(n - MIN_MATCH);
      symbol = MATCH + c;
      const int bucket = 31 - __builtin_clz(distance);
      distances[bucket]++;
      extra_bits += Length_extra[c] + bucket;
      last = distance;
    }
    count[symbol]++;
    s[0] = symbol;
    s[1] = n;
    s[2] = distance;
    s += 3;
    // The places in between can be found too
    const uint32_t next = i + n;
    if (next >= PACK_PAGE - 4) {
      i = next;
      break;
    }
    for (uint32_t k = i + 1 + (n > 32 ? n - 32 : 0); k < next; k += 2)
      Last_place[hash(window(k))] = base + k;
    i = next;
    v = window(i);
  }
  for (; i < PACK_PAGE; i++) {
    count[page[i]]++;
    *s++ = page[i];
  }

  static uint8_t length[SYMBOLS];
  uint8_t distance_length[DISTANCE_BUCKETS];
  MakeLengths(count, SYMBOLS, MAX_BITS, length);
  MakeLengths(distances, DISTANCE_BUCKETS, DISTANCE_BITS, distance_length);
  uint32_t bits = extra_bits;
  for (int k = 0; k < SYMBOLS; k++)
    bits += count[k] * length[k];
  for (int k = 0; k < DISTANCE_BUCKETS; k++)
    bits += distances[k] * distance_length[k];
  if (bits / 8 + 160 > room) // the lengths can take a bit less, but then hardly anything would be saved
    return 0;

  static uint16_t code[SYMBOLS];
  uint16_t distance_code[DISTANCE_BUCKETS];
  MakeCodes(length, SYMBOLS, code);
  MakeCodes(distance_length, DISTANCE_BUCKETS, distance_code);
  Writer w{reinterpret_cast<uint16_t *>(out)};
  PutLengths(w, length, SYMBOLS);
  PutLengths(w, distance_length, DISTANCE_BUCKETS);
  if (2 * static_cast<uint32_t>(w.p - reinterpret_cast<uint16_t *>(out)) + bits / 8 + 8 > room)
    return 0;
  for (const uint16_t *q = Symbols; q < s; q++) {
    const int symbol = *q;
    w.Put(code[symbol], length[symbol]);
    if (symbol < MATCH)
      continue;
    const bool again = symbol >= AGAIN;
    const int c = (symbol - MATCH) % LENGTH_CODES;
    if (Length_extra[c])
      w.Put(q[1] - (again ? MIN_AGAIN : MIN_MATCH) - Length_base[c], Length_extra[c]);
    if (!again) {
      const uint32_t distance = q[2];
      const int bucket = 31 - __builtin_clz(distance);
      w.Put(distance_code[bucket], distance_length[bucket]);
      if (bucket)
        w.Put(distance - (1 << bucket), bucket);
    }
    q += 2;
  }
  *w.p++ = w.bits >> 16;
  return reinterpret_cast<uint8_t *>(w.p) - out;
}

bool UnpackPage(const uint8_t *in, uint32_t size, uint8_t *page) {
  static uint8_t length[SYMBOLS];
  uint8_t distance_length[DISTANCE_BUCKETS];
  static uint16_t table[1 << MAX_BITS], distance_table[1 << DISTANCE_BITS];
  Reader r(in);
  if (!GetLengths(r, length, SYMBOLS, MAX_BITS) || !GetLengths(r, distance_length, DISTANCE_BUCKETS, DISTANCE_BITS) ||
      !MakeTable(length, SYMBOLS, MAX_BITS, table) || !MakeTable(distance_length, DISTANCE_BUCKETS, DISTANCE_BITS, distance_table))
    return false;

  uint8_t *p = page, *const end = page + PACK_PAGE;
  uint32_t last = 4;
  while (p < end) {
    const uint32_t t = table[r.bits >> (32 - MAX_BITS)];
    r.Skip(t & 15);
    const uint32_t symbol = t >> 4;
    if (symbol < MATCH) {
      *p++ = symbol;
      continue;
    }
    const bool again = symbol >= AGAIN;
    const int c = (symbol - MATCH) % LENGTH_CODES;
    int n = Length_base[c] + r.Get(Length_extra[c]) + (again ? MIN_AGAIN : MIN_MATCH);
    if (!again) {
      const uint32_t d = distance_table[r.bits >> (32 - DISTANCE_BITS)];
      r.Skip(d & 15);
      last = (1 << (d >> 4)) + r.Get(d >> 4);
    }
    if (last > static_cast<uint32_t>(p - page) || n > end - p)
      return false;
    const uint8_t *q = p - last;
    do
      *p++ = *q++;
    while (--n);
  }
  return reinterpret_cast<const uint8_t *>(r.p) - in <= static_cast<int>(size) + 4;
}

//-----------------------------------------------------------------------------------------------------------------
// The fast format. Each step is a byte with the number of new bytes in the upper three bits, whether the distance is that of
// last time, and the length of the copy, then the new bytes and the distance. The highest number and length go on in more
// bytes. The page ends after new bytes, without a copy.

namespace {
constexpr uint32_t MAX_NEW = 7, MAX_LENGTH = 15;
constexpr int FAST_HASH_BITS = 10;

inline uint32_t GetMore(const uint8_t *&in) {
  uint32_t n = 0, c;
  do
    n += c = *in++;
  while (c == 255);
  return n;
}

inline void CopyBytes(uint8_t *&to, const uint8_t *from, uint32_t n) {
  uint8_t *p = to;
  to += n;
  if (((reinterpret_cast<uintptr_t>(p) | reinterpret_cast<uintptr_t>(from)) & 3) == 0 && p - from >= 4) {
    for (; n >= 4; n -= 4, p += 4, from += 4)
      *reinterpret_cast<uint32_t *>(p) = *reinterpret_cast<const uint32_t *>(from);
  }
  for (; n >= 4; n -= 4, p += 4, from += 4) {
    p[0] = from[0];
    p[1] = from[1];
    p[2] = from[2];
    p[3] = from[3];
  }
  while (n--)
    *p++ = *from++;
}
} // namespace

// Only looks for repetitions at whole words, as most of what the game keeps consists of those, and then extends them
uint32_t PackPageFast(const uint8_t *page, uint8_t *out, uint32_t room) {
  constexpr uint32_t WORDS = PACK_PAGE / 4;
  const uint32_t *const words = reinterpret_cast<const uint32_t *>(page);
  static uint16_t place_of[1 << FAST_HASH_BITS]; // the last words with each hash
  auto hash = [](uint32_t v) { return v * 2654435761u >> (32 - FAST_HASH_BITS); };
  uint8_t *o = out, *const limit = out + room - 24;
  auto put_more = [&o](uint32_t n) {
    for (; n >= 255; n -= 255)
      *o++ = 255;
    *o++ = n;
  };
  uint32_t start = 0, last = 4; // start is that of the new bytes
  for (uint32_t w = 0; w < WORDS;) {
    const uint32_t v = words[w];
    uint16_t &place = place_of[hash(v)];
    const uint32_t from = place;
    place = w;
    const uint8_t *at = page + w * 4;
    uint32_t distance;
    // An old entry can be from another page, but then the words differ, or it's behind this one
    if (from < w && words[from] == v)
      distance = (w - from) * 4;
    else {
      w++;
      continue;
    }
    // The distance of last time takes less space
    if (distance != last && last <= w * 4 && (last & 3) == 0 && words[w - last / 4] == v)
      distance = last;
    uint32_t next = w + 1;
    const uint32_t step = distance / 4;
    while (next < WORDS && words[next] == words[next - step])
      next++;
    const uint8_t *a = page + next * 4;
    if (next < WORDS) // which stops it
      while (*a == a[-static_cast<int>(distance)])
        a++;
    const uint8_t *const lowest = page + std::max(start, distance);
    while (at > lowest && at[-1] == at[-1 - static_cast<int>(distance)])
      at--;
    const uint32_t i = at - page, n = a - at, fresh = i - start;
    if (o + fresh + n / 255 + 16 >= limit)
      return 0;
    const bool again = distance == last;
    const uint32_t length = n - (again ? MIN_AGAIN : MIN_MATCH);
    *o++ = std::min(fresh, MAX_NEW) << 5 | again << 4 | std::min(length, MAX_LENGTH);
    if (fresh >= MAX_NEW)
      put_more(fresh - MAX_NEW);
    CopyBytes(o, page + start, fresh);
    if (!again) {
      *o++ = distance;
      *o++ = distance >> 8;
      last = distance;
    }
    if (length >= MAX_LENGTH)
      put_more(length - MAX_LENGTH);
    start = a - page;
    w = (start + 3) / 4;
  }
  const uint32_t fresh = PACK_PAGE - start;
  if (o + fresh + fresh / 255 >= limit)
    return 0;
  *o++ = std::min(fresh, MAX_NEW) << 5;
  if (fresh >= MAX_NEW)
    put_more(fresh - MAX_NEW);
  CopyBytes(o, page + start, fresh);
  return o - out;
}

bool UnpackPageFast(const uint8_t *in, uint32_t size, uint8_t *page) {
  const uint8_t *const in_end = in + size;
  uint8_t *p = page, *const end = page + PACK_PAGE;
  uint32_t last = 4;
  while (in < in_end) {
    const uint32_t c = *in++;
    uint32_t fresh = c >> 5;
    if (fresh == MAX_NEW)
      fresh += GetMore(in);
    if (fresh > static_cast<uint32_t>(end - p))
      return false;
    CopyBytes(p, in, fresh);
    in += fresh;
    if (p == end)
      return in == in_end;
    uint32_t n = c & 15;
    const bool again = c & 16;
    if (!again) {
      last = in[0] | in[1] << 8;
      in += 2;
    }
    if (n == MAX_LENGTH)
      n += GetMore(in);
    n += again ? MIN_AGAIN : MIN_MATCH;
    if (last == 0 || last > static_cast<uint32_t>(p - page) || n > static_cast<uint32_t>(end - p))
      return false;
    CopyBytes(p, p - last, n);
  }
  return false;
}
