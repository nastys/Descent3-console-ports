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

#include "vecmat_external.h"

// What the graphics chip can do beyond lib/renderer.h, and how long everything takes

// Whether there is a compressed version of a texture (see vq.h), so that there is no need to read the original.
bool DC_IsCompressed(int bm_handle);

// Shows what has been drawn since the last rend_Flip(), if anything
void DC_ShowUnfinishedPicture();

// Averages of the last half second
struct DC_FrameTimes {
  float fps;
  float game_ms; // what the processor needs for a frame
  float gpu_ms;  // what the graphics chip needs for one. Both work at the same time, so the longer one counts.
  int polys;
};
const DC_FrameTimes &DC_GetFrameTimes();

// While this is on, p3_a of each point is how much of this color covers it, for polygons that aren't blended. That saves
// drawing the fog in a pass of its own.
void DC_SetPointFog(bool on, float r = 0, float g = 0, float b = 0);

// Pixels get closer to this color with the distance, and are nothing else from there on. 0 turns it off. It costs nothing,
// and is only used for what is drawn after DC_DrawWithDistanceFade(true).
void DC_SetDistanceFade(float distance, float r, float g, float b);
void DC_DrawWithDistanceFade(bool on);

// Pictures for both eyes: next to each other, or for glasses with a red and a cyan lens
enum { STEREO_OFF, STEREO_SIDE_BY_SIDE, STEREO_COLORED_GLASSES, NUM_STEREO_MODES };
constexpr int MAX_STEREO_DEPTH = 10;
void DC_SetStereo(int mode, int depth);
// What is drawn in between has a depth. Everything else is as far away as the screen.
// Before drawing another part of the screen, which nothing drawn so far reaches into
void DC_NextView();

// Smoother edges between left and right, by drawing twice as many pixels. Has to be called before rend_Init().
void DC_SetAntialiasing(bool on);

// For what is at the same place on the screen in each frame, such as the cockpit. If the polygons of this slot have been kept, with
// the same key, this draws them with the light they are given, and returns true. Else what gets drawn until DC_StopKeeping() is kept
// for the next time. Only the light of Gouraud shaded polygons may differ.
constexpr int NUM_KEPT = 2;
bool DC_DrawKept(int slot, uint32_t key, const float light[3]);
void DC_StopKeeping();
void DC_FreeKept();

// The short way to draw the faces of a model whose vertices have been rotated together, as they share most of the work.
struct g3Point;
union packed_uv;
struct packed_fraction;
// Returns false if that isn't possible here. Without light, everything is white.
bool DC_StartModelFaces(const g3Point *points, int num, bool light);
// For the next faces, with the alpha and blending which the renderer has been set to. The slide is added to their coordinates. Returns
// false if there is no such texture.
bool DC_SetModelTexture(int bm_handle, bool full_bright, float slide_u, float slide_v);
// The coordinates of vertex i are uv[-1 - i], and those in the lightmap, unless that is -1, are in u2 and v2. Returns false if the
// face has to be drawn the long way.
bool DC_DrawModelFace(const int16_t *vertnums, const packed_uv *uv, int nv, int lm_handle, const packed_fraction *u2,
                      const packed_fraction *v2);

// Draws a picture that faces the viewer, turned by an angle with this cosine and sine. The light settings of the renderer count, and
// where those need the color of the points, it is this one. Returns false if it has to be drawn the long way.
bool DC_DrawSprite(const vector &pos, float cos_angle, float sin_angle, float width, float height, int bm_handle, int color);

// Draws a ring that faces the viewer in one go, with the settings of the renderer. The circle has num points, up to 32, with a radius
// of 1 in x and y. Returns false if it has to be drawn piece by piece.
bool DC_DrawRing(const vector &pos, const vector *circle, int num, float inner_size, float outer_size, float r, float g, float b,
                 float inner_alpha, float outer_alpha);

// Draws a letter, if that can be done the short way
bool DC_DrawCharacter(int bm_handle, int x1, int y1, int x2, int y2, float u, float v, float w, float h);

void DC_BeginStereoWorld();
void DC_EndStereoWorld();
// From 0 for that of the screen to 1 for infinity, for what is drawn on top of the world
void DC_SetFlatDepth(float how_far);
// How many pixels something behind the edge of an opening at this distance can move past it
float DC_StereoMargin(float z);
