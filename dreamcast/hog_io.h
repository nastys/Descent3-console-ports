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

#include <cstddef>
#include <cstdio>

#include <kos/fs.h>

// Opens a HOG file for reading, in a way that suits a slow disc drive: reads are done in large blocks which all users
// of the file share, and the first bytes of every file inside come from "<hog>.idx" if there is one (see hog_index.py).
FILE *DC_OpenHog(const char *path);

// Frees the contents of the .idx files. Call this once the game has read the headers of all its data.
void DC_FreeHogIndexes();

// Opens any other file for reading. Use this rather than fopen() for files on the disc.
FILE *DC_OpenFile(const char *path);

// A file which a thread reads ahead of its use, for movies. The disc drive can take a while to find its place.
struct DC_ReadAhead;
DC_ReadAhead *DC_OpenReadAhead(const char *path);
void DC_CloseReadAhead(DC_ReadAhead *file);
// Waits until there is enough. Returns false if the file ends first.
bool DC_ReadAheadRead(DC_ReadAhead *file, void *dest, size_t size);

// As fs_open() etc., for files to be read with DC_Read(). After an error these open the file again and keep trying for a
// while: a drive or its replacement can fail for a moment, and the game can't go on without its data.
file_t DC_Open(const char *path);
void DC_Close(file_t fd);
bool DC_Seek(file_t fd, uint32_t pos);

struct DC_DiscErrors {
  int files;      // that were opened
  int count;      // attempts that failed
  int lost;       // reads that were given up
  int last_errno;
  int stuck;      // times KallistiOS had to be freed from a transfer that had already ended
};
extern DC_DiscErrors DC_Disc_errors;

// Reads all of the bytes, or returns false. KallistiOS streams from the disc when the destination is aligned, and then
// reads of less than 32 bytes can wait forever, for example at the end of a file. This avoids those.
bool DC_Read(file_t fd, void *dest, size_t size);
