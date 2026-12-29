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

#include "save_file.h"
#include "save_pack.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <sys/types.h>

namespace {

struct FileHeader {
  char magic[4];
  uint32_t size;    // uncompressed
  uint32_t patches; // where these are in the file: after the compressed data
};

// The game goes back to fill in sizes once it knows them, which can't be done to compressed data. Those changes are kept
// separately, and applied in order when reading.
struct Patch {
  uint32_t at;
  uint8_t size;
  uint8_t data[7];
};

constexpr char MAGIC[4] = {'D', '3', 'Z', '3'};

struct Writer {
  FILE *file = nullptr;
  PackEncoder encoder;
  uint32_t size = 0;
  uint32_t goal = 0; // where the next write should be
  std::vector<Patch> patches;
  bool failed = false;

  static bool Output(void *cookie, const uint8_t *data, size_t size) {
    return fwrite(data, 1, size, static_cast<Writer *>(cookie)->file) == size;
  }
};

ssize_t Write(void *cookie, const char *data, size_t size) {
  auto *writer = static_cast<Writer *>(cookie);
  size_t done = 0;
  while (done < size && writer->goal < writer->size) {
    Patch patch{};
    patch.at = writer->goal;
    patch.size = std::min({sizeof(patch.data), size - done, static_cast<size_t>(writer->size - writer->goal)});
    memcpy(patch.data, data + done, patch.size);
    writer->patches.push_back(patch);
    writer->goal += patch.size;
    done += patch.size;
  }
  if (done == size)
    return size;

  if (writer->failed || !writer->encoder.Write(reinterpret_cast<const uint8_t *>(data + done), size - done)) {
    writer->failed = true;
    errno = ENOSPC;
    return -1;
  }
  writer->size += size - done;
  writer->goal = writer->size;
  return size;
}

// Finds where to go to. There can't be gaps in a file.
bool SeekTo(uint32_t &goal, uint32_t size, off_t *offset, int whence) {
  off_t to = *offset;
  if (whence == SEEK_CUR)
    to += goal;
  else if (whence == SEEK_END)
    to += size;
  if (to < 0 || to > static_cast<off_t>(size)) {
    errno = EINVAL;
    return false;
  }
  goal = *offset = to;
  return true;
}

int SeekWriter(void *cookie, off_t *offset, int whence) {
  auto *writer = static_cast<Writer *>(cookie);
  return SeekTo(writer->goal, writer->size, offset, whence) ? 0 : -1;
}

int CloseWriter(void *cookie) {
  std::unique_ptr<Writer> writer(static_cast<Writer *>(cookie));
  bool ok = !writer->failed && writer->encoder.Finish();
  const long patches = ftell(writer->file);
  if (ok) {
    ok = fwrite(writer->patches.data(), sizeof(Patch), writer->patches.size(), writer->file) == writer->patches.size() &&
         fflush(writer->file) == 0;
  }
  if (ok) {
    // Until now the header was blank, so an incomplete file is never mistaken for a good one
    FileHeader header;
    memcpy(header.magic, MAGIC, sizeof(MAGIC));
    header.size = writer->size;
    header.patches = patches;
    ok = fseek(writer->file, 0, SEEK_SET) == 0 && fwrite(&header, sizeof(header), 1, writer->file) == 1;
  }
  if (fclose(writer->file) != 0)
    ok = false;
  return ok ? 0 : EOF;
}

struct Reader {
  FILE *file = nullptr;
  PackDecoder decoder;
  uint32_t size = 0;
  uint32_t at = 0;   // what has been unpacked so far
  uint32_t goal = 0; // where the next read should be
  std::vector<Patch> patches;

  static size_t Input(void *cookie, uint8_t *data, size_t size) {
    return fread(data, 1, size, static_cast<Reader *>(cookie)->file);
  }

  bool Restart() {
    at = 0;
    return fseek(file, sizeof(FileHeader), SEEK_SET) == 0 && decoder.Start(Input, this);
  }

  ssize_t Unpack(uint8_t *dest, size_t count) {
    const size_t n = decoder.Read(dest, count);
    for (const Patch &patch : patches) {
      for (uint32_t i = 0; i < patch.size; i++) {
        if (patch.at + i >= at && patch.at + i < at + n)
          dest[patch.at + i - at] = patch.data[i];
      }
    }
    at += n;
    return n;
  }
};

ssize_t Read(void *cookie, char *dest, size_t size) {
  auto *reader = static_cast<Reader *>(cookie);
  if (reader->goal < reader->at) {
    if (!reader->Restart())
      return -1;
  }
  while (reader->at < reader->goal) {
    uint8_t skipped[256];
    if (reader->Unpack(skipped, std::min<size_t>(sizeof(skipped), reader->goal - reader->at)) <= 0)
      return -1;
  }
  size = std::min<size_t>(size, reader->size - reader->at);
  if (size == 0)
    return 0;
  const ssize_t n = reader->Unpack(reinterpret_cast<uint8_t *>(dest), size);
  reader->goal = reader->at;
  if (n == 0) {
    errno = EIO;
    return -1;
  }
  return n;
}

int SeekReader(void *cookie, off_t *offset, int whence) {
  auto *reader = static_cast<Reader *>(cookie);
  return SeekTo(reader->goal, reader->size, offset, whence) ? 0 : -1;
}

bool ReadPatches(Reader &reader, uint32_t where) {
  if (fseek(reader.file, where, SEEK_SET) != 0)
    return false;
  Patch patch;
  while (fread(&patch, sizeof(patch), 1, reader.file) == 1) {
    if (patch.size > sizeof(patch.data))
      return false;
    reader.patches.push_back(patch);
  }
  return !ferror(reader.file) && reader.Restart();
}

int CloseReader(void *cookie) {
  std::unique_ptr<Reader> reader(static_cast<Reader *>(cookie));
  return fclose(reader->file);
}

} // namespace

bool DC_IsSavedGame(const std::filesystem::path &path) { return path.filename().string().rfind("saveg", 0) == 0; }

FILE *DC_CreateCompressed(const char *path) {
  auto writer = std::make_unique<Writer>();
  writer->file = fopen(path, "wb");
  if (!writer->file)
    return nullptr;
  const FileHeader blank{};
  if (fwrite(&blank, sizeof(blank), 1, writer->file) == 1 && writer->encoder.Start(Writer::Output, writer.get())) {
    if (FILE *fp = fopencookie(writer.get(), "wb", {nullptr, Write, SeekWriter, CloseWriter})) {
      writer.release();
      return fp;
    }
  }
  fclose(writer->file);
  return nullptr;
}

FILE *DC_OpenCompressed(const char *path) {
  auto reader = std::make_unique<Reader>();
  reader->file = fopen(path, "rb");
  if (!reader->file)
    return nullptr;
  FileHeader header;
  if (fread(&header, sizeof(header), 1, reader->file) == 1 && !memcmp(header.magic, MAGIC, sizeof(MAGIC)) &&
      ReadPatches(*reader, header.patches)) {
    reader->size = header.size;
    if (FILE *fp = fopencookie(reader.get(), "rb", {Read, nullptr, SeekReader, CloseReader})) {
      reader.release();
      return fp;
    }
  }
  fclose(reader->file);
  return nullptr;
}
