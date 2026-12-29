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

// Virtual memory: the game sees more memory than the console has. What has not been used for a while is compressed, and
// is put back when it is touched, by a handler for the exceptions of the processor's memory management unit.
//
// mem_malloc() and operator new use this memory. The hardware (DMA, the BIOS) and interrupt handlers can't, and must use
// malloc() or aligned_alloc().

#include <cstddef>
#include <cstdint>

// VM_BASE and VM_SIZE, the range of addresses, are set in platform.cmake, as the linker needs them too

// Puts a large static table in virtual memory. It starts out as zeroes. ("!" hides the flags the compiler adds.)
#define VM_BSS __attribute__((section("vbss,\"aw\",@nobits!")))

void *VM_Malloc(size_t size);
void *VM_Realloc(void *p, size_t size);
void VM_Free(void *p); // free() does the same
char *VM_Strdup(const char *s);

// Takes a large block of the console's own memory away from all of this, such as for code. There can be one at a time.
// Returns null if there already is.
void *VM_TakeBlock(size_t size);
bool VM_ReturnBlock(void *block); // false if it isn't that block

inline bool VM_Contains(const void *p) { return reinterpret_cast<unsigned>(p) - VM_BASE < VM_SIZE; }

struct VM_Stats {
  unsigned pool;       // KB of memory for all of this
  unsigned allocated;  // KB in use by the game
  unsigned resident;   // KB which are not compressed at the moment
  unsigned compressed; // KB taken up by compressed data
  unsigned contents;   // KB that data would take up without compression
  unsigned loads, stores; // pages decompressed and compressed so far
  unsigned load_us, store_us; // time spent on those
  unsigned longest_us; // the longest time a single access took
};
VM_Stats VM_GetStats();
uint32_t VM_ResidentKB(); // only that
