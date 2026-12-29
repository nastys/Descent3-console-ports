/*
* Descent 3 
* Copyright (C) 2024 Parallax Software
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

#include "3d.h"
#include "HardwareInternal.h"
#include <string.h>
#ifdef __DREAMCAST__
#include "HardwareSH4.h"
#endif

extern vector Clip_plane_point;
// code a point.  fills in the p3_codes field of the point, and returns the codes
uint8_t g3_CodePoint(g3Point *p) {
  uint8_t cc = 0;

  if (p->p3_x > p->p3_z)
    cc |= CC_OFF_RIGHT;

  if (p->p3_y > p->p3_z)
    cc |= CC_OFF_TOP;

  if (p->p3_x < -p->p3_z)
    cc |= CC_OFF_LEFT;

  if (p->p3_y < -p->p3_z)
    cc |= CC_OFF_BOT;

  if (p->p3_z < 0)
    cc |= CC_BEHIND;

  if (p->p3_z > Far_clip_z)
    cc |= CC_OFF_FAR;

  // Check to see if we should be clipped to the custom plane
  if (Clip_custom) {
    vector vec = p->p3_vec - Clip_plane_point;
    vec /= Matrix_scale;

    scalar dp = vm_Dot3Product(vec, Clip_plane);
    if (dp < -0.005f) {
      cc |= CC_OFF_CUSTOM;
    }
  }

  return p->p3_codes = cc;
}

// rotates a point. returns codes.  does not check if already rotated
uint8_t g3_RotatePoint(g3Point *dest, vector *src) {
  // store the pre-rotated point
  dest->p3_vecPreRot = *src;

  // find the point offset from the view/camera position
  vector tempv = *src - View_position;

  // rotate the point by the view/camera's orientation
  dest->p3_vec = tempv * View_matrix;

  // determine the flags for the point
  dest->p3_flags = PF_ORIGPOINT;
  return g3_CodePoint(dest);
}

// projects a point
void g3_ProjectPoint(g3Point *p) {
  if (p->p3_flags & PF_PROJECTED || p->p3_codes & CC_BEHIND)
    return;

  float one_over_z = 1.0f / p->p3_z;
  p->p3_sx = Window_w2 + (p->p3_x * (Window_w2 * one_over_z));
  p->p3_sy = Window_h2 - (p->p3_y * (Window_h2 * one_over_z));
  p->p3_flags |= PF_PROJECTED;
}

void g3_RotatePoints(g3Point *dest, vector *src, int count, bool project) {
#ifdef __DREAMCAST__
  if (!Clip_custom && SH4_Same_scale) {
    SH4_LoadMatrix();
    const float w2 = Window_w2, h2 = Window_h2, far_z = Far_clip_z;
    const int16_t id = static_cast<int16_t>(SH4_Matrix_id);
    for (int i = 0; i < count; i++) {
      g3Point &p = dest[i];
      __builtin_prefetch(&src[i + 3]);
      float x, y, z;
      SH4_Transform(src[i], &x, &y, &z);
      p.p3_vecPreRot = src[i];
      p.p3_x = x;
      p.p3_y = y;
      p.p3_z = z;
      p.p3_pad = id;
      const float neg = -z;
      const uint8_t cc = (x < neg) * CC_OFF_LEFT | (x > z) * CC_OFF_RIGHT | (y < neg) * CC_OFF_BOT |
                         (y > z) * CC_OFF_TOP | (z > far_z) * CC_OFF_FAR | (z < 0) * CC_BEHIND;
      p.p3_codes = cc;
      p.p3_flags = PF_ORIGPOINT | PF_TRANSFORMED;
      if (project && !(cc & CC_BEHIND) && z > 0) {
        const float one_over_z = SH4_Reciprocal(z);
        p.p3_sx = w2 + x * (w2 * one_over_z);
        p.p3_sy = h2 - y * (h2 * one_over_z);
        p.p3_flags = PF_ORIGPOINT | PF_TRANSFORMED | PF_PROJECTED;
      }
    }
    return;
  }
#endif
  for (int i = 0; i < count; i++) {
    g3_RotatePoint(&dest[i], &src[i]);
    if (project)
      g3_ProjectPoint(&dest[i]);
  }
}

// from a 2d point, compute the vector through that point
void g3_Point2Vec(vector *v, int16_t sx, int16_t sy) {
  vector tempv;
  matrix tempm;

  tempv.x() = (((sx - Window_w2) / Window_w2) * Matrix_scale.z() / Matrix_scale.x());
  tempv.y() = -(((sy - Window_h2) / Window_h2) * Matrix_scale.z() / Matrix_scale.y());
  tempv.z() = 1.0f;

  vm_NormalizeVector(&tempv);

  tempm = ~Unscaled_matrix;

  *v = tempv * tempm;
}

// delta rotation functions
vector *g3_RotateDeltaX(vector *dest, float dx) {
  dest->x() = View_matrix.rvec.x() * dx;
  dest->y() = View_matrix.uvec.x() * dx;
  dest->z() = View_matrix.fvec.x() * dx;

  return dest;
}

vector *g3_RotateDeltaY(vector *dest, float dy) {
  dest->x() = View_matrix.rvec.y() * dy;
  dest->y() = View_matrix.uvec.y() * dy;
  dest->z() = View_matrix.fvec.y() * dy;

  return dest;
}

vector *g3_RotateDeltaZ(vector *dest, float dz) {
  dest->x() = View_matrix.rvec.z() * dz;
  dest->y() = View_matrix.uvec.z() * dz;
  dest->z() = View_matrix.fvec.z() * dz;

  return dest;
}

vector *g3_RotateDeltaVec(vector *dest, vector *src) {
  *dest = *src * View_matrix;

  return dest;
}

uint8_t g3_AddDeltaVec(g3Point *dest, g3Point *src, vector *deltav) {
  dest->p3_vec = src->p3_vec + *deltav;

  dest->p3_flags = 0; // not projected

  return g3_CodePoint(dest);
}

// calculate the depth of a point - returns the z coord of the rotated point
float g3_CalcPointDepth(vector *pnt) {
  return ((pnt->x() - View_position.x()) * View_matrix.fvec.x()) + ((pnt->y() - View_position.y()) * View_matrix.fvec.y()) +
         ((pnt->z() - View_position.z()) * View_matrix.fvec.z());
}
