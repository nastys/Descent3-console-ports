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

// Texture coordinates which take 32 bits for u and v together, for use on systems with little memory

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// A texture coordinate in 15 bits, starting at bit SHIFT of a word. The word's top bits say how large the numbers are.
template <int SHIFT> struct texture_coordinate {
  uint32_t bits;
  [[gnu::always_inline]] operator float() const {
    static constexpr float STEP[4] = {1.0f / 2048, 1.0f / 512, 1.0f / 128, 1.0f / 16};
    return (static_cast<int32_t>(bits << (17 - SHIFT)) >> 17) * STEP[bits >> 30];
  }
};

inline uint32_t PackTextureCoordinates(float new_u, float new_v) {
  static constexpr float STEPS[4] = {2048, 512, 128, 16};
  const float size = std::max(std::abs(new_u), std::abs(new_v));
  const uint32_t scale = size < 7.99f ? 0 : size < 31.9f ? 1 : size < 127 ? 2 : 3;
  auto pack = [&](float f) {
    return static_cast<uint32_t>(std::clamp(std::lround(f * STEPS[scale]), -16384l, 16383l)) & 0x7FFF;
  };
  return pack(new_u) | pack(new_v) << 15 | scale << 30;
}

union packed_uv {
  uint32_t bits;
  texture_coordinate<0> u; // to 1/32 of a texel if they are below 8
  texture_coordinate<15> v;
};
