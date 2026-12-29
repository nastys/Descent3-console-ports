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

#include "vq_files.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <unistd.h>

#include "cfile.h"
#include "hog_io.h"
#include "log.h"
#include "mem.h"
#include "sd_card.h"

namespace {

struct VqFile {
  std::string library;
  FILE *fp = nullptr; // open for reading, or for both while adding to it
  std::vector<vq_table_entry> table; // sorted
  uint32_t end = sizeof(vq_file_header); // of the textures
  bool writing = false, can_write = false;
};
std::vector<VqFile *> Files;
constexpr uint32_t MAX_ENTRIES = 20000;

bool Before(const vq_table_entry &a, const vq_table_entry &b) { return a.key < b.key; }

// A file which isn't complete has no table, and then it starts over
void ReadTable(VqFile *file) {
  vq_file_header header;
  if (fread(&header, sizeof(header), 1, file->fp) != 1 || memcmp(header.magic, "DVQ1", 4) || !header.table ||
      header.count > MAX_ENTRIES)
    return;
  file->table.resize(header.count);
  if (fseek(file->fp, header.table, SEEK_SET) ||
      (header.count && fread(file->table.data(), sizeof(vq_table_entry), header.count, file->fp) != header.count) ||
      !std::is_sorted(file->table.begin(), file->table.end(), Before)) {
    file->table.clear();
    return;
  }
  file->end = header.table;
}

VqFile *FileFor(const char *library) {
  for (VqFile *file : Files) {
    if (file->library == library)
      return file;
  }
  auto *file = new VqFile;
  file->library = library;
  // The path may also be relative, as the current directory is on the card
  file->can_write = DC_HaveSdCard() && strncmp(library, "/cd/", 4) != 0;
  const std::string path = file->library + ".vq";
  file->fp = file->can_write ? fopen(path.c_str(), "rb") : DC_OpenHog(path.c_str());
  if (file->fp)
    ReadTable(file);
  LOG_INFO.printf("%s: %d compressed textures", path.c_str(), static_cast<int>(file->table.size()));
  Files.push_back(file);
  return file;
}

VqFile *FindFile(const char *name, int offset, uint32_t *key) {
  uint32_t size;
  const char *library = cf_FindInLibraries(name, &size);
  if (!library)
    return nullptr;
  *key = VQ_Key(name, size, offset);
  return FileFor(library);
}

void GiveUpWriting(VqFile *file) {
  LOG_WARNING.printf("Can't write %s.vq", file->library.c_str());
  file->can_write = file->writing = false;
}

} // namespace

DC_VqResult DC_FindCompressed(const char *name, int offset, DC_CompressedTexture *found) {
  uint32_t key;
  VqFile *file = FindFile(name, offset, &key);
  if (!file)
    return VQ_UNSUITABLE;
  const auto entry = std::lower_bound(file->table.begin(), file->table.end(), vq_table_entry{key, 0}, Before);
  if (entry == file->table.end() || entry->key != key)
    return VQ_MISSING;
  if (!entry->offset || !file->fp)
    return VQ_UNSUITABLE;
  found->file = std::find(Files.begin(), Files.end(), file) - Files.begin();
  found->offset = entry->offset;
  return VQ_FOUND;
}

const vq_texture_header *DC_ReadCompressed(const DC_CompressedTexture &texture) {
  static std::vector<uint8_t> data;
  FILE *fp = Files[texture.file]->fp;
  vq_texture_header header;
  if (fseek(fp, texture.offset, SEEK_SET) || fread(&header, sizeof(header), 1, fp) != 1 ||
      !VQ_CanCompress(header.size, header.size) || header.codes < 1 || header.codes > 256)
    return nullptr;
  const size_t size = VQ_TotalSize(header);
  if (data.size() < size)
    data.resize(size);
  memcpy(data.data(), &header, sizeof(header));
  if (fread(data.data() + sizeof(header), size - sizeof(header), 1, fp) != 1)
    return nullptr;
  return reinterpret_cast<const vq_texture_header *>(data.data());
}

bool DC_ShouldCompress(const char *name) {
  uint32_t size;
  const char *library = cf_FindInLibraries(name, &size);
  return library && FileFor(library)->can_write;
}

void DC_AddCompressed(const char *name, int offset, const void *data, size_t size) {
  uint32_t key;
  VqFile *file = FindFile(name, offset, &key);
  if (!file || !file->can_write)
    return;
  if (!file->writing) {
    // Until DC_FinishCompressed() the header says that there is no table, so nothing goes wrong if the console is turned off
    const std::string path = file->library + ".vq";
    if (file->fp)
      fclose(file->fp);
    file->fp = fopen(path.c_str(), file->table.empty() ? "w+b" : "r+b");
    const vq_file_header header = {{'D', 'V', 'Q', '1'}, 0, 0, 0};
    if (!file->fp || fwrite(&header, sizeof(header), 1, file->fp) != 1) {
      GiveUpWriting(file);
      return;
    }
    file->writing = true;
  }
  if (data && (fseek(file->fp, file->end, SEEK_SET) || fwrite(data, size, 1, file->fp) != 1)) {
    GiveUpWriting(file);
    return;
  }
  const vq_table_entry entry = {key, data ? file->end : 0};
  file->table.insert(std::lower_bound(file->table.begin(), file->table.end(), entry, Before), entry);
  if (data)
    file->end += size;
}

void DC_FinishCompressed() {
  for (VqFile *file : Files) {
    if (!file->writing)
      continue;
    const vq_file_header header = {
        {'D', 'V', 'Q', '1'}, static_cast<uint32_t>(file->table.size()), file->end, 0};
    if (fseek(file->fp, file->end, SEEK_SET) ||
        fwrite(file->table.data(), sizeof(vq_table_entry), file->table.size(), file->fp) != file->table.size() ||
        fflush(file->fp) || fseek(file->fp, 0, SEEK_SET) || fwrite(&header, sizeof(header), 1, file->fp) != 1) {
      GiveUpWriting(file);
      continue;
    }
    // Closing it is what puts everything on the card
    fclose(file->fp);
    file->fp = fopen((file->library + ".vq").c_str(), "rb");
    file->writing = false;
    LOG_INFO.printf("%s.vq: now has %d textures", file->library.c_str(), static_cast<int>(file->table.size()));
  }
}
