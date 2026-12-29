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

#include "aica_mixer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <dc/g2bus.h>
#include <dc/sound/aica_comm.h>
#include <dc/sound/sfxmgr.h>
#include <dc/sound/sound.h>
#include <dc/spu.h>
#include <kos/mutex.h>
#include <kos/timer.h>

#include "log.h"
#include "mixer.h"

namespace {

constexpr int GAME_RATE = 22050;
constexpr int MAX_LENGTH = 65532;             // in samples; the chip's registers for this have 16 bits
constexpr size_t STREAM_RESERVE = 36 * 1024;  // left free for the streams of movies

// Bits of a channel's first register
constexpr uint32_t LOOP_BIT = 0x0200;
constexpr uint32_t KEY_EXECUTE_BIT = 0x8000;

struct Channel {
  int hw = -1; // number of the channel on the chip
  int uid = -1;
  bool active = false;
  bool paused = false;
  bool looping = false;
  const sound_file_info *file = nullptr;
  uint64_t start_time = 0; // when it was at start_sample
  int start_sample = 0;
  int loop_start = 0, loop_end = 0;
  int volume = 0, pan = 0;
};

Channel Channels[AICA_SOUND_CHANNELS];
llsSystem *Sound_lib = nullptr; // null until initialized
bool Allow_eviction = true;
mutex_t Aica_mutex = RECURSIVE_MUTEX_INITIALIZER; // guards the above, and which sounds have memory

struct AicaLock {
  AicaLock() { mutex_lock(&Aica_mutex); }
  ~AicaLock() { mutex_unlock(&Aica_mutex); }
};

void SendCommand(const Channel &c, uint32_t command, const aica_channel_t &settings = {}) {
  AICA_CMDSTR_CHANNEL(tmp, cmd, chan);
  *chan = settings;
  chan->cmd = command;
  cmd->cmd = AICA_CMD_CHAN;
  cmd->timestamp = 0;
  cmd->size = AICA_CMDSTR_CHANNEL_SIZE;
  cmd->cmd_id = c.hw;
  snd_sh4_to_aica(tmp, cmd->size);
}

// The chip has a volume, and turns one side down for panning, in 16 steps of 3 dB.
void SetVolume(Channel &c, const play_information *info) {
  const float left = std::clamp(info->left_volume, 0.0f, 1.0f), right = std::clamp(info->right_volume, 0.0f, 1.0f);
  const float loud = std::max(left, right), quiet = std::min(left, right);
  c.volume = static_cast<int>(loud * 255.0f + 0.5f);
  int steps = 0;
  if (loud > 0.0f)
    steps = quiet > 0.0f ? std::min(static_cast<int>(-20.0f / 3.0f * log10f(quiet / loud) + 0.5f), 15) : 15;
  c.pan = left > right ? 0x7f - steps * 8 : 0x80 + steps * 8;
  if (steps == 0)
    c.pan = 0x80;
}

// To the rate the chip plays a sound at, which is lower for those that were too long
int ToChip(const sound_file_info *file, int sample) {
  return static_cast<int64_t>(sample) * file->aica_length / std::max(file->np_sample_length, 1);
}

int ChipRate(const sound_file_info *file) { return ToChip(file, GAME_RATE); }

// Position in the original sound
int Position(const Channel &c) {
  int pos = c.start_sample;
  if (!c.paused)
    pos += static_cast<int>((timer_ms_gettime64() - c.start_time) * GAME_RATE / 1000);
  if (c.looping && pos > c.loop_end)
    pos = c.loop_start + (pos - c.loop_start) % (c.loop_end - c.loop_start);
  return pos;
}

void Stop(Channel &c) {
  if (c.active)
    SendCommand(c, AICA_CH_CMD_STOP);
  c.active = false;
  c.file = nullptr;
}

void Start(Channel &c, const sound_buffer_info *buf, sound_file_info *file) {
  const sound_info &sound = Sounds[buf->m_sound_index];
  play_information *info = buf->play_info;
  const int last = file->np_sample_length - 1;

  c.loop_start = std::clamp(sound.loop_start, 0, last);
  c.loop_end = std::clamp(sound.loop_end, 0, last);
  c.looping = (buf->m_status & SSF_PLAY_LOOPING) && c.loop_end > c.loop_start;
  // Decoding can only start anywhere because the decoder adapts within a few samples
  c.start_sample = c.looping ? 0 : std::clamp(info->m_samples_played, 0, last);
  const int skip = ToChip(file, c.start_sample) & ~63; // whole units of 32 bytes
  c.uid = buf->m_unique_id;
  c.file = file;
  c.paused = false;
  c.active = true;
  c.start_time = timer_ms_gettime64();
  file->aica_last_use = static_cast<uint32_t>(c.start_time);
  SetVolume(c, info);

  aica_channel_t chan = {};
  chan.base = file->aica_address + skip / 2;
  chan.type = AICA_SM_ADPCM;
  chan.length = file->aica_length - skip;
  chan.loop = c.looping;
  chan.loopstart = c.looping ? ToChip(file, c.loop_start) : 0;
  chan.loopend = c.looping ? ToChip(file, c.loop_end) : chan.length;
  chan.freq = ChipRate(file);
  chan.vol = c.volume;
  chan.pan = c.pan;
  SendCommand(c, AICA_CH_CMD_START, chan);
}

// Lets a looping sound play to its end instead
void EndLoop(Channel &c) {
  c.start_sample = Position(c);
  c.start_time = timer_ms_gettime64();
  c.looping = false;
  // There is no command for this
  const uint32_t regs = MEM_AREA_P2_BASE + 0x00700000 + 0x80 * c.hw;
  g2_write_32(regs + 12, c.file->aica_length);
  g2_write_32(regs, g2_read_32(regs) & ~(LOOP_BIT | KEY_EXECUTE_BIT));
}

// The chip can't pause, but its lowest rate is 172 Hz, at which a sound hardly moves
void Pause(Channel &c, bool pause) {
  if (pause) {
    c.start_sample = Position(c);
    c.paused = true;
  } else {
    c.start_time = timer_ms_gettime64();
    c.paused = false;
  }
  aica_channel_t chan = {};
  chan.freq = pause ? 1 : ChipRate(c.file);
  chan.vol = pause ? 0 : c.volume;
  SendCommand(c, AICA_CH_CMD_UPDATE | AICA_CH_UPDATE_SET_FREQ | AICA_CH_UPDATE_SET_VOL, chan);
}

bool IsPlaying(const sound_file_info *file) {
  return std::any_of(std::begin(Channels), std::end(Channels),
                     [file](const Channel &c) { return c.active && c.file == file; });
}

uint32_t Allocate(size_t size) {
  AicaLock lock;
  for (;;) {
    // snd_mem_available() counts blocks in use too, so try
    if (const uint32_t address = snd_mem_malloc(size + STREAM_RESERVE)) {
      snd_mem_free(address);
      return snd_mem_malloc(size);
    }
    sound_file_info *oldest = nullptr;
    if (Allow_eviction) {
      for (auto &f : SoundFiles) {
        if (f.aica_address && !IsPlaying(&f) &&
            (!oldest || static_cast<int32_t>(f.aica_last_use - oldest->aica_last_use) < 0))
          oldest = &f;
      }
    }
    if (!oldest)
      return 0;
    aica_FreeSound(oldest);
  }
}

// Yamaha ADPCM, as in KallistiOS's wav2adpcm, which is based on the public domain
// https://github.com/superctr/adpcm/blob/master/ymz_codec.c
class Encoder {
  int m_step = 127;
  int m_history = 0;

public:
  int Encode(int sample) {
    static const int step_table[8] = {230, 230, 230, 230, 307, 409, 512, 614};
    const int diff = (sample & -8) - m_history;
    const int code = std::min((abs(diff) << 2) / m_step, 7);
    const int change = std::min(((1 + (code << 1)) * m_step) >> 3, 32767);
    m_history = std::clamp(diff < 0 ? m_history - change : m_history + change, -32768, 32767);
    m_step = std::clamp((step_table[code] * m_step) >> 8, 127, 24576);
    return diff < 0 ? code | 8 : code;
  }
};

// Encodes samples and sends them to sound memory in blocks
class Uploader {
  alignas(32) uint8_t m_buffer[1024];
  uint32_t m_address;
  int m_count = 0; // samples in the buffer
  Encoder m_encoder;

public:
  explicit Uploader(uint32_t address) : m_address(address) {}
  void Add(int sample) {
    const int code = m_encoder.Encode(sample);
    uint8_t &b = m_buffer[m_count / 2];
    b = (m_count & 1) ? b | (code << 4) : code; // low half first
    if (++m_count == static_cast<int>(sizeof(m_buffer)) * 2)
      Flush();
  }
  void Flush() {
    for (; m_count & 63; m_count++) { // transfers are in units of 32 bytes
      if (!(m_count & 1))
        m_buffer[m_count / 2] = 0;
    }
    if (m_count)
      spu_memload_sq(m_address, m_buffer, m_count / 2);
    m_address += m_count / 2;
    m_count = 0;
  }
};

} // namespace

bool aica_Init(llsSystem *sound_system) {
  AicaLock lock;
  for (auto &c : Channels) {
    if (c.hw < 0)
      c.hw = snd_sfx_chn_alloc();
    if (c.hw < 0)
      return false;
  }
  Sound_lib = sound_system;
  return true;
}

bool aica_LoadSound(CFILE *file, int num_bytes, int bits_per_sample, float volume, sound_file_info *sound) {
  const int bytes_per_sample = bits_per_sample / 8;
  const int length = num_bytes / bytes_per_sample;
  sound->sample_length = sound->np_sample_length = length;
  if (!Sound_lib || length <= 0)
    return false;

  const int chip_length = std::min(length, MAX_LENGTH);
  const uint32_t address = Allocate((chip_length / 2 + 32) & ~31);
  if (!address) {
    LOG_DEBUG.printf("No sound memory for %s (%d samples)", sound->name, length);
    return false;
  }

  Uploader uploader(address);
  int written = 0;
  // Sounds which are too long are averaged down to a lower rate
  const float ratio = static_cast<float>(length) / chip_length;
  float room = ratio, sum = 0.0f;
  for (int done = 0; done < length;) {
    int16_t in[512];
    const int count = std::min<int>(length - done, sizeof(in) / sizeof(in[0]));
    cf_ReadBytes(reinterpret_cast<uint8_t *>(in), count * bytes_per_sample, file);
    if (bytes_per_sample == 1) {
      const uint8_t *in8 = reinterpret_cast<uint8_t *>(in);
      for (int i = count - 1; i >= 0; i--)
        in[i] = (in8[i] - 128) * 256;
    }
    for (int i = 0; i < count; i++) {
      const float sample = in[i] * volume;
      if (length == chip_length) {
        uploader.Add(static_cast<int>(sample));
        continue;
      }
      if (room > 1.0f) {
        sum += sample;
        room -= 1.0f;
      } else if (written < chip_length) {
        uploader.Add(static_cast<int>((sum + sample * room) / ratio));
        written++;
        sum = sample * (1.0f - room);
        room = ratio - (1.0f - room);
      }
    }
    done += count;
  }
  uploader.Flush();

  AicaLock lock;
  sound->aica_length = chip_length;
  sound->aica_last_use = static_cast<uint32_t>(timer_ms_gettime64());
  sound->aica_address = address;
  return true;
}

void aica_FreeSound(sound_file_info *sound) {
  AicaLock lock;
  if (!sound->aica_address)
    return;
  for (auto &c : Channels) {
    if (c.active && c.file == sound)
      Stop(c);
  }
  snd_mem_free(sound->aica_address);
  sound->aica_address = 0;
}

void aica_SetEviction(bool allowed) {
  AicaLock lock;
  Allow_eviction = allowed;
}

bool aica_UpdateSlot(int slot, sound_buffer_info *buf) {
  AicaLock lock;
  if (!Sound_lib || slot >= AICA_SOUND_CHANNELS)
    return !(buf->m_status & SSF_PLAY_STREAMING);
  Channel &c = Channels[slot];
  const int status = buf->m_status;
  const bool stream = status & SSF_PLAY_STREAMING;
  const bool wanted = status != SSF_UNUSED && !stream;

  if (c.active && (!wanted || c.uid != buf->m_unique_id))
    Stop(c);
  if (!wanted)
    return !stream;

  const bool paused = status & SSF_PAUSED;
  if (!c.active) {
    if (paused)
      return true;
    sound_file_info *file = &SoundFiles[Sounds[buf->m_sound_index].sample_index];
    if (!file->aica_address) {
      Sound_lib->StopSound(buf->m_unique_id);
      return true;
    }
    Start(c, buf, file);
    return true;
  }

  if (paused != c.paused)
    Pause(c, paused);
  if (paused)
    return true;
  if (c.looping && !(status & SSF_PLAY_LOOPING))
    EndLoop(c);

  const int position = Position(c);
  buf->play_info->m_samples_played = position;
  if (!c.looping && position >= c.file->np_sample_length) {
    Stop(c);
    Sound_lib->StopSound(buf->m_unique_id);
    return true;
  }

  const int old_volume = c.volume, old_pan = c.pan;
  SetVolume(c, buf->play_info);
  if (c.volume != old_volume || c.pan != old_pan) {
    aica_channel_t chan = {};
    chan.vol = c.volume;
    chan.pan = c.pan;
    SendCommand(c, AICA_CH_CMD_UPDATE | AICA_CH_UPDATE_SET_VOL | AICA_CH_UPDATE_SET_PAN, chan);
  }
  return true;
}
