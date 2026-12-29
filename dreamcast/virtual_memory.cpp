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


#include "virtual_memory.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#include <arch/arch.h>
#include <arch/irq.h>
#include <arch/stack.h>
#include <arch/timer.h>
#include <dc/mmu.h>
#include <kos/dbgio.h>
#include <malloc.h>

#include "page_pack.h"

extern "C" {
extern char __start_vbss[], __stop_vbss[];
extern const char vm_vectors[];
void vm_set_vectors();
void vm_forget(uint32_t address);
// The translation of each page as the processor wants it, or 0 if it isn't in memory. See vm_exceptions.S
uint32_t vm_table[VM_SIZE / 4096];
}

namespace {

constexpr uint32_t PAGE = 4096;
constexpr uint32_t PAGES = VM_SIZE / PAGE;

// Bits of vm_table
constexpr uint32_t PTE_USED = 0x80000000;  // since the clock hand last passed. The handler sets it.
constexpr uint32_t PTE_STALE = 0x40000000; // has no compressed copy, although it isn't dirty
constexpr uint32_t PTE_ADDRESS = 0x1FFFF000;
constexpr uint32_t PTE_DIRTY = 4;
constexpr uint32_t PTE_FLAGS = 0x17A; // valid, 4 KB, cached

// Memory is left to KallistiOS for thread stacks, drivers, files and vertex lists. The game has used up to 1200 KB of it.
constexpr uint32_t RESERVE = 1376 * 1024;

//-----------------------------------------------------------------------------------------------------------------
// The pool of real memory. Each of its pages holds either a page of the game, or 32 granules of compressed
// data, which are parts of chains.

struct Granule {
  uint32_t next;
  uint8_t data[124];
};
constexpr uint32_t PAYLOAD = sizeof(Granule::data);
constexpr uint32_t GRANULES_PER_PAGE = PAGE / sizeof(Granule);
constexpr uint32_t MAX_POOL = 7168;
constexpr uint16_t NONE = 0xFFFF, STORE = 0xFFFE;

uint8_t *Pool;
uint32_t Pool_pages;
uint16_t Owner[MAX_POOL]; // the game's page in it, NONE or STORE

// The cache is indexed by virtual address but finds data by real address. If bits 12 and 13 of both are the same, then
// all users of a page find it in the same place, and the cache never has to be flushed. That gives four kinds of pages.
constexpr uint32_t COLORS = 4;
uint16_t Free_next[MAX_POOL], Free_first[COLORS], Hand[COLORS];
uint32_t Free_count, Resident;
uint8_t Keep[MAX_POOL]; // how many times to pass over pages that couldn't be compressed
bool Passed[MAX_POOL];   // whether the clock hand has seen the page since it was loaded

uint8_t *PoolPage(uint32_t i) { return Pool + i * PAGE; }

void AddFree(uint32_t i) {
  Owner[i] = NONE;
  Free_next[i] = Free_first[i % COLORS];
  Free_first[i % COLORS] = i;
  Free_count++;
}

uint32_t TakeFree(uint32_t color) {
  const uint32_t i = Free_first[color];
  if (i != NONE) {
    Free_first[color] = Free_next[i];
    Free_count--;
  }
  return i;
}

//-----------------------------------------------------------------------------------------------------------------
// Compressed data

// Which granules are free, for the pages of the pool that have them. A granule's number is its place in the pool.
uint32_t Store_free[MAX_POOL];
uint32_t Store_pages, Store_free_granules, Store_hint;

uint32_t Copy_first[PAGES]; // of each page of the game
uint16_t Copy_size[PAGES];  // 0 if there is none
uint8_t Copy_fast[PAGES];   // whether it has the format of PackPageFast()
uint32_t Fast_copies;

Granule &GetGranule(uint32_t g) { return reinterpret_cast<Granule *>(Pool)[g]; }

void AddStorePage(uint32_t i) {
  Owner[i] = STORE;
  Store_free[i] = 0xFFFFFFFF;
  Store_free_granules += GRANULES_PER_PAGE;
  Store_pages++;
}

uint32_t TakeGranule() {
  while (!Store_free[Store_hint])
    Store_hint = (Store_hint + 1) % Pool_pages;
  const int bit = __builtin_ctz(Store_free[Store_hint]);
  Store_free[Store_hint] &= ~(1u << bit);
  Store_free_granules--;
  return Store_hint * GRANULES_PER_PAGE + bit;
}

void DropCopy(uint32_t page) {
  uint32_t g = Copy_first[page];
  for (int32_t left = Copy_size[page]; left > 0; left -= PAYLOAD) {
    const uint32_t next = GetGranule(g).next, i = g / GRANULES_PER_PAGE;
    Store_free[i] |= 1u << (g % GRANULES_PER_PAGE);
    if (i >= Pool_pages) { // see TakeBlock()
      g = next;
      continue;
    }
    Store_free_granules++;
    if (Store_free[i] == 0xFFFFFFFF && Store_free_granules > 2 * GRANULES_PER_PAGE) {
      Store_free[i] = 0;
      Store_free_granules -= GRANULES_PER_PAGE;
      Store_pages--;
      AddFree(i);
    }
    g = next;
  }
  Copy_size[page] = 0;
  Fast_copies -= Copy_fast[page];
  Copy_fast[page] = 0;
}

//-----------------------------------------------------------------------------------------------------------------
// Compression

constexpr uint32_t MAX_PACKED = (GRANULES_PER_PAGE - 1) * PAYLOAD;
alignas(32) uint8_t Packed[MAX_PACKED + 12]; // UnpackPage() reads a bit more

uint32_t Checksums[MAX_POOL]; // of the pages that were loaded, only used if Assume_dirty
uint32_t Checksum(uint32_t slot);

uint32_t Loads, Stores, Load_us, Store_us, Longest_us;

[[noreturn]] void Fail(const char *why) {
  const VM_Stats s = VM_GetStats();
  dbgio_printf("VM: %s. pool %u KB, allocated %u, resident %u, compressed %u from %u\n", why, s.pool, s.allocated,
               s.resident, s.compressed, s.contents);
  arch_panic(why);
}

// Compresses a page into Packed. Returns the size, or 0 if that would save next to nothing. What it returns always fits
// in a page of the pool, so that a page can be stored in its own place if there is no other.
uint32_t Pack(const uint8_t *data, bool &fast) {
  if (fast) {
    if (const uint32_t size = PackPageFast(data, Packed, MAX_PACKED))
      return size;
    fast = false;
  }
  return PackPage(data, Packed, MAX_PACKED);
}

void Unpack(uint32_t page, uint8_t *data) {
  const uint32_t size = Copy_size[page];
  uint32_t g = Copy_first[page];
  for (uint32_t i = 0; i < size; i += PAYLOAD) {
    memcpy(Packed + i, GetGranule(g).data, PAYLOAD);
    g = GetGranule(g).next;
  }
  if (!(Copy_fast[page] ? UnpackPageFast : UnpackPage)(Packed, size, data))
    Fail("damaged data");
}

//-----------------------------------------------------------------------------------------------------------------
// Paging

// Flycast keeps all translations until all of them are cleared, and doesn't tell the first write to a page from others.
// Init() finds out.
bool Must_clear_all, Assume_dirty;

volatile uint32_t &Register(uint32_t address) { return *reinterpret_cast<volatile uint32_t *>(address); }

void ClearAll() {
  // KallistiOS uses the last two for the store queues
  const uint32_t address[] = {Register(0xF6003E00), Register(0xF6003F00)};
  const uint32_t data[] = {Register(0xF7003E00), Register(0xF7003F00)};
  Register(0xFF000010) |= 4;
  for (int i = 0; i < 2; i++) {
    Register(0xF6003E00 + i * 0x100) = address[i];
    Register(0xF7003E00 + i * 0x100) = data[i];
  }
}

// Makes the processor look at vm_table again
void Forget(uint32_t page) {
  if (Must_clear_all)
    ClearAll();
  else
    vm_forget(VM_BASE + page * PAGE);
}

void Unmap(uint32_t page) {
  vm_table[page] = 0;
  Forget(page);
  Resident--;
}

// The pages in memory lose their compressed copies, to gain space
bool DropCopiesOfResident() {
  const uint32_t before = Store_free_granules + Free_count * GRANULES_PER_PAGE;
  for (uint32_t i = 0; i < Pool_pages; i++) {
    const uint32_t page = Owner[i];
    if (page < STORE && Copy_size[page]) {
      DropCopy(page);
      vm_table[page] |= PTE_STALE;
    }
  }
  return Store_free_granules + Free_count * GRANULES_PER_PAGE > before + 4 * GRANULES_PER_PAGE;
}

// If a frame uses slightly more than there is, taking the page that hasn't been used for the longest time is the worst
// choice: that is always the one which is needed next, so that all of them are loaded again in every frame, and not just
// those that don't fit. This notices when most of the pages that are loaded had to go shortly before. Then the ones that
// were loaded last replace each other, and the others stay.
constexpr uint32_t WINDOW = 96 / COLORS; // pages of each color
struct window_entry {
  uint16_t slot, page;
};
window_entry Window[COLORS][WINDOW]; // the last ones that were loaded
uint32_t Window_next[COLORS];
uint16_t Evicted_at[PAGES]; // the lower bits of Evictions
uint8_t Comes_back[PAGES];  // whether it was last loaded shortly after it had to go
uint32_t Evictions;
int Pressure; // from 0 to 256, the part of the latest loads which were of pages that had to go shortly before

void NoteLoad(uint32_t slot, uint32_t page, bool again) {
  const uint32_t color = page % COLORS;
  Window[color][Window_next[color]] = {static_cast<uint16_t>(slot), static_cast<uint16_t>(page)};
  Window_next[color] = (Window_next[color] + 1) % WINDOW;
  const bool recently = again && static_cast<uint16_t>(Evictions - Evicted_at[page]) < Pool_pages;
  Comes_back[page] = recently;
  Pressure += ((recently ? 256 : 0) - Pressure) / 32 + (recently ? 1 : -1);
  Pressure = std::clamp(Pressure, 0, 256);
}

// Under pressure, returns the page that was loaded the longest time ago of the last few
uint32_t ChooseFromWindow(uint32_t color) {
  if (Pressure < 160)
    return NONE;
  const window_entry &e = Window[color][Window_next[color]];
  if (e.slot % COLORS != color || Owner[e.slot] != e.page || !vm_table[e.page] || Keep[e.slot])
    return NONE;
  return e.slot;
}

// Chooses a page of the pool that has not been used for a while
uint32_t ChooseVictim(uint32_t color) {
  uint32_t i = Hand[color], in_use = 0;
  for (uint32_t tries = 0; tries < 4 * Pool_pages; tries++) {
    const uint32_t candidate = i;
    i += COLORS;
    if (i >= Pool_pages)
      i = color;
    const uint32_t page = Owner[candidate];
    if (page >= STORE)
      continue;
    if (Keep[candidate]) {
      Keep[candidate]--;
      continue;
    }
    if (vm_table[page] & PTE_USED) {
      vm_table[page] &= ~PTE_USED;
      // A page that is still in use when the hand passes again is likely to stay, so a copy would waste memory
      if (Passed[candidate] && Copy_size[page]) {
        DropCopy(page);
        vm_table[page] |= PTE_STALE;
      }
      Passed[candidate] = true;
      Forget(page);
      if (++in_use == 2) {
        if (const uint32_t recent = ChooseFromWindow(color); recent != NONE) {
          Hand[color] = i;
          return recent;
        }
      }
      continue;
    }
    Hand[color] = i;
    return candidate;
  }
  return NONE;
}

// Puts what is in Packed in the store, which has to have enough room
void StoreCopy(uint32_t page, uint32_t size, bool fast) {
  uint32_t *link = &Copy_first[page];
  for (uint32_t i = 0; i < size; i += PAYLOAD) {
    const uint32_t g = TakeGranule();
    *link = g;
    memcpy(GetGranule(g).data, Packed + i, PAYLOAD);
    link = &GetGranule(g).next;
  }
  Copy_size[page] = size;
  Copy_fast[page] = fast;
  Fast_copies += fast;
}

// Copies in the fast format take more space, so there can only be so many. Those of pages which haven't come back for a while
// are changed to the other format. Returns whether there may be another one.
bool RoomForFastCopy() {
#ifndef VM_FAST_COPIES
#define VM_FAST_COPIES 1000
#endif
  static uint32_t hand, last_time;
  if (Fast_copies < VM_FAST_COPIES)
    return true;
  if (Evictions - last_time < 16) // it takes longer than a page saves in one go
    return false;
  last_time = Evictions;
  for (int tries = 0; tries < 256; tries++) {
    const uint32_t page = hand;
    hand = (hand + 1) % PAGES;
    if (!Copy_fast[page] || vm_table[page] || static_cast<uint16_t>(Evictions - Evicted_at[page]) < Pool_pages)
      continue;
    alignas(32) static uint8_t contents[PAGE];
    Unpack(page, contents);
    const uint32_t size = PackPage(contents, Packed, MAX_PACKED);
    if (size == 0 || size > Copy_size[page])
      continue;
    DropCopy(page); // which makes enough room
    StoreCopy(page, size, false);
    return true;
  }
  return false;
}

// Returns a free page of the pool
uint32_t GetPage(uint32_t color) {
  bool dropped = false;
  uint32_t kept = 0;
  while (true) {
    if (const uint32_t i = TakeFree(color); i != NONE)
      return i;
    const uint32_t victim = ChooseVictim(color);
    if (victim == NONE)
      Fail("out of memory");
    const uint32_t page = Owner[victim];
    const uint32_t pte = vm_table[page];
    Unmap(page);
    Evicted_at[page] = ++Evictions;
    if (Assume_dirty && Copy_size[page] && Checksum(victim) == Checksums[victim])
      return victim;
    if (!(pte & (PTE_DIRTY | PTE_STALE)))
      return victim;

    const uint64_t start = timer_us_gettime64();
    bool fast = Comes_back[page] && RoomForFastCopy();
    const uint32_t size = Pack(PoolPage(victim), fast);
    Stores++;
    Store_us += timer_us_gettime64() - start;
    if (size == 0) {
      vm_table[page] = pte;
      Resident++;
      Keep[victim] = 16;
      if (++kept > Pool_pages)
        Fail("out of memory, as nothing can be compressed");
      continue;
    }
    DropCopy(page);
    const uint32_t granules = (size + PAYLOAD - 1) / PAYLOAD;
    bool victim_used = false;
    while (Store_free_granules < granules) {
      uint32_t extra = NONE;
      if (Free_count > 0) {
        for (uint32_t c = 0; c < COLORS && extra == NONE; c++)
          extra = TakeFree(c);
      } else if (!victim_used) {
        extra = victim;
        victim_used = true;
      } else if (dropped || !DropCopiesOfResident()) {
        Fail("out of memory for compressed data");
      } else {
        dropped = true;
        continue;
      }
      AddStorePage(extra);
    }
    StoreCopy(page, size, fast);
    if (!victim_used)
      return victim;
  }
}

// Under Flycast this tells whether a page was written to
uint32_t Checksum(uint32_t slot) {
  const uint32_t *p = reinterpret_cast<const uint32_t *>(PoolPage(slot));
  uint32_t a = 1, b = 0;
  for (uint32_t i = 0; i < PAGE / 4; i += 4) {
    b += a += p[i];
    b += a += p[i + 1];
    b += a += p[i + 2];
    b += a += p[i + 3];
  }
  return a ^ (b << 16 | b >> 16);
}

void Load(uint32_t page, bool write) {
  const uint32_t i = GetPage(page % COLORS);
  Owner[i] = page;
  Keep[i] = 0;
  Passed[i] = false;
  Resident++;
  NoteLoad(i, page, Copy_size[page] != 0);
  uint32_t pte = (reinterpret_cast<uint32_t>(PoolPage(i)) & PTE_ADDRESS) | PTE_FLAGS | PTE_USED;
  if (Copy_size[page]) {
    const uint64_t start = timer_us_gettime64();
    Unpack(page, PoolPage(i));
    Loads++;
    Load_us += timer_us_gettime64() - start;
  } else {
    memset(PoolPage(i), 0, PAGE);
  }
  if (Assume_dirty && Copy_size[page]) {
    pte |= PTE_DIRTY;
    Checksums[i] = Checksum(i);
  } else if (write || Assume_dirty) {
    pte |= PTE_DIRTY;
    DropCopy(page);
  }
  vm_table[page] = pte;
}

uint32_t FaultAddress() { return Register(0xFF00000C); }

void OnMiss(irq_t source, irq_context_t *, void *) {
  const uint32_t address = FaultAddress(), page = (address - VM_BASE) / PAGE;
  if (address >= VM_BASE && page < PAGES) {
    if (!vm_table[page]) {
      const uint64_t start = timer_us_gettime64();
      Load(page, source == EXC_DTLB_MISS_WRITE);
      Longest_us = std::max<uint32_t>(Longest_us, timer_us_gettime64() - start);
    }
    return;
  }
  // Anything else means the same as without virtual memory. Unfinished objects are at address 0 in some places.
  Register(0xFF000000) = address & 0xFFFFF000;
  Register(0xFF000004) = (address & PTE_ADDRESS) | PTE_FLAGS | PTE_DIRTY;
  __asm__ volatile("ldtlb\n\tnop\n\tnop");
}

void OnFirstWrite(irq_t, irq_context_t *, void *) {
  const uint32_t address = FaultAddress(), page = (address - VM_BASE) / PAGE;
  if (address >= VM_BASE && page < PAGES) {
    vm_table[page] |= PTE_DIRTY;
    DropCopy(page);
  }
  Forget(page);
}

uint32_t PoolIndex(uint32_t pte) {
  return ((pte & PTE_ADDRESS) - (reinterpret_cast<uint32_t>(Pool) & PTE_ADDRESS)) / PAGE;
}

// The contents won't be needed any more
void Discard(uint32_t page) {
  if (vm_table[page]) {
    const uint32_t i = PoolIndex(vm_table[page]);
    Unmap(page);
    AddFree(i);
  }
  DropCopy(page);
}

//-----------------------------------------------------------------------------------------------------------------
// The allocator. Its tables are outside of virtual memory, so that it doesn't load pages just to look at them.

// Blocks of up to 1 KB share a page with others of their size. All others are made up of units of 256 bytes.
constexpr uint32_t UNIT = 256, UNITS = VM_SIZE / UNIT, UNITS_PER_PAGE = PAGE / UNIT;
constexpr uint32_t MAX_SMALL = 1024;
constexpr uint16_t SMALL_SIZES[] = {8,   16,  24,  32,  40,  48,  56,  64,  80,  96,  112, 128,
                                    160, 192, 224, 256, 312, 368, 448, 584, 680, 816, 1016};
constexpr int NUM_SMALL = sizeof(SMALL_SIZES) / sizeof(*SMALL_SIZES);

uint32_t Unit_used[UNITS / 32], Unit_first[UNITS / 32];
uint32_t Next_unit, Allocated;

struct SmallPage { // at the start of the page
  uint16_t first_free, used, fresh, unused;
};
uint8_t Small_class[PAGES]; // plus 1. 0 if this isn't one of those pages.
uint16_t Small_next[PAGES], Small_first[NUM_SMALL]; // pages with free blocks

bool Bit(const uint32_t *bits, uint32_t i) { return bits[i / 32] >> (i % 32) & 1; }
void Set(uint32_t *bits, uint32_t i) { bits[i / 32] |= 1u << (i % 32); }
void Clear(uint32_t *bits, uint32_t i) { bits[i / 32] &= ~(1u << (i % 32)); }

// Looks for free units in part of the table. Returns UNITS if there aren't enough together.
uint32_t FindUnits(uint32_t start, uint32_t end, uint32_t count, uint32_t align) {
  uint32_t i = start, found = 0;
  while (i < end) {
    if (i % 32 == 0 && Unit_used[i / 32] == 0xFFFFFFFF) {
      i += 32;
      found = 0;
    } else if (Bit(Unit_used, i) || (found == 0 && i % align)) {
      i++;
      found = 0;
    } else {
      i++;
      if (++found == count)
        return i - count;
    }
  }
  return UNITS;
}

void *AllocUnits(uint32_t count, uint32_t align) {
  uint32_t first = FindUnits(Next_unit, UNITS, count, align);
  if (first == UNITS)
    first = FindUnits(0, UNITS, count, align);
  if (first == UNITS)
    return nullptr;
  if (align == 1 || first == Next_unit)
    Next_unit = first + count;
  for (uint32_t i = first; i < first + count; i++)
    Set(Unit_used, i);
  Set(Unit_first, first);
  Allocated += count * UNIT;
  return reinterpret_cast<void *>(VM_BASE + first * UNIT);
}

uint32_t CountUnits(uint32_t first) {
  uint32_t end = first + 1;
  while (end < UNITS && Bit(Unit_used, end) && !Bit(Unit_first, end))
    end++;
  return end - first;
}

void FreeUnits(uint32_t first) {
  const uint32_t count = CountUnits(first);
  Clear(Unit_first, first);
  for (uint32_t i = first; i < first + count; i++)
    Clear(Unit_used, i);
  Allocated -= count * UNIT;
  Next_unit = std::min(Next_unit, first);
  for (uint32_t page = first / UNITS_PER_PAGE; page <= (first + count - 1) / UNITS_PER_PAGE; page++) {
    if ((Unit_used[page * UNITS_PER_PAGE / 32] >> (page * UNITS_PER_PAGE % 32) & 0xFFFF) == 0)
      Discard(page);
  }
}

void *AllocSmall(int c) {
  const uint32_t size = SMALL_SIZES[c];
  uint32_t page = Small_first[c];
  if (page == NONE) {
    void *p = AllocUnits(UNITS_PER_PAGE, UNITS_PER_PAGE);
    if (!p)
      return nullptr;
    page = (reinterpret_cast<uint32_t>(p) - VM_BASE) / PAGE;
    *static_cast<SmallPage *>(p) = {0, 0, sizeof(SmallPage), 0};
    Small_class[page] = c + 1;
    Small_next[page] = NONE;
    Small_first[c] = page;
  }
  auto *base = reinterpret_cast<uint8_t *>(VM_BASE + page * PAGE);
  auto *header = reinterpret_cast<SmallPage *>(base);
  uint8_t *p;
  if (header->first_free) {
    p = base + header->first_free;
    header->first_free = *reinterpret_cast<uint16_t *>(p);
  } else {
    p = base + header->fresh;
    header->fresh += size;
  }
  header->used++;
  if (!header->first_free && header->fresh + size > PAGE)
    Small_first[c] = Small_next[page]; // full
  return p;
}

void FreeSmall(uint8_t *p, uint32_t page) {
  const int c = Small_class[page] - 1;
  const uint32_t size = SMALL_SIZES[c];
  auto *base = reinterpret_cast<uint8_t *>(VM_BASE + page * PAGE);
  auto *header = reinterpret_cast<SmallPage *>(base);
  if (!header->first_free && header->fresh + size > PAGE) {
    Small_next[page] = Small_first[c];
    Small_first[c] = page;
  }
  *reinterpret_cast<uint16_t *>(p) = header->first_free;
  header->first_free = p - base;
  if (--header->used == 0) {
    uint16_t *link = &Small_first[c];
    while (*link != page)
      link = &Small_next[*link];
    *link = Small_next[page];
    Small_class[page] = 0;
    FreeUnits(page * UNITS_PER_PAGE);
  }
}

uint32_t BlockSize(void *p) {
  const uint32_t offset = reinterpret_cast<uint32_t>(p) - VM_BASE;
  if (const int c = Small_class[offset / PAGE])
    return SMALL_SIZES[c - 1];
  return CountUnits(offset / UNIT) * UNIT;
}

void CheckProcessor() {
  constexpr uint32_t page = PAGES - COLORS;
  volatile uint32_t &test = Register(VM_BASE + page * PAGE);
  if (test == 0)
    test = 1;
  Assume_dirty = !(vm_table[page] & PTE_DIRTY);
  const uint32_t pte = vm_table[page];
  vm_table[page] = 0;
  Forget(page);
  if (test == 0) { // a new page
    AddFree(PoolIndex(pte));
    Resident--;
  } else {
    vm_table[page] = pte;
    Must_clear_all = true;
  }
  Discard(page);
}

void Init() {
  // Take all memory but the reserve, in one block
#ifndef VM_POOL_LIMIT
#define VM_POOL_LIMIT (MAX_POOL * PAGE) // tests can set less
#endif
  size_t size = VM_POOL_LIMIT;
  void *volatile block; // or the compiler leaves this out, as the block isn't used
  while ((block = malloc(size + RESERVE)) == nullptr)
    size -= 16 * 1024;
  free(block);
  block = malloc(size);
  const uint32_t start = (reinterpret_cast<uint32_t>(block) + COLORS * PAGE - 1) & ~(COLORS * PAGE - 1);
  Pool = reinterpret_cast<uint8_t *>(start);
  Pool_pages = std::min((reinterpret_cast<uint32_t>(block) + size - start) / PAGE, MAX_POOL);

  for (uint32_t c = 0; c < COLORS; c++) {
    Free_first[c] = NONE;
    Hand[c] = c;
  }
  for (uint32_t i = Pool_pages; i-- > 0;)
    AddFree(i);
  std::fill_n(Small_first, NUM_SMALL, NONE);

  // The static tables
  Next_unit = (reinterpret_cast<uint32_t>(__stop_vbss) - VM_BASE + PAGE - 1) / PAGE * UNITS_PER_PAGE;
  for (uint32_t i = 0; i < Next_unit; i++)
    Set(Unit_used, i);
  Set(Unit_first, 0);
  Allocated = Next_unit * UNIT;

  irq_disable_scoped();
  irq_set_handler(EXC_DTLB_MISS_READ, OnMiss, nullptr);
  irq_set_handler(EXC_DTLB_MISS_WRITE, OnMiss, nullptr);
  irq_set_handler(EXC_INITIAL_PAGE_WRITE, OnFirstWrite, nullptr);
  vm_set_vectors();
  Register(0xFF000010) = 4; // forget all translations
  // Flycast looks for translations in the tables of Windows CE before it raises an exception. The processor doesn't use
  // this register itself. Make it find nothing.
  static uint32_t directory[64], no_pages[512];
  std::fill_n(directory, 64, reinterpret_cast<uint32_t>(no_pages));
  Register(0xFF000008) = reinterpret_cast<uint32_t>(directory);
  mmu_init_basic();
  CheckProcessor();
}

uint32_t Taken_pages; // of the end of the pool

// Frees the last pages of the pool. What is in them moves elsewhere.
void TakeBlock(uint32_t count) {
  const uint32_t end = Pool_pages, first = end - count;
  Pool_pages = first;
  Taken_pages = count;
  for (uint32_t c = 0; c < COLORS; c++) {
    Free_first[c] = NONE;
    if (Hand[c] >= first)
      Hand[c] = c;
  }
  if (Store_hint >= first)
    Store_hint = 0;
  Free_count = 0;
  for (uint32_t i = first; i-- > 0;) {
    if (Owner[i] == NONE)
      AddFree(i);
  }

  // Compressed data. Granules that are free there aren't available any more.
  for (uint32_t i = first; i < end; i++) {
    if (Owner[i] == STORE) {
      Store_free_granules -= __builtin_popcount(Store_free[i]);
      Store_pages--;
    }
  }
  const auto used = [&] {
    uint32_t n = 0;
    for (uint32_t i = first; i < end; i++)
      n += Owner[i] == STORE ? GRANULES_PER_PAGE - __builtin_popcount(Store_free[i]) : 0;
    return n;
  };
  for (uint32_t color = 0; Store_free_granules < used(); color = (color + 1) % COLORS)
    AddStorePage(GetPage(color)); // this may compress something else, which takes granules too
  for (uint32_t page = 0; page < PAGES; page++) {
    uint32_t *link = &Copy_first[page];
    for (int32_t left = Copy_size[page]; left > 0; left -= PAYLOAD) {
      if (*link / GRANULES_PER_PAGE >= first) {
        const uint32_t g = TakeGranule();
        GetGranule(g) = GetGranule(*link);
        *link = g;
      }
      link = &GetGranule(*link).next;
    }
  }

  // Pages of the game
  for (uint32_t i = first; i < end; i++) {
    const uint32_t page = Owner[i];
    Owner[i] = NONE;
    Store_free[i] = 0;
    if (page >= STORE)
      continue;
    const uint32_t to = GetPage(page % COLORS);
    memcpy(PoolPage(to), PoolPage(i), PAGE);
    Owner[to] = page;
    Keep[to] = Keep[i];
    Passed[to] = Passed[i];
    Checksums[to] = Checksums[i];
    vm_table[page] = (vm_table[page] & ~PTE_ADDRESS) | (reinterpret_cast<uint32_t>(PoolPage(to)) & PTE_ADDRESS);
    Forget(page);
  }
}

// Static objects use operator new before main() runs
bool Ready;
void EnsureReady() {
  if (!Ready) {
    Ready = true;
    Init();
  }
}
__attribute__((constructor(101))) void InitEarly() { EnsureReady(); }

} // namespace

void *VM_Malloc(size_t size) {
  EnsureReady();
  irq_disable_scoped();
  if (size > MAX_SMALL)
    return AllocUnits((size + UNIT - 1) / UNIT, 1);
  int c = 0;
  while (c < NUM_SMALL && SMALL_SIZES[c] < size)
    c++;
  return c < NUM_SMALL ? AllocSmall(c) : AllocUnits((size + UNIT - 1) / UNIT, 1);
}

void VM_Free(void *p) {
  const uint32_t offset = reinterpret_cast<uint32_t>(p) - VM_BASE;
  irq_disable_scoped();
  if (Small_class[offset / PAGE]) {
    FreeSmall(static_cast<uint8_t *>(p), offset / PAGE);
  } else {
    if (offset % UNIT || !Bit(Unit_first, offset / UNIT))
      Fail("freed something which was not allocated");
    FreeUnits(offset / UNIT);
  }
}

void *VM_Realloc(void *p, size_t size) {
  const size_t old = BlockSize(p);
  if (size <= old && size >= old / 2)
    return p;
  void *moved = VM_Malloc(size);
  if (moved) {
    memcpy(moved, p, std::min(old, size));
    VM_Free(p);
  }
  return moved;
}

void *VM_TakeBlock(size_t size) {
  EnsureReady();
  irq_disable_scoped();
  const uint32_t count = (size + PAGE - 1) / PAGE;
  if (Taken_pages || count == 0 || count > Pool_pages / 4)
    return nullptr;
  TakeBlock(count);
  return PoolPage(Pool_pages);
}

bool VM_ReturnBlock(void *block) {
  irq_disable_scoped();
  if (!Taken_pages || block != PoolPage(Pool_pages))
    return false;
  const uint32_t first = Pool_pages;
  Pool_pages += Taken_pages;
  Taken_pages = 0;
  for (uint32_t i = first; i < Pool_pages; i++)
    AddFree(i);
  return true;
}

char *VM_Strdup(const char *s) {
  const size_t size = strlen(s) + 1;
  auto *p = static_cast<char *>(VM_Malloc(size));
  if (p)
    memcpy(p, s, size);
  return p;
}

VM_Stats VM_GetStats() {
  uint32_t copies = 0;
  for (uint32_t i = 0; i < PAGES; i++)
    copies += Copy_size[i] != 0;
  return {Pool_pages * 4, Allocated / 1024, Resident * 4, Store_pages * 4, copies * 4,
          Loads,          Stores,           Load_us,      Store_us,        Longest_us};
}

uint32_t VM_ResidentKB() { return Resident * 4; }

// Memory from malloc() is the console's own, unless that has run out. Either kind can be passed to free().
extern "C" {
void *__real_malloc(size_t size);
void *__real_realloc(void *p, size_t size);
void __real_free(void *p);

void __real_mmu_set_sq_addr(void *address);

// Flycast would go on sending the store queues to where they went before, such as polygons to a texture
void __wrap_mmu_set_sq_addr(void *address) {
  if (!Must_clear_all) {
    __real_mmu_set_sq_addr(address);
    return;
  }
  irq_disable_scoped();
  const uint32_t before = Register(0xF7003E00);
  __real_mmu_set_sq_addr(address);
  if (Register(0xF7003E00) != before)
    ClearAll();
}

void *__real_mm_sbrk(ptrdiff_t increment);

// KallistiOS's own writes a message to the serial port when there is no more, which takes 6 ms, and that happens all the time
void *__wrap_mm_sbrk(ptrdiff_t increment) {
  const auto end = reinterpret_cast<uintptr_t>(__real_mm_sbrk(0));
  if (increment > 0 && end + increment + 4 >= _arch_mem_top - THD_KERNEL_STACK_SIZE) {
    errno = ENOMEM;
    return reinterpret_cast<void *>(-1);
  }
  return __real_mm_sbrk(increment);
}

void *__wrap_malloc(size_t size) {
  void *p = __real_malloc(size);
  return p || !Pool ? p : VM_Malloc(size);
}

void *__wrap_realloc(void *p, size_t size) {
  if (VM_Contains(p))
    return VM_Realloc(p, size);
  if (!p)
    return __wrap_malloc(size);
  void *grown = __real_realloc(p, size);
  if (!grown && size > 0 && Pool) {
    grown = VM_Malloc(size);
    if (grown) {
      memcpy(grown, p, std::min(malloc_usable_size(p), size));
      __real_free(p);
    }
  }
  return grown;
}

void __wrap_free(void *p) {
  if (VM_Contains(p))
    VM_Free(p);
  else
    __real_free(p);
}
}

void *operator new(size_t size) {
  void *p = VM_Malloc(size);
  if (!p)
    Fail("out of virtual memory");
  return p;
}
void *operator new[](size_t size) { return operator new(size); }
void *operator new(size_t size, const std::nothrow_t &) noexcept { return VM_Malloc(size); }
void *operator new[](size_t size, const std::nothrow_t &) noexcept { return VM_Malloc(size); }
void operator delete(void *p) noexcept { __wrap_free(p); }
void operator delete[](void *p) noexcept { __wrap_free(p); }
void operator delete(void *p, size_t) noexcept { __wrap_free(p); }
void operator delete[](void *p, size_t) noexcept { __wrap_free(p); }
