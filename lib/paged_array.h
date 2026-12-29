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


// A large array which only takes up memory for the parts that have been reserved. The rest reads as zeroes.
// INIT sets those elements which have not been used yet to something other than zeroes.
// Used on systems with little memory for tables whose limits are far above what most levels need.

#pragma once

#ifdef __DREAMCAST__
#include <cstring>

#include "mem.h"
#include "pserror.h"

template <typename T, int SIZE, int PAGE_SHIFT = 6, void (*INIT)(T &) = nullptr> class paged_array {
  static constexpr int PAGE_SIZE = 1 << PAGE_SHIFT;

public:
  T &operator[](int i) {
    if (i < 0) // code takes the address of "no object", without using it
      return Unreserved();
    T *page = pages[i >> PAGE_SHIFT];
    return page ? page[i & (PAGE_SIZE - 1)] : Unreserved();
  }

  // Must be called before writing to an element
  void Reserve(int i) {
    if (i < 0 || i >= SIZE)
      Error("Table with %d entries is full", SIZE);
    T *&page = pages[i >> PAGE_SHIFT];
    if (page)
      return;
    page = static_cast<T *>(mem_malloc(PAGE_SIZE * sizeof(T)));
    if (!page)
      Error("Out of memory");
    memset(static_cast<void *>(page), 0, PAGE_SIZE * sizeof(T));
    if constexpr (INIT != nullptr) {
      for (int j = 0; j < PAGE_SIZE; j++)
        INIT(page[j]);
    }
  }

  bool Reserved(int i) const { return pages[i >> PAGE_SHIFT] != nullptr; }

  // The index of an element which has been reserved, or -1
  int IndexOf(const T *element) const {
    for (int i = 0; i < static_cast<int>(sizeof(pages) / sizeof(*pages)); i++) {
      if (pages[i] && element >= pages[i] && element < pages[i] + PAGE_SIZE)
        return i * PAGE_SIZE + static_cast<int>(element - pages[i]);
    }
    return -1;
  }

private:
  // Shared by all elements that aren't reserved. Loops over whole tables read it very often, so it isn't cleared again.
  // Those may only store what an unused element has anyway.
  static T &Unreserved() {
    static T *blank = nullptr;
    if (!blank) {
      alignas(T) static unsigned char memory[sizeof(T)];
      blank = reinterpret_cast<T *>(memory);
      if constexpr (INIT != nullptr)
        INIT(*blank);
    }
    return *blank;
  }

  T *pages[(SIZE + PAGE_SIZE - 1) / PAGE_SIZE] = {};
};

// The index of an element of a table that may or may not be paged
template <typename T, int SIZE, int PAGE_SHIFT, void (*INIT)(T &)>
int TableIndex(const paged_array<T, SIZE, PAGE_SHIFT, INIT> &table, const T *element) {
  return table.IndexOf(element);
}
template <typename T, int SIZE, int PAGE_SHIFT, void (*INIT)(T &)>
int operator-(const T *element, const paged_array<T, SIZE, PAGE_SHIFT, INIT> &table) {
  return table.IndexOf(element);
}
#endif // __DREAMCAST__

template <typename T> int TableIndex(const T *table, const T *element) { return static_cast<int>(element - table); }
