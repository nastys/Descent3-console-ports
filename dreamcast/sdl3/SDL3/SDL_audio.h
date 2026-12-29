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

// See SDL.h

#pragma once

#include <cstdint>

using SDL_AudioDeviceID = uint32_t;
enum SDL_AudioFormat { SDL_AUDIO_U8 = 0x0008, SDL_AUDIO_S16LE = 0x8010, SDL_AUDIO_S16 = SDL_AUDIO_S16LE };
struct SDL_AudioSpec {
  SDL_AudioFormat format;
  int channels;
  int freq;
};
struct SDL_AudioStream;
using SDL_AudioStreamCallback = void (*)(void *userdata, SDL_AudioStream *stream, int additional_amount,
                                         int total_amount);
#define SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ((SDL_AudioDeviceID)0xFFFFFFFFu)

SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID device, const SDL_AudioSpec *spec,
                                           SDL_AudioStreamCallback callback, void *userdata);
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream);
void SDL_CloseAudioDevice(SDL_AudioDeviceID device);
bool SDL_ResumeAudioDevice(SDL_AudioDeviceID device);
bool SDL_PauseAudioDevice(SDL_AudioDeviceID device);
bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *buf, int len);
bool SDL_SetAudioStreamGain(SDL_AudioStream *stream, float gain);
