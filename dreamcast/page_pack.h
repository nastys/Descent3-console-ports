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

// Compression of single pages of memory, for virtual_memory.cpp. Like deflate it looks for repetitions and gives common
// bytes short codes, but it's made for pieces of this size, and several times as fast as zlib.

#include <cstdint>

constexpr uint32_t PACK_PAGE = 4096;

// The compressed data must be aligned to 2 bytes. Returns the size of the result, or 0 if that would be more than "room" bytes.
uint32_t PackPage(const uint8_t *page, uint8_t *out, uint32_t room);

// It reads a few bytes past the end of "in". Returns false if the data is damaged.
bool UnpackPage(const uint8_t *in, uint32_t size, uint8_t *page);

// The same with whole bytes instead of codes. The result takes about a third more space, but a page is read back several
// times as fast. This is for pages that come and go all the time.
uint32_t PackPageFast(const uint8_t *page, uint8_t *out, uint32_t room);
bool UnpackPageFast(const uint8_t *in, uint32_t size, uint8_t *page);
