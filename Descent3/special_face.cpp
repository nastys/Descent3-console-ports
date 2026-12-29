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

#include <cstdlib>
#include <cstring>

#include "mem.h"
#include "pserror.h"
#include "special_face.h"

int Num_of_special_faces = 0;
special_face SpecialFaces[MAX_SPECIAL_FACES];

static uint16_t Free_special_face_list[MAX_SPECIAL_FACES];

// Sets all the special faces to unused
void InitSpecialFaces() {
  int i;

  for (i = 0; i < MAX_SPECIAL_FACES; i++) {
    SpecialFaces[i].used = 0;
    SpecialFaces[i].vertnorms = nullptr;
    SpecialFaces[i].spec_instance = nullptr;
    Free_special_face_list[i] = i;
  }
}
// Returns an index into the special faces array
int AllocSpecialFace(int type, int num, bool vertnorms, int num_vertnorms) {
  int n;

  if (Num_of_special_faces >= MAX_SPECIAL_FACES) {
    Int3(); // Get Jason, ran out of special faces!
    return BAD_SPECIAL_FACE_INDEX;
  }

  n = Free_special_face_list[Num_of_special_faces++];
  ASSERT(SpecialFaces[n].used == 0);

  ASSERT(n >= 0 && n < MAX_SPECIAL_FACES);

  memset(&SpecialFaces[n], 0, sizeof(special_face));

  SpecialFaces[n].spec_instance = mem_rmalloc<specular_instance>(num);
  ASSERT(SpecialFaces[n].spec_instance);

  SpecialFaces[n].type = type;
  SpecialFaces[n].num = num;
  SpecialFaces[n].flags = 0;
  SpecialFaces[n].used = 1;

  if (vertnorms) {
    SpecialFaces[n].vertnorms = mem_rmalloc<vector>(num_vertnorms);
    ASSERT(SpecialFaces[n].vertnorms);
    SpecialFaces[n].flags |= SFF_SPEC_SMOOTH;
  }

  return n;
}

// Given a handle, frees the special face
void FreeSpecialFace(int handle) {
  ASSERT(handle >= 0 && handle <= MAX_SPECIAL_FACES);

  if (SpecialFaces[handle].used < 1)
    return;

  SpecialFaces[handle].used--;

  if (SpecialFaces[handle].used == 0) {
    Free_special_face_list[--Num_of_special_faces] = handle;
    if (SpecialFaces[handle].spec_instance) {
      mem_free(SpecialFaces[handle].spec_instance);
      SpecialFaces[handle].spec_instance = nullptr;
    }

    if (SpecialFaces[handle].vertnorms) {
      mem_free(SpecialFaces[handle].vertnorms);
      SpecialFaces[handle].vertnorms = nullptr;
    }
  }
}

#ifdef __DREAMCAST__

static highlight_source *Sources;
static int Num_sources, Max_sources;
static uint16_t Source_hash[256]; // one more than the index of the first
// Each face has: num | count << 4 | smooth << 8, the indexes, the normals. It starts at a multiple of 4.
static uint16_t *Highlights;
static int Highlights_used, Highlights_size;

static int FindSource(const vector &center, uint16_t color) {
  uint32_t bits[3];
  memcpy(bits, &center, sizeof(bits));
  uint32_t hash = (bits[0] ^ bits[1] * 31 ^ bits[2] * 961 ^ color) * 0x9E3779B1u;
  uint16_t &first = Source_hash[hash >> 24];
  for (int i = first; i; i = Sources[i - 1].next) {
    if (Sources[i - 1].center == center && Sources[i - 1].color == color)
      return i - 1;
  }
  if (Num_sources == Max_sources) {
    if (Max_sources >= 32768)
      return -1;
    const int size = Max_sources ? Max_sources * 2 : 512;
    auto *bigger = static_cast<highlight_source *>(mem_realloc(Sources, size * sizeof(highlight_source)));
    if (!bigger)
      return -1;
    Sources = bigger;
    Max_sources = size;
  }
  Sources[Num_sources] = {center, color, first};
  first = ++Num_sources;
  return Num_sources - 1;
}

int DC_AddHighlights(int num, const vector *centers, const uint16_t *colors, const vector *vertnorms,
                     int num_vertnorms) {
  constexpr int MAX_COUNT = 4;
  uint16_t sources[MAX_COUNT];
  int count = 0;
  // They are sorted by strength
  while (count < num && count < MAX_COUNT && colors[count]) {
    const int source = FindSource(centers[count], colors[count]);
    if (source < 0)
      break;
    sources[count++] = source;
  }
  if (!count)
    return BAD_SPECIAL_FACE_INDEX;

  const int size = (1 + count + (vertnorms ? (num_vertnorms * 3 + 1) / 2 : 0) + 3) & ~3;
  if ((Highlights_used + size) / 4 > INT16_MAX)
    return BAD_SPECIAL_FACE_INDEX;
  if (Highlights_used + size > Highlights_size) {
    const int new_size = Highlights_size + 16384;
    auto *bigger = static_cast<uint16_t *>(mem_realloc(Highlights, new_size * sizeof(uint16_t)));
    if (!bigger)
      return BAD_SPECIAL_FACE_INDEX;
    Highlights = bigger;
    Highlights_size = new_size;
  }
  uint16_t *face = Highlights + Highlights_used;
  face[0] = num | count << 4 | (vertnorms ? 0x100 : 0);
  memcpy(face + 1, sources, count * sizeof(uint16_t));
  if (vertnorms) {
    auto *norms = reinterpret_cast<int8_t *>(face + 1 + count);
    for (int i = 0; i < num_vertnorms; i++) {
      *norms++ = static_cast<int8_t>(vertnorms[i].x() * 127);
      *norms++ = static_cast<int8_t>(vertnorms[i].y() * 127);
      *norms++ = static_cast<int8_t>(vertnorms[i].z() * 127);
    }
  }
  const int handle = Highlights_used / 4;
  Highlights_used += size;
  return handle;
}

face_highlights DC_GetHighlights(int handle) {
  const uint16_t *face = Highlights + handle * 4;
  const int count = face[0] >> 4 & 15;
  return {face[0] & 15, count, face + 1,
          face[0] & 0x100 ? reinterpret_cast<const int8_t *>(face + 1 + count) : nullptr};
}

const highlight_source &DC_HighlightSource(int index) { return Sources[index]; }

void DC_FreeHighlights() {
  if (Sources)
    mem_free(Sources);
  if (Highlights)
    mem_free(Highlights);
  Sources = nullptr;
  Highlights = nullptr;
  Num_sources = Max_sources = Highlights_used = Highlights_size = 0;
  memset(Source_hash, 0, sizeof(Source_hash));
}

#endif
