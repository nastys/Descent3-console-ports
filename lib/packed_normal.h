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

#include <cstdint>

#include "vecmat_external.h"

// A unit vector in 6 bytes. Its address is that of a copy, which exists until the end of the statement.
struct packed_normal {
  int16_t v[3];
  void operator=(const vector &o) {
    const float parts[3] = {o.x(), o.y(), o.z()};
    for (int i = 0; i < 3; i++)
      v[i] = parts[i] >= 1 ? 32767 : parts[i] <= -1 ? -32767 : static_cast<int16_t>(parts[i] * 32767.0f);
  }
  operator vector() const { return vector{v[0] / 32767.0f, v[1] / 32767.0f, v[2] / 32767.0f}; }

  struct copy {
    vector value;
    operator vector *() { return &value; }
  };
  copy operator&() const { return {*this}; }
};

// A rotation in 8 bytes, as a quaternion
struct packed_rotation {
  int16_t q[4]; // w, x, y, z
  void operator=(const matrix &m);
  operator matrix() const;
};
