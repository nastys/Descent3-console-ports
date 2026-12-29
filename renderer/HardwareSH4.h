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


// Transformation of points with the vector unit of the SH-4.
//
// FTRV multiplies a vector by the matrix in the other bank of floating point registers, which nothing else here uses, and
// which the kernel keeps for each thread. Every point has to go through this one function, because passes over the same
// polygon only show where their depths are exactly the same.

#pragma once

#include <cstdint>
#include <dc/matrix.h>
#include "3d.h"
#include "HardwareInternal.h"

// Changes with the view or instance, and is what it was before once an instance is done
extern uint32_t SH4_Matrix_id;
void SH4_NewMatrix();
// False if the view matrix is not scaled like the projection matrix, which is the case for views higher than wide
extern bool SH4_Same_scale;

// 1/x for a positive x. A division takes longer than transforming a point.
inline float SH4_Reciprocal(float x) {
  x *= x;
  __asm__("fsrra %0" : "+f"(x));
  return x;
}

inline float SH4_SquareRoot(float x) {
  if (x <= 0)
    return 0;
  float r = x;
  __asm__("fsrra %0" : "+f"(r));
  return x * r;
}

// Has to come before SH4_Transform()
inline void SH4_LoadMatrix() {
  extern uint32_t SH4_Loaded_id;
  if (SH4_Loaded_id == SH4_Matrix_id)
    return;
  SH4_Loaded_id = SH4_Matrix_id;
  const matrix &m = SH4_Same_scale ? View_matrix : Unscaled_matrix;
  const float sx = SH4_Same_scale ? 1.0f : gTransformProjection[0][0];
  const float sy = SH4_Same_scale ? 1.0f : gTransformProjection[1][1];
  alignas(32) matrix_t t = {
      {m.rvec.x() * sx, m.uvec.x() * sy, m.fvec.x(), 0},
      {m.rvec.y() * sx, m.uvec.y() * sy, m.fvec.y(), 0},
      {m.rvec.z() * sx, m.uvec.z() * sy, m.fvec.z(), 0},
      {0, 0, 0, 1},
  };
  mat_load(&t);
}

// Gives the coordinates in clip space, where z is the w of the hardware. The view position is subtracted first, as that
// leaves smaller numbers for FTRV, which is not as exact as separate steps.
inline void SH4_Transform(const vector &pos, float *cx, float *cy, float *cz) {
  register float x __asm__("fr0") = pos.x() - View_position.x();
  register float y __asm__("fr1") = pos.y() - View_position.y();
  register float z __asm__("fr2") = pos.z() - View_position.z();
  register float w __asm__("fr3") = 0;
  __asm__("ftrv xmtrx, fv0" : "+f"(x), "+f"(y), "+f"(z), "+f"(w));
  *cx = x;
  *cy = y;
  *cz = z;
}
