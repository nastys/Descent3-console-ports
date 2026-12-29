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

// Dreamcast (PowerVR2 / KallistiOS) renderer backend.
//
// This replaces HardwareOpenGL.cpp. The PVR differs from the GL model the engine was written for in ways that
// shape this file:
//
//  * Primitives are binned into opaque (OP), punch-through (PT) and translucent (TR) lists, which are always
//    rendered in that order. Order is only kept inside a list. OP goes straight to the TA; PT and TR are
//    buffered in RAM until the flip. TR runs presorted, because the engine already sorts its blended faces.
//  * There is no way to clear depth in the middle of a scene. Each "clear" moves on to a new depth layer
//    instead, in which every 1/w is multiplied by a larger constant. Perspective correction only depends on
//    ratios of 1/w within a polygon, so it is not affected.
//  * There is no "depth test off" that works across lists. Such primitives are flattened to just behind or
//    just in front of the current layer, depending on whether the layer has depth-tested geometry yet.
//  * There is no near-plane clipping, so polygons are clipped here.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <arch/timer.h>
#include <arch/arch.h>
#include <dc/pvr.h>
#include <dc/sq.h>
#include <dc/video.h>

#include "3d.h"
#include "HardwareInternal.h"
#include "packed_texture.h"
#include "polymodel_external.h"
#include "NewBitmap.h"
#include "application.h"
#include "bitmap.h"
#include "config.h"
#include "grdefs.h"
#include "lightmap.h"
#include "log.h"
#include "mem.h"
#include "pserror.h"
#include "renderer.h"
#include "pvr_extras.h"
#include "vq_files.h"
#include "HardwareSH4.h"

float Z_bias = 0.0f;
uint8_t Renderer_close_flag = 0;
renderer_type Renderer_type = RENDERER_OPENGL;

extern uint8_t Renderer_initted;
extern int gpu_Overlay_map;
extern uint8_t gpu_Overlay_type;
extern rendering_state gpu_state;
extern renderer_preferred_state gpu_preferred_state;
extern int gpu_last_frame_polys_drawn;
extern int gpu_last_frame_verts_processed;
extern int gpu_last_uploaded;
extern float gpu_Alpha_factor;
extern float gpu_Alpha_multiplier;
extern bool Force_one_texture;

namespace {

constexpr int SCREEN_W = 640;
constexpr int SCREEN_H = 480;

// ---------------------------------------------------------------------------------------------------------------
// Textures
// ---------------------------------------------------------------------------------------------------------------

constexpr int MAX_VRAM_TEXTURES = 3000;
// The PVR may still be reading textures used by the frame before the one being built.
constexpr uint32_t FRAMES_IN_FLIGHT = 3;
constexpr int16_t NO_SLOT = -1;

struct Texture {
  pvr_ptr_t vram;
  uint32_t last_used;
  int32_t handle;   // engine handle, or -1 if this record is free
  uint32_t format;  // PVR_TXRFMT_*
  uint16_t w, h;    // size in VRAM
  uint8_t map_type; // MAP_TYPE_*
  bool mipped;
  bool has_alpha; // contains texels which are not opaque
  bool glossy;    // the alpha of the texels is how much they shine, and they are all opaque
  uint8_t average[3]; // color of a lightmap
  uint16_t codes;    // in the codebook in front of it, or 0 if it isn't compressed
  uint32_t vq_key;   // which one it is, to know if it is still the same

  // What the hardware is told. It takes all codebooks to have 256 entries, so for a smaller one this points to where the first
  // of them would be, and the codes only use the last ones.
  uintptr_t Address() const {
    return reinterpret_cast<uintptr_t>(vram) - (codes ? (256 - codes) * 8 : 0);
  }
};

Texture *Textures = nullptr;
constexpr uint32_t MIN_RESIDENT_FOR_LIGHTMAPS = 5500; // KB
int Texture_search_hint = 0;
uint32_t Frame_number = FRAMES_IN_FLIGHT;

uint8_t Gamma_8[256];
uint16_t Gamma_5[32];
uint16_t Gamma_4[16];
uint8_t Inverse_gamma_5[32];
uint8_t Inverse_gamma_4[16];

int16_t &SlotOf(int handle, int map_type) {
  return map_type == MAP_TYPE_LIGHTMAP ? GameLightmaps[handle].cache_slot : GameBitmaps[handle].cache_slot;
}

void FreeTexture(int slot) {
  Texture &tex = Textures[slot];
  if (tex.handle < 0)
    return;
  // The engine resets cache_slot when it recycles a handle, so only unlink if it still points here.
  if (SlotOf(tex.handle, tex.map_type) == slot)
    SlotOf(tex.handle, tex.map_type) = NO_SLOT;
  pvr_mem_free(tex.vram);
  tex.vram = nullptr;
  tex.handle = -1;
}

// Whether the engine has freed the bitmap or lightmap, or it has moved to another record
bool IsStale(int slot) { return SlotOf(Textures[slot].handle, Textures[slot].map_type) != slot; }

// Whether this is the only copy there is of a lightmap or bitmap
bool IsOnlyCopy(int slot) {
  const Texture &tex = Textures[slot];
  if (IsStale(slot))
    return false;
  if (tex.map_type == MAP_TYPE_LIGHTMAP)
    return !GameLightmaps[tex.handle].data;
  return bm_IsKeptInVideoMemory(tex.handle) && !GameBitmaps[tex.handle].data16;
}

bool RestoreLightmap(int handle);
bool RestoreBitmap(int handle);

bool RestoreTexture(int slot) {
  const Texture &tex = Textures[slot];
  return tex.map_type == MAP_TYPE_LIGHTMAP ? RestoreLightmap(tex.handle) : RestoreBitmap(tex.handle);
}

uint32_t Checksum(const Texture &tex) {
  const auto *words = static_cast<const uint32_t *>(tex.vram);
  uint32_t sum = 1;
  for (int i = tex.w * tex.h / 2; i > 0; i--)
    sum = sum * 31 + *words++;
  return sum;
}

// Whether to do without a copy of a lightmap in main memory, as it is still the same as in the level's file. Reading it
// from there takes longer, so this is only for levels which leave little memory.
bool CanReadLightmapAgain(int slot) {
  const Texture &tex = Textures[slot];
  return tex.map_type == MAP_TYPE_LIGHTMAP && GameLightmaps[tex.handle].source &&
         VM_ResidentKB() < MIN_RESIDENT_FOR_LIGHTMAPS && GameLightmaps[tex.handle].checksum == Checksum(tex);
}

// Frees the least recently used texture the hardware is finished with. Those that the engine doesn't have anymore go
// first, and those which would have to be moved to main memory go last.
bool EvictOne() {
  int best = -1, best_rank = 0;
  for (int i = 0; i < MAX_VRAM_TEXTURES; i++) {
    const Texture &tex = Textures[i];
    if (tex.handle < 0 || Frame_number - tex.last_used < FRAMES_IN_FLIGHT)
      continue;
    const int rank = IsStale(i) ? 0 : IsOnlyCopy(i) ? 2 : 1;
    if (best < 0 || rank < best_rank || (rank == best_rank && tex.last_used < Textures[best].last_used))
      best = i, best_rank = rank;
  }
  if (best < 0 || (best_rank == 2 && !CanReadLightmapAgain(best) && !RestoreTexture(best)))
    return false;
  FreeTexture(best);
  return true;
}

struct BumpMap {
  pvr_ptr_t vram = nullptr;
  int texture; // the bitmap
  uint32_t last_used;
  int size;
};
constexpr float TAU = 6.2831853f;
constexpr int MAX_BUMP_MAPS = 24, MAX_BUMP_SIZE = 128, MAX_BUMP_VRAM = 512 * 1024;
BumpMap Bump_maps[MAX_BUMP_MAPS];
int Bump_vram = 0;
uint32_t Bump_light = 0; // the offset color, or 0 for none

void FreeBumpMap(BumpMap &bump) {
  if (!bump.vram)
    return;
  pvr_mem_free(bump.vram);
  bump.vram = nullptr;
  Bump_vram -= bump.size * bump.size * sizeof(uint16_t);
}

bool FreeOldestBumpMap() {
  BumpMap *oldest = nullptr;
  for (auto &bump : Bump_maps) {
    if (bump.vram && Frame_number - bump.last_used >= FRAMES_IN_FLIGHT &&
        (!oldest || bump.last_used < oldest->last_used))
      oldest = &bump;
  }
  if (!oldest)
    return false;
  FreeBumpMap(*oldest);
  return true;
}

int FindFreeRecord() {
  for (int pass = 0; pass < 2; pass++) {
    for (int n = 0; n < MAX_VRAM_TEXTURES; n++) {
      int i = (Texture_search_hint + n) % MAX_VRAM_TEXTURES;
      if (Textures[i].handle < 0) {
        Texture_search_hint = i + 1;
        return i;
      }
    }
    if (!EvictOne())
      break;
  }
  return -1;
}

pvr_ptr_t AllocVram(size_t size) {
  pvr_ptr_t p;
  // A failed allocation is slow, as it writes to the serial port
  while (pvr_mem_available() < size + 1024 || (p = pvr_mem_malloc(size)) == nullptr) {
    if (!FreeOldestBumpMap() && !EvictOne())
      return nullptr;
  }
  return p;
}

// Spreads the low 10 bits of v into the even bit positions.
inline uint32_t Spread(uint32_t v) {
  v = (v | (v << 8)) & 0x00FF00FF;
  v = (v | (v << 4)) & 0x0F0F0F0F;
  v = (v | (v << 2)) & 0x33333333;
  v = (v | (v << 1)) & 0x55555555;
  return v;
}

// Index of a texel in a twiddled texture. Rectangular textures are a row of square twiddled blocks.
inline uint32_t TwiddledIndex(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  uint32_t min = std::min(w, h);
  uint32_t mask = min - 1;
  return (Spread(x & mask) << 1 | Spread(y & mask)) + ((x / min) + (y / min)) * min * min;
}

// The part of it which depends on x, for a whole row. That of a texel is the sum of this and TwiddledIndex(0, y, w, h).
// Dividing for each texel would take longer than everything else.
const uint32_t *TwiddledColumns(int w, int h) {
  static uint32_t columns[1024];
  static int last_w = 0, last_h = 0;
  ASSERT(w <= 1024);
  if (w != last_w || h != last_h) {
    for (int x = 0; x < w; x++)
      columns[x] = TwiddledIndex(x, 0, w, h);
    last_w = w, last_h = h;
  }
  return columns;
}

inline uint16_t ConvertTexel(uint16_t c, bool is_4444, bool force_opaque) {
  if (is_4444) {
    uint16_t out = (c & 0xF000) | Gamma_4[(c >> 8) & 0xF] << 8 | Gamma_4[(c >> 4) & 0xF] << 4 | Gamma_4[c & 0xF];
    return force_opaque ? (out | 0xF000) : out;
  }
  if (!(c & OPAQUE_FLAG))
    return 0;
  return OPAQUE_FLAG | Gamma_5[(c >> 10) & 0x1F] << 10 | Gamma_5[(c >> 5) & 0x1F] << 5 | Gamma_5[c & 0x1F];
}

// Writes one mip level, resampling if the source size differs. Returns whether any texel is not opaque.
bool WriteLevel(uint16_t *dest, int dw, int dh, const uint16_t *src, int sw, int sh, bool stretch, bool is_4444,
                bool force_opaque) {
  const uint16_t alpha_mask = is_4444 ? 0xF000 : OPAQUE_FLAG;
  bool has_alpha = false;
  if (dw == sw && dh == sh && std::min(dw, dh) >= 4 && !(reinterpret_cast<uintptr_t>(dest) & 31)) {
    // The texels of a square block follow each other in video memory, so make one at a time here and send it in bursts.
    // Writing each texel on its own to video memory takes far longer.
    constexpr int BLOCK = 32;
    alignas(32) static uint16_t block[BLOCK * BLOCK];
    static uint16_t order[BLOCK];
    if (!order[1]) {
      for (int i = 0; i < BLOCK; i++)
        order[i] = Spread(i);
    }
    const int size = std::min({dw, dh, BLOCK});
    for (int top = 0; top < dh; top += size) {
      for (int left = 0; left < dw; left += size) {
        for (int y = 0; y < size; y++) {
          const uint16_t *from = src + (top + y) * sw + left;
          uint16_t *to = block + order[y];
          for (int x = 0; x < size; x++) {
            const uint16_t texel = ConvertTexel(from[x], is_4444, force_opaque);
            has_alpha |= (texel & alpha_mask) != alpha_mask;
            to[order[x] << 1] = texel;
          }
        }
        sq_cpy(dest + TwiddledIndex(left, top, dw, dh), block, size * size * sizeof(uint16_t));
      }
    }
    return has_alpha;
  }

  const uint32_t *columns = TwiddledColumns(dw, dh);
  static uint16_t source_x[1024];
  for (int x = 0; x < dw; x++)
    source_x[x] = stretch ? x * sw / dw : std::min(x, sw - 1);
  for (int y = 0; y < dh; y++) {
    int sy = stretch ? y * sh / dh : std::min(y, sh - 1);
    const uint16_t *row = src + sy * sw;
    uint16_t *dest_row = dest + TwiddledIndex(0, y, dw, dh);
    for (int x = 0; x < dw; x++) {
      uint16_t texel = ConvertTexel(row[source_x[x]], is_4444, force_opaque);
      has_alpha |= (texel & alpha_mask) != alpha_mask;
      dest_row[columns[x]] = texel;
    }
  }
  return has_alpha;
}

// Lights change a few texels of some lightmaps in every frame, in one with 128 x 128 for a quarter of the ground for example.
// Converting all of it again takes milliseconds, so find out which parts of the rows are different. The engine does say where to
// look, but forgets the edges it blends with their neighbors.
struct LightmapHashes {
  static constexpr int PART = 32, MAX_PARTS = 128 * 128 / PART;
  int handle = -1;
  const void *vram = nullptr;
  uint32_t last_used = 0;
  uint32_t hashes[MAX_PARTS];
};
LightmapHashes Lightmap_hashes[8];

// Brings a lightmap which is in video memory up to date. Returns false if all of it has to be written.
bool UpdateLightmap(const Texture &tex, const bms_lightmap &lm) {
  constexpr int PART = LightmapHashes::PART;
  // Around the others are texels which repeat the last ones
  if (!lm.data || lm.width != tex.w || lm.height != tex.h || lm.width % PART || lm.width * lm.height > PART * LightmapHashes::MAX_PARTS)
    return false;
  LightmapHashes *found = &Lightmap_hashes[0];
  for (auto &entry : Lightmap_hashes) {
    if (entry.handle == tex.handle) {
      found = &entry;
      break;
    }
    if (entry.last_used < found->last_used)
      found = &entry;
  }
  const bool known = found->handle == tex.handle && found->vram == tex.vram;
  found->handle = tex.handle;
  found->vram = tex.vram;
  found->last_used = Frame_number;

  auto *dest = static_cast<uint16_t *>(tex.vram);
  const uint32_t *columns = TwiddledColumns(tex.w, tex.h);
  typedef uint32_t __attribute__((may_alias)) word;
  const uint16_t *src = lm.data;
  uint32_t *last = found->hashes;
  for (int y = 0; y < lm.height; y++) {
    for (int x = 0; x < lm.width; x += PART, src += PART, last++) {
      const word *from = reinterpret_cast<const word *>(src);
      uint32_t sum = 0, sums = 0;
      for (int i = 0; i < PART / 2; i += 4) {
        if (!(i & 4))
          __builtin_prefetch(from + 16);
        sums += sum += *from++;
        sums += sum += *from++;
        sums += sum += *from++;
        sums += sum += *from++;
      }
      const uint32_t hash = sums * 31 + sum;
      if (hash == *last && known)
        continue;
      *last = hash;
      uint16_t *dest_row = dest + TwiddledIndex(0, y, tex.w, tex.h);
      for (int i = 0; i < PART; i++)
        dest_row[columns[x + i]] = ConvertTexel(src[i], false, false);
    }
  }
  return true;
}

// Lightmaps with a copy in both memories, the last used at the end. Dynamic lighting reads the lightmaps near the player
// each frame, so a few are kept.
std::vector<int> Lightmap_copies;
constexpr size_t LIGHTMAP_COPIES_SIZE = 192 * 1024;

size_t LightmapSize(int handle) { return GameLightmaps[handle].width * GameLightmaps[handle].height * sizeof(uint16_t); }

// Notes that a lightmap which is in main memory is being used, and frees the copies of others if there are too many.
void KeepLightmapCopy(int handle) {
  auto &list = Lightmap_copies;
  list.erase(std::remove_if(list.begin(), list.end(),
                            [handle](int h) { return h == handle || !GameLightmaps[h].used || !GameLightmaps[h].data; }),
             list.end());
  size_t total = LightmapSize(handle);
  for (int h : list)
    total += LightmapSize(h);
  for (auto it = list.begin(); it != list.end() && total > LIGHTMAP_COPIES_SIZE;) {
    bms_lightmap &lm = GameLightmaps[*it];
    const int slot = lm.cache_slot;
    if (slot >= 0 && Textures[slot].handle == *it && Textures[slot].map_type == MAP_TYPE_LIGHTMAP &&
        !(lm.flags & (LF_CHANGED | LF_BRAND_NEW))) {
      total -= LightmapSize(*it);
      mem_free(lm.data);
      lm.data = nullptr;
    }
    it = lm.data ? it + 1 : list.erase(it);
  }
  list.push_back(handle);
}

inline uint16_t WithoutGamma(uint16_t c) {
  return (c & OPAQUE_FLAG) | Inverse_gamma_5[(c >> 10) & 0x1F] << 10 | Inverse_gamma_5[(c >> 5) & 0x1F] << 5 |
         Inverse_gamma_5[c & 0x1F];
}

inline uint16_t WithoutGamma4(uint16_t c, const uint8_t *inverse) {
  return (c & 0xF000) | inverse[(c >> 8) & 0xF] << 8 | inverse[(c >> 4) & 0xF] << 4 | inverse[c & 0xF];
}

// Copies a lightmap from video memory back to main memory, or reads it from the disc again
bool RestoreLightmap(int handle) {
  bms_lightmap &lm = GameLightmaps[handle];
  const int slot = lm.cache_slot;
  const bool in_video_memory =
      slot >= 0 && Textures[slot].handle == handle && Textures[slot].map_type == MAP_TYPE_LIGHTMAP;
  if (!in_video_memory && !lm.source)
    return false;
  auto *data = static_cast<uint16_t *>(mem_malloc(LightmapSize(handle)));
  if (!data)
    return false;
  if (!in_video_memory) {
    if (!lm_ReadSource(handle, data)) {
      mem_free(data);
      return false;
    }
    lm.data = data;
    return true;
  }
  const Texture &tex = Textures[slot];
  const auto *src = static_cast<const uint16_t *>(tex.vram);
  const uint32_t *columns = TwiddledColumns(tex.w, tex.h);
  const int width = lm.width;
  for (int y = 0; y < lm.height; y++) {
    const uint16_t *row = src + TwiddledIndex(0, y, tex.w, tex.h);
    for (int x = 0; x < width; x++)
      data[y * width + x] = WithoutGamma(row[columns[x]]);
  }
  lm.data = data;
  return true;
}

// Copies the pixels of a bitmap from video memory back to main memory
bool RestoreBitmap(int handle) {
  bms_bitmap &bm = GameBitmaps[handle];
  const int slot = bm.cache_slot;
  if (slot < 0 || Textures[slot].handle != handle || Textures[slot].map_type != MAP_TYPE_BITMAP || Textures[slot].codes)
    return false;
  const Texture &tex = Textures[slot];
  auto *data = static_cast<uint16_t *>(mem_malloc(bm.width * bm.height * sizeof(uint16_t)));
  if (!data)
    return false;
  const auto *src = static_cast<const uint16_t *>(tex.vram);
  for (int y = 0; y < bm.height; y++) {
    for (int x = 0; x < bm.width; x++) {
      const uint16_t c = src[TwiddledIndex(x, y, tex.w, tex.h)];
      data[y * bm.width + x] = bm.format == BITMAP_FORMAT_4444 ? WithoutGamma4(c, Inverse_gamma_4) : WithoutGamma(c);
    }
  }
  bm.data16 = data;
  return true;
}

void BeforeLightmapAccess(int handle);

uint16_t ReadLightmapTexel(int handle, int x, int y) {
  const int slot = GameLightmaps[handle].cache_slot;
  if (slot < 0 || Textures[slot].handle != handle || Textures[slot].map_type != MAP_TYPE_LIGHTMAP) {
    BeforeLightmapAccess(handle);
    return GameLightmaps[handle].data[y * GameLightmaps[handle].width + x];
  }
  const Texture &tex = Textures[slot];
  return WithoutGamma(static_cast<const uint16_t *>(tex.vram)[TwiddledIndex(x, y, tex.w, tex.h)]);
}

void BeforeLightmapAccess(int handle) {
  if (GameLightmaps[handle].data) {
    if (std::find(Lightmap_copies.begin(), Lightmap_copies.end(), handle) != Lightmap_copies.end())
      KeepLightmapCopy(handle);
  } else if (RestoreLightmap(handle)) {
    KeepLightmapCopy(handle);
  } else {
    Error("Out of memory for a lightmap");
  }
}

inline int NextPow2(int v) {
  int r = 8; // smallest size the PVR supports
  while (r < v)
    r <<= 1;
  return std::min(r, 1024);
}

constexpr int MAX_STRETCHED_TEXELS = 512 * 256;

// Offset in texels of a level inside a twiddled 16-bit mip chain. The chain runs from 1x1 upwards, after 3
// texels of padding.
inline uint32_t MipOffset(uint32_t size) { return 3 + (size * size - 1) / 3; }

// ---- Compressed textures, see vq.h

DC_VqResult FindCompressed(int handle, bm_file_source *source, DC_CompressedTexture *found) {
  if (bm_IsKeptInVideoMemory(handle) || !bm_GetFileSource(handle, source))
    return VQ_UNSUITABLE;
  return DC_FindCompressed(source->file, source->offset, found);
}

// Puts one in VRAM, and returns its record. The bitmap doesn't have to be in main memory.
Texture *UploadCompressed(int handle, const vq_texture_header &h, uint32_t key) {
  const bool is_4444 = h.flags & VQ_4444;
  const int size = h.size;
  bm_file_source source;
  if (bm_GetFileSource(handle, &source) && !source.known) {
    if (source.wants_4444 && !is_4444)
      return nullptr;
    bm_SetAsRead(handle, size, size, is_4444 ? BITMAP_FORMAT_4444 : BITMAP_FORMAT_1555, h.file_mips || source.wants_mips);
  }
  const bms_bitmap &bm = GameBitmaps[handle];
  if ((bm.format == BITMAP_FORMAT_4444) != is_4444 || bm.width != bm.height)
    return nullptr;
  const bool mipped = bm.flags & BF_MIPMAPPED;

  const int slot = FindFreeRecord();
  if (slot < 0)
    return nullptr;
  const uint32_t skipped = mipped ? 0 : VQ_LevelOffset(size), codes_size = VQ_CodesSize(size) - skipped;
  auto *vram = static_cast<uint8_t *>(AllocVram((h.codes * 8 + codes_size + 7) & ~7u));
  if (!vram)
    return nullptr;
  const auto *book = reinterpret_cast<const uint16_t *>(&h + 1);
  auto *dest = reinterpret_cast<uint16_t *>(vram);
  for (int i = 0; i < h.codes * 4; i++)
    *dest++ = ConvertTexel(book[i], is_4444, false);
  // The memory can't be written in bytes
  const auto *codes = reinterpret_cast<const uint8_t *>(book + h.codes * 4) + skipped;
  const uint32_t first = 256 - h.codes;
  for (uint32_t i = 0; i < codes_size; i += 2) {
    const uint32_t second = i + 1 < codes_size ? codes[i + 1] : 0;
    *dest++ = (codes[i] + first) | (second + first) << 8;
  }

  Texture tex{vram, Frame_number, handle, 0, static_cast<uint16_t>(size), static_cast<uint16_t>(size), MAP_TYPE_BITMAP,
              mipped, false, false, {255, 255, 255}};
  tex.format = (is_4444 ? PVR_TXRFMT_ARGB4444 : PVR_TXRFMT_ARGB1555) | PVR_TXRFMT_TWIDDLED | PVR_TXRFMT_VQ_ENABLE;
  tex.glossy = is_4444 && mipped;
  tex.has_alpha = (h.flags & VQ_HAS_ALPHA) && !tex.glossy;
  tex.codes = h.codes;
  tex.vq_key = key;
  Textures[slot] = tex;
  GameBitmaps[handle].cache_slot = slot;
  GameBitmaps[handle].flags &= ~(BF_CHANGED | BF_BRAND_NEW);
  bm_DropPixels(handle);
  gpu_last_uploaded++;
  return &Textures[slot];
}

Texture *UseCompressed(int handle, int slot) {
  bm_file_source source;
  DC_CompressedTexture found;
  if (FindCompressed(handle, &source, &found) != VQ_FOUND)
    return nullptr;
  const uint32_t key = found.offset << 3 ^ found.file; // offsets are multiples of 8
  if (slot >= 0) {
    // The engine has only read the pixels again
    if (Textures[slot].codes && Textures[slot].vq_key == key) {
      GameBitmaps[handle].flags &= ~(BF_CHANGED | BF_BRAND_NEW);
      bm_DropPixels(handle);
      Textures[slot].last_used = Frame_number;
      return &Textures[slot];
    }
    SlotOf(handle, MAP_TYPE_BITMAP) = NO_SLOT; // to be evicted later, as the hardware may still need it
  }
  const vq_texture_header *header = DC_ReadCompressed(found);
  return header ? UploadCompressed(handle, *header, key) : nullptr;
}

// Compresses a texture of a mission on an SD card. Only done while loading, as it takes some time.
void CompressNow(int handle) {
  bm_file_source source;
  DC_CompressedTexture found;
  if (FindCompressed(handle, &source, &found) != VQ_MISSING || !DC_ShouldCompress(source.file))
    return;
  const std::string file = source.file;
  const uint16_t *pixels = bm_ReadOnlyData(handle, 0);
  if (!pixels)
    return;
  const int size = bm_w(handle, 0);
  if (!VQ_CanCompress(size, bm_h(handle, 0)))
    return;
  const bool is_4444 = bm_format(handle) == BITMAP_FORMAT_4444;
  // The smaller levels take up less than a third of it, and are followed by what the function needs
  const size_t smaller = (size * size / 3 + 8) * sizeof(uint16_t) & ~7u;
  auto *temp = static_cast<uint8_t *>(mem_malloc(smaller + VQ_TempSize(size)));
  if (!temp)
    return;
  const uint16_t *levels[9] = {pixels};
  auto *level = reinterpret_cast<uint16_t *>(temp);
  for (int s = size, n = 1; s > 1; s /= 2, n++) {
    VQ_MakeLevel(levels[n - 1], s, level, is_4444);
    levels[n] = level;
    level += s / 2 * (s / 2);
  }
  static std::vector<uint8_t> result;
  constexpr float MAX_ERROR = 170; // as in vq_tool.cpp
  [[maybe_unused]] const uint64_t start = timer_ms_gettime64();
  const bool good = VQ_Compress(levels, size, is_4444, bm_mipped(handle) > 0, 0, temp + smaller, &result) <= MAX_ERROR;
  LOG_DEBUG.printf("Compressed %s (%d) in %d ms", file.c_str(), size, static_cast<int>(timer_ms_gettime64() - start));
  mem_free(temp);
  DC_AddCompressed(file.c_str(), source.offset, good ? result.data() : nullptr, result.size());
}

// Makes sure a texture is in VRAM and returns its record, or null if it can not be.
Texture *UseTexture(int handle, int map_type) {
  if (map_type == MAP_TYPE_BITMAP && Force_one_texture)
    handle = 0;
  if (handle < 0)
    return nullptr;

  const bool is_lightmap = map_type == MAP_TYPE_LIGHTMAP;
  int slot = SlotOf(handle, map_type);
  // Handles get recycled, so check that the record really is for this one.
  if (slot >= 0 && (slot >= MAX_VRAM_TEXTURES || Textures[slot].handle != handle || Textures[slot].map_type != map_type))
    slot = NO_SLOT;

  const uint8_t flags = is_lightmap ? GameLightmaps[handle].flags : GameBitmaps[handle].flags;
  const bool changed = is_lightmap ? (flags & (LF_CHANGED | LF_BRAND_NEW)) : (flags & (BF_CHANGED | BF_BRAND_NEW));
  if (is_lightmap && !changed && slot < 0 && !GameLightmaps[handle].data && !GameLightmaps[handle].source)
    return nullptr;
  if (slot >= 0 && !changed) {
    Textures[slot].last_used = Frame_number;
    return &Textures[slot];
  }

  if (is_lightmap && slot >= 0 && !(flags & LF_BRAND_NEW)) {
    bms_lightmap &lm = GameLightmaps[handle];
    if (UpdateLightmap(Textures[slot], lm)) {
      lm.flags &= ~(LF_CHANGED | LF_LIMITS);
      KeepLightmapCopy(handle);
      Textures[slot].last_used = Frame_number;
      gpu_last_uploaded++;
      return &Textures[slot];
    }
  }

  if (!is_lightmap) {
    if (Texture *compressed = UseCompressed(handle, slot))
      return compressed;
    if (slot >= 0 && (Textures[slot].codes || SlotOf(handle, map_type) != slot))
      slot = NO_SLOT;
  }

  // Fetching the data pages the bitmap in if needed, which can change its size. So do that first.
  const uint16_t *src = is_lightmap ? lm_data(handle) : bm_ReadOnlyData(handle, 0);
  if (!src)
    return nullptr;
  const int sw = is_lightmap ? lm_w(handle) : bm_w(handle, 0);
  const int sh = is_lightmap ? lm_h(handle) : bm_h(handle, 0);
  const bool is_4444 = !is_lightmap && bm_format(handle) == BITMAP_FORMAT_4444;
  const bool engine_mips = !is_lightmap && bm_mipped(handle) > 0;
  // Lightmap UVs are relative to square_res and get rescaled when drawing.
  int w = NextPow2(is_lightmap ? GameLightmaps[handle].square_res : sw);
  int h = NextPow2(is_lightmap ? GameLightmaps[handle].square_res : sh);
  // Rounding up a large image could take a megabyte, and push out everything else. Lose some detail instead.
  while (!is_lightmap && w * h > MAX_STRETCHED_TEXELS && (w != sw || h != sh)) {
    if (w * sh > h * sw)
      w /= 2;
    else
      h /= 2;
  }
  const bool mipped = engine_mips && w == h && w == sw && h == sh;
  const uint32_t format = (is_4444 ? PVR_TXRFMT_ARGB4444 : PVR_TXRFMT_ARGB1555) | PVR_TXRFMT_TWIDDLED;

  if (slot >= 0) {
    const Texture &old = Textures[slot];
    if (old.w != w || old.h != h || old.format != format || old.mipped != mipped) {
      // Can't reuse the storage. The hardware may still need it, so leave it to be evicted later.
      SlotOf(handle, map_type) = NO_SLOT;
      slot = NO_SLOT;
    }
  }
  if (slot < 0) {
    slot = FindFreeRecord();
    if (slot < 0)
      return nullptr;
    pvr_ptr_t vram = AllocVram((mipped ? MipOffset(w) + w * h : w * h) * sizeof(uint16_t));
    if (!vram)
      return nullptr;
    Textures[slot] = Texture{vram, Frame_number, handle, format, (uint16_t)w, (uint16_t)h, (uint8_t)map_type, mipped,
                             false, false, {255, 255, 255}};
    SlotOf(handle, map_type) = slot;
  }

  Texture &tex = Textures[slot];
  auto *dest = static_cast<uint16_t *>(tex.vram);
  if (mipped) {
    tex.has_alpha = false;
    int level = 0;
    for (int size = w; size >= 1; size >>= 1, level++) {
      // The engine doesn't keep the smallest levels, so derive those from the last one it has.
      int from = std::min(level, NUM_MIP_LEVELS - 1);
      bool alpha = WriteLevel(dest + MipOffset(size), size, size, bm_ReadOnlyData(handle, from), bm_w(handle, from),
                              bm_h(handle, from), true, is_4444, false);
      if (level == 0)
        tex.has_alpha = alpha && !is_4444;
    }
  } else {
    // Images which aren't a power of two are stretched, so 0..1 texture coordinates still cover all of them.
    tex.has_alpha =
        WriteLevel(dest, w, h, src, sw, sh, !is_lightmap, is_4444, false) && !(is_4444 && engine_mips);
  }
  tex.glossy = is_4444 && engine_mips;

  if (is_lightmap) {
    uint32_t r = 0, g = 0, b = 0;
    for (int i = 0; i < sw * sh; i++)
      r += src[i] >> 10 & 31, g += src[i] >> 5 & 31, b += src[i] & 31;
    const float scale = 255.0f / (31 * std::max(sw * sh, 1));
    tex.average[0] = Gamma_8[static_cast<int>(r * scale)];
    tex.average[1] = Gamma_8[static_cast<int>(g * scale)];
    tex.average[2] = Gamma_8[static_cast<int>(b * scale)];

    if (GameLightmaps[handle].source && !GameLightmaps[handle].checksum) // this is the first time
      GameLightmaps[handle].checksum = Checksum(tex);
    GameLightmaps[handle].flags &= ~(LF_CHANGED | LF_BRAND_NEW | LF_LIMITS);
    for (auto &entry : Lightmap_hashes)
      if (entry.handle == handle)
        entry.handle = -1;
    KeepLightmapCopy(handle);
  } else {
    GameBitmaps[handle].flags &= ~(BF_CHANGED | BF_BRAND_NEW);
    if (!bm_IsKeptInVideoMemory(handle) || (!engine_mips && w == sw && h == sh))
      bm_DropPixels(handle);
  }
  tex.last_used = Frame_number;
  gpu_last_uploaded++;
  return &tex;
}

bool Scene_open = false;

// KallistiOS gives up waiting after 100 ms, but a crowded picture can take longer. Sending the next one while the chip still
// needs its lists for another would damage both.
void WaitFor(int (*wait)()) {
  for (int i = 0; wait() < 0; i++) {
    if (i == 50)
      arch_panic("The graphics chip doesn't finish its picture");
  }
}

// Afterwards nothing reads textures or tables, except for the picture that is being made
void WaitForPictures() {
  if (!Scene_open)
    WaitFor(pvr_wait_ready); // there may be one that hasn't been started
  WaitFor(pvr_wait_render_done);
}

// Those with no other copy can be kept
void FreeAllTextures(bool keep_only_copies) {
  if (!Textures)
    return;
  WaitForPictures();
  for (auto &bump : Bump_maps)
    FreeBumpMap(bump);
  for (int i = 0; i < MAX_VRAM_TEXTURES; i++) {
    if (Textures[i].handle < 0 || IsStale(i)) {
      FreeTexture(i);
      continue;
    }
    if (Textures[i].map_type == MAP_TYPE_BITMAP && !keep_only_copies && IsOnlyCopy(i))
      RestoreBitmap(Textures[i].handle);
    if (!keep_only_copies || (Textures[i].map_type != MAP_TYPE_LIGHTMAP && !IsOnlyCopy(i)))
      FreeTexture(i);
  }
}

// Changes the gamma of the textures which stay in video memory
void ChangeTextureGamma(const uint8_t *old_inverse_5, const uint8_t *old_inverse_4) {
  for (int i = 0; i < MAX_VRAM_TEXTURES; i++) {
    const Texture &tex = Textures[i];
    if (tex.handle < 0 || IsStale(i) || (tex.map_type != MAP_TYPE_LIGHTMAP && !IsOnlyCopy(i)))
      continue;
    auto *texels = static_cast<uint16_t *>(tex.vram);
    const bool is_4444 = tex.map_type == MAP_TYPE_BITMAP && GameBitmaps[tex.handle].format == BITMAP_FORMAT_4444;
    auto convert = [old_inverse_5](int v) { return Gamma_5[old_inverse_5[v & 0x1F]]; };
    for (int t = 0; t < tex.w * tex.h; t++) {
      const uint16_t c = texels[t];
      if (is_4444)
        texels[t] = ConvertTexel(WithoutGamma4(c, old_inverse_4), true, false);
      else
        texels[t] = (c & OPAQUE_FLAG) | convert(c >> 10) << 10 | convert(c >> 5) << 5 | convert(c);
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Primitive lists
// ---------------------------------------------------------------------------------------------------------------

// Everything which ends up in a polygon header. This is compared for each polygon, as four words.
struct alignas(4) PolyState {
  const Texture *tex = nullptr;
  uint8_t list = PVR_LIST_OP_POLY;
  uint8_t depth_cmp = PVR_DEPTHCMP_GEQUAL;
  uint8_t src_blend = PVR_BLEND_ONE;
  uint8_t dst_blend = PVR_BLEND_ZERO;
  bool depth_write = true;
  bool filter = true;
  bool offset_color = false;
  bool ignore_alpha = false; // that of the texture
  bool fades = false;        // with the distance, see DC_SetDistanceFade()
  uint8_t wrap = WT_WRAP;
  uint16_t unused = 0;

  bool operator==(const PolyState &o) const {
    typedef uint32_t __attribute__((may_alias)) word;
    const word *a = reinterpret_cast<const word *>(this), *b = reinterpret_cast<const word *>(&o);
    return ((a[0] ^ b[0]) | (a[1] ^ b[1]) | (a[2] ^ b[2]) | (a[3] ^ b[3])) == 0;
  }
};
static_assert(sizeof(PolyState) == 16);

// Holds a list in RAM until it can be sent to the TA
struct ListBuffer {
  uint8_t *data = nullptr;
  size_t used = 0;
  size_t size = 0;
};

constexpr size_t PT_BUFFER_SIZE = 96 * 1024;
constexpr size_t TR_BUFFER_SIZE = 320 * 1024;
constexpr int MAX_CLIPPED_VERTS = MAX_POINTS_IN_POLY + 8;

ListBuffer Pt_buffer, Tr_buffer;
// Opaque polygons go to the TA while the frame is drawn, a few at a time
constexpr size_t OP_BUFFER_SIZE = 8 * 1024;
alignas(32) uint8_t Op_data[OP_BUFFER_SIZE];
size_t Op_used = 0;
static_assert(MAX_CLIPPED_VERTS * sizeof(pvr_vertex_t) + sizeof(pvr_poly_hdr_t) <= OP_BUFFER_SIZE);
PolyState Last_state[3]; // last header sent, for OP, PT and TR
bool Last_state_valid[3];
uint32_t Time_waited = 0; // microseconds, for the last frame to be shown
int Dropped_polys = 0;
int Polys_drawn = 0;
int Verts_processed = 0;

int ListIndex(uint8_t list) { return list == PVR_LIST_OP_POLY ? 0 : list == PVR_LIST_PT_POLY ? 1 : 2; }

void BuildHeader(pvr_poly_hdr_t *hdr, const PolyState &s) {
  pvr_poly_cxt_t cxt;
  if (s.tex) {
    pvr_poly_cxt_txr(&cxt, static_cast<pvr_list_t>(s.list), s.tex->format, s.tex->w, s.tex->h, s.tex->vram,
                     s.filter ? PVR_FILTER_BILINEAR : PVR_FILTER_NEAREST);
    cxt.txr.mipmap = s.tex->mipped ? PVR_MIPMAP_ENABLE : PVR_MIPMAP_DISABLE;
    cxt.txr.uv_clamp = s.wrap == WT_CLAMP    ? PVR_UVCLAMP_UV
                       : s.wrap == WT_WRAP_V ? PVR_UVCLAMP_U
                                             : PVR_UVCLAMP_NONE;
    cxt.txr.env = PVR_TXRENV_MODULATEALPHA;
    cxt.txr.alpha = s.ignore_alpha ? PVR_TXRALPHA_DISABLE : PVR_TXRALPHA_ENABLE;
  } else {
    pvr_poly_cxt_col(&cxt, static_cast<pvr_list_t>(s.list));
  }
  cxt.gen.alpha = PVR_ALPHA_ENABLE;
  cxt.gen.shading = PVR_SHADE_GOURAUD;
  cxt.gen.culling = PVR_CULLING_NONE; // the engine culls back faces itself
  cxt.gen.fog_type = s.fades ? PVR_FOG_TABLE : PVR_FOG_DISABLE;
  cxt.gen.specular = s.offset_color ? PVR_SPECULAR_ENABLE : PVR_SPECULAR_DISABLE;
  cxt.depth.comparison = static_cast<pvr_depthcmp_mode_t>(s.depth_cmp);
  cxt.depth.write = s.depth_write ? PVR_DEPTHWRITE_ENABLE : PVR_DEPTHWRITE_DISABLE;
  cxt.blend.src = static_cast<pvr_blend_mode_t>(s.src_blend);
  cxt.blend.dst = static_cast<pvr_blend_mode_t>(s.dst_blend);
  pvr_poly_compile(hdr, &cxt);
}

// Building a header takes long, and nearly every polygon needs one for its lightmap. They rarely differ in anything but the
// address of the texture, so keep a few without it.
void WriteHeader(pvr_poly_hdr_t *out, const PolyState &s) {
  struct Cached {
    PolyState state; // without the texture
    uint32_t format, size;
    alignas(32) pvr_poly_hdr_t header;
  };
  static Cached cache[16];
  const Texture *tex = s.tex;
  PolyState key = s;
  key.tex = nullptr;
  const uint32_t format = tex ? tex->format : ~0u;
  const uint32_t size = tex ? tex->w << 16 | tex->h << 1 | tex->mipped : 1;
  const uint32_t hash = size ^ size >> 15 ^ format >> 24 ^ s.list ^ s.src_blend << 1 ^ s.fades << 2 ^ s.wrap ^ s.offset_color << 3;
  Cached &c = cache[(hash ^ hash >> 4) & 15];
  if (c.size != size || c.format != format || !(c.state == key)) {
    PolyState whole = s;
    Texture blank;
    if (tex) {
      blank = *tex;
      blank.vram = reinterpret_cast<pvr_ptr_t>(PVR_RAM_INT_BASE);
      blank.codes = 0;
      whole.tex = &blank;
    }
    BuildHeader(&c.header, whole);
    c.state = key;
    c.format = format;
    c.size = size;
  }
  auto *from = reinterpret_cast<const uint32_t *>(&c.header);
  auto *to = reinterpret_cast<uint32_t *>(out);
  for (int i = 0; i < 8; i++)
    to[i] = from[i];
  if (tex)
    to[3] |= (tex->Address() & 0x00FFFFF8) >> 3;
}

// ---------------------------------------------------------------------------------------------------------------
// Stereoscopic pictures
// ---------------------------------------------------------------------------------------------------------------

// The view of each eye differs from that of the engine only in how far everything is moved sideways, which depends on 1/w. So
// the world is transformed once. Each vertex says in the unused low bits of its command how far apart its two images are, and
// everything is sent to the chip twice, once for each half of the picture.
//
// For colored glasses, the world goes to a texture that way. Its halves are then put on top of each other, one in red and one
// in the other two colors, and what comes after the world is drawn on that as usual.

constexpr float STEREO_CONVERGENCE = 15.0f; // the distance at which things seem to be as far away as the screen
constexpr float DISPARITY_UNITS = 32.0f;    // per pixel

int Stereo_mode = STEREO_OFF;
float Stereo_separation = 0; // pixels between the images of something very far away
bool Stereo_world = false;   // what is drawn has a depth
float Flat_disparity = 0;    // pixels between the images of what has no depth
bool Scene_doubled = false;  // this scene has two halves
// With antialiasing, the chip draws a picture twice as wide and mixes every two pixels. Positions have to be scaled for that,
// which SendDoubled() does itself.
bool Antialiasing = false;
float X_scale = 1;
bool Scene_to_texture = false;
pvr_ptr_t Stereo_vram = nullptr;

inline uint32_t PackDisparity(float pixels) {
  return static_cast<uint16_t>(static_cast<int16_t>(std::clamp(pixels * DISPARITY_UNITS, -32000.0f, 32000.0f)));
}

// What is left of a strip on one side of the middle of the picture. The strip is a convex polygon. Returns the number of
// vertices, in strip order.
int CutAtMiddle(const pvr_vertex_t *in, int nv, bool left, pvr_vertex_t *out) {
  const float MIDDLE = Antialiasing ? SCREEN_W : SCREEN_W / 2;
  static pvr_vertex_t cut[MAX_CLIPPED_VERTS * 2];
  // Along the outline, those with even numbers come first, and the others on the way back
  auto corner = [=](int i) -> const pvr_vertex_t & {
    const int evens = (nv + 1) / 2;
    return in[i < evens ? i * 2 : (nv / 2 - 1 - (i - evens)) * 2 + 1];
  };
  auto inside = [=](const pvr_vertex_t &v) { return left ? v.x <= MIDDLE : v.x >= MIDDLE; };
  int n = 0;
  for (int i = 0; i < nv; i++) {
    const pvr_vertex_t &a = corner(i), &b = corner(i + 1 < nv ? i + 1 : 0);
    const bool a_in = inside(a);
    if (a_in)
      cut[n++] = a;
    if (a_in == inside(b) || a.x == MIDDLE || b.x == MIDDLE)
      continue;
    // Always from left to right, so that polygons with a common edge are cut at the same place
    const pvr_vertex_t &from = a.x < b.x ? a : b, &to = a.x < b.x ? b : a;
    const float t = (MIDDLE - from.x) / (to.x - from.x);
    pvr_vertex_t &v = cut[n++];
    v.x = MIDDLE;
    v.y = from.y + (to.y - from.y) * t;
    v.z = from.z + (to.z - from.z) * t; // it is 1/w, which is what changes evenly on the screen
    const float part = t * to.z / v.z;  // while everything else does so in space
    v.u = from.u + (to.u - from.u) * part;
    v.v = from.v + (to.v - from.v) * part;
    auto mix = [part](uint32_t c, uint32_t d) {
      const int amount = std::clamp(static_cast<int>(part * 256.0f), 0, 256);
      uint32_t result = 0;
      for (int shift = 0; shift < 32; shift += 8) {
        const int x = c >> shift & 255, y = d >> shift & 255;
        result |= static_cast<uint32_t>(x + ((y - x) * amount >> 8)) << shift;
      }
      return result;
    };
    v.argb = from.argb == to.argb ? from.argb : mix(from.argb, to.argb);
    v.oargb = from.oargb == to.oargb ? from.oargb : mix(from.oargb, to.oargb);
  }
  if (n < 3)
    return 0;
  for (int i = 0; i < n; i++) {
    out[i] = cut[(i & 1) ? n - 1 - i / 2 : i / 2];
    out[i].flags = i == n - 1 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
  }
  return n;
}

// Sends headers and vertices, once for each eye. The chip can limit polygons to a part of the picture by itself, but isn't
// asked to: with that, walls appeared out of nowhere on a real console, though not in Flycast. Without it they
// don't. Perhaps the limits took effect a polygon too early, which looks the same.
void SendDoubled(const uint8_t *data, size_t size) {
  static_assert(sizeof(pvr_vertex_t) == 32 && sizeof(pvr_poly_hdr_t) == 32);
  constexpr int MOST_FOR_STRIP = MAX_CLIPPED_VERTS * 2 + 1; // and its header
  constexpr int AT_ONCE = 64;
  alignas(32) static pvr_vertex_t buffer[AT_ONCE + MOST_FOR_STRIP];
  static pvr_vertex_t strip[MAX_CLIPPED_VERTS];
  const float MIDDLE = Antialiasing ? SCREEN_W : SCREEN_W / 2, x_scale = Antialiasing ? 1.0f : 0.5f;
  auto copy = [](pvr_vertex_t *to, const pvr_vertex_t *from) {
    typedef uint32_t __attribute__((may_alias)) word;
    auto *a = reinterpret_cast<word *>(to);
    auto *b = reinterpret_cast<const word *>(from);
    a[2] = b[2], a[3] = b[3], a[4] = b[4], a[5] = b[5], a[6] = b[6], a[7] = b[7];
  };
  auto *const begin = reinterpret_cast<const pvr_vertex_t *>(data), *const end = begin + size / sizeof(pvr_vertex_t);
  pvr_vertex_t *out = buffer;
  for (int eye = 0; eye < 2; eye++) {
    const float offset = eye ? MIDDLE : 0;
    const float scale = (eye ? 0.5f : -0.5f) * x_scale / DISPARITY_UNITS; // half of the distance, at half of the width
    const pvr_vertex_t *header = nullptr;                         // not sent yet
    for (const pvr_vertex_t *from = begin; from < end;) {
      if (from->flags < PVR_CMD_VERTEX) {
        header = from++;
        continue;
      }
      pvr_vertex_t *const start = out + (header != nullptr);
      pvr_vertex_t *to = start;
      float lowest = 1e10f, highest = -1e10f;
      uint32_t command;
      do {
        __builtin_prefetch(from + 1);
        command = from->flags;
        const float x = offset + from->x * x_scale + static_cast<int16_t>(command) * scale;
        to->flags = command & 0xFFFF0000;
        to->x = x;
        copy(to++, from++);
        if (x < lowest)
          lowest = x;
        if (x > highest)
          highest = x;
      } while (!(command & (PVR_CMD_VERTEX_EOL ^ PVR_CMD_VERTEX)));
      if (eye ? highest <= MIDDLE : lowest >= MIDDLE)
        continue; // the next one takes its place
      if (eye ? lowest < MIDDLE : highest > MIDDLE) {
        const int nv = to - start;
        std::copy(start, to, strip);
        to = start + CutAtMiddle(strip, nv, !eye, start);
        if (to == start)
          continue;
      }
      if (header) {
        out->flags = header->flags;
        out->x = header->x;
        copy(out, header);
        header = nullptr;
      }
      out = to;
      if (out - buffer >= AT_ONCE) {
        pvr_prim(buffer, (out - buffer) * sizeof(*out));
        out = buffer;
      }
    }
  }
  if (out != buffer)
    pvr_prim(buffer, (out - buffer) * sizeof(*out));
}

void SendToChip(const uint8_t *data, size_t size) {
  if (Scene_doubled)
    SendDoubled(data, size);
  else
    pvr_prim(data, size);
}

void OpenScene() {
  if (Scene_open)
    return;
  const uint64_t start = timer_us_gettime64();
  WaitFor(pvr_wait_ready);
  Time_waited += timer_us_gettime64() - start;
  if (Scene_to_texture)
    pvr_scene_begin_rtt(Stereo_vram, SCREEN_W, SCREEN_H, SCREEN_W);
  else
    pvr_scene_begin();
  Scene_doubled = Scene_to_texture || Stereo_mode == STEREO_SIDE_BY_SIDE;
  X_scale = Antialiasing && !Scene_doubled ? 2.0f : 1.0f;
  pvr_list_begin(PVR_LIST_OP_POLY);
  Op_used = Pt_buffer.used = Tr_buffer.used = 0;
  std::fill(std::begin(Last_state_valid), std::end(Last_state_valid), false);
  Scene_open = true;
}

void SendBuffer(pvr_list_t list, const ListBuffer &buf) {
  if (!buf.used)
    return;
  pvr_list_begin(list);
  SendToChip(buf.data, buf.used);
  pvr_list_finish();
}

void FlushOpaque() {
  if (Op_used)
    SendToChip(Op_data, Op_used);
  Op_used = 0;
  if (Scene_doubled)
    Last_state_valid[0] = false; // the next part starts with the last header of the other eye still in effect
}

void CloseScene() {
  OpenScene(); // an empty scene still has to show the background
  FlushOpaque();
  pvr_list_finish();
  SendBuffer(PVR_LIST_PT_POLY, Pt_buffer);
  SendBuffer(PVR_LIST_TR_POLY, Tr_buffer);
  pvr_scene_finish();
  Scene_open = false;
}

// Makes room for a convex polygon, whose vertices the caller writes in strip order. They can be read until the next call for
// the same list. Returns null if there is no room left.
pvr_vertex_t *StartPolygon(const PolyState &state, int nv) {
  if (!Scene_open)
    OpenScene();
  const int idx = ListIndex(state.list);
  if (idx == 0 && Op_used + nv * sizeof(pvr_vertex_t) + sizeof(pvr_poly_hdr_t) > OP_BUFFER_SIZE)
    FlushOpaque();
  const bool need_header = !Last_state_valid[idx] || !(Last_state[idx] == state);
  const size_t size = nv * sizeof(pvr_vertex_t) + (need_header ? sizeof(pvr_poly_hdr_t) : 0);

  uint8_t *data;
  if (idx == 0) {
    data = Op_data + Op_used;
    Op_used += size;
  } else {
    ListBuffer &buf = idx == 1 ? Pt_buffer : Tr_buffer;
    if (buf.used + size > buf.size) {
      Dropped_polys++;
      return nullptr;
    }
    data = buf.data + buf.used;
    buf.used += size;
  }
  if (need_header) {
    WriteHeader(reinterpret_cast<pvr_poly_hdr_t *>(data), state);
    data += sizeof(pvr_poly_hdr_t);
    Last_state[idx] = state;
    Last_state_valid[idx] = true;
  }
  Polys_drawn++;
  Verts_processed += nv;
  return reinterpret_cast<pvr_vertex_t *>(data);
}

// ---------------------------------------------------------------------------------------------------------------
// Depth layers
// ---------------------------------------------------------------------------------------------------------------

// With the near plane at 0.5, 1/w of visible geometry is within 2^-14 .. 2^1. Each layer is 2^17 times closer than
// the one before it, and has room for one constant depth on either side of its geometry.
constexpr int MAX_DEPTH_LAYERS = 3;
constexpr float LAYER_SCALE[MAX_DEPTH_LAYERS] = {0x1p0f, 0x1p17f, 0x1p34f};
constexpr float LAYER_BACKGROUND = 0x1p-15f;
constexpr float LAYER_OVERLAY = 3.0f;

int Depth_layer = 0;
bool Layer_has_depth = false; // depth-tested geometry has been drawn in this layer
bool Layer_has_blend = false; // blended geometry has been drawn in this layer

void NextDepthLayer() {
  // Without depth-tested geometry there is nothing to clear, and backdrops stay in order. Windows clear a lot, so don't
  // waste layers on those. In the last layer everything has to keep its order too.
  if (!Layer_has_depth || Depth_layer == MAX_DEPTH_LAYERS - 1)
    return;
  Depth_layer++;
  Layer_has_depth = Layer_has_blend = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Transform, clipping and drawing
// ---------------------------------------------------------------------------------------------------------------

// In the order in which these are written and read, as the processor is fast at going to the next float, but has no way to
// load one at some distance from an address.
struct Vertex {
  float x, y; // clip space, with w
  float z;    // 1/w, as the hardware has it. Set after clipping
  float u, v;
  float u2, v2;
  float fog;  // 1 = no fog
  float kept; // what is left after fading with the distance. Set after clipping
  float w;
  float r, g, b, a;
};
constexpr int VERTEX_FLOATS = sizeof(Vertex) / sizeof(float);

// Walks over the vertices of a convex fan 0,1,2..n-1 in the order of the same strip, 0,1,n-1,2,n-2...
struct StripOrder {
  const Vertex *cur, *low, *high;
  bool from_low = true;
  StripOrder(const Vertex *poly, int nv) : cur(poly), low(poly + 1), high(poly + nv - 1) {}
  void Next() {
    cur = from_low ? low++ : high--;
    from_low = !from_low;
  }
};

bool Passthru = true;
float View_x = 0, View_y = 0, View_w = SCREEN_W, View_h = SCREEN_H;
// These point to the matrices of the 3D library, as copying them for each polygon takes long
const float (*Projection)[4] = gTransformProjection;

bool Depth_write = true;
bool Coplanar_offset = false;
bool Fog_enabled = false;
float Fog_start = 0, Fog_end = 1;
float Fog_r = 0, Fog_g = 0, Fog_b = 0;
bool Point_fog = false; // the points say how much
bool Fade_on = false;
float Fade_start = 0, Fade_end = 0;
uint32_t Fade_color = 0;
int Cur_bitmap[2] = {-1, -1};
int Cur_map_type[2] = {MAP_TYPE_BITMAP, MAP_TYPE_LIGHTMAP};

constexpr float NEAR_W = 0.5f; // same as the GL projection matrix gives

inline float PlaneDistance(const Vertex &p, int plane, float guard) {
  switch (plane) {
  case 0:
    return p.w - NEAR_W;
  case 1:
    return p.w * guard + p.x;
  case 2:
    return p.w * guard - p.x;
  case 3:
    return p.w * guard + p.y;
  default:
    return p.w * guard - p.y;
  }
}

// Clips a polygon against one plane, returning the new number of vertices
int ClipAgainst(const Vertex *in, int nv, Vertex *out, int plane, float guard) {
  int count = 0;
  float dprev = PlaneDistance(in[nv - 1], plane, guard);
  const Vertex *prev = &in[nv - 1];
  for (int i = 0; i < nv; i++) {
    const Vertex *cur = &in[i];
    float dcur = PlaneDistance(*cur, plane, guard);
    if ((dprev >= 0) != (dcur >= 0) && count < MAX_CLIPPED_VERTS) {
      float t = dprev / (dprev - dcur);
      auto *a = reinterpret_cast<const float *>(prev);
      auto *b = reinterpret_cast<const float *>(cur);
      auto *o = reinterpret_cast<float *>(&out[count++]);
      for (int f = 0; f < VERTEX_FLOATS; f++)
        o[f] = a[f] + (b[f] - a[f]) * t;
    }
    if (dcur >= 0 && count < MAX_CLIPPED_VERTS)
      out[count++] = *cur;
    dprev = dcur;
    prev = cur;
  }
  return count;
}

inline uint32_t ToByte(float v) {
  const int i = static_cast<int>(v * 255.0f);
  if (__builtin_expect(static_cast<uint32_t>(i) <= 255, 1))
    return i;
  return i < 0 ? 0 : 255;
}

inline uint32_t PackColor(float a, float r, float g, float b) {
  return ToByte(a) << 24 | ToByte(r) << 16 | ToByte(g) << 8 | ToByte(b);
}

inline float ApplyGamma(float v) { return Gamma_8[ToByte(v)] * (1.0f / 255.0f); }

// Chooses the list and blending for the current alpha type
void SetBlending(PolyState &s, bool opaque_vertices) {
  switch (gpu_state.cur_alpha_type) {
  case AT_ALWAYS:
  case AT_TEXTURE:
    s.list = PVR_LIST_OP_POLY;
    return;
  case AT_LIGHTMAP_BLEND:
    s.list = PVR_LIST_TR_POLY;
    s.src_blend = PVR_BLEND_DESTCOLOR;
    s.dst_blend = PVR_BLEND_ZERO;
    return;
  case AT_SATURATE_TEXTURE:
  case AT_LIGHTMAP_BLEND_SATURATE:
  case AT_SATURATE_VERTEX:
  case AT_SATURATE_CONSTANT_VERTEX:
  case AT_SATURATE_TEXTURE_VERTEX:
    s.list = PVR_LIST_TR_POLY;
    s.src_blend = PVR_BLEND_SRCALPHA;
    s.dst_blend = PVR_BLEND_ONE;
    return;
  case AT_SPECULAR:
    // The color of the vertices goes on top of the picture, as much as the alpha of the texture says
    s.list = PVR_LIST_TR_POLY;
    s.src_blend = PVR_BLEND_SRCALPHA;
    s.dst_blend = PVR_BLEND_ONE;
    return;
  default:
    break;
  }

  // Normal alpha blending. Much of this is really opaque or on/off transparency, which is far cheaper to draw.
  if (opaque_vertices && (!s.tex || !s.tex->has_alpha)) {
    s.list = PVR_LIST_OP_POLY;
  } else if (opaque_vertices && s.tex && (s.tex->format & PVR_TXRFMT_ARGB4444) == 0) {
    s.list = PVR_LIST_PT_POLY;
    s.src_blend = PVR_BLEND_SRCALPHA;
    s.dst_blend = PVR_BLEND_INVSRCALPHA;
  } else {
    s.list = PVR_LIST_TR_POLY;
    s.src_blend = PVR_BLEND_SRCALPHA;
    s.dst_blend = PVR_BLEND_INVSRCALPHA;
  }
}

// ---- Bump maps
// The hardware works out how much light each texel gets from its direction, which the texture has, and that of the light,
// which is in the offset color. The result is the alpha of the polygon. These are made from the brightness of the
// texture, like the original does.

const BumpMap *FindBumpMap(const Texture &tex) {
  if (tex.w != tex.h || tex.w < 32 || tex.map_type != MAP_TYPE_BITMAP)
    return nullptr;
  BumpMap *unused = nullptr;
  for (auto &bump : Bump_maps) {
    if (!bump.vram) {
      unused = &bump;
    } else if (bump.texture == tex.handle) {
      bump.last_used = Frame_number;
      return &bump;
    }
  }
  // One per frame, as it takes a few milliseconds
  static uint32_t last_made;
  if (last_made == Frame_number)
    return nullptr;
  last_made = Frame_number;

  const int size = std::min<int>(tex.w, MAX_BUMP_SIZE), bytes = size * size * sizeof(uint16_t);
  if (!unused || Bump_vram + bytes > MAX_BUMP_VRAM) {
    FreeOldestBumpMap(); // there may be room the next time
    return nullptr;
  }
  // Never at the cost of a texture
  if (pvr_mem_available() < bytes + 64 * 1024u)
    return nullptr;
  auto *vram = static_cast<uint16_t *>(pvr_mem_malloc(bytes));
  if (!vram)
    return nullptr;

  auto *height = static_cast<uint8_t *>(mem_malloc(size * size));
  if (!height) {
    pvr_mem_free(vram);
    return nullptr;
  }
  const auto *texels = static_cast<const uint16_t *>(tex.vram);
  const uint8_t *codes = reinterpret_cast<const uint8_t *>(texels + tex.codes * 4);
  if (tex.mipped) {
    texels += MipOffset(size);
    codes += VQ_LevelOffset(size);
  }
  const int step = tex.mipped ? 1 : tex.w / size;
  const bool is_4444 = tex.format & PVR_TXRFMT_ARGB4444;
  for (int y = 0; y < size; y++) {
    for (int x = 0; x < size; x++) {
      const uint32_t index = Spread(x * step) << 1 | Spread(y * step);
      const uint16_t c = tex.codes ? static_cast<const uint16_t *>(
                                         tex.vram)[(codes[index >> 2] - (256 - tex.codes)) * 4 + (index & 3)]
                                   : texels[index];
      const int r = is_4444 ? (c >> 8 & 15) * 17 : (c >> 10 & 31) * 8;
      const int g = is_4444 ? (c >> 4 & 15) * 17 : (c >> 5 & 31) * 8;
      const int b = is_4444 ? (c & 15) * 17 : (c & 31) * 8;
      height[y * size + x] = (r * 5 + g * 9 + b * 2) >> 4;
    }
  }
  for (int y = 0; y < size; y++) {
    for (int x = 0; x < size; x++) {
      auto at = [&](int ax, int ay) { return static_cast<int>(height[(ay & (size - 1)) * size + (ax & (size - 1))]); };
      const float du = at(x - 1, y) - at(x + 1, y), dv = at(x, y - 1) - at(x, y + 1);
      const float slope = std::sqrt(du * du + dv * dv) * (1.0f / 64.0f);
      const int elevation = 255 - static_cast<int>(std::atan(slope) * (4 * 255.0f / TAU));
      const int direction = static_cast<int>(std::atan2(dv, du) * (256.0f / TAU)) & 255;
      vram[Spread(x) << 1 | Spread(y)] = elevation << 8 | direction;
    }
  }
  mem_free(height);
  Bump_vram += bytes;
  *unused = {vram, tex.handle, Frame_number, size};
  return unused;
}

// Goes over a polygon that has just been drawn.
void DrawBumps(const Texture &tex, uint8_t wrap, const pvr_vertex_t *base, int nv) {
  const BumpMap *bump = FindBumpMap(tex);
  if (!bump)
    return;
  static Texture textures[MAX_BUMP_MAPS]; // what a header is made from
  Texture &t = textures[bump - Bump_maps];
  t.vram = bump->vram;
  t.handle = -1;
  t.format = PVR_TXRFMT_BUMP | PVR_TXRFMT_TWIDDLED;
  t.w = t.h = bump->size;

  // Something flat has an alpha of a half and stays as it is: picture * 0.5 + picture * alpha
  PolyState state;
  state.tex = &t;
  state.list = PVR_LIST_TR_POLY;
  state.depth_cmp = PVR_DEPTHCMP_EQUAL;
  state.depth_write = false;
  state.src_blend = PVR_BLEND_DESTCOLOR;
  state.dst_blend = PVR_BLEND_SRCALPHA;
  state.filter = false; // directions can't be averaged
  state.offset_color = true;
  state.wrap = wrap;
  Layer_has_blend = true;
  pvr_vertex_t *v = StartPolygon(state, nv);
  if (!v)
    return;
  for (int i = 0; i < nv; i++) {
    v[i] = base[i];
    v[i].argb = 0xFF808080;
    v[i].oargb = Bump_light;
  }
}

// ---- Polygons that are drawn again
// See DC_DrawKept(). They are kept as the chip gets them, but with the light of each vertex apart from its color.

struct KeptVertex {
  float x, y, z, u, v;
  float light; // times that of the slot, or negative if the color doesn't depend on it
  uint32_t flags, argb;
};
struct KeptRun { // polygons with the same header
  PolyState state;
  int handle, map_type;
  int polys, nv;
};
struct KeptSetup { // of the renderer
  uint32_t key;
  int depth_layer, stereo_mode;
  float x_scale, view[4], projection[4], flat_disparity, gamma;
  bool doubled, stereo_world, filtering, textured, has_depth, has_blend;
};
struct KeptPolygons {
  std::vector<KeptRun> runs;
  std::vector<KeptVertex> verts;
  KeptSetup setup;
  float light[3];
  bool valid = false;
  bool usable = false; // else they have to be drawn anew each time
};
KeptPolygons Kept[NUM_KEPT];
KeptPolygons *Keeping = nullptr;

void Keep(const PolyState &state, const pvr_vertex_t *out, const Vertex *poly, int nv, bool textured, bool lit) {
  if (gpu_state.cur_zbuffer_state || (state.tex != nullptr) != textured) {
    Keeping->usable = false;
    return;
  }
  PolyState plain = state;
  plain.tex = nullptr;
  const int handle = textured ? Cur_bitmap[0] : -1, map_type = Cur_map_type[0];
  std::vector<KeptRun> &runs = Keeping->runs;
  // The buffer of the opaque ones holds 255 vertices
  if (runs.empty() || runs.back().nv + nv > 240 || !(runs.back().state == plain) || runs.back().handle != handle || runs.back().map_type != map_type)
    runs.push_back({plain, handle, map_type, 0, 0});
  runs.back().polys++;
  runs.back().nv += nv;
  StripOrder order(poly, nv);
  for (int i = 0; i < nv; i++, order.Next()) {
    const pvr_vertex_t &o = out[i];
    float light = -1.0f;
    if (lit) {
      const Vertex &p = *order.cur;
      light = std::max(0.0f, p.g / Keeping->light[1]);
      // Light of a color of its own can't be told apart from that of the slot
      if (fabsf(p.r - light * Keeping->light[0]) > 0.004f || fabsf(p.b - light * Keeping->light[2]) > 0.004f)
        Keeping->usable = false;
    }
    Keeping->verts.push_back({o.x, o.y, o.z, o.u, o.v, light, o.flags, o.argb});
  }
}

// Draws a convex polygon. Positions are screen coordinates in passthru mode, else clip space. What is
// known about all of its vertices saves time.
struct KnownVertices {
  const color_array *color = nullptr; // the same color and alpha, which the vertices don't have then
  bool same_alpha = false;
  bool inside = false; // nothing needs clipping
  bool clear = false;  // no fog, and the vertices don't say so
};
void DrawVertices(Vertex *in, int nv, bool textured, bool lightmapped, const KnownVertices &known = {}) {
  if (nv < 3 || nv > MAX_POINTS_IN_POLY)
    return;

  static Vertex scratch[2][MAX_CLIPPED_VERTS];
  Vertex *poly = in;

  if (!Passthru && !known.inside) {
    // Sides at the edge of the screen are clipped by the hardware, so only keep coordinates sane. Others need exact edges.
    const float guard_x = View_w >= SCREEN_W ? 4.0f : 1.0f, guard_y = View_h >= SCREEN_H ? 4.0f : 1.0f;
    // Most polygons are inside of all planes
    uint32_t some_outside = 0, all_outside = 0x1F;
    for (int i = 0; i < nv; i++) {
      const float w = in[i].w * guard_x, h = in[i].w * guard_y, x = in[i].x, y = in[i].y;
      const uint32_t code = (in[i].w < NEAR_W) | (x < -w) << 1 | (x > w) << 2 | (y < -h) << 3 | (y > h) << 4;
      some_outside |= code;
      all_outside &= code;
    }
    if (all_outside)
      return;
    int next = 0;
    for (int plane = 0; some_outside && plane < 5; plane++) {
      int outside = 0;
      const float guard = plane < 3 ? guard_x : guard_y;
      for (int i = 0; i < nv; i++)
        outside += PlaneDistance(poly[i], plane, guard) < 0;
      if (outside == nv)
        return;
      if (outside) {
        nv = ClipAgainst(poly, nv, scratch[next], plane, guard);
        poly = scratch[next];
        next ^= 1;
        if (nv < 3)
          return;
      }
    }
  }

  PolyState state;
  state.wrap = gpu_state.cur_wrap_type;
  state.filter = gpu_state.cur_bilinear_state && gpu_preferred_state.filtering;
  if (textured) {
    state.tex = UseTexture(Cur_bitmap[0], Cur_map_type[0]);
    if (!state.tex)
      return;
    state.ignore_alpha = state.tex->glossy && gpu_state.cur_alpha_type != AT_SPECULAR;
  }

  bool opaque_vertices = true;
  const color_array *one_color = known.color;
  if (one_color) {
    opaque_vertices = one_color->a >= 254.0f / 255.0f;
  } else if (known.same_alpha) {
    opaque_vertices = poly[0].a >= 254.0f / 255.0f;
  } else {
    for (int i = 0; i < nv; i++)
      opaque_vertices &= poly[i].a >= 254.0f / 255.0f;
  }
  SetBlending(state, opaque_vertices);
  state.offset_color = Fog_enabled && textured && !Passthru;

  for (int i = 0; i < nv; i++)
    poly[i].z = Passthru ? 1.0f : SH4_Reciprocal(poly[i].w);

  // Work out where it belongs in depth
  const float layer = LAYER_SCALE[Depth_layer];
  float z_scale;
  auto nearer = [](const Vertex &a, const Vertex &b) { return a.z < b.z; };
  if (gpu_state.cur_zbuffer_state) {
    z_scale = layer;
    // Depth-tested 2D is at depth 0 in GL, which is as near as possible.
    if (Passthru)
      z_scale *= 2.0f;
    if (Coplanar_offset)
      z_scale *= 1.0f + 1.0f / 2048.0f;
    state.depth_write = Depth_write;
    if (state.list == PVR_LIST_OP_POLY && !Depth_write && Layer_has_blend)
      state.list = PVR_LIST_TR_POLY;
    Layer_has_depth = true;
  } else {
    state.depth_write = false;
    if (Layer_has_depth) {
      // Goes on top of everything so far, including what is in the later lists.
      z_scale = layer * LAYER_OVERLAY / std::min_element(poly, poly + nv, nearer)->z;
      state.list = PVR_LIST_TR_POLY;
    } else {
      // Nothing with depth yet, so this is a backdrop. Anything opaque has to stay in front of blended parts.
      z_scale = layer * LAYER_BACKGROUND / std::max_element(poly, poly + nv, nearer)->z;
      if (Layer_has_blend || state.list == PVR_LIST_PT_POLY)
        state.list = PVR_LIST_TR_POLY;
    }
  }
  if (state.list == PVR_LIST_TR_POLY)
    Layer_has_blend = true;
  // The chip looks up the fog by 1/w, which only is what it says in the first layer. What is added to the picture or multiplied
  // with it has to vanish instead, which the vertices do.
  const bool fades = Fade_on && !Passthru && Depth_layer == 0;
  const bool additive = state.dst_blend == PVR_BLEND_ONE;
  state.fades = fades && !additive && state.src_blend != PVR_BLEND_DESTCOLOR;
  if (fades) {
    const float scale = 1.0f / (Fade_end - Fade_start);
    for (int i = 0; i < nv; i++)
      poly[i].kept = std::clamp((Fade_end - poly[i].w) * scale, 0.0f, 1.0f);
  }
  const bool alpha_fades = fades && additive;

  // The lightmap goes on top of the fog, so make up for what that takes away
  const float *lit = nullptr;
  float lit_color[3];
  if (Point_fog && lightmapped && Fog_enabled && !known.clear) {
    if (const Texture *lm = UseTexture(Cur_bitmap[1], MAP_TYPE_LIGHTMAP)) {
      for (int i = 0; i < 3; i++)
        lit_color[i] = lm->average[i] * (1.0f / 255.0f);
      lit = lit_color;
    }
  }

  const bool specular = gpu_state.cur_alpha_type == AT_SPECULAR;
  state.offset_color |= specular;
  pvr_vertex_t *out = StartPolygon(state, nv);
  if (!out)
    return;

  const bool fogged = Fog_enabled && !Passthru && !known.clear;
  const float half_w = X_scale * (Passthru ? 1.0f : View_w * 0.5f), half_h = Passthru ? 1.0f : View_h * -0.5f;
  // With a single picture, which is what the glasses are given after the world, what has a disparity is drawn for the right eye.
  // That is the reticle, which is green, so the left one can't see it.
  const float shift = Scene_doubled ? 0.0f : Flat_disparity * 0.5f;
  const float mid_x = X_scale * (shift + (Passthru ? 0.0f : View_x + View_w * 0.5f)), mid_y = Passthru ? 0.0f : View_y + View_h * 0.5f;
  auto pack = [](float r, float g, float b) {
    return static_cast<uint32_t>(Gamma_8[ToByte(r)] << 16 | Gamma_8[ToByte(g)] << 8 | Gamma_8[ToByte(b)]);
  };
  uint32_t argb = one_color ? ToByte(one_color->a) << 24 | pack(one_color->r, one_color->g, one_color->b) : 0;
  auto position = [=](const Vertex &p, pvr_vertex_t &o) {
    const float *from = &p.x;
    const float x = *from++, y = *from++, z = *from++;
    o.flags = PVR_CMD_VERTEX;
    float *to = &o.x;
    *to++ = mid_x + half_w * (x * z);
    *to++ = mid_y + half_h * (y * z);
    *to++ = z * z_scale;
    *to++ = *from++;
    *to++ = *from++;
  };
  StripOrder order(poly, nv);
  pvr_vertex_t *const end = out + nv;
  if (one_color && !fogged && !specular && !alpha_fades) {
    // By far the most common
    for (pvr_vertex_t *o = out; o < end; o++, order.Next()) {
      position(*order.cur, *o);
      o->argb = argb;
      o->oargb = 0;
    }
  } else {
    for (pvr_vertex_t *o = out; o < end; o++, order.Next()) {
      const Vertex &p = *order.cur;
      position(p, *o);
      if (specular) {
        // Only the alpha of the texture is wanted, so its color is multiplied by black, and that of the vertices is added
        float f = Fog_enabled && !known.clear ? p.fog : 1.0f;
        if (fades)
          f *= p.kept;
        o->argb = 0xFF000000;
        o->oargb = one_color ? PackColor(0, one_color->r * f, one_color->g * f, one_color->b * f)
                             : PackColor(0, p.r * f, p.g * f, p.b * f);
        continue;
      }
      if (!one_color)
        argb = ToByte(p.a) << 24 | pack(p.r, p.g, p.b);
      uint32_t color = argb;
      if (alpha_fades)
        color = (color & 0xFFFFFF) | ToByte((one_color ? one_color->a : p.a) * p.kept) << 24;
      o->argb = color;
      o->oargb = 0;
      if (!fogged)
        continue;
      const float f = p.fog, inv = 1.0f - f;
      constexpr float SCALE = 1.0f / 255.0f;
      const float r = (color >> 16 & 255) * SCALE, g = (color >> 8 & 255) * SCALE, b = (color & 255) * SCALE;
      if (textured) {
        o->argb = (color & 0xFF000000) | PackColor(0, r * f, g * f, b * f);
        if (lit) {
          o->oargb = PackColor(0, Fog_r * inv * SH4_Reciprocal(lit[0] * f + inv + 0.001f),
                               Fog_g * inv * SH4_Reciprocal(lit[1] * f + inv + 0.001f),
                               Fog_b * inv * SH4_Reciprocal(lit[2] * f + inv + 0.001f));
        } else {
          o->oargb = PackColor(0, Fog_r * inv, Fog_g * inv, Fog_b * inv);
        }
      } else {
        o->argb = (color & 0xFF000000) | PackColor(0, r * f + Fog_r * inv, g * f + Fog_g * inv, b * f + Fog_b * inv);
      }
    }
  }
  end[-1].flags = PVR_CMD_VERTEX_EOL;
  if (Scene_doubled) {
    if (Stereo_world && !Passthru) {
      StripOrder depth_order(poly, nv);
      for (pvr_vertex_t *o = out; o < end; o++, depth_order.Next())
        o->flags |= PackDisparity(Stereo_separation * (1.0f - STEREO_CONVERGENCE * depth_order.cur->z));
    } else if (Flat_disparity != 0) {
      for (pvr_vertex_t *o = out; o < end; o++)
        o->flags |= PackDisparity(Flat_disparity);
    }
  }
  if (Keeping)
    Keep(state, out, poly, nv, textured, !one_color && gpu_state.cur_light_state == LS_GOURAUD && gpu_state.cur_color_model != CM_MONO);

  if (Bump_light && textured && state.depth_write && state.list != PVR_LIST_TR_POLY)
    DrawBumps(*state.tex, state.wrap, out, nv);

  // Multiply by the lightmap in a second pass. Matching the depth exactly leaves holes in the base texture alone.
  // Blended faces don't write depth, so those can't be lightmapped this way.
  if (!lightmapped || !state.depth_write || state.list == PVR_LIST_TR_POLY)
    return;
  const bool lit_fog = Fog_enabled && !known.clear;
  if (lit_fog || fades) {
    bool hidden = true;
    for (int i = 0; i < nv && hidden; i++)
      hidden = (lit_fog && poly[i].fog <= 0) || (fades && poly[i].kept <= 0);
    if (hidden)
      return;
  }
  const Texture *lm = UseTexture(Cur_bitmap[1], MAP_TYPE_LIGHTMAP);
  if (!lm)
    return;

  PolyState lm_state;
  lm_state.tex = lm;
  lm_state.list = PVR_LIST_TR_POLY;
  lm_state.depth_cmp = PVR_DEPTHCMP_EQUAL;
  lm_state.depth_write = false;
  lm_state.src_blend = PVR_BLEND_DESTCOLOR;
  lm_state.dst_blend = PVR_BLEND_ZERO;
  lm_state.wrap = (GameLightmaps[Cur_bitmap[1]].flags & LF_WRAP) ? WT_WRAP : WT_CLAMP;
  lm_state.offset_color = Fog_enabled || fades;
  const float uv_scale = static_cast<float>(GameLightmaps[Cur_bitmap[1]].square_res) / lm->w;
  Layer_has_blend = true;
  pvr_vertex_t *lit_out = StartPolygon(lm_state, nv);
  if (!lit_out)
    return;
  StripOrder lit_order(poly, nv);
  for (const pvr_vertex_t *from = out; from < end; from++, lit_out++, lit_order.Next()) {
    const Vertex &p = *lit_order.cur;
    lit_out->flags = from->flags;
    const float *position = &from->x, *uv = &p.u2;
    float *to = &lit_out->x;
    *to++ = *position++;
    *to++ = *position++;
    *to++ = *position++;
    *to++ = *uv++ * uv_scale;
    *to++ = *uv++ * uv_scale;
    lit_out->argb = 0xFFFFFFFF;
    lit_out->oargb = 0;
    if (lit_fog || fades) {
      // The fog is already in the framebuffer, so fade the lightmap to white with it.
      float f = lit_fog ? p.fog : 1.0f;
      if (fades)
        f *= p.kept;
      const uint32_t part = ToByte(f);
      lit_out->argb = 0xFF000000 | part * 0x010101;
      lit_out->oargb = (255 - part) * 0x010101;
    }
  }
}

// The same for the most common polygons, whose vertices are all on the screen, without fog. Returns false if it isn't one of
// those.
bool DrawSimple(const Vertex *in, int nv, bool lightmapped, const KnownVertices &known) {
  if (!known.inside || Passthru || (Fog_enabled && !known.clear) || Fade_on || !gpu_state.cur_zbuffer_state ||
      gpu_state.cur_alpha_type == AT_SPECULAR || gpu_state.cur_texture_quality == 0 || Bump_light || Flat_disparity != 0 ||
      !Scene_open || Scene_doubled)
    return false;

  PolyState state;
  state.wrap = gpu_state.cur_wrap_type;
  state.filter = gpu_state.cur_bilinear_state && gpu_preferred_state.filtering;
  state.tex = UseTexture(Cur_bitmap[0], Cur_map_type[0]);
  if (!state.tex)
    return true;
  state.ignore_alpha = state.tex->glossy;
  constexpr float OPAQUE = 254.0f / 255.0f;
  const color_array *const one_color = known.color;
  bool opaque_vertices = (one_color ? one_color->a : in[0].a) >= OPAQUE;
  if (!one_color && !known.same_alpha)
    for (int i = 1; i < nv; i++)
      opaque_vertices &= in[i].a >= OPAQUE;
  SetBlending(state, opaque_vertices);
  state.offset_color = Fog_enabled;
  state.depth_write = Depth_write;
  if (state.list == PVR_LIST_OP_POLY && !Depth_write && Layer_has_blend)
    state.list = PVR_LIST_TR_POLY;
  Layer_has_depth = true;
  if (state.list == PVR_LIST_TR_POLY)
    Layer_has_blend = true;

  pvr_vertex_t *out = StartPolygon(state, nv);
  if (!out)
    return true;
  pvr_vertex_t *lit_out = nullptr;
  float uv_scale = 0;
  if (lightmapped && state.depth_write && state.list != PVR_LIST_TR_POLY) {
    if (const Texture *lm = UseTexture(Cur_bitmap[1], MAP_TYPE_LIGHTMAP)) {
      PolyState lm_state;
      lm_state.tex = lm;
      lm_state.list = PVR_LIST_TR_POLY; // so that this doesn't move the other vertices
      lm_state.depth_cmp = PVR_DEPTHCMP_EQUAL;
      lm_state.depth_write = false;
      lm_state.src_blend = PVR_BLEND_DESTCOLOR;
      lm_state.dst_blend = PVR_BLEND_ZERO;
      lm_state.wrap = (GameLightmaps[Cur_bitmap[1]].flags & LF_WRAP) ? WT_WRAP : WT_CLAMP;
      lm_state.offset_color = Fog_enabled;
      uv_scale = static_cast<float>(GameLightmaps[Cur_bitmap[1]].square_res) / lm->w;
      Layer_has_blend = true;
      lit_out = StartPolygon(lm_state, nv);
    }
  }

  const float z_scale = LAYER_SCALE[Depth_layer] * (Coplanar_offset ? 1.0f + 1.0f / 2048.0f : 1.0f);
  const float half_w = X_scale * View_w * 0.5f, half_h = View_h * -0.5f;
  const float mid_x = X_scale * (View_x + View_w * 0.5f), mid_y = View_y + View_h * 0.5f;
  auto pack = [](float a, float r, float g, float b) -> uint32_t {
    if (r == g && r == b)
      return ToByte(a) << 24 | Gamma_8[ToByte(r)] * 0x010101;
    return ToByte(a) << 24 | Gamma_8[ToByte(r)] << 16 | Gamma_8[ToByte(g)] << 8 | Gamma_8[ToByte(b)];
  };
  const uint32_t argb = one_color ? pack(one_color->a, one_color->r, one_color->g, one_color->b) : 0;
  auto write = [&](const Vertex &p) {
    const float inv = SH4_Reciprocal(p.w);
    const float *from = &p.x;
    const float px = *from++, py = *from++;
    from++;
    const float x = mid_x + half_w * (px * inv), y = mid_y + half_h * (py * inv), z = inv * z_scale;
    out->flags = PVR_CMD_VERTEX;
    float *to = &out->x;
    *to++ = x;
    *to++ = y;
    *to++ = z;
    *to++ = *from++;
    *to++ = *from++;
    out->argb = one_color ? argb : pack(p.a, p.r, p.g, p.b);
    out->oargb = 0;
    out++;
    if (lit_out) {
      lit_out->flags = PVR_CMD_VERTEX;
      to = &lit_out->x;
      *to++ = x;
      *to++ = y;
      *to++ = z;
      *to++ = *from++ * uv_scale;
      *to++ = *from++ * uv_scale;
      lit_out->argb = 0xFFFFFFFF;
      lit_out->oargb = 0;
      lit_out++;
    }
  };
  // See StripOrder
  write(in[0]);
  const Vertex *low = in + 1, *high = in + nv - 1;
  while (low < high) {
    write(*low++);
    write(*high--);
  }
  if (low == high)
    write(*low);
  out[-1].flags = PVR_CMD_VERTEX_EOL;
  if (lit_out)
    lit_out[-1].flags = PVR_CMD_VERTEX_EOL;
  return true;
}

// Applies the model/view/projection transform the engine has set up. SH4_LoadMatrix() has to come first, unless in passthru
// mode.
inline void TransformPosition(const vector &pos, Vertex *out) {
  if (Passthru) {
    out->x = pos.x();
    out->y = pos.y();
    out->w = 1.0f;
    out->fog = 1.0f;
    return;
  }
  SH4_Transform(pos, &out->x, &out->y, &out->w);
  out->w += Z_bias;
}

// How much of a vertex can be seen in the fog
inline float VertexFog(const Vertex &v) {
  const float range = Fog_end - Fog_start;
  if (range == 0)
    return 0;
  const float ex = v.x / Projection[0][0], ey = v.y / Projection[1][1];
  const float dist = SH4_SquareRoot(ex * ex + ey * ey + v.w * v.w);
  return std::clamp((Fog_end - dist) / range, 0.0f, 1.0f);
}

void DrawFlatQuad(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, ddgr_color color) {
  const float r = GR_COLOR_RED(color) / 255.0f, g = GR_COLOR_GREEN(color) / 255.0f, b = GR_COLOR_BLUE(color) / 255.0f;
  const float xs[4] = {x1, x2, x3, x4}, ys[4] = {y1, y2, y3, y4};
  Vertex v[4]{};
  for (int i = 0; i < 4; i++) {
    v[i].x = xs[i];
    v[i].y = ys[i];
    v[i].w = v[i].a = v[i].fog = 1.0f;
    v[i].r = r;
    v[i].g = g;
    v[i].b = b;
  }
  DrawVertices(v, 4, false, false);
}

// Draws a line as a quad that is one pixel wide
void DrawWideLine(float x1, float y1, float x2, float y2, const color_array &c1, const color_array &c2) {
  float dx = x2 - x1, dy = y2 - y1;
  const float len = std::sqrt(dx * dx + dy * dy);
  if (len < 0.001f) {
    dx = 1;
    dy = 0;
  } else {
    dx /= len;
    dy /= len;
  }
  const float nx = -dy * 0.5f, ny = dx * 0.5f;
  // Move to pixel centers, and cover both end pixels
  x1 += 0.5f - dx * 0.5f, y1 += 0.5f - dy * 0.5f;
  x2 += 0.5f + dx * 0.5f, y2 += 0.5f + dy * 0.5f;
  const float xs[4] = {x1 + nx, x2 + nx, x2 - nx, x1 - nx}, ys[4] = {y1 + ny, y2 + ny, y2 - ny, y1 - ny};
  Vertex v[4]{};
  for (int i = 0; i < 4; i++) {
    const color_array &c = (i == 1 || i == 2) ? c2 : c1;
    v[i].x = xs[i];
    v[i].y = ys[i];
    v[i].w = v[i].fog = 1.0f;
    v[i].r = c.r, v[i].g = c.g, v[i].b = c.b, v[i].a = c.a;
  }
  DrawVertices(v, 4, false, false);
}

void BuildGammaTables(float gamma) {
  const float inv = gamma > 0 ? 1.0f / gamma : 1.0f;
  auto curve = [inv](int i, int max) {
    return static_cast<int>(std::pow(static_cast<float>(i) / max, inv) * max + 0.5f);
  };
  for (int i = 0; i < 256; i++)
    Gamma_8[i] = curve(i, 255);
  for (int i = 0; i < 32; i++)
    Gamma_5[i] = curve(i, 31);
  for (int i = 0; i < 16; i++)
    Gamma_4[i] = curve(i, 15);
  // The value whose result is closest, so that going back and forth makes no difference
  auto invert = [](const uint16_t *table, int size, uint8_t *inverse) {
    for (int i = 0; i < size; i++) {
      int best = 0;
      for (int j = 1; j < size; j++) {
        if (abs(table[j] - i) < abs(table[best] - i) || (table[j] == table[best] && abs(j - i) < abs(best - i)))
          best = j;
      }
      inverse[i] = best;
    }
  };
  invert(Gamma_5, 32, Inverse_gamma_5);
  invert(Gamma_4, 16, Inverse_gamma_4);
}

bool InitHardware() {
  vid_set_mode(DM_640x480, PM_RGB565);

  pvr_init_params_t params{};
  params.opb_sizes[PVR_LIST_OP_POLY] = PVR_BINSIZE_16;
  params.opb_sizes[PVR_LIST_TR_POLY] = PVR_BINSIZE_16;
  params.opb_sizes[PVR_LIST_PT_POLY] = PVR_BINSIZE_8;
  params.vertex_buf_size = 768 * 1024;
  params.autosort_disabled = 1;
  // There are twice as many tiles with antialiasing, but not twice as much in all of them together. The chip only takes this
  // when it is set up.
  params.fsaa_enabled = Antialiasing;
  params.opb_overflow_count = Antialiasing ? 2 : 3;
  if (pvr_init(&params) < 0) {
    rend_SetErrorMessage("pvr_init() failed");
    return false;
  }
  pvr_set_bg_color(0, 0, 0);
  // The background is a polygon at this depth, which has to be behind everything. The far corner of a part of the sky that reaches
  // behind the viewer can be thousands of times farther away than the near one.
  pvr_set_zclip(LAYER_BACKGROUND * 0x1p-30f);

  auto alloc = [](ListBuffer &buf, size_t size) {
    buf.data = static_cast<uint8_t *>(aligned_alloc(32, size));
    buf.size = buf.data ? size : 0;
    buf.used = 0;
    return buf.data != nullptr;
  };
  Textures = mem_rmalloc<Texture>(MAX_VRAM_TEXTURES);
  if (!Textures || !alloc(Pt_buffer, PT_BUFFER_SIZE) || !alloc(Tr_buffer, TR_BUFFER_SIZE)) {
    rend_SetErrorMessage("Out of memory for the renderer");
    return false;
  }
  for (int i = 0; i < MAX_VRAM_TEXTURES; i++) {
    Textures[i].handle = -1;
    Textures[i].vram = nullptr;
  }
  LOG_INFO.printf("PVR: %u bytes of VRAM free for textures", static_cast<unsigned>(pvr_mem_available()));
  return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// Interface used by the hardware-independent part of the renderer
// ---------------------------------------------------------------------------------------------------------------

// This is about the maps the engine makes, which take main memory. FindBumpMap() makes them here.
int rend_SupportsBumpmapping() { return 0; }

// The direction of the light, from rend_PackBumpLight(), is used for the polygons drawn until it is turned off again
void rend_SetBumpmapReadyState(int state, int light) { Bump_light = state ? light : 0; }

// Strength is how much the slopes of the bumps matter, and direction is the angle from the texture's u to its v axis
int rend_PackBumpLight(float strength, float direction) {
  const int turn = static_cast<int>(direction * (256.0f / TAU)) & 255;
  return 0x80 << 16 | ToByte(strength) << 8 | turn;
}

void gpu_SetMultitextureBlendMode(bool state) {}

bool DC_IsCompressed(int handle) {
  bm_file_source source;
  DC_CompressedTexture found;
  return handle >= 0 && FindCompressed(handle, &source, &found) == VQ_FOUND;
}

// Used while a level loads. Puts as many textures in VRAM as fit, and leaves the others to be read when they are needed,
// as there isn't enough main memory to keep them all there.
void rend_PreUploadTextureToCard(int handle, int map_type) {
  if (handle < 0 || !Textures)
    return;
  if (map_type == MAP_TYPE_LIGHTMAP) {
    UseTexture(handle, map_type);
    return;
  }
  CompressNow(handle);
  if (DC_IsCompressed(handle)) {
    if (pvr_mem_available() > 512 * 1024)
      UseTexture(handle, map_type);
    else
      bm_DropPixels(handle);
    return;
  }
  const size_t size = NextPow2(bm_w(handle, 0)) * NextPow2(bm_h(handle, 0)) * sizeof(uint16_t);
  if (pvr_mem_available() > size * 2 + 512 * 1024)
    UseTexture(handle, map_type);
  else
    bm_DropPixels(handle);
}

void gpu_BindTexture(int handle, int map_type, int slot) {
  Cur_bitmap[slot] = handle;
  Cur_map_type[slot] = map_type;
}

void gpu_RenderPolygon(PosColorUVVertex *vData, uint32_t nv) {
  if (nv > MAX_POINTS_IN_POLY)
    return;
  static Vertex verts[MAX_POINTS_IN_POLY];
  SH4_LoadMatrix();
  for (uint32_t i = 0; i < nv; i++) {
    Vertex &v = verts[i];
    TransformPosition(vData[i].pos, &v);
    v.fog = Fog_enabled && !Passthru ? VertexFog(v) : 1.0f;
    v.r = vData[i].color.r, v.g = vData[i].color.g, v.b = vData[i].color.b, v.a = vData[i].color.a;
    v.u = vData[i].uv.s, v.v = vData[i].uv.t;
    v.u2 = v.v2 = 0;
  }
  DrawVertices(verts, nv, gpu_state.cur_texture_quality != 0, false);
}

void gpu_RenderPolygonUV2(PosColorUV2Vertex *vData, uint32_t nv) {
  if (nv > MAX_POINTS_IN_POLY)
    return;
  static Vertex verts[MAX_POINTS_IN_POLY];
  SH4_LoadMatrix();
  for (uint32_t i = 0; i < nv; i++) {
    Vertex &v = verts[i];
    TransformPosition(vData[i].pos, &v);
    v.fog = Fog_enabled && !Passthru ? VertexFog(v) : 1.0f;
    v.r = vData[i].color.r, v.g = vData[i].color.g, v.b = vData[i].color.b, v.a = vData[i].color.a;
    v.u = vData[i].uv0.s, v.v = vData[i].uv0.t;
    v.u2 = vData[i].uv1.s, v.v2 = vData[i].uv1.t;
  }
  DrawVertices(verts, nv, gpu_state.cur_texture_quality != 0, true);
}

// Most of what is drawn comes through here, so points become vertices in one step, and the color is worked out once if it is
// the same for all of them.
static void DrawPoints(int handle, g3Point **p, int nv, int map_type, bool overlay) {
  if (nv < 3 || nv > MAX_POINTS_IN_POLY)
    return;
  gpu_BindTexture(handle, map_type, 0);
  float u2_scale = 0, v2_scale = 0;
  if (overlay) {
    gpu_BindTexture(gpu_Overlay_map, MAP_TYPE_LIGHTMAP, 1);
    const bms_lightmap &lm = GameLightmaps[gpu_Overlay_map];
    const float scale = 1.0f / lm.square_res;
    u2_scale = lm.width * scale;
    v2_scale = lm.height * scale;
  }
  // See DeterminePointColor()
  const bool vertex_alpha = gpu_state.cur_alpha_type & ATF_VERTEX;
  const bool vertex_light = gpu_state.cur_light_state != LS_NONE &&
                            (gpu_state.cur_light_state != LS_FLAT_GOURAUD || overlay);
  const bool mono = gpu_state.cur_color_model == CM_MONO;
  const float alpha = gpu_Alpha_multiplier * gpu_Alpha_factor;
  color_array color;
  bool same_color = !vertex_alpha;
  if (vertex_light) {
    color = {0, 0, 0, alpha};
    if (!mono)
      same_color = false;
    for (int i = 1; i < nv && same_color; i++)
      same_color = p[i]->p3_l == p[0]->p3_l;
    if (same_color)
      color.r = color.g = color.b = p[0]->p3_l;
  } else {
    color = DeterminePointColor(p[0], overlay);
    color.a = alpha;
  }

  static Vertex verts[MAX_POINTS_IN_POLY];
  SH4_LoadMatrix();
  const int16_t matrix_id = static_cast<int16_t>(SH4_Matrix_id);
  const float z_bias = Z_bias;
  const bool point_fog = Point_fog, fog = Fog_enabled && !point_fog;
  const float to_x = fog ? SH4_Reciprocal(Projection[0][0]) : 0, to_y = fog ? SH4_Reciprocal(Projection[1][1]) : 0;
  float farthest = 0; // squared
  float nearest = 1e30f;
  uint32_t outside = 0;
  Vertex *v = verts;
  for (g3Point *const *cur = p, *const *end = p + nv; cur < end; cur++, v++) {
    const g3Point &pnt = **cur;
    // Those of rooms and models have been transformed together
    if ((pnt.p3_flags & PF_TRANSFORMED) && pnt.p3_pad == matrix_id) {
      v->x = pnt.p3_x;
      v->y = pnt.p3_y;
      v->w = pnt.p3_z + z_bias;
      outside |= pnt.p3_codes;
    } else {
      TransformPosition(pnt.p3_vecPreRot, v);
      outside = 1; // or not
    }
    nearest = std::min(nearest, v->w);
    if (point_fog)
      v->fog = 1.0f - pnt.p3_a;
    else if (fog) {
      const float ex = v->x * to_x, ey = v->y * to_y;
      farthest = std::max(farthest, ex * ex + ey * ey + v->w * v->w);
    }
    v->u = pnt.p3_u;
    v->v = pnt.p3_v;
    if (overlay) {
      v->u2 = pnt.p3_u2 * u2_scale;
      v->v2 = pnt.p3_v2 * v2_scale;
    }
    if (!same_color) {
      if (!vertex_light)
        v->r = color.r, v->g = color.g, v->b = color.b;
      else if (mono)
        v->r = v->g = v->b = pnt.p3_l;
      else
        v->r = pnt.p3_r, v->g = pnt.p3_g, v->b = pnt.p3_b;
      v->a = vertex_alpha ? alpha * pnt.p3_a : alpha;
    }
  }
  KnownVertices known;
  if (fog) {
    // Most of the polygons are closer than any fog
    known.clear = farthest < Fog_start * Fog_start * 0.999f && Fog_end > Fog_start;
    if (!known.clear)
      for (int i = 0; i < nv; i++)
        verts[i].fog = VertexFog(verts[i]);
  }
  known.color = same_color ? &color : nullptr;
  known.same_alpha = !vertex_alpha;
  known.inside = !outside && nearest >= NEAR_W && (z_bias >= 0 || (View_w >= SCREEN_W && View_h >= SCREEN_H)); // or the hardware clips it
  if (!DrawSimple(verts, nv, overlay, known))
    DrawVertices(verts, nv, gpu_state.cur_texture_quality != 0, overlay, known);
}

bool DC_DrawKept(int slot, uint32_t key, const float light[3]) {
  KeptPolygons &kept = Kept[slot];
  Keeping = nullptr;
  g3_RefreshTransforms(false);
  if (Fog_enabled || Fade_on || Bump_light)
    return false;
  KeptSetup setup;
  memset(&setup, 0, sizeof(setup)); // it gets compared as a whole
  setup.key = key;
  setup.depth_layer = Depth_layer;
  setup.stereo_mode = Stereo_mode;
  setup.x_scale = X_scale;
  setup.view[0] = View_x, setup.view[1] = View_y, setup.view[2] = View_w, setup.view[3] = View_h;
  setup.projection[0] = Projection[0][0], setup.projection[1] = Projection[1][1];
  setup.projection[2] = Projection[2][0], setup.projection[3] = Projection[2][1];
  setup.flat_disparity = Flat_disparity;
  setup.gamma = gpu_preferred_state.gamma;
  setup.doubled = Scene_doubled;
  setup.has_depth = Layer_has_depth;
  setup.has_blend = Layer_has_blend;
  setup.stereo_world = Stereo_world;
  setup.textured = gpu_state.cur_texture_quality != 0;
  setup.filtering = gpu_preferred_state.filtering && gpu_state.cur_bilinear_state;

  if (!kept.valid || memcmp(&setup, &kept.setup, sizeof(setup))) {
    kept.runs.clear();
    kept.verts.clear();
    kept.setup = setup;
    std::copy(light, light + 3, kept.light);
    kept.valid = kept.usable = true;
    Keeping = &kept;
    return false;
  }
  if (!kept.usable)
    return false;

  if (!std::equal(light, light + 3, kept.light)) {
    std::copy(light, light + 3, kept.light);
    const float r = light[0], g = light[1], b = light[2];
    for (KeptVertex &v : kept.verts)
      if (v.light >= 0)
        v.argb = (v.argb & 0xFF000000) | Gamma_8[ToByte(v.light * r)] << 16 | Gamma_8[ToByte(v.light * g)] << 8 |
                 Gamma_8[ToByte(v.light * b)];
  }
  const KeptVertex *from = kept.verts.data();
  for (const KeptRun &run : kept.runs) {
    PolyState state = run.state;
    if (run.handle != -1)
      state.tex = UseTexture(run.handle, run.map_type);
    pvr_vertex_t *out = run.handle == -1 || state.tex ? StartPolygon(state, run.nv) : nullptr;
    if (!out) {
      from += run.nv;
      continue;
    }
    Polys_drawn += run.polys - 1;
    Layer_has_blend |= state.list == PVR_LIST_TR_POLY;
    for (const KeptVertex *const end = from + run.nv; from < end; from++, out++) {
      out->flags = from->flags;
      out->x = from->x;
      out->y = from->y;
      out->z = from->z;
      out->u = from->u;
      out->v = from->v;
      out->argb = from->argb;
      out->oargb = 0;
    }
  }
  return true;
}

void DC_StopKeeping() {
  if (!Keeping)
    return;
  if (Keeping->usable) {
    Keeping->runs.shrink_to_fit();
    Keeping->verts.shrink_to_fit();
  } else {
    std::vector<KeptRun>().swap(Keeping->runs);
    std::vector<KeptVertex>().swap(Keeping->verts);
  }
  Keeping = nullptr;
}

void DC_FreeKept() {
  for (KeptPolygons &kept : Kept)
    kept = KeptPolygons();
  Keeping = nullptr;
}

// ---- Models
constexpr int MAX_MODEL_VERTS = 512;
struct ModelVertex {
  float x, y, z; // the latter is 0 if it isn't certain to be on the screen, or if there may be fog
  uint32_t rgb;
} Model_verts[MAX_MODEL_VERTS];
uint8_t Model_codes[MAX_MODEL_VERTS]; // on which sides of the screen those without z are
PolyState Model_state;
float Model_slide_u, Model_slide_v;
uint32_t Model_alpha, Model_rgb_mask; // the latter is 0 for a texture that is always bright

bool DC_StartModelFaces(const g3Point *points, int num, bool light) {
  g3_RefreshTransforms(false);
  if (num > MAX_MODEL_VERTS || Passthru || (Fog_enabled && Point_fog) || Fade_on || !gpu_state.cur_zbuffer_state ||
      gpu_state.cur_texture_quality == 0 || Flat_disparity != 0 || !Scene_open || Scene_doubled || Z_bias != 0 || Coplanar_offset ||
      Keeping || gpu_state.cur_color_model == CM_MONO)
    return false;
  const int16_t matrix_id = static_cast<int16_t>(SH4_Matrix_id);
  const float to_x = SH4_Reciprocal(Projection[0][0]), to_y = SH4_Reciprocal(Projection[1][1]);
  const float clear = Fog_enabled ? (Fog_end > Fog_start ? Fog_start * Fog_start * 0.999f : 0.0f) : 1e30f;
  const float half_w = X_scale * View_w * 0.5f, half_h = View_h * -0.5f;
  const float mid_x = X_scale * (View_x + View_w * 0.5f), mid_y = View_y + View_h * 0.5f;
  ModelVertex *out = Model_verts;
  for (const g3Point *p = points, *const end = points + num; p < end; p++, out++) {
    const float x = p->p3_x, y = p->p3_y, w = p->p3_z;
    out->z = 0;
    const bool transformed = (p->p3_flags & PF_TRANSFORMED) && p->p3_pad == matrix_id;
    Model_codes[p - points] = transformed ? p->p3_codes : 0;
    if (!transformed || p->p3_codes || w < NEAR_W)
      continue;
    if (Fog_enabled) {
      const float ex = x * to_x, ey = y * to_y;
      if (ex * ex + ey * ey + w * w >= clear)
        continue;
    }
    // The same steps as in DrawSimple(), as other passes have to get the same depth
    const float inv = SH4_Reciprocal(w);
    out->x = mid_x + half_w * (x * inv);
    out->y = mid_y + half_h * (y * inv);
    out->z = inv;
    out->rgb = light ? Gamma_8[ToByte(p->p3_r)] << 16 | Gamma_8[ToByte(p->p3_g)] << 8 | Gamma_8[ToByte(p->p3_b)] : 0xFFFFFF;
  }
  const float z_scale = LAYER_SCALE[Depth_layer];
  if (z_scale != 1.0f)
    for (int i = 0; i < num; i++)
      Model_verts[i].z *= z_scale;
  return true;
}

bool DC_SetModelTexture(int bm_handle, bool full_bright, float slide_u, float slide_v) {
  PolyState state;
  state.wrap = gpu_state.cur_wrap_type;
  state.filter = gpu_state.cur_bilinear_state && gpu_preferred_state.filtering;
  state.tex = UseTexture(bm_handle, MAP_TYPE_BITMAP);
  if (!state.tex)
    return false;
  state.ignore_alpha = state.tex->glossy;
  const float alpha = gpu_Alpha_multiplier * gpu_Alpha_factor;
  SetBlending(state, alpha >= 254.0f / 255.0f);
  state.offset_color = Fog_enabled;
  state.depth_write = Depth_write;
  if (state.list == PVR_LIST_OP_POLY && !Depth_write && Layer_has_blend)
    state.list = PVR_LIST_TR_POLY;
  Model_state = state;
  Model_alpha = ToByte(alpha) << 24;
  Model_rgb_mask = full_bright ? 0xFFFFFF : 0;
  Model_slide_u = slide_u;
  Model_slide_v = slide_v;
  return true;
}

bool DC_DrawModelFace(const int16_t *vertnums, const packed_uv *uv, int nv, int lm_handle, const packed_fraction *u2,
                      const packed_fraction *v2) {
  bool known = true;
  uint8_t all_codes = 0xFF;
  for (int i = 0; i < nv; i++) {
    if (Model_verts[vertnums[i]].z == 0) {
      known = false;
      all_codes &= Model_codes[vertnums[i]];
    } else
      all_codes = 0;
  }
  if (!known)
    return all_codes != 0; // then there is nothing to see
  Layer_has_depth = true;
  if (Model_state.list == PVR_LIST_TR_POLY)
    Layer_has_blend = true;
  pvr_vertex_t *const out = StartPolygon(Model_state, nv);
  if (!out)
    return true;
  pvr_vertex_t *lit_out = nullptr;
  float u2_scale = 0, v2_scale = 0, uv_scale = 0;
  if (lm_handle != -1 && Model_state.depth_write && Model_state.list != PVR_LIST_TR_POLY) {
    if (const Texture *lm = UseTexture(lm_handle, MAP_TYPE_LIGHTMAP)) {
      const bms_lightmap &map = GameLightmaps[lm_handle];
      PolyState lm_state;
      lm_state.tex = lm;
      lm_state.list = PVR_LIST_TR_POLY;
      lm_state.depth_cmp = PVR_DEPTHCMP_EQUAL;
      lm_state.depth_write = false;
      lm_state.src_blend = PVR_BLEND_DESTCOLOR;
      lm_state.dst_blend = PVR_BLEND_ZERO;
      lm_state.wrap = (map.flags & LF_WRAP) ? WT_WRAP : WT_CLAMP;
      lm_state.offset_color = Fog_enabled;
      const float scale = 1.0f / map.square_res;
      u2_scale = map.width * scale;
      v2_scale = map.height * scale;
      uv_scale = static_cast<float>(map.square_res) / lm->w;
      Layer_has_blend = true;
      lit_out = StartPolygon(lm_state, nv);
    }
  }
  const uint32_t alpha = Model_alpha, bright = Model_rgb_mask;
  const float slide_u = Model_slide_u, slide_v = Model_slide_v;
  pvr_vertex_t *o = out;
  auto write = [&](int i) {
    const ModelVertex &from = Model_verts[vertnums[i]];
    const packed_uv &t = uv[-1 - i];
    o->flags = PVR_CMD_VERTEX;
    o->x = from.x;
    o->y = from.y;
    o->z = from.z;
    o->u = t.u + slide_u;
    o->v = t.v + slide_v;
    o->argb = alpha | from.rgb | bright;
    o->oargb = 0;
    o++;
    if (lit_out) {
      lit_out->flags = PVR_CMD_VERTEX;
      lit_out->x = from.x;
      lit_out->y = from.y;
      lit_out->z = from.z;
      lit_out->u = u2[i] * u2_scale * uv_scale;
      lit_out->v = v2[i] * v2_scale * uv_scale;
      lit_out->argb = 0xFFFFFFFF;
      lit_out->oargb = 0;
      lit_out++;
    }
  };
  // See StripOrder
  write(0);
  int low = 1, high = nv - 1;
  while (low < high) {
    write(low++);
    write(high--);
  }
  if (low == high)
    write(low);
  o[-1].flags = PVR_CMD_VERTEX_EOL;
  if (lit_out)
    lit_out[-1].flags = PVR_CMD_VERTEX_EOL;
  if (Bump_light && Model_state.depth_write && Model_state.list != PVR_LIST_TR_POLY)
    DrawBumps(*Model_state.tex, Model_state.wrap, out, nv);
  return true;
}

bool DC_DrawSprite(const vector &pos, float cos_angle, float sin_angle, float width, float height, int bm_handle, int color) {
  const auto light = gpu_state.cur_light_state;
  if (Point_fog || gpu_state.cur_texture_quality == 0 || gpu_Overlay_type != OT_NONE || Clip_custom ||
      (light != LS_NONE && light != LS_FLAT_GOURAUD && color == -1))
    return false;
  g3_RefreshTransforms(false);
  gpu_BindTexture(bm_handle, MAP_TYPE_BITMAP, 0);
  SH4_LoadMatrix();
  static Vertex verts[4];
  Vertex center;
  SH4_Transform(pos, &center.x, &center.y, &center.w);
  center.w += Z_bias;
  // All of it is at the same depth
  const float scale_x = vm_Dot3Product(View_matrix.rvec, Unscaled_matrix.rvec);
  const float scale_y = vm_Dot3Product(View_matrix.uvec, Unscaled_matrix.uvec);
  uint32_t outside = center.w < NEAR_W;
  for (int i = 0; i < 4; i++) {
    const bool right = i == 1 || i == 2, bottom = i >= 2;
    const float x = right ? width : -width, y = bottom ? -height : height;
    Vertex &v = verts[i];
    v.x = center.x + (x * cos_angle + y * sin_angle) * scale_x;
    v.y = center.y + (y * cos_angle - x * sin_angle) * scale_y;
    v.w = center.w;
    v.u = right;
    v.v = bottom;
    outside |= (v.x < -v.w) | (v.x > v.w) | (v.y < -v.w) | (v.y > v.w);
  }
  const ddgr_color c = light == LS_NONE ? 0xFFFFFF : light == LS_FLAT_GOURAUD ? gpu_state.cur_color : color;
  constexpr float SCALE = 1.0f / 255.0f;
  const color_array flat = {GR_COLOR_RED(c) * SCALE, GR_COLOR_GREEN(c) * SCALE, GR_COLOR_BLUE(c) * SCALE,
                            gpu_Alpha_multiplier * gpu_Alpha_factor};
  KnownVertices known;
  known.color = &flat;
  known.same_alpha = true;
  known.inside = !outside;
  if (Fog_enabled) {
    known.clear = true;
    for (Vertex &v : verts) {
      v.fog = VertexFog(v);
      known.clear &= v.fog >= 1.0f;
    }
  }
  if (!DrawSimple(verts, 4, false, known))
    DrawVertices(verts, 4, true, false, known);
  return true;
}

bool DC_DrawRing(const vector &pos, const vector *circle, int num, float inner_size, float outer_size, float r, float g, float b,
                 float inner_alpha, float outer_alpha) {
  if (Passthru || Fade_on || Point_fog || !gpu_state.cur_zbuffer_state || Flat_disparity != 0 || !Scene_open || Scene_doubled ||
      Clip_custom || Keeping || num < 3 || num > 32)
    return false;
  g3_RefreshTransforms(false);
  SH4_LoadMatrix();
  Vertex center;
  SH4_Transform(pos, &center.x, &center.y, &center.w);
  center.w += Z_bias;
  if (center.w < NEAR_W)
    return false;
  if (Fog_enabled) {
    const float reach = Fog_start - outer_size;
    const float ex = center.x * SH4_Reciprocal(Projection[0][0]), ey = center.y * SH4_Reciprocal(Projection[1][1]);
    if (Fog_end <= Fog_start || reach <= 0 || ex * ex + ey * ey + center.w * center.w >= reach * reach)
      return false;
  }
  // All of it is at the same depth
  const float scale_x = vm_Dot3Product(View_matrix.rvec, Unscaled_matrix.rvec);
  const float scale_y = vm_Dot3Product(View_matrix.uvec, Unscaled_matrix.uvec);
  const float guard_x = View_w >= SCREEN_W ? 4.0f : 1.0f, guard_y = View_h >= SCREEN_H ? 4.0f : 1.0f;
  const float reach_x = fabsf(outer_size * scale_x), reach_y = fabsf(outer_size * scale_y);
  if (fabsf(center.x) - reach_x > center.w || fabsf(center.y) - reach_y > center.w)
    return true; // out of sight
  if (fabsf(center.x) + reach_x > center.w * guard_x || fabsf(center.y) + reach_y > center.w * guard_y)
    return false;

  const float alpha = gpu_Alpha_multiplier * gpu_Alpha_factor;
  PolyState state;
  state.wrap = gpu_state.cur_wrap_type;
  state.filter = gpu_state.cur_bilinear_state && gpu_preferred_state.filtering;
  SetBlending(state, std::min(inner_alpha, outer_alpha) * alpha >= 254.0f / 255.0f);
  state.offset_color = false;
  state.depth_write = Depth_write;
  if (state.list == PVR_LIST_OP_POLY && !Depth_write && Layer_has_blend)
    state.list = PVR_LIST_TR_POLY;
  Layer_has_depth = true;
  if (state.list == PVR_LIST_TR_POLY)
    Layer_has_blend = true;
  pvr_vertex_t *out = StartPolygon(state, 2 * num + 2);
  if (!out)
    return true;

  const float inv = SH4_Reciprocal(center.w);
  const float z = inv * LAYER_SCALE[Depth_layer] * (Coplanar_offset ? 1.0f + 1.0f / 2048.0f : 1.0f);
  const float half_w = X_scale * View_w * 0.5f * inv, half_h = View_h * -0.5f * inv;
  const float mid_x = X_scale * (View_x + View_w * 0.5f) + half_w * center.x, mid_y = View_y + View_h * 0.5f + half_h * center.y;
  const float grow_x = half_w * scale_x, grow_y = half_h * scale_y;
  const uint32_t rgb = Gamma_8[ToByte(r)] << 16 | Gamma_8[ToByte(g)] << 8 | Gamma_8[ToByte(b)];
  const uint32_t outer = ToByte(outer_alpha * alpha) << 24 | rgb, inner = ToByte(inner_alpha * alpha) << 24 | rgb;
  auto write = [&](const vector &c, float size, uint32_t argb) {
    out->flags = PVR_CMD_VERTEX;
    out->x = mid_x + grow_x * (c.x() * size);
    out->y = mid_y + grow_y * (c.y() * size);
    out->z = z;
    out->u = out->v = 0;
    out->argb = argb;
    out->oargb = 0;
    out++;
  };
  for (int i = 0; i <= num; i++) {
    const vector &c = circle[i < num ? i : 0];
    write(c, outer_size, outer);
    write(c, inner_size, inner);
  }
  out[-1].flags = PVR_CMD_VERTEX_EOL;
  return true;
}

bool DC_DrawCharacter(int bm_handle, int x1, int y1, int x2, int y2, float u, float v, float w, float h) {
  if (gpu_state.cur_zbuffer_state || gpu_state.cur_texture_quality == 0 || gpu_state.cur_light_state != LS_FLAT_GOURAUD ||
      gpu_state.cur_alpha_type & ATF_VERTEX || gpu_state.cur_alpha_type == AT_SPECULAR || Flat_disparity != 0 || Bump_light || Keeping)
    return false;
  g3_RefreshTransforms(true);

  PolyState state;
  state.wrap = gpu_state.cur_wrap_type;
  state.filter = gpu_state.cur_bilinear_state && gpu_preferred_state.filtering;
  state.tex = UseTexture(bm_handle, MAP_TYPE_BITMAP);
  if (!state.tex)
    return true;
  state.ignore_alpha = state.tex->glossy;
  const float alpha = gpu_Alpha_multiplier * gpu_Alpha_factor;
  SetBlending(state, alpha >= 254.0f / 255.0f);
  state.depth_write = false;
  if (Layer_has_depth || Layer_has_blend || state.list == PVR_LIST_PT_POLY)
    state.list = PVR_LIST_TR_POLY;
  if (state.list == PVR_LIST_TR_POLY)
    Layer_has_blend = true;
  const float z = LAYER_SCALE[Depth_layer] * (Layer_has_depth ? LAYER_OVERLAY : LAYER_BACKGROUND);

  pvr_vertex_t *out = StartPolygon(state, 4);
  if (!out)
    return true;
  const ddgr_color c = gpu_state.cur_color;
  const uint32_t argb = ToByte(alpha) << 24 | Gamma_8[GR_COLOR_RED(c)] << 16 | Gamma_8[GR_COLOR_GREEN(c)] << 8 | Gamma_8[GR_COLOR_BLUE(c)];
  const float left = X_scale * (x1 + gpu_state.clip_x1), right = X_scale * (x2 + gpu_state.clip_x1);
  const float top = y1 + gpu_state.clip_y1, bottom = y2 + gpu_state.clip_y1;
  out[0] = {PVR_CMD_VERTEX, left, top, z, {{u, v}}, argb, 0};
  out[1] = {PVR_CMD_VERTEX, right, top, z, {{u + w, v}}, argb, 0};
  out[2] = {PVR_CMD_VERTEX, left, bottom, z, {{u, v + h}}, argb, 0};
  out[3] = {PVR_CMD_VERTEX_EOL, right, bottom, z, {{u + w, v + h}}, argb, 0};
  return true;
}

void rend_DrawPolygon3D(int handle, g3Point **p, int nv, int map_type) {
  g3_RefreshTransforms(false);
  if (gpu_state.cur_texture_quality == 0)
    gpu_DrawFlatPolygon3D(p, nv);
  else
    DrawPoints(handle, p, nv, map_type, gpu_Overlay_type != OT_NONE);
}

void rend_DrawMultitexturePolygon3D(int handle, g3Point **p, int nv, int map_type) {
  DrawPoints(handle, p, nv, map_type, true);
}

void gpu_DrawFlatPolygon3D(g3Point **p, int nv) {
  if (nv > MAX_POINTS_IN_POLY)
    return;
  static Vertex verts[MAX_POINTS_IN_POLY];
  SH4_LoadMatrix();
  for (int i = 0; i < nv; i++) {
    Vertex &v = verts[i];
    const color_array c = DeterminePointColor(p[i], true, false, true);
    TransformPosition(p[i]->p3_vecPreRot, &v);
    v.fog = Fog_enabled ? VertexFog(v) : 1.0f;
    v.r = c.r, v.g = c.g, v.b = c.b, v.a = c.a;
    v.u = v.v = v.u2 = v.v2 = 0;
  }
  DrawVertices(verts, nv, false, false);
}

// ---------------------------------------------------------------------------------------------------------------
// Startup and shutdown
// ---------------------------------------------------------------------------------------------------------------

int rend_Init(renderer_type state, oeApplication *app, renderer_preferred_state *pref_state) {
  rend_SetRendererType(state);
  if (!Renderer_close_flag) {
    atexit(rend_Close);
    Renderer_close_flag = 1;
  }
  if (pref_state)
    gpu_preferred_state = *pref_state;

  // The Dreamcast always runs in one mode.
  gpu_preferred_state.width = SCREEN_W;
  gpu_preferred_state.height = SCREEN_H;
  gpu_preferred_state.bit_depth = 16;

  if (!Renderer_initted && !InitHardware())
    return 0;
  Renderer_initted = 1;

  memset(&gpu_state, 0, sizeof(gpu_state));
  gpu_state.screen_width = SCREEN_W;
  gpu_state.screen_height = SCREEN_H;
  gpu_state.clip_x2 = SCREEN_W;
  gpu_state.clip_y2 = SCREEN_H;
  gpu_state.cur_color = 0x00FFFFFF;
  gpu_state.cur_zbuffer_state = 1;
  gpu_state.cur_alpha_type = -1;
  gpu_state.cur_texture_type = TT_PERSPECTIVE;

  rend_SetAlphaType(AT_ALWAYS);
  rend_SetAlphaValue(255);
  rend_SetFiltering(1);
  rend_SetLighting(LS_NONE);
  rend_SetTextureType(TT_FLAT);
  rend_SetColorModel(CM_RGB);
  BuildGammaTables(gpu_preferred_state.gamma);
  rend_ResetCache();
  lm_BeforeAccess = BeforeLightmapAccess;
  lm_ReadTexel = ReadLightmapTexel;
  bm_RestorePixels = RestoreBitmap;
  bm_MoveToVideoMemory = [](int handle) { UseTexture(handle, MAP_TYPE_BITMAP); };
  // Those made before now, such as the fonts
  for (int i = 0; i < MAX_BITMAPS; i++) {
    if (GameBitmaps[i].used && GameBitmaps[i].data16 && bm_IsKeptInVideoMemory(i))
      UseTexture(i, MAP_TYPE_BITMAP);
  }
  g3_ForceTransformRefresh();
  gpu_state.initted = 1;
  return 1;
}

void rend_Close() {
  if (!Renderer_initted)
    return;
  if (Scene_open)
    CloseScene();
  lm_BeforeAccess = nullptr;
  Lightmap_copies.clear();
  FreeAllTextures(false);
  bm_RestorePixels = nullptr;
  bm_MoveToVideoMemory = nullptr;
  pvr_shutdown();
  mem_free(Textures);
  mem_free(Pt_buffer.data);
  mem_free(Tr_buffer.data);
  Textures = nullptr;
  Pt_buffer = Tr_buffer = ListBuffer{};
  gpu_state.initted = 0;
  Renderer_initted = 0;
}

int rend_ReInit() { return 1; }

int rend_InitOpenGLWindow(oeApplication *app, renderer_preferred_state *pref_state) {
  return rend_Init(RENDERER_OPENGL, app, pref_state);
}

void rend_CloseOpenGLWindow() { rend_Close(); }

void rend_SetRendererType(renderer_type state) { Renderer_type = state; }
void rend_SetFullScreen(bool fullscreen) {}
bool rend_InitWindowMode() { return true; }

void rend_ResetCache() {
  FreeAllTextures(true);
  for (int i = 0; i < MAX_BITMAPS; i++) {
    if (!GameBitmaps[i].used || (GameBitmaps[i].cache_slot >= 0 && IsOnlyCopy(GameBitmaps[i].cache_slot)))
      continue;
    GameBitmaps[i].cache_slot = NO_SLOT;
    GameBitmaps[i].flags |= BF_CHANGED | BF_BRAND_NEW;
  }
}

// ---------------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------------

void rend_SetGammaValue(float val) {
  const bool changed = gpu_preferred_state.gamma != val;
  gpu_preferred_state.gamma = val;
  uint8_t old_inverse_5[32], old_inverse_4[16];
  memcpy(old_inverse_5, Inverse_gamma_5, sizeof(old_inverse_5));
  memcpy(old_inverse_4, Inverse_gamma_4, sizeof(old_inverse_4));
  BuildGammaTables(val);
  // Gamma is baked into the textures
  if (changed && Renderer_initted) {
    rend_ResetCache();
    ChangeTextureGamma(old_inverse_5, old_inverse_4);
  }
}

void rend_SetMipState(int8_t mipstate) {}
void rend_SetFlatColor(ddgr_color color) { gpu_state.cur_color = color; }
void rend_SetFogState(int8_t state) { Fog_enabled = state != 0; }

void rend_SetFogBorders(float nearz, float farz) {
  Fog_start = nearz;
  Fog_end = farz;
}

void rend_SetFogColor(ddgr_color color) {
  Fog_r = ApplyGamma(GR_COLOR_RED(color) / 255.0f);
  Fog_g = ApplyGamma(GR_COLOR_GREEN(color) / 255.0f);
  Fog_b = ApplyGamma(GR_COLOR_BLUE(color) / 255.0f);
}

void DC_SetPointFog(bool on, float r, float g, float b) {
  static bool old_enabled;
  static float old_r, old_g, old_b;
  if (on == Point_fog)
    return;
  Point_fog = on;
  if (on) {
    old_enabled = Fog_enabled, old_r = Fog_r, old_g = Fog_g, old_b = Fog_b;
    Fog_enabled = true;
    Fog_r = ApplyGamma(r), Fog_g = ApplyGamma(g), Fog_b = ApplyGamma(b);
  } else {
    Fog_enabled = old_enabled;
    Fog_r = old_r, Fog_g = old_g, Fog_b = old_b;
  }
}

void DC_SetDistanceFade(float distance, float r, float g, float b) {
  if (distance != Fade_end) {
    Fade_on = false;
    Fade_end = distance;
    Fade_start = distance * 0.5f;
    if (distance > 0) {
      // How much there is by 1/w, starting from the farthest
      static float table[129];
      for (int i = 0; i < 129; i++) {
        const float w = distance / ((1 << (i >> 4)) * ((i & 15) + 16) / 16.0f);
        table[i] = std::clamp((w - Fade_start) / (Fade_end - Fade_start), 0.0f, 1.0f);
      }
      WaitForPictures(); // that uses the table
      pvr_fog_table_color(1.0f, 0.0f, 0.0f, 0.0f);
      pvr_fog_table_custom(table);
      pvr_fog_far_depth(distance);
      Fade_color = 0;
    }
  }
  if (distance <= 0)
    return;
  const uint32_t color = PackColor(1.0f, ApplyGamma(r), ApplyGamma(g), ApplyGamma(b));
  if (color != Fade_color) {
    // The last frame may still be using it, but it only changes a little at a time
    Fade_color = color;
    PVR_SET(PVR_FOG_TABLE_COLOR, color);
  }
}

void DC_DrawWithDistanceFade(bool on) { Fade_on = on && Fade_end > 0; }

static DC_FrameTimes Frame_times;
const DC_FrameTimes &DC_GetFrameTimes() { return Frame_times; }

static void UpdateFrameTimes() {
  static uint64_t start;
  static uint32_t frames, waited, polys;
  static uint64_t gpu;
  const uint64_t now = timer_us_gettime64();
  pvr_stats_t stats;
  if (pvr_get_stats(&stats) == 0)
    gpu += stats.rnd_last_time / 1000;
  waited += Time_waited;
  Time_waited = 0;
  polys += Polys_drawn;
  frames++;
  const uint32_t passed = now - start;
  if (passed < 500000)
    return;
  Frame_times.fps = frames * 1e6f / passed;
  Frame_times.game_ms = (passed - std::min(waited, passed)) * 0.001f / frames;
  Frame_times.gpu_ms = gpu * 0.001f / frames;
  Frame_times.polys = polys / frames;
  start = now;
  frames = waited = polys = 0;
  gpu = 0;
}

void rend_SetLighting(light_state state) { gpu_state.cur_light_state = state == LS_PHONG ? LS_GOURAUD : state; }
void rend_SetColorModel(color_model state) { gpu_state.cur_color_model = state; }

void rend_SetTextureType(texture_type state) {
  gpu_state.cur_texture_type = state;
  gpu_state.cur_texture_quality = state == TT_FLAT ? 0 : 2;
}

void rend_SetAlphaType(int8_t atype) {
  if (atype == gpu_state.cur_alpha_type)
    return;
  gpu_state.cur_alpha_type = atype;
  if (atype == AT_ALWAYS || atype == AT_TEXTURE)
    rend_SetAlphaValue(255);
  gpu_Alpha_multiplier = rend_GetAlphaMultiplier();
}

void rend_SetZBufferState(int8_t state) { gpu_state.cur_zbuffer_state = state; }
void rend_SetZBufferWriteMask(int state) { Depth_write = state != 0; }
void rend_SetCoplanarPolygonOffset(float factor) { Coplanar_offset = factor != 0.0f; }

void rend_TransformSetToPassthru() { Passthru = true; }

void rend_TransformSetViewport(int lx, int ty, int width, int height) {
  View_x = lx;
  View_y = ty;
  View_w = width;
  View_h = height;
}

void rend_TransformSetProjection(float trans[4][4]) { Projection = trans; }

void rend_TransformSetModelView(float trans[4][4]) {
  Passthru = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------------------------------------------

void rend_StartFrame(int x1, int y1, int x2, int y2, int clear_flags) {
  if (clear_flags & RF_CLEAR_ZBUFFER)
    NextDepthLayer();
  gpu_state.clip_x1 = x1;
  gpu_state.clip_y1 = y1;
  gpu_state.clip_x2 = x2;
  gpu_state.clip_y2 = y2;
  g3_ForceTransformRefresh(); // the view may be another
}

void rend_EndFrame() {}

static void FreeStereoTexture() {
  if (!Stereo_vram)
    return;
  WaitForPictures();
  pvr_mem_free(Stereo_vram);
  Stereo_vram = nullptr;
}

void DC_SetStereo(int mode, int depth) {
  Stereo_mode = mode;
  Stereo_separation = mode == STEREO_OFF ? 0 : depth * 2.4f;
  if (mode != STEREO_COLORED_GLASSES)
    FreeStereoTexture();
}

float DC_StereoMargin(float z) {
  return Stereo_world ? Stereo_separation * 0.5f * STEREO_CONVERGENCE / std::max(z, NEAR_W) : 0;
}

void DC_SetFlatDepth(float how_far) { Flat_disparity = Stereo_separation * how_far; }

void DC_SetAntialiasing(bool on) { Antialiasing = on; }

void DC_BeginStereoWorld() {
  if (Stereo_mode == STEREO_OFF)
    return;
  Stereo_world = true;
  if (Stereo_mode != STEREO_COLORED_GLASSES || Scene_open)
    return;
  if (!Stereo_vram)
    Stereo_vram = AllocVram(SCREEN_W * SCREEN_H * sizeof(uint16_t));
  if (!Stereo_vram)
    return;
  Scene_to_texture = true;
  OpenScene();
}

void DC_EndStereoWorld() {
  Stereo_world = false;
  if (!Scene_to_texture)
    return;
  CloseScene();
  Scene_to_texture = false;
  Depth_layer = 0;
  Layer_has_depth = Layer_has_blend = true; // as after drawing the world itself, so the rest goes in front

  static Texture tex; // not in the list, so nothing else frees it
  tex.vram = Stereo_vram;
  tex.handle = -1;
  tex.format = PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED | PVR_TXRFMT_X32_STRIDE;
  tex.w = 1024;
  tex.h = 512;
  pvr_txr_set_stride(SCREEN_W);
  for (int eye = 0; eye < 2; eye++) {
    PolyState state;
    state.tex = &tex;
    state.filter = true;
    state.wrap = WT_CLAMP;
    if (eye) {
      state.list = PVR_LIST_TR_POLY;
      state.src_blend = PVR_BLEND_ONE;
      state.dst_blend = PVR_BLEND_ONE;
    }
    pvr_vertex_t *v = StartPolygon(state, 4);
    for (int i = 0; i < 4 && v; i++) {
      v[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
      v[i].x = (i & 1) ? SCREEN_W * X_scale : 0;
      v[i].y = (i & 2) ? SCREEN_H : 0;
      v[i].z = LAYER_BACKGROUND;
      // Half a pixel away from the other half
      v[i].u = (eye * SCREEN_W / 2 + ((i & 1) ? SCREEN_W / 2 - 0.5f : 0.5f)) / 1024.0f;
      v[i].v = (i & 2) ? SCREEN_H / 512.0f : 0;
      v[i].argb = eye ? 0xFF00FFFF : 0xFFFF0000;
      v[i].oargb = 0;
    }
  }
}

void DC_NextView() {
  Depth_layer = 0;
  Layer_has_depth = Layer_has_blend = false;
}

void DC_ShowUnfinishedPicture() {
  if (Scene_open)
    rend_Flip();
}

void rend_Flip() {
  CloseScene();
  if (Dropped_polys) {
    LOG_WARNING.printf("PVR: dropped %d blended polygons, the list buffer is full", Dropped_polys);
    Dropped_polys = 0;
  }
  UpdateFrameTimes();
  gpu_last_frame_polys_drawn = Polys_drawn;
  gpu_last_frame_verts_processed = Verts_processed;
  gpu_last_uploaded = 0;
  Polys_drawn = Verts_processed = 0;
  Depth_layer = 0;
  Layer_has_depth = Layer_has_blend = false;
  Frame_number++;
}

void rend_ClearZBuffer() { NextDepthLayer(); }

void rend_ClearScreen(ddgr_color color) {
  if (Polys_drawn == 0) {
    pvr_set_bg_color(GR_COLOR_RED(color) / 255.0f, GR_COLOR_GREEN(color) / 255.0f, GR_COLOR_BLUE(color) / 255.0f);
    return;
  }
  const int cx = gpu_state.clip_x1, cy = gpu_state.clip_y1;
  rend_FillRect(color, -cx, -cy, SCREEN_W - cx, SCREEN_H - cy);
}

void rend_FillRect(ddgr_color color, int x1, int y1, int x2, int y2) {
  NextDepthLayer(); // the GL version clears depth in the rectangle too
  const auto old_state = gpu_state;
  const bool old_passthru = Passthru;
  Passthru = true;
  gpu_state.cur_zbuffer_state = 0;
  gpu_state.cur_alpha_type = AT_ALWAYS;
  const float l = x1 + gpu_state.clip_x1, r = x2 + gpu_state.clip_x1;
  const float t = y1 + gpu_state.clip_y1, b = y2 + gpu_state.clip_y1;
  DrawFlatQuad(l, t, r, t, r, b, l, b, color);
  gpu_state = old_state;
  Passthru = old_passthru;
}

void rend_SetPixel(ddgr_color color, int x, int y) {
  g3_RefreshTransforms(true);
  DrawFlatQuad(x, y, x + 1, y, x + 1, y + 1, x, y + 1, color);
}

// The frame being drawn doesn't exist as pixels until the hardware renders it.
ddgr_color rend_GetPixel(int x, int y) { return 0; }

void rend_DrawLine(int x1, int y1, int x2, int y2) {
  g3_RefreshTransforms(true);
  const int8_t atype = gpu_state.cur_alpha_type;
  rend_SetAlphaType(AT_ALWAYS);
  const color_array c{GR_COLOR_RED(gpu_state.cur_color) / 255.0f, GR_COLOR_GREEN(gpu_state.cur_color) / 255.0f,
                      GR_COLOR_BLUE(gpu_state.cur_color) / 255.0f, 1.0f};
  DrawWideLine(x1 + gpu_state.clip_x1, y1 + gpu_state.clip_y1, x2 + gpu_state.clip_x1, y2 + gpu_state.clip_y1, c, c);
  rend_SetAlphaType(atype);
}

void rend_DrawSpecialLine(g3Point *p0, g3Point *p1) {
  g3_RefreshTransforms(true);
  DrawWideLine(p0->p3_sx + gpu_state.clip_x1, p0->p3_sy + gpu_state.clip_y1, p1->p3_sx + gpu_state.clip_x1,
               p1->p3_sy + gpu_state.clip_y1, DeterminePointColor(p0, false, false, true),
               DeterminePointColor(p1, false, false, true));
}

// ---------------------------------------------------------------------------------------------------------------
// Screenshots and full screen images
// ---------------------------------------------------------------------------------------------------------------

// These read the frame which is being displayed, since the next one hasn't been rendered yet.
std::unique_ptr<NewBitmap> rend_Screenshot() {
  auto result = std::make_unique<NewBitmap>(SCREEN_W, SCREEN_H, PixelDataFormat::RGBA32, true);
  if (!result || !result->getData())
    return nullptr;
  auto *dest = reinterpret_cast<uint32_t *>(result->getData());
  for (int y = 0; y < SCREEN_H; y++) {
    // Rows are bottom up, like glReadPixels
    const uint16_t *src = vram_s + (SCREEN_H - 1 - y) * SCREEN_W;
    for (int x = 0; x < SCREEN_W; x++) {
      const uint16_t c = src[x];
      const uint32_t r = (c >> 11) << 3, g = ((c >> 5) & 0x3F) << 2, b = (c & 0x1F) << 3;
      *dest++ = 0xFF000000 | b << 16 | g << 8 | r;
    }
  }
  return result;
}

// The bitmap can be smaller than the screen
void rend_Screenshot(int bm_handle) {
  const int w = bm_w(bm_handle, 0), h = bm_h(bm_handle, 0);
  uint16_t *dest = bm_data(bm_handle, 0);
  if (!dest)
    return;
  for (int y = 0; y < h; y++) {
    const uint16_t *src = vram_s + (y * SCREEN_H / h) * SCREEN_W;
    for (int x = 0; x < w; x++) {
      const uint16_t c = src[x * SCREEN_W / w];
      *dest++ = OPAQUE_FLAG | (c >> 11) << 10 | ((c >> 6) & 0x1F) << 5 | (c & 0x1F);
    }
  }
  GameBitmaps[bm_handle].flags |= BF_CHANGED;
}

static uint8_t Framebuffer_ready = 0;
static chunked_bitmap Framebuffer_chunks;

// Copies new pixels into bitmaps made by bm_CreateChunkedBitmap()
static void UpdateChunkedBitmap(int bm_handle, chunked_bitmap *chunk) {
  const int bw = bm_w(bm_handle, 0), bh = bm_h(bm_handle, 0);
  const uint16_t *src = bm_ReadOnlyData(bm_handle, 0);
  for (int cy = 0; cy < chunk->h; cy++) {
    for (int cx = 0; cx < chunk->w; cx++) {
      const int piece = chunk->bm_array[cy * chunk->w + cx];
      const int pw = bm_w(piece, 0), ph = bm_h(piece, 0);
      const int cols = std::min(pw, bw - cx * pw), rows = std::min(ph, bh - cy * ph);
      uint16_t *dest = bm_data(piece, 0);
      for (int y = 0; y < rows; y++)
        memcpy(dest + y * pw, src + (cy * ph + y) * bw + cx * pw, cols * sizeof(uint16_t));
      GameBitmaps[piece].flags |= BF_CHANGED;
    }
  }
}

// Movies show a new image for every frame. They are written straight to video memory, without a bitmap in between, to one of
// two textures in turn.
static pvr_ptr_t Movie_vram = nullptr;
static size_t Movie_vram_size = 0;
static int Movie_vram_index = 0;
void rend_FreeMovieFrames();

bool rend_LoadMovieFrame(const uint8_t *pixels, const uint16_t *palette, int w, int h) {
  const int stride = (w + 31) & ~31;
  const size_t frame_size = stride * h * sizeof(uint16_t);
  if (stride > 992 || h > 512 || Scene_open)
    return false;
  WaitForPictures(); // it may be reading the texture which is about to change
  if (Movie_vram_size != frame_size * 2) {
    rend_FreeMovieFrames();
    Movie_vram = AllocVram(frame_size * 2);
    if (!Movie_vram)
      return false;
    Movie_vram_size = frame_size * 2;
    pvr_txr_set_stride(stride);
  }
  Movie_vram_index ^= 1;
  auto *dest = static_cast<uint8_t *>(Movie_vram) + Movie_vram_index * frame_size;
  if (!palette && stride == w && (reinterpret_cast<uintptr_t>(pixels) & 3) == 0) {
    pvr_txr_load(pixels, dest, frame_size);
    return true;
  }
  alignas(32) uint16_t row[992] = {};
  for (int y = 0; y < h; y++, dest += stride * sizeof(uint16_t)) {
    if (palette) {
      for (int x = 0; x < w; x++)
        row[x] = palette[*pixels++];
    } else {
      memcpy(row, pixels, w * sizeof(uint16_t));
      pixels += w * sizeof(uint16_t);
    }
    pvr_txr_load(row, dest, stride * sizeof(uint16_t));
  }
  return true;
}

void rend_DrawMovieFrame(int x, int y, int w, int h) {
  if (!Movie_vram)
    return;
  static Texture textures[2]; // these aren't in the list, so nothing else frees them
  Texture &tex = textures[Movie_vram_index];
  tex.vram = static_cast<uint8_t *>(Movie_vram) + Movie_vram_index * (Movie_vram_size / 2);
  tex.handle = -1;
  tex.format = PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_NONTWIDDLED | PVR_TXRFMT_X32_STRIDE;
  tex.w = 1024;
  tex.h = 512;
  PolyState state;
  state.tex = &tex;
  state.filter = false;
  state.wrap = WT_CLAMP;
  pvr_vertex_t *v = StartPolygon(state, 4);
  for (int i = 0; i < 4 && v; i++) {
    const int px = (i & 1) ? w : 0, py = (i & 2) ? h : 0;
    v[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
    v[i].x = X_scale * (320 + (x + px - 320) / g3_GetAspectRatio()); // movies are made for normal televisions
    v[i].y = y + py;
    v[i].z = LAYER_BACKGROUND;
    v[i].u = px / 1024.0f;
    v[i].v = py / 512.0f;
    v[i].argb = 0xFFFFFFFF;
    v[i].oargb = 0;
  }
}

void rend_FreeMovieFrames() {
  if (!Movie_vram)
    return;
  WaitForPictures();
  pvr_mem_free(Movie_vram);
  Movie_vram = nullptr;
  Movie_vram_size = 0;
}

void rend_CopyBitmapToFramebuffer(int bm_handle, int x, int y) {
  ASSERT(Framebuffer_ready);
  if (Framebuffer_ready == 1) {
    bm_CreateChunkedBitmap(bm_handle, &Framebuffer_chunks);
    Framebuffer_ready = 2;
  } else {
    UpdateChunkedBitmap(bm_handle, &Framebuffer_chunks);
  }
  rend_DrawChunkedBitmap(&Framebuffer_chunks, 0, 0, 255);
}

void rend_SetFrameBufferCopyState(bool state) {
  if (state) {
    ASSERT(Framebuffer_ready == 0);
    Framebuffer_ready = 1;
  } else {
    if (Framebuffer_ready == 2)
      bm_DestroyChunkedBitmap(&Framebuffer_chunks);
    Framebuffer_ready = 0;
  }
}
