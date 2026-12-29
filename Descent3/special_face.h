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

#ifndef SPECIAL_FACE_H
#define SPECIAL_FACE_H

#include <cstdint>

#include "vecmat.h"

#define BAD_SPECIAL_FACE_INDEX -1
#ifdef __DREAMCAST__
#define MAX_SPECIAL_FACES 1 // these take too much memory. This is used instead:

// The lights whose reflections can be seen in a face. Many faces share the same few lights, so only the numbers of those are
// kept for each. The handles go into face::special_handle.
struct highlight_source {
  vector center;
  uint16_t color;
  uint16_t next; // with the same hash
};
struct face_highlights {
  int num;                   // the number there were, which their strength depends on
  int count;                 // the number to use
  const uint16_t *sources;   // indexes for DC_HighlightSource()
  const int8_t *vertnorms;   // three for each vertex, or null if the face is flat
};
// Returns BAD_SPECIAL_FACE_INDEX if there is no room
int DC_AddHighlights(int num, const vector *centers, const uint16_t *colors, const vector *vertnorms, int num_vertnorms);
face_highlights DC_GetHighlights(int handle);
const highlight_source &DC_HighlightSource(int index);
void DC_FreeHighlights(); // of the whole level
#else
#define MAX_SPECIAL_FACES 13000 // made large enough for Josh's Mercenary level 3
#endif

// What this special face is used for:
#define SFT_SPECULAR 1

struct specular_instance {
  vector bright_center;
  uint16_t bright_color;
};

#define SFF_SPEC_OBJECT 1
#define SFF_SPEC_SMOOTH 2

struct special_face {
  uint8_t type; // See types (above)
  uint8_t num;  // Number of instances
  uint8_t used;
  uint8_t flags;

  specular_instance *spec_instance;

  vector *vertnorms;

};

extern special_face SpecialFaces[];
extern int Num_of_special_faces;

// Sets all the special faces to unused
void InitSpecialFaces();

// Returns an index into the special faces array
int AllocSpecialFace(int type, int num, bool vertnorms = false, int num_vertnorms = 0);

// Given a handle, frees the special face
void FreeSpecialFace(int handle);

#endif
