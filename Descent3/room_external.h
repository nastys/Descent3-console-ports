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

--- HISTORICAL COMMENTS FOLLOW ---

 * $Logfile: /DescentIII/main/room_external.h $
 * $Revision: 21 $
 * $Date: 10/21/99 1:32p $
 * $Author: Jeff $
 *
 * Defines and structs for room definitions (for DLL export)
 *
 * $Log: /DescentIII/main/room_external.h $
 *
 * 21    10/21/99 1:32p Jeff
 * added checkbox to prevent certain rooms from lighting
 *
 * 20    4/28/99 1:39p Chris
 * Added the ability to block portals
 *
 * 19    4/26/99 11:11a Chris
 * Updated Bnode system
 *
 * 18    4/18/99 5:39a Chris
 * Vastly improved the path node system
 *
 * 17    4/15/99 5:49p Chris
 * Fixed a bug with rendering the BOAPath nodes
 *
 * 16    4/15/99 12:20p Jason
 * made mirrors more robust and able to have multiple mirrored faces in
 * the same room (as long as they are all on the same plane)
 *
 * 15    4/14/99 3:13p Chris
 * Beginning to add BoaNode stuff
 *
 * 14    4/14/99 11:40a Jason
 * added secret flag
 *
 * 13    4/05/99 10:54a Matt
 * Added auto-waypoint system
 *
 * 12    3/31/99 5:14p Matt
 * Added shell flag for faces
 *
 * 11    3/11/99 1:08p Jason
 * more fixes for smooth specular lighting
 *
 * 10    3/01/99 8:10p Matt
 * Added flag for manually-set path points
 *
 * 9     2/21/99 4:35p Chris
 * Improving the level goal system...  Not done.
 *
 * 8     2/19/99 4:26p Jason
 * more work on Katmai support
 *
 * 7     2/09/99 9:59a Chris
 * Massive BOA update  :)  Terrain happy now.  Vis happy now.  Sound happy
 * now.
 *
 * 6     2/03/99 5:49p Matt
 * Added room damage system
 *
 * 5     2/03/99 4:26p Jason
 * made multiplayer coop actually work!
 *
 * 4     2/01/99 4:17p Jason
 * more changes for multisafe
 *
 * 3     1/29/99 12:48p Matt
 * Rewrote the doorway system
 *
 * 2     1/21/99 11:15p Jeff
 * pulled out some structs and defines from header files and moved them
 * into separate header files so that multiplayer dlls don't require major
 * game headers, just those new headers.  Side effect is a shorter build
 * time.  Also cleaned up some header file #includes that weren't needed.
 * This affected polymodel.h, object.h, player.h, vecmat.h, room.h,
 * manage.h and multi.h
 *
 * $NoKeywords: $
 */

#ifndef _ROOM_EXTERNAL_H_
#define _ROOM_EXTERNAL_H_

#include <algorithm>
#include <cmath>

#include "pstypes.h"
#include "vecmat_external.h"
#include "bnode.h"
#include "packed_normal.h"
#include "packed_texture.h"

#define MAX_FACES_PER_ROOM 3000  // max number of faces per room
#define MAX_VERTS_PER_ROOM 10000 // max vertices per room
#define MAX_VERTS_PER_FACE 64    // max vertices per face

// Face flags
// NOTE:  If you add a flag here, please check the function CopyFaceFlags()
#define FF_LIGHTMAP 0x0001        // Render this face with a lightmap on top
#define FF_VERTEX_ALPHA 0x0002    // This face has vertex alpha blending
#define FF_CORONA 0x0004          // This face has a lighting corona
#define FF_TEXTURE_CHANGED 0x0008 // The texture on this face has changed
#define FF_HAS_TRIGGER 0x0010     // This face has a trigger
#define FF_SPEC_INVISIBLE 0x0020  // This face needs to be not rendered during specularity pass
#define FF_FLOATING_TRIG 0x0040   // This face only exists as a floating trigger
#define FF_DESTROYED 0x0080       // This face has been blown up
#define FF_VOLUMETRIC 0x0100      // This face is a volumetric face
#define FF_TRIANGULATED 0x0200    // ??
#define FF_VISIBLE 0x0400         // This face is visible this frame (Valid only during render)
#define FF_NOT_SHELL 0x0800       // This face is not part of the room shell
#define FF_TOUCHED 0x1000         // This face has been touched by fvi_QuickDistFaceList
#define FF_GOALFACE 0x2000        // This face is a goal texture face
#define FF_NOT_FACING 0x4000      // This face is not facing us this frame (Valid only during render)
#define FF_SCORCHED 0x8000        // This face has one or more scorch marks
// NOTE:  If you add a flag here, please check the function CopyFaceFlags()

// UVLs for room verts
#ifdef __DREAMCAST__
// A number from 0 to 1 in 12 bits, starting at bit SHIFT of a word that others share
template <int SHIFT> struct unit_12bit {
  uint32_t bits;
  operator float() const { return ((bits >> SHIFT) & 0xFFF) * (1.0f / 4095.0f); }
  void operator=(float f) {
    const uint32_t value = f <= 0 ? 0 : f >= 1 ? 4095 : static_cast<uint32_t>(f * 4095.0f + 0.5f);
    bits = (bits & ~(0xFFFu << SHIFT)) | value << SHIFT;
  }
  void operator=(const unit_12bit &o) { *this = static_cast<float>(o); }
};

struct top_byte {
  uint32_t bits;
  operator uint8_t() const { return bits >> 24; }
  void operator=(uint8_t v) { bits = (bits & 0xFFFFFF) | static_cast<uint32_t>(v) << 24; }
  void operator=(const top_byte &o) { *this = static_cast<uint8_t>(o); }
};

struct roomUVL {
  union {
    uint32_t packed_uv;
    texture_coordinate<0> u; // texture coordinates, to 1/32 of a texel if they are below 8
    texture_coordinate<15> v;
  };
  union {
    uint32_t packed;
    unit_12bit<0> u2; // lightmap coordinates, to 1/32 of a texel at worst
    unit_12bit<12> v2;
    top_byte alpha; // alpha for this vertex
  };

  roomUVL &operator=(const roomUVL &o) {
    packed_uv = o.packed_uv, packed = o.packed;
    return *this;
  }

  void SetTexture(float new_u, float new_v) { packed_uv = PackTextureCoordinates(new_u, new_v); }
};

// The bounding box of a face, rounded outwards. The lowest coordinates are in steps from those of the whole level.
struct face_extent_range {
  float lowest[3], step[3], steps_per_unit[3];

  void Set(const vector &min, const vector &max);
};
extern face_extent_range Face_extent_range;

class face_min_extent {
  uint16_t value[3];

  static uint16_t Pack(float f, int axis) {
    f = (f - Face_extent_range.lowest[axis]) * Face_extent_range.steps_per_unit[axis] - 0.01f;
    return f < 0 ? 0 : f > 65535 ? 65535 : static_cast<uint16_t>(f);
  }

public:
  int Steps(int axis) const { return value[axis]; }
  float Get(int axis) const { return value[axis] * Face_extent_range.step[axis] + Face_extent_range.lowest[axis]; }
  float x() const { return Get(0); }
  float y() const { return Get(1); }
  float z() const { return Get(2); }
  void operator=(const vector &v) { value[0] = Pack(v.x(), 0), value[1] = Pack(v.y(), 1), value[2] = Pack(v.z(), 2); }
  operator vector() const { return vector{x(), y(), z()}; }
};

// The highest coordinates are the size of the box, with 4 bits of precision. This has to be behind the face_min_extent, and
// be set after it.
class face_max_extent {
  uint8_t size[3];

  static int Unpack(uint8_t packed) {
    const int exponent = packed >> 4, mantissa = packed & 15;
    return exponent ? (16 + mantissa) << (exponent - 1) : mantissa;
  }
  friend struct face_steps_box;
  const face_min_extent &Min() const { return reinterpret_cast<const face_min_extent *>(this)[-1]; }
  uint8_t Pack(float f, int axis) const {
    const int steps =
        static_cast<int>((f - Face_extent_range.lowest[axis]) * Face_extent_range.steps_per_unit[axis] + 1.01f) -
        Min().Steps(axis);
    int low = 0, high = 255; // the smallest that is large enough
    while (low < high) {
      const int middle = (low + high) / 2;
      if (Unpack(middle) >= steps)
        high = middle;
      else
        low = middle + 1;
    }
    return low;
  }

public:
  float Get(int axis) const {
    return (Min().Steps(axis) + Unpack(size[axis])) * Face_extent_range.step[axis] + Face_extent_range.lowest[axis];
  }
  float x() const { return Get(0); }
  float y() const { return Get(1); }
  float z() const { return Get(2); }
  void operator=(const vector &v) { size[0] = Pack(v.x(), 0), size[1] = Pack(v.y(), 1), size[2] = Pack(v.z(), 2); }
  operator vector() const { return vector{x(), y(), z()}; }
};
// A box in the steps of the extents, rounded outwards, to rule out most faces without floating point
struct face_steps_box {
  int min[3], max[3];

  face_steps_box(const vector &lowest, const vector &highest) {
    const face_extent_range &r = Face_extent_range;
    const float low[3] = {lowest.x(), lowest.y(), lowest.z()}, high[3] = {highest.x(), highest.y(), highest.z()};
    for (int i = 0; i < 3; i++) {
      min[i] = Steps((low[i] - r.lowest[i]) * r.steps_per_unit[i]) - 2;
      max[i] = Steps((high[i] - r.lowest[i]) * r.steps_per_unit[i]) + 2;
    }
  }
  static int Steps(float f) { return f < -1e6f ? -1000000 : f > 1e6f ? 1000000 : static_cast<int>(f); }
  bool Misses(const face_min_extent &a, const face_max_extent &b) const {
    const int x = a.Steps(0), y = a.Steps(1), z = a.Steps(2);
    return x > max[0] || y > max[1] || z > max[2] || x + face_max_extent::Unpack(b.size[0]) < min[0] ||
           y + face_max_extent::Unpack(b.size[1]) < min[1] || z + face_max_extent::Unpack(b.size[2]) < min[2];
  }
};
using face_normal = packed_normal;

// The texture coordinates of a face are in front of its list of vertices, last one first, which saves a pointer
struct face_uvl_list {
  int16_t *face_verts;
  roomUVL &operator[](int i) const { return reinterpret_cast<roomUVL *>(face_verts)[-1 - i]; }
};
#else
struct roomUVL {
  float u, v; // texture coordinates
  float u2, v2;
  uint8_t alpha; // alpha for this vertex

  void SetTexture(float new_u, float new_v) { u = new_u, v = new_v; }
};

using face_min_extent = vector;
using face_max_extent = vector;
using face_normal = vector;
#endif

// an n-sided polygon used as part of a room or portal
struct face {
  uint16_t flags;     // flags for this face (see above)
  uint8_t num_verts;  // how many vertices in this face
  int8_t portal_num; // which portal this face is part of, or -1 if none

#ifdef __DREAMCAST__
  union {
    int16_t *face_verts;
    face_uvl_list face_uvls;
  };
#else
  int16_t *face_verts;       // index into list of vertices for this face
  roomUVL *face_uvls;      // index into list of uvls for this face
#endif
  face_normal normal;      // the surface normal of this face
  int16_t tmap;              // texture numbers for this face
  uint16_t lmi_handle;       // the lightmap info number for this face
  int16_t special_handle;    // the index into the special_faces array
  uint8_t renderframe;       // what frame this face was last rendered (for lighting)
  uint8_t light_multiple;    // what multiple to times by
  face_min_extent min_xyz; // min & max extents of this face (for FVI)
  face_max_extent max_xyz;
};
#ifdef __DREAMCAST__
static_assert(sizeof(face) == 32); // one line of the cache
static_assert(offsetof(face, max_xyz) == offsetof(face, min_xyz) + sizeof(face_min_extent)); // see face_max_extent::Min()
#endif

// Portal flags
#define PF_RENDER_FACES 1        // render the face(s) in the portal
#define PF_RENDERED_FLYTHROUGH 2 // allow flythrough of rendered faces
#define PF_TOO_SMALL_FOR_ROBOT 4 // Too small for a robot to use for path following (like a small window)
#define PF_COMBINED 8            // This portal has been combined with another for rendering purposes
#define PF_CHANGED 16            // Used for multiplayer - this portal has been changed
#define PF_BLOCK 32
#define PF_BLOCK_REMOVABLE 64

// a connection between two rooms
struct portal {
  int flags;         // flags for this portal
  int16_t portal_face; // the face for this portal
  int16_t croom;       // the room this portal connects to
  int16_t cportal;     // the portal in croom this portal connects to
  int16_t bnode_index;
  int combine_master; // For rendering combined portals
  vector path_pnt;    // Point used by the path system
#ifdef __DREAMCAST__
  face_min_extent min_xyz; // copies of those of the portal's face, see StorePortalExtents()
  face_max_extent max_xyz;
#endif
};

// Room flags
#define RF_FUELCEN 1                // room is a refueling center
#define RF_DOOR (1 << 1)            // a 3d door is here.
#define RF_EXTERNAL (1 << 2)        // this is an external room (i.e. a building)
#define RF_GOAL1 (1 << 3)           // this room is goal 1
#define RF_GOAL2 (1 << 4)           // this room is goal 2
#define RF_TOUCHES_TERRAIN (1 << 5) // this room should recieve lighting from satellites
#define RF_SORTED_INC_Y (1 << 6)    // Faces are sorted with increasing y
#define RF_GOAL3 (1 << 7)           // this room is goal 3
#define RF_GOAL4 (1 << 8)           // this room is goal 4
#define RF_FOG (1 << 9)             // this room is fogged
#define RF_SPECIAL1 (1 << 10)       // This room is a special room
#define RF_SPECIAL2 (1 << 11)       // This room is a special room
#define RF_SPECIAL3 (1 << 12)       // This room is a special room
#define RF_SPECIAL4 (1 << 13)       // This room is a special room
#define RF_SPECIAL5 (1 << 14)       // This room is a special room
#define RF_SPECIAL6 (1 << 15)       // This room is a special room
#define RF_MIRROR_VISIBLE (1 << 16) // The mirror is this room is visible
#define RF_TRIANGULATE (1 << 17)    // All the faces in this room should be drawn with triagulation on
#define RF_STROBE (1 << 18)         // This room strobes with pulse lighting
#define RF_FLICKER (1 << 19)        // This room flickers with pulse lighting
#define RFM_MINE                                                                                                       \
  ((1 << 20) | (1 << 21) | (1 << 22) | (1 << 23) |                                                                     \
   (1 << 24)) // Mine index of this room (we support up to 32 individual mines without a problem)
#define RF_INFORM_RELINK_TO_LG (1 << 25) // Informs the level goal system on player relinking to this room
#define RF_MANUAL_PATH_PNT (1 << 26)     // The room path_pnt has been set manually (i.e. by the designer)
#define RF_WAYPOINT (1 << 27)            // This room has a waypoint in it
#define RF_SECRET (1 << 28)              // This room is a secret room
#define RF_NO_LIGHT (1 << 29)            // This room does not get lit

#define GOALROOM (RF_GOAL1 | RF_GOAL2 | RF_GOAL3 | RF_GOAL4)

#define ROOM_NAME_LEN 19 // how long a room name can be (not counting null terminator)

struct doorway;

// the basic building-block of a Descent 3 level
struct room {
  int flags; // various room flags

  int num_faces;   // how many poygons in this room
  int num_portals; // how many connections in this room
  int num_verts;   // how many verts in the room
  face *faces;     // pointer to list of faces
  portal *portals; // pointer to list of portals
  vector *verts;   // array of vertices for this room

  doorway *doorway_data;   // pointer to this room's doorway data, or NULL if not a doorway
  char *name;              // name of this room, or NULL
  int objects;             // index of first object in this room
  vector max_xyz, min_xyz; // for external room visibility checking

  float last_render_time; // Last time we rendered this room

  // Hierarchical bounding boxes for this room
  vector bbf_min_xyz;
  vector bbf_max_xyz;
  int16_t num_bbf_regions;
  int16_t pad1;
  int16_t **bbf_list;
  int16_t *num_bbf;
  vector *bbf_list_min_xyz;
  vector *bbf_list_max_xyz;
  uint8_t *bbf_list_sector;

  bn_list bn_info;

  int16_t wpb_index;           // world point buffer index - where this room starts
  uint8_t pulse_time;          // each room can has a pulse time
  uint8_t pulse_offset;        // each room has a timer offset for which it pulses
  vector wind;               // Wind vector for the room
  int ambient_sound;         // Index of ambient sound pattern for this room, or -1 if none
  int16_t vis_effects;         // index of first visual effect in this room
  int16_t mirror_face;         // Index of face that this room is to be mirrored by
  uint8_t num_mirror_faces;    // Number of faces in this room that have the same texture as the mirror
  uint16_t *mirror_faces_list; // the list of faces in this room that have the same texture as the mirror
  float damage;              // The damage per second applied to players (& maybe others) in room

  vector path_pnt;      // Point used by the path system
  uint8_t *volume_lights; // Pointer to memory for our volumetric lighting
#ifdef __DREAMCAST__
  uint32_t volume_source; // position of volume_lights in the level's file if they are only read when needed, or 0
  float volume_last_used; // timer_GetTime()
#endif
  int16_t volume_width;   // The dimensions of our volumetric room
  int16_t volume_height;
  int16_t volume_depth;
  float fog_depth;           // How far until fog is totally opaque
  float fog_r, fog_g, fog_b; // Fog color

  uint8_t env_reverb;        // environmental reverb preset
  uint8_t room_change_flags; // For multiplayer, detects what characteristics have to be sent
  uint8_t damage_type;       // What type of damage this rooms does (for sound) if damage > 0
  uint8_t used;              // is this room holding data?

};

#endif
