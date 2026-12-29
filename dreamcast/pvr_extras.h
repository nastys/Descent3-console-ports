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

void DC_BeginStereoWorld();
void DC_EndStereoWorld();
// From 0 for that of the screen to 1 for infinity, for what is drawn on top of the world
void DC_SetFlatDepth(float how_far);
// How many pixels something behind the edge of an opening at this distance can move past it
float DC_StereoMargin(float z);
