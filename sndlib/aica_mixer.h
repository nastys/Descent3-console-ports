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

// Plays sound effects on the channels of the Dreamcast's sound chip. The samples are kept as ADPCM in its 2 MB of
// memory, so they take no main memory.
// Streams (music, speech) still go through the software mixer.

#pragma once

#include "cfile.h"
#include "ssl_lib.h"

class sound_buffer_info;

constexpr int AICA_SOUND_CHANNELS = 48; // of 64. Streams need up to four.

// Call once the sound chip has been started. Until then no sounds load.
bool aica_Init(llsSystem *sound_system);

// Reads PCM samples from a file, converts them and puts them in sound memory. If that is full then sounds which
// haven't been played for the longest are removed, unless aica_SetEviction() turned that off.
bool aica_LoadSound(CFILE *file, int num_bytes, int bits_per_sample, float volume, sound_file_info *sound);
void aica_FreeSound(sound_file_info *sound);

// Turned off while a level loads. It would only replace some sounds by others that are no more likely to be needed.
void aica_SetEviction(bool allowed);

// Makes the channel for a mixer slot do what the slot says. The mixer calls this regularly, from the audio thread.
// Returns false if the slot is a stream, which the caller has to mix.
bool aica_UpdateSlot(int slot, sound_buffer_info *buf);
