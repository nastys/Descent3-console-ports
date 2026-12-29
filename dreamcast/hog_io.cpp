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


#include "hog_io.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <dc/cdrom.h>
#include <kos/fs.h>
#include <kos/cond.h>
#include <kos/mutex.h>
#include <kos/thread.h>

#include "pserror.h"
#include "virtual_memory.h"

DC_DiscErrors DC_Disc_errors;

// What is known about the open files, so that they can be opened again. After some errors KallistiOS refuses to use the
// handles it has given out until then, even if the disc is fine.
struct OpenFile {
  std::string path;
  uint32_t size = 0, pos = 0;
};
static OpenFile Files[FD_SETSIZE]; // each entry is only used by whoever has the file

constexpr int ATTEMPTS = 25;          // for about 10 seconds
constexpr unsigned RETRY_AFTER = 400; // milliseconds

file_t DC_Open(const char *path) {
  file_t fd = fs_open(path, O_RDONLY);
  // The drive isn't ready after an error. If no file has been read yet, there may just be no disc.
  for (int i = 0; fd == FILEHND_INVALID && (errno == ENODEV || errno == EIO) && DC_Disc_errors.files && i < ATTEMPTS; i++) {
    DC_Disc_errors.count++;
    thd_sleep(RETRY_AFTER);
    fd = fs_open(path, O_RDONLY);
  }
  if (fd != FILEHND_INVALID) {
    Files[fd].path = path;
    Files[fd].size = fs_total(fd);
    Files[fd].pos = 0;
    DC_Disc_errors.files++;
  }
  return fd;
}

void DC_Close(file_t fd) {
  Files[fd].path.clear();
  fs_close(fd);
}

bool DC_Seek(file_t fd, uint32_t pos) {
  Files[fd].pos = std::min(pos, Files[fd].size);
  return fs_seek(fd, Files[fd].pos, SEEK_SET) >= 0 || !Files[fd].path.empty(); // ReadPart() opens it again
}

static ssize_t TryToReadPart(file_t fd, uint8_t *dest, size_t size) {
  const uint32_t pos = Files[fd].pos;
  if (size >= 32 && pos % 32 == 0)
    return fs_read(fd, dest, size & ~31);
  // Moving away and back ends the streaming. Then stay within a sector, so that it isn't started again.
  fs_seek(fd, pos ? pos - 1 : 1, SEEK_SET);
  fs_seek(fd, pos, SEEK_SET);
  return fs_read(fd, dest, std::min<size_t>(size, 2048 - pos % 2048));
}

// Returns how many bytes were read, which can be fewer than asked for, or a number below 1 if there are no more
static ssize_t ReadPart(file_t fd, uint8_t *dest, size_t size) {
  OpenFile &file = Files[fd];
  if (file.pos >= file.size)
    return 0;
  ssize_t n = TryToReadPart(fd, dest, size);
  for (int i = 0; n <= 0 && i < ATTEMPTS; i++) {
    DC_Disc_errors.count++;
    DC_Disc_errors.last_errno = errno;
    if (i > 0)
      thd_sleep(RETRY_AFTER);
    // The new handle takes the number of the old one
    const file_t again = fs_open(file.path.c_str(), O_RDONLY);
    if (again == FILEHND_INVALID)
      continue;
    fs_dup2(again, fd);
    fs_close(again);
    if (fs_seek(fd, file.pos, SEEK_SET) >= 0)
      n = TryToReadPart(fd, dest, size);
  }
  if (n > 0) {
    file.pos += n;
    return n;
  }
  DC_Disc_errors.lost++;
  // The game would freeze like this again for each piece of the music. Other threads can't take the screen from it.
  if (strcmp(thd_get_label(thd_get_current()), "game") == 0)
    Error("Can't read %s", file.path.c_str());
  return n;
}

bool DC_Read(file_t fd, void *dest, size_t size) {
  auto *p = static_cast<uint8_t *>(dest);
  if (VM_Contains(dest)) { // the disc drive writes to memory directly
    alignas(32) static uint8_t buffer[8 * 1024];
    static mutex_t mutex = MUTEX_INITIALIZER;
    mutex_lock(&mutex);
    while (size) {
      const ssize_t n = ReadPart(fd, buffer, std::min(size, sizeof(buffer)));
      if (n <= 0)
        break;
      memcpy(p, buffer, n);
      p += n;
      size -= n;
    }
    mutex_unlock(&mutex);
    return size == 0;
  }
  while (size) {
    const ssize_t n = ReadPart(fd, p, size);
    if (n <= 0)
      return false;
    p += n;
    size -= n;
  }
  return true;
}

namespace {

constexpr uint32_t INDEX_MAGIC = 0x58444948; // "HIDX"

struct Hog {
  std::string path;
  file_t fd = FILEHND_INVALID;
  uint32_t size = 0;
  // From the .idx file: where each file starts, how much of it is known, and those bytes
  std::vector<uint32_t> offsets;
  std::vector<uint8_t> known;
  std::vector<uint8_t> heads;
  uint32_t head_size = 0;
  // Also from there: whole files, compressed
  struct Packed {
    uint32_t offset, size;        // in the HOG
    std::vector<uint32_t> chunks; // where each starts in the data, and the end
    std::vector<uint8_t> data;
  };
  std::vector<Packed> packed;
};

struct Stream {
  Hog *hog;
  uint32_t pos;
};

constexpr uint32_t BLOCK_SIZE = 16 * 1024;
constexpr int NUM_BLOCKS = 4;

struct Block {
  Hog *hog = nullptr;
  uint32_t start = 0;
  uint32_t length = 0;
  uint32_t last_used = 0;
};

mutex_t Lock = MUTEX_INITIALIZER; // sound is streamed from another thread
std::vector<Hog *> Hogs;
Block Blocks[NUM_BLOCKS];
alignas(32) uint8_t Block_data[NUM_BLOCKS][BLOCK_SIZE];
uint32_t Use_counter = 0;

// The last unpacked chunks of compressed files. Only there while an index is.
constexpr uint32_t CHUNK_SIZE = 32 * 1024; // as in hog_index.py
constexpr int NUM_CHUNKS = 3;
struct Chunk {
  uint32_t last_used = 0;
  const Hog::Packed *file = nullptr;
  uint32_t number = 0;
  std::vector<uint8_t> data;
} Chunks[NUM_CHUNKS];

bool LoadPacked(Hog *hog, file_t fd) {
  uint32_t count;
  if (!DC_Read(fd, &count, sizeof(count)) || count > 8)
    return false;
  hog->packed.resize(count);
  for (Hog::Packed &file : hog->packed) {
    uint32_t header[2];
    if (!DC_Read(fd, header, sizeof(header)) || header[1] > hog->size)
      return false;
    file.offset = header[0];
    file.size = header[1];
    file.chunks.resize((file.size + CHUNK_SIZE - 1) / CHUNK_SIZE + 1);
    if (!DC_Read(fd, file.chunks.data(), file.chunks.size() * sizeof(uint32_t)) || file.chunks.back() > fs_total(fd))
      return false;
    file.data.resize(file.chunks.back());
    if (!DC_Read(fd, file.data.data(), file.data.size()))
      return false;
  }
  return true;
}

// Unpacks the format hog_index.py writes, which is like LZ4's: literals and then a match, over and over. The upper half
// of the first byte is the number of literals and the lower half that of matching bytes less 4. If a half is 15, bytes
// to add to it follow, up to one which isn't 255. A distance of 2 bytes comes before each match. The last has none.
bool Unpack(const uint8_t *in, const uint8_t *in_end, uint8_t *const out, size_t size) {
  size_t done = 0;
  const auto read_length = [&](size_t n) {
    if (n == 15) {
      uint8_t more;
      do {
        more = in < in_end ? *in++ : 0;
        n += more;
      } while (more == 255);
    }
    return n;
  };
  while (in < in_end) {
    const uint8_t lengths = *in++;
    const size_t literals = read_length(lengths >> 4);
    if (literals > static_cast<size_t>(in_end - in) || literals > size - done)
      return false;
    memcpy(out + done, in, literals);
    in += literals;
    done += literals;
    if (in == in_end)
      break;
    if (in_end - in < 2)
      return false;
    const size_t distance = in[0] | in[1] << 8;
    in += 2;
    size_t length = read_length(lengths & 15) + 4;
    if (distance == 0 || distance > done || length > size - done)
      return false;
    // What has been copied can be part of the match, and each round makes twice as much of it
    const size_t from = done - distance;
    while (length) {
      const size_t n = std::min(length, done - from);
      memcpy(out + done, out + from, n);
      done += n;
      length -= n;
    }
  }
  return done == size;
}

// Reads from a compressed file. Returns 0 if there is none at this position.
size_t ReadPacked(const Hog *hog, uint32_t pos, uint8_t *dest, size_t size) {
  for (const Hog::Packed &file : hog->packed) {
    if (pos < file.offset || pos - file.offset >= file.size)
      continue;
    const uint32_t from = pos - file.offset, number = from / CHUNK_SIZE;
    Chunk *chunk = &Chunks[0];
    for (Chunk &c : Chunks) {
      if (c.file == &file && c.number == number) {
        chunk = &c;
        break;
      }
      if (c.last_used < chunk->last_used)
        chunk = &c;
    }
    if (chunk->file != &file || chunk->number != number) {
      chunk->file = nullptr;
      chunk->data.resize(std::min(CHUNK_SIZE, file.size - number * CHUNK_SIZE));
      const uint32_t start = file.chunks[number], end = file.chunks[number + 1];
      if (start > end || end > file.data.size() ||
          !Unpack(&file.data[start], file.data.data() + end, chunk->data.data(), chunk->data.size()))
        return 0; // the HOG has it too
      chunk->file = &file;
      chunk->number = number;
    }
    chunk->last_used = ++Use_counter;
    size = std::min<size_t>(size, chunk->data.size() - from % CHUNK_SIZE);
    memcpy(dest, &chunk->data[from % CHUNK_SIZE], size);
    return size;
  }
  return 0;
}

void LoadIndex(Hog *hog) {
  const file_t fd = DC_Open((hog->path + ".idx").c_str());
  if (fd == FILEHND_INVALID)
    return;
  uint32_t header[4]; // magic, size of the HOG, number of files, bytes for each file
  if (DC_Read(fd, header, sizeof(header)) && header[0] == INDEX_MAGIC && header[1] == hog->size &&
      header[3] <= 255 && fs_total(fd) >= sizeof(header) + header[2] * (sizeof(uint32_t) + 1 + header[3])) {
    hog->offsets.resize(header[2]);
    hog->known.resize(header[2]);
    hog->heads.resize(header[2] * header[3]);
    hog->head_size = header[3];
    if (!DC_Read(fd, hog->offsets.data(), hog->offsets.size() * sizeof(uint32_t)) ||
        !DC_Read(fd, hog->known.data(), hog->known.size()) ||
        !DC_Read(fd, hog->heads.data(), hog->heads.size()))
      hog->offsets.clear();
    else if (!LoadPacked(hog, fd))
      hog->packed.clear();
  }
  DC_Close(fd);
}

// Reads from the index. Returns 0 if it doesn't have what is at this position.
size_t ReadHead(const Hog *hog, uint32_t pos, uint8_t *dest, size_t size) {
  auto it = std::upper_bound(hog->offsets.begin(), hog->offsets.end(), pos);
  if (it == hog->offsets.begin())
    return 0;
  const size_t i = it - hog->offsets.begin() - 1;
  const uint32_t from = pos - hog->offsets[i];
  if (from >= hog->known[i])
    return 0;
  size = std::min<size_t>(size, hog->known[i] - from);
  memcpy(dest, &hog->heads[i * hog->head_size + from], size);
  return size;
}

ssize_t ReadBlock(Hog *hog, uint32_t pos, uint8_t *dest, size_t size) {
  const uint32_t start = pos & ~(BLOCK_SIZE - 1);
  Block *block = &Blocks[0];
  for (Block &b : Blocks) {
    if (b.hog == hog && b.start == start) {
      block = &b;
      break;
    }
    if (b.last_used < block->last_used)
      block = &b;
  }
  uint8_t *data = Block_data[block - Blocks];
  if (block->hog != hog || block->start != start) {
    block->hog = nullptr;
    const uint32_t length = std::min(BLOCK_SIZE, hog->size - start);
    if (!DC_Seek(hog->fd, start) || !DC_Read(hog->fd, data, length)) {
      errno = EIO;
      return -1;
    }
    *block = {hog, start, length, 0};
  }
  block->last_used = ++Use_counter;
  size = std::min<size_t>(size, block->length - (pos - start));
  memcpy(dest, data + (pos - start), size);
  return size;
}

ssize_t StreamRead(void *cookie, char *dest, size_t size) {
  auto *stream = static_cast<Stream *>(cookie);
  if (stream->pos >= stream->hog->size)
    return 0;
  mutex_lock(&Lock);
  auto *out = reinterpret_cast<uint8_t *>(dest);
  ssize_t n = ReadHead(stream->hog, stream->pos, out, size);
  if (n == 0)
    n = ReadPacked(stream->hog, stream->pos, out, size);
  if (n == 0)
    n = ReadBlock(stream->hog, stream->pos, out, size);
  mutex_unlock(&Lock);
  if (n > 0)
    stream->pos += n;
  return n;
}

int StreamSeek(void *cookie, off_t *offset, int whence) {
  auto *stream = static_cast<Stream *>(cookie);
  off_t to = *offset;
  if (whence == SEEK_CUR)
    to += stream->pos;
  else if (whence == SEEK_END)
    to += stream->hog->size;
  if (to < 0) {
    errno = EINVAL;
    return -1;
  }
  stream->pos = *offset = to;
  return 0;
}

int StreamClose(void *cookie) {
  delete static_cast<Stream *>(cookie);
  return 0;
}

// For DC_OpenFile(). The cookie is the file itself.
ssize_t FileRead(void *cookie, char *dest, size_t size) {
  const file_t fd = reinterpret_cast<intptr_t>(cookie);
  size = std::min<size_t>(size, Files[fd].size - Files[fd].pos);
  return size ? ReadPart(fd, reinterpret_cast<uint8_t *>(dest), size) : 0;
}

int FileSeek(void *cookie, off_t *offset, int whence) {
  const file_t fd = reinterpret_cast<intptr_t>(cookie);
  const off_t to = *offset + (whence == SEEK_CUR ? Files[fd].pos : whence == SEEK_END ? Files[fd].size : 0);
  if (to < 0 || !DC_Seek(fd, to)) {
    errno = EINVAL;
    return -1;
  }
  *offset = Files[fd].pos;
  return 0;
}

int FileClose(void *cookie) {
  DC_Close(reinterpret_cast<intptr_t>(cookie));
  return 0;
}

} // namespace

FILE *DC_OpenFile(const char *path) {
  const file_t fd = DC_Open(path);
  if (fd == FILEHND_INVALID)
    return nullptr;
  FILE *fp = fopencookie(reinterpret_cast<void *>(static_cast<intptr_t>(fd)), "rb",
                         {FileRead, nullptr, FileSeek, FileClose});
  if (!fp)
    DC_Close(fd);
  return fp;
}

FILE *DC_OpenHog(const char *path) {
  mutex_lock(&Lock);
  Hog *hog = nullptr;
  for (Hog *h : Hogs) {
    if (h->path == path)
      hog = h;
  }
  if (!hog) {
    const file_t fd = DC_Open(path);
    if (fd == FILEHND_INVALID) {
      mutex_unlock(&Lock);
      return nullptr;
    }
    // Stays open from now on: there are only a few of these, and opening them again takes time
    hog = new Hog;
    hog->path = path;
    hog->fd = fd;
    hog->size = fs_total(fd);
    LoadIndex(hog);
    Hogs.push_back(hog);
  }
  mutex_unlock(&Lock);

  auto *stream = new Stream{hog, 0};
  FILE *fp = fopencookie(stream, "rb", {StreamRead, nullptr, StreamSeek, StreamClose});
  if (!fp)
    delete stream;
  return fp;
}

void DC_FreeHogIndexes() {
  mutex_lock(&Lock);
  for (Hog *hog : Hogs) {
    std::vector<uint32_t>().swap(hog->offsets);
    std::vector<uint8_t>().swap(hog->known);
    std::vector<uint8_t>().swap(hog->heads);
    std::vector<Hog::Packed>().swap(hog->packed);
  }
  for (Chunk &chunk : Chunks)
    chunk = {};
  mutex_unlock(&Lock);
}

struct DC_ReadAhead {
  file_t fd;
  uint8_t *buffer;
  size_t buffer_size;
  size_t left;             // in the file, which the thread has yet to read
  size_t read = 0, used = 0; // in the buffer
  bool failed = false, closing = false;
  mutex_t lock = MUTEX_INITIALIZER;
  condvar_t changed = COND_INITIALIZER;
  kthread_t *thread = nullptr;
};

static void *ReadAheadThread(void *arg) {
  constexpr size_t PIECE = 32 * 1024;
  auto *f = static_cast<DC_ReadAhead *>(arg);
  size_t write = 0; // stays a multiple of the size of a piece
  mutex_lock(&f->lock);
  while (f->left && !f->closing) {
    if (f->buffer_size - f->used < PIECE) {
      cond_wait(&f->changed, &f->lock);
      continue;
    }
    const size_t size = std::min(PIECE, f->left);
    mutex_unlock(&f->lock);
    const bool ok = DC_Read(f->fd, f->buffer + write, size);
    mutex_lock(&f->lock);
    if (!ok) {
      f->failed = true;
      break;
    }
    write = (write + PIECE) % f->buffer_size;
    f->used += size;
    f->left -= size;
    cond_broadcast(&f->changed);
  }
  cond_broadcast(&f->changed);
  mutex_unlock(&f->lock);
  return nullptr;
}

DC_ReadAhead *DC_OpenReadAhead(const char *path) {
  const file_t fd = DC_Open(path);
  if (fd == FILEHND_INVALID)
    return nullptr;
  auto *f = new DC_ReadAhead;
  f->fd = fd;
  f->left = fs_total(fd);
  // About a second of a movie, or less if there isn't the memory
  for (f->buffer_size = 512 * 1024; f->buffer_size >= 64 * 1024; f->buffer_size /= 2) {
    f->buffer = static_cast<uint8_t *>(aligned_alloc(32, f->buffer_size));
    if (f->buffer)
      break;
  }
  if (f->buffer) {
    f->thread = thd_create(false, ReadAheadThread, f);
    if (f->thread) {
      thd_set_label(f->thread, "read ahead");
      thd_set_prio(f->thread, PRIO_DEFAULT - 1); // mostly waits for the drive
      return f;
    }
  }
  free(f->buffer);
  DC_Close(fd);
  delete f;
  return nullptr;
}

void DC_CloseReadAhead(DC_ReadAhead *f) {
  mutex_lock(&f->lock);
  f->closing = true;
  cond_broadcast(&f->changed);
  mutex_unlock(&f->lock);
  thd_join(f->thread, nullptr);
  DC_Close(f->fd);
  free(f->buffer);
  cond_destroy(&f->changed);
  mutex_destroy(&f->lock);
  delete f;
}

bool DC_ReadAheadRead(DC_ReadAhead *f, void *dest, size_t size) {
  auto *out = static_cast<uint8_t *>(dest);
  mutex_lock(&f->lock);
  while (size) {
    if (!f->used) {
      if (f->failed || !f->left)
        break;
      cond_wait(&f->changed, &f->lock);
      continue;
    }
    const size_t n = std::min({size, f->used, f->buffer_size - f->read});
    // Nothing else touches this part until it's counted as free
    mutex_unlock(&f->lock);
    memcpy(out, f->buffer + f->read, n);
    mutex_lock(&f->lock);
    f->read = (f->read + n) % f->buffer_size;
    f->used -= n;
    out += n;
    size -= n;
    cond_broadcast(&f->changed);
  }
  mutex_unlock(&f->lock);
  return size == 0;
}

// KallistiOS submits a DMA read and then notes that one is in progress. If the read ends in between, which takes a disc
// drive or emulator that already has the data and a thread switch at the wrong moment, the note stays, and it refuses
// every stream from then on: no file can be read until the console is reset. Another DMA read clears it.
// That only happens to the first request of a stream, as its file system reads in no other way while there is one.
static struct {
  int sector, count;
  bool dma, used;
} Disc_stream;

extern "C" int __real_cdrom_stream_start(int sector, int count, bool dma);
extern "C" int __real_cdrom_stream_request(void *buffer, size_t size, bool block);

extern "C" int __wrap_cdrom_stream_start(int sector, int count, bool dma) {
  Disc_stream = {sector, count, dma, false};
  return __real_cdrom_stream_start(sector, count, dma);
}

extern "C" int __wrap_cdrom_stream_request(void *buffer, size_t size, bool block) {
  int result = __real_cdrom_stream_request(buffer, size, block);
  for (int i = 0; result == ERR_SYS && !Disc_stream.used && Disc_stream.dma && i < 3; i++) {
    alignas(32) static uint8_t unused[2048];
    DC_Disc_errors.stuck++;
    cdrom_stream_stop(false);
    cdrom_read_sectors_ex(unused, Disc_stream.sector, 1, true);
    if (__real_cdrom_stream_start(Disc_stream.sector, Disc_stream.count, true) != ERR_OK)
      break;
    result = __real_cdrom_stream_request(buffer, size, block);
  }
  Disc_stream.used = true;
  return result;
}
