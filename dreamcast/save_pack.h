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

#include <cstddef>
#include <cstdint>
#include <memory>

// The compression of saved games: matches and literals chosen as in LZ77 and stored with adaptive binary range coding,
// like LZMA does. Saved games come out a quarter smaller than with zlib, which decides whether those of the larger levels
// fit on a memory card.

constexpr uint32_t PACK_WINDOW = 1 << 17;
constexpr int PACK_MIN_MATCH = 2;
constexpr int PACK_MAX_MATCH = 273;

struct PackModel {
  static constexpr int STATES = 6; // the last three choices between a literal and a match, somewhat merged
  uint16_t literal[8][0x300];
  uint16_t is_match[STATES][4];
  uint16_t is_repeat[STATES];
  uint16_t not_last[STATES]; // of the repeated distances, it isn't the last one
  uint16_t not_second[STATES];
  struct Length {
    uint16_t choice[2];
    uint16_t low[4][8];
    uint16_t middle[4][8];
    uint16_t high[256];
  } length, repeat_length;
  uint16_t slot[4][64];
  uint16_t far[64][32];
  uint16_t align[16];

  void Reset();
};

class PackEncoder {
public:
  // Gets the compressed data. Returns whether that worked.
  using Output = bool (*)(void *cookie, const uint8_t *data, size_t size);

  bool Start(Output output, void *cookie); // fails if there isn't enough memory
  bool Write(const uint8_t *data, size_t size);
  bool Finish();

private:
  static constexpr uint32_t BUFFER = PACK_WINDOW + 32 * 1024;
  static constexpr int HASH_BITS = 13;
  static constexpr int WAYS = 4;
  struct Memory {
    PackModel model;
    uint32_t recent[1 << HASH_BITS][WAYS]; // where the same four bytes were, plus 1
    uint32_t recent_short[1 << 11];        // the same for three
    uint8_t buffer[BUFFER];
  };
  struct Match {
    int length = 0;
    uint32_t distance = 0;
    int repeat = -1; // which of the repeated distances it is
  };

  void Bit(uint16_t &probability, int bit);
  void DirectBits(uint32_t value, int count);
  void Tree(uint16_t *probabilities, int bits, uint32_t value);
  void ReverseTree(uint16_t *probabilities, int bits, uint32_t value);
  void ShiftLow();
  void Put(uint8_t value);
  void PutLength(PackModel::Length &length, int value, int align);
  void PutLiteral();
  void PutMatch(const Match &match);
  int Compare(uint32_t distance, int limit) const;
  void Insert(uint32_t at);
  Match Find();
  void Advance(int count);
  void Encode(bool all);

  std::unique_ptr<Memory> memory;
  Output output = nullptr;
  void *cookie = nullptr;
  bool failed = false;
  uint32_t base = 0; // the position of the start of the buffer
  uint32_t at = 0;   // in the buffer
  uint32_t end = 0;
  uint32_t repeats[4] = {1, 1, 1, 1};
  int state = 0;
  uint64_t low = 0;
  uint32_t range = 0xFFFFFFFF;
  uint8_t cache = 0;
  uint32_t pending = 1;
  uint32_t out_count = 0;
  uint8_t out[1024];
};

class PackDecoder {
public:
  // Returns how much could be read
  using Input = size_t (*)(void *cookie, uint8_t *data, size_t size);

  bool Start(Input input, void *cookie); // also to start again. Fails if there isn't enough memory.
  // Returns how much there was. Less than asked for if the data ends or is damaged.
  size_t Read(uint8_t *data, size_t size);

private:
  struct Memory {
    PackModel model;
    uint8_t window[PACK_WINDOW];
  };

  int Bit(uint16_t &probability);
  uint32_t DirectBits(int count);
  uint32_t Tree(uint16_t *probabilities, int bits);
  uint32_t ReverseTree(uint16_t *probabilities, int bits);
  uint8_t Get();
  int GetLength(PackModel::Length &length, int align);

  std::unique_ptr<Memory> memory;
  Input input = nullptr;
  void *cookie = nullptr;
  bool failed = false;
  uint32_t at = 0;
  int left = 0; // of the current match
  uint32_t repeats[4] = {1, 1, 1, 1};
  int state = 0;
  uint32_t range = 0;
  uint32_t code = 0;
  uint32_t in_count = 0;
  uint32_t in_at = 0;
  uint8_t in[1024];
};
