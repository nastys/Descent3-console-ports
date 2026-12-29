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
// How modules with game modes get at the tables of the main program. Elsewhere these are pointers to the first element.
// On systems where the tables are paged, they behave like one.

#pragma once

#include "bitmap.h"
#include "gametexture.h"
#include "object_external.h"
#include "object_external_struct.h"
#include "objinfo.h"
#include "polymodel_external.h"

#ifdef __DREAMCAST__
#include "paged_array.h"

template <typename T, typename ARRAY> class paged_pointer {
public:
  paged_pointer() = default;
  paged_pointer(ARRAY *a) : array(a) {}
  T &operator[](int i) const { return (*array)[i]; }
  friend int operator-(const T *element, const paged_pointer &table) { return table.array->IndexOf(element); }

private:
  ARRAY *array = nullptr;
};

using object_array = paged_array<object, MAX_OBJECTS, 4, InitUnusedObject>;
using object_info_array = decltype(Object_info);
using texture_array = decltype(GameTextures);
using poly_model_array = paged_array<poly_model, MAX_POLY_MODELS>;

using object_table = paged_pointer<object, object_array>;
using object_info_table = paged_pointer<object_info, object_info_array>;
using texture_table = paged_pointer<texture, texture_array>;
using poly_model_table = paged_pointer<poly_model, poly_model_array>;
#else
using object_table = object *;
using object_info_table = object_info *;
using texture_table = texture *;
using poly_model_table = poly_model *;
using object_array = object;
using object_info_array = object_info;
using texture_array = texture;
using poly_model_array = poly_model;
#endif
