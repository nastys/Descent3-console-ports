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

#include "save_pack.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <new>

namespace {

constexpr int PROBABILITY_BITS = 12;
constexpr int ADAPT = 4;
constexpr uint32_t TOP = 1 << 24;

// States: 0 = literals only, 1 = one literal since a match, 2 = since a repeat, 3 = after a match, 4 = after a repeat,
// 5 = after several of these
int AfterLiteral(int state) { return state == 3 ? 1 : state >= 4 ? 2 : 0; }
int AfterMatch(int state) { return state >= 3 ? 5 : 3; }
int AfterRepeat(int state) { return state >= 3 ? 5 : 4; }

void ResetAll(uint16_t *probabilities, size_t count) {
  std::fill(probabilities, probabilities + count, 1 << (PROBABILITY_BITS - 1));
}

uint32_t Hash4(const uint8_t *p) {
  return (p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24) * 0x9E3779B1u;
}
uint32_t Hash3(const uint8_t *p) { return (p[0] | p[1] << 8 | p[2] << 16) * 0x9E3779B1u; }

int LengthGroup(int length) { return std::min(length - PACK_MIN_MATCH, 3); }

} // namespace

void PackModel::Reset() { ResetAll(reinterpret_cast<uint16_t *>(this), sizeof(*this) / sizeof(uint16_t)); }

bool PackEncoder::Start(Output new_output, void *new_cookie) {
  memory.reset(new (std::nothrow) Memory);
  if (!memory)
    return false;
  memory->model.Reset();
  memset(memory->recent, 0, sizeof(memory->recent));
  memset(memory->recent_short, 0, sizeof(memory->recent_short));
  output = new_output;
  cookie = new_cookie;
  return true;
}

void PackEncoder::Put(uint8_t value) {
  out[out_count++] = value;
  if (out_count == sizeof(out)) {
    failed = failed || !output(cookie, out, out_count);
    out_count = 0;
  }
}

void PackEncoder::ShiftLow() {
  if (low < 0xFF000000u || low > 0xFFFFFFFFu) {
    const uint8_t carry = low >> 32;
    do {
      Put(cache + carry);
      cache = 0xFF;
    } while (--pending);
    cache = low >> 24;
  }
  pending++;
  low = (low & 0x00FFFFFF) << 8;
}

void PackEncoder::Bit(uint16_t &probability, int bit) {
  const uint32_t bound = (range >> PROBABILITY_BITS) * probability;
  if (!bit) {
    range = bound;
    probability += ((1 << PROBABILITY_BITS) - probability) >> ADAPT;
  } else {
    low += bound;
    range -= bound;
    probability -= probability >> ADAPT;
  }
  while (range < TOP) {
    range <<= 8;
    ShiftLow();
  }
}

void PackEncoder::DirectBits(uint32_t value, int count) {
  while (count-- > 0) {
    range >>= 1;
    if ((value >> count) & 1)
      low += range;
    while (range < TOP) {
      range <<= 8;
      ShiftLow();
    }
  }
}

void PackEncoder::Tree(uint16_t *probabilities, int bits, uint32_t value) {
  uint32_t node = 1;
  while (bits-- > 0) {
    const int bit = (value >> bits) & 1;
    Bit(probabilities[node], bit);
    node = node * 2 + bit;
  }
}

void PackEncoder::ReverseTree(uint16_t *probabilities, int bits, uint32_t value) {
  uint32_t node = 1;
  for (int i = 0; i < bits; i++) {
    const int bit = (value >> i) & 1;
    Bit(probabilities[node], bit);
    node = node * 2 + bit;
  }
}

void PackEncoder::PutLength(PackModel::Length &length, int value, int align) {
  value -= PACK_MIN_MATCH;
  Bit(length.choice[0], value >= 8);
  if (value < 8) {
    Tree(length.low[align], 3, value);
    return;
  }
  Bit(length.choice[1], value >= 16);
  if (value < 16)
    Tree(length.middle[align], 3, value - 8);
  else
    Tree(length.high, 8, value - 16);
}

void PackEncoder::PutLiteral() {
  PackModel &m = memory->model;
  const uint32_t position = base + at;
  Bit(m.is_match[state][position & 3], 0);
  const int before = at > 0 ? memory->buffer[at - 1] : 0;
  uint16_t *probabilities = m.literal[before >> 5];
  const uint32_t value = memory->buffer[at];
  uint32_t node = 1;
  if (state != 0 && repeats[0] <= at) {
    // After a match, it differs from what follows there. That says something about what it is.
    uint32_t expected = memory->buffer[at - repeats[0]];
    int shift = 7;
    for (; shift >= 0; shift--) {
      const int bit = (value >> shift) & 1;
      const int expected_bit = (expected >> shift) & 1;
      Bit(probabilities[0x100 + (expected_bit << 8) + node], bit);
      node = node * 2 + bit;
      if (bit != expected_bit) {
        shift--;
        break;
      }
    }
    for (; shift >= 0; shift--) {
      const int bit = (value >> shift) & 1;
      Bit(probabilities[node], bit);
      node = node * 2 + bit;
    }
  } else {
    Tree(probabilities, 8, value);
  }
  state = AfterLiteral(state);
}

void PackEncoder::PutMatch(const Match &match) {
  PackModel &m = memory->model;
  const int align = (base + at) & 3;
  Bit(m.is_match[state][align], 1);
  Bit(m.is_repeat[state], match.repeat >= 0);
  if (match.repeat >= 0) {
    Bit(m.not_last[state], match.repeat > 0);
    if (match.repeat > 0) {
      Bit(m.not_second[state], match.repeat > 1);
      if (match.repeat > 1)
        DirectBits(match.repeat - 2, 1);
    }
    for (int i = match.repeat; i > 0; i--)
      repeats[i] = repeats[i - 1];
    repeats[0] = match.distance;
    PutLength(m.repeat_length, match.length, align);
    state = AfterRepeat(state);
    return;
  }
  PutLength(m.length, match.length, align);
  const uint32_t distance = match.distance - 1;
  uint32_t slot = distance;
  int bits = 0;
  if (distance >= 4) {
    bits = 30 - __builtin_clz(distance);
    slot = (bits + 1) * 2 + ((distance >> bits) & 1);
  }
  Tree(m.slot[LengthGroup(match.length)], 6, slot);
  if (bits > 0) {
    const uint32_t rest = distance & ((1u << bits) - 1);
    if (bits <= 4) {
      ReverseTree(m.far[slot], bits, rest);
    } else {
      DirectBits(rest >> 4, bits - 4);
      ReverseTree(m.align, 4, rest & 15);
    }
  }
  for (int i = 3; i > 0; i--)
    repeats[i] = repeats[i - 1];
  repeats[0] = match.distance;
  state = AfterMatch(state);
}

int PackEncoder::Compare(uint32_t distance, int limit) const {
  const uint8_t *a = &memory->buffer[at];
  const uint8_t *b = a - distance;
  int n = 0;
  while (n < limit && a[n] == b[n])
    n++;
  return n;
}

void PackEncoder::Insert(uint32_t where) {
  if (where + 4 > end)
    return;
  const uint8_t *p = &memory->buffer[where];
  uint32_t *bucket = memory->recent[Hash4(p) >> (32 - HASH_BITS)];
  memmove(bucket + 1, bucket, (WAYS - 1) * sizeof(*bucket));
  bucket[0] = base + where + 1;
  memory->recent_short[Hash3(p) >> (32 - 11)] = base + where + 1;
}

PackEncoder::Match PackEncoder::Find() {
  Match best;
  const int limit = std::min<uint32_t>(end - at, PACK_MAX_MATCH);
  if (limit < PACK_MIN_MATCH)
    return best;
  const uint32_t furthest = std::min(at, PACK_WINDOW);
  for (int i = 0; i < 4; i++) {
    if (repeats[i] > furthest)
      continue;
    const int length = Compare(repeats[i], limit);
    if (length >= PACK_MIN_MATCH && length > best.length)
      best = {length, repeats[i], i};
  }
  if (best.length >= 64 || limit < 4)
    return best;
  Match found;
  const uint8_t *p = &memory->buffer[at];
  auto look = [&](uint32_t where) {
    if (where == 0 || where - 1 < base)
      return;
    const uint32_t distance = base + at - (where - 1);
    if (distance == 0 || distance > furthest || (found.length > 0 && p[found.length] != (p - distance)[found.length]))
      return;
    const int length = Compare(distance, limit);
    if (length > found.length)
      found = {length, distance, -1};
  };
  for (uint32_t where : memory->recent[Hash4(p) >> (32 - HASH_BITS)]) {
    look(where);
    if (found.length == limit)
      break;
  }
  if (found.length < 4)
    look(memory->recent_short[Hash3(p) >> (32 - 11)]);
  // Short ones from far away need more bits than the literals
  if (found.length < 3 || (found.length == 3 && found.distance > 2048) || (found.length == 4 && found.distance > 65536))
    return best;
  // A repeated distance costs next to nothing, so it may be shorter
  if (best.length >= 2 && (best.length + 1 >= found.length || (best.length + 2 >= found.length && found.distance > 512) ||
                           (best.length + 3 >= found.length && found.distance > 32768)))
    return best;
  return found;
}

void PackEncoder::Advance(int count) {
  while (count-- > 0)
    Insert(at++);
}

void PackEncoder::Encode(bool all) {
  while (at < end && (all || end - at > PACK_MAX_MATCH + 1)) {
    const Match match = Find();
    if (match.length == 0) {
      PutLiteral();
      Advance(1);
      continue;
    }
    if (match.length < 32 && end - at > 1) {
      // It may be better to start one byte later
      Insert(at++);
      const Match next = Find();
      at--;
      if (next.length > match.length + (next.repeat < 0 && match.repeat >= 0 ? 2 : next.repeat >= 0 ? 0 : 1) ||
          (next.repeat >= 0 && match.repeat < 0 && next.length + 1 >= match.length && next.length > 2)) {
        PutLiteral();
        at++;
        continue;
      }
      PutMatch(match);
      at++;
      Advance(match.length - 1);
      continue;
    }
    PutMatch(match);
    Advance(match.length);
  }
}

bool PackEncoder::Write(const uint8_t *data, size_t size) {
  while (size > 0 && !failed) {
    if (end == BUFFER) {
      const uint32_t drop = at - PACK_WINDOW;
      memmove(memory->buffer, memory->buffer + drop, end - drop);
      base += drop;
      at -= drop;
      end -= drop;
    }
    const size_t n = std::min<size_t>(size, BUFFER - end);
    memcpy(memory->buffer + end, data, n);
    end += n;
    data += n;
    size -= n;
    Encode(false);
  }
  return !failed;
}

bool PackEncoder::Finish() {
  Encode(true);
  for (int i = 0; i < 5; i++)
    ShiftLow();
  if (out_count > 0)
    failed = failed || !output(cookie, out, out_count);
  memory.reset();
  return !failed;
}

bool PackDecoder::Start(Input new_input, void *new_cookie) {
  if (!memory)
    memory.reset(new (std::nothrow) Memory);
  if (!memory)
    return false;
  memory->model.Reset();
  input = new_input;
  cookie = new_cookie;
  failed = false;
  at = 0;
  left = 0;
  std::fill(std::begin(repeats), std::end(repeats), 1);
  state = 0;
  range = 0xFFFFFFFF;
  code = 0;
  in_count = in_at = 0;
  for (int i = 0; i < 5; i++)
    code = code << 8 | Get();
  return !failed;
}

uint8_t PackDecoder::Get() {
  if (in_at == in_count) {
    in_count = input(cookie, in, sizeof(in));
    in_at = 0;
    if (in_count == 0) {
      failed = true;
      return 0;
    }
  }
  return in[in_at++];
}

int PackDecoder::Bit(uint16_t &probability) {
  const uint32_t bound = (range >> PROBABILITY_BITS) * probability;
  int bit;
  if (code < bound) {
    range = bound;
    probability += ((1 << PROBABILITY_BITS) - probability) >> ADAPT;
    bit = 0;
  } else {
    code -= bound;
    range -= bound;
    probability -= probability >> ADAPT;
    bit = 1;
  }
  while (range < TOP) {
    range <<= 8;
    code = code << 8 | Get();
  }
  return bit;
}

uint32_t PackDecoder::DirectBits(int count) {
  uint32_t value = 0;
  while (count-- > 0) {
    range >>= 1;
    const int bit = code >= range;
    if (bit)
      code -= range;
    value = value * 2 + bit;
    while (range < TOP) {
      range <<= 8;
      code = code << 8 | Get();
    }
  }
  return value;
}

uint32_t PackDecoder::Tree(uint16_t *probabilities, int bits) {
  uint32_t node = 1;
  for (int i = 0; i < bits; i++)
    node = node * 2 + Bit(probabilities[node]);
  return node - (1u << bits);
}

uint32_t PackDecoder::ReverseTree(uint16_t *probabilities, int bits) {
  uint32_t node = 1;
  uint32_t value = 0;
  for (int i = 0; i < bits; i++) {
    const int bit = Bit(probabilities[node]);
    node = node * 2 + bit;
    value |= bit << i;
  }
  return value;
}

int PackDecoder::GetLength(PackModel::Length &length, int align) {
  if (!Bit(length.choice[0]))
    return PACK_MIN_MATCH + Tree(length.low[align], 3);
  if (!Bit(length.choice[1]))
    return PACK_MIN_MATCH + 8 + Tree(length.middle[align], 3);
  return PACK_MIN_MATCH + 16 + Tree(length.high, 8);
}

size_t PackDecoder::Read(uint8_t *data, size_t size) {
  constexpr uint32_t MASK = PACK_WINDOW - 1;
  PackModel &m = memory->model;
  uint8_t *window = memory->window;
  size_t done = 0;
  while (done < size && !failed) {
    if (left > 0) {
      const uint8_t value = window[(at - repeats[0]) & MASK];
      window[at++ & MASK] = value;
      data[done++] = value;
      left--;
      continue;
    }
    const int align = at & 3;
    if (!Bit(m.is_match[state][align])) {
      const int before = at > 0 ? window[(at - 1) & MASK] : 0;
      uint16_t *probabilities = m.literal[before >> 5];
      uint32_t node = 1;
      if (state != 0 && repeats[0] <= at) {
        uint32_t expected = window[(at - repeats[0]) & MASK];
        for (int shift = 7; shift >= 0; shift--) {
          const int expected_bit = (expected >> shift) & 1;
          const int bit = Bit(probabilities[0x100 + (expected_bit << 8) + node]);
          node = node * 2 + bit;
          if (bit != expected_bit)
            break;
        }
      }
      while (node < 0x100)
        node = node * 2 + Bit(probabilities[node]);
      if (failed)
        break;
      state = AfterLiteral(state);
      window[at++ & MASK] = node;
      data[done++] = node;
      continue;
    }
    if (Bit(m.is_repeat[state])) {
      int which = 0;
      if (Bit(m.not_last[state]))
        which = Bit(m.not_second[state]) ? 2 + DirectBits(1) : 1;
      const uint32_t distance = repeats[which];
      for (int i = which; i > 0; i--)
        repeats[i] = repeats[i - 1];
      repeats[0] = distance;
      left = GetLength(m.repeat_length, align);
      state = AfterRepeat(state);
    } else {
      left = GetLength(m.length, align);
      const uint32_t slot = Tree(m.slot[LengthGroup(left)], 6);
      uint32_t distance = slot;
      if (slot >= 4) {
        const int bits = slot / 2 - 1;
        distance = (2 | (slot & 1)) << bits;
        if (bits <= 4) {
          distance += ReverseTree(m.far[slot], bits);
        } else if (bits < 24) {
          distance += DirectBits(bits - 4) << 4;
          distance += ReverseTree(m.align, 4);
        } else {
          failed = true;
        }
      }
      for (int i = 3; i > 0; i--)
        repeats[i] = repeats[i - 1];
      repeats[0] = distance + 1;
      state = AfterMatch(state);
    }
    if (repeats[0] > at || repeats[0] > PACK_WINDOW)
      failed = true; // damaged
  }
  return done;
}
