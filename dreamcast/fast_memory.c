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

// These replace the C library's versions, which copy a word or two per loop. The game copies points, matrices and
// vertices all the time. Compiled with -fno-tree-loop-distribute-patterns, or these loops would become calls to
// themselves. Only integer registers are used, as interrupt handlers and the pager call these too.

#include <stddef.h>
#include <stdint.h>

typedef uint32_t __attribute__((may_alias)) word;

void *memcpy(void *restrict dest, const void *restrict src, size_t n) {
  uint8_t *d = dest;
  const uint8_t *s = src;

  if (n >= 8) {
    while ((uintptr_t)d & 3)
      *d++ = *s++, n--;
    const unsigned shift = ((uintptr_t)s & 3) * 8;
    word *dw = (word *)d;
    if (!shift) {
      const word *sw = (const word *)s;
      for (; n >= 32; n -= 32, dw += 8, sw += 8) {
        __builtin_prefetch(sw + 8);
        const uint32_t a = sw[0], b = sw[1], c = sw[2], e = sw[3];
        dw[0] = a, dw[1] = b, dw[2] = c, dw[3] = e;
        const uint32_t f = sw[4], g = sw[5], h = sw[6], i = sw[7];
        dw[4] = f, dw[5] = g, dw[6] = h, dw[7] = i;
      }
      for (; n >= 4; n -= 4)
        *dw++ = *sw++;
      s = (const uint8_t *)sw;
    } else {
      // Whole words of the source, which are never outside the pages it is in
      const word *sw = (const word *)(s - shift / 8);
      uint32_t last = *sw++;
      for (; n >= 4; n -= 4, s += 4) {
        const uint32_t next = *sw++;
        *dw++ = last >> shift | next << (32 - shift);
        last = next;
      }
    }
    d = (uint8_t *)dw;
  }
  while (n--)
    *d++ = *s++;
  return dest;
}

void *memset(void *dest, int value, size_t n) {
  uint8_t *d = dest;

  if (n >= 8) {
    while ((uintptr_t)d & 3)
      *d++ = value, n--;
    const uint32_t v = (uint8_t)value * 0x01010101u;
    word *dw = (word *)d;
    for (; n >= 32; n -= 32, dw += 8) {
      dw[0] = v, dw[1] = v, dw[2] = v, dw[3] = v;
      dw[4] = v, dw[5] = v, dw[6] = v, dw[7] = v;
    }
    for (; n >= 4; n -= 4)
      *dw++ = v;
    d = (uint8_t *)dw;
  }
  while (n--)
    *d++ = value;
  return dest;
}
