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


// Each file is stored as a card file named D3_ and a hash of its real name, as card file names are at most 12
// characters. The contents are a CardHeader and the file, which is zlib compressed unless it's a saved game, as those are
// compressed already.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/stat.h>

#include <dc/maple.h>
#include <dc/vmu_pkg.h>
#include <dc/vmufs.h>
#include <kos/net.h>
#include <zlib.h>

#include "log.h"
#include "memory_card.h"
#include "save_file.h"
#include "sd_card.h"

namespace {

constexpr char MAGIC_COMPRESSED[4] = {'D', '3', 'F', '1'};
constexpr char MAGIC_PLAIN[4] = {'D', '3', 'F', '2'};
constexpr char APP_ID[] = "DESCENT3";
constexpr int CARD_BLOCK = 512;
constexpr uint32_t MAX_FILE_SIZE = 2 * 1024 * 1024; // sanity check when reading

struct CardHeader {
  char magic[4];
  uint32_t size; // uncompressed
  char name[56]; // file name without directory
};

std::string CardName(const std::string &name) {
  uint32_t hash = 2166136261u; // FNV-1a
  for (unsigned char c : name)
    hash = (hash ^ c) * 16777619u;
  char buf[16];
  snprintf(buf, sizeof(buf), "D3_%08lX", static_cast<unsigned long>(hash));
  return buf;
}

maple_device_t *Card(int n) { return maple_enum_type(n, MAPLE_FUNC_MEMCARD); }

bool ReadFile(const std::filesystem::path &path, std::vector<uint8_t> &data) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f)
    return false;
  uint8_t buf[1024];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
    data.insert(data.end(), buf, buf + n);
  const bool ok = !ferror(f);
  fclose(f);
  return ok;
}

// Compresses onto the end of out. Small windows, as memory is short while a level is loaded.
bool Compress(const std::vector<uint8_t> &in, std::vector<uint8_t> &out) {
  z_stream z{};
  if (deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, 13, 6, Z_DEFAULT_STRATEGY) != Z_OK)
    return false;
  const size_t start = out.size();
  out.resize(start + deflateBound(&z, in.size()));
  z.next_in = const_cast<uint8_t *>(in.data());
  z.avail_in = in.size();
  z.next_out = out.data() + start;
  z.avail_out = out.size() - start;
  const int result = deflate(&z, Z_FINISH);
  out.resize(start + z.total_out);
  deflateEnd(&z);
  return result == Z_STREAM_END;
}

// The icon of the files: the blue orb with lightning from the game's box, and the 3 of the logo. Each character is a
// color, '.' is transparent.
constexpr uint16_t Icon_colors[15] = { // for 1 to f: 0xARGB
    0xF112, 0xF211, 0xF125, 0xF433, 0xF236, 0xF249, 0xF45A, 0xF766,
    0xFB75, 0xF68C, 0xF999, 0xF9BD, 0xFEBA, 0xFCCD, 0xFEEE,
};
constexpr const char *Icon[32] = {
    "............67776777............", ".........aaac7a76666666.........", "........a777cefa66666666........",
    "......77766777ff6666667aa6......", ".....e677accccfc666666a7666.....", "....ae667ffeccea76666ca66666....",
    "...6efeeeffeffffeeeeefeeeeeec...", "...cffddbbbbbbbbbbbbbbbbbbbef...", "..7ef99922222222222221111114fe..",
    ".7ced99999999999999982111111bea.", ".eaefdddddddddddddd994111111ee7.", ".c6aeeefffffeefff99994111111ee7.",
    "ea67667feaaaaaacf99994111114fc7c", "a6767eeffeeefeffe9889411111ff77a", "c777afcfddddb88842222111114fb77a",
    "c676efaf9999422222222111111ff7ce", "eeeea78fd9998888844482111118ffce", "cfc777aeffffffffe99994111111bfce",
    "cc6566677efcfc8cf999941111111fcc", "ec655555ae73665bf999941111111fcc", ".c57beeefeeeeeeff989841111114fe.",
    ".77effddbeeeebbb844441111111efe.", ".67cd99944442111111111111448fbe.", "..7efd99888888888bbb888beffff7..",
    "...bfffffffffffffffffffffeb85...", "...55787c88855555335a5353333a...", "....337ca3333355335a63355337....",
    ".....6ca7565333335a53333357.....", "......6356a633333763333357......", "........356333333a533335........",
    ".........333333337a535a.........", "............5333336c............",
};

// Makes a picture with 4 bits per pixel
void DrawIcon(uint16_t *palette, uint8_t *pixels) {
  palette[0] = 0x0000;
  std::copy(std::begin(Icon_colors), std::end(Icon_colors), palette + 1);
  for (int y = 0; y < 32; y++) {
    for (int x = 0; x < 32; x++) {
      const char c = Icon[y][x];
      const int color = c == '.' ? 0 : c <= '9' ? c - '0' : c - 'a' + 10;
      pixels[(y * 32 + x) / 2] |= (x & 1) ? color : color << 4;
    }
  }
}

// Makes what goes on the card, with room for the file's contents at the end. There is only ever one copy of those, as they
// can be 70 KB and memory is short. Returns null if there isn't enough.
uint8_t *StartCardFile(const CardHeader &header, size_t contents_size, size_t *size) {
  uint8_t icon[512] = {};
  vmu_pkg_t pkg{};
  strcpy(pkg.desc_short, "Descent 3");
  snprintf(pkg.desc_long, sizeof(pkg.desc_long), "%.31s", header.name);
  strcpy(pkg.app_id, APP_ID);
  pkg.icon_cnt = 1;
  DrawIcon(pkg.icon_pal, icon);
  pkg.icon_data = icon;
  pkg.eyecatch_type = VMUPKG_EC_NONE;
  pkg.data = reinterpret_cast<const uint8_t *>(&header);
  pkg.data_len = sizeof(header);
  uint8_t *start = nullptr;
  int start_size = 0;
  if (vmu_pkg_build(&pkg, &start, &start_size) < 0)
    return nullptr;
  *size = start_size + contents_size;
  auto *file = static_cast<uint8_t *>(malloc(*size));
  if (file) {
    memcpy(file, start, start_size);
    reinterpret_cast<vmu_hdr_t *>(file)->data_len = sizeof(header) + contents_size;
  }
  free(start);
  return file;
}

void FinishCardFile(uint8_t *file, size_t size) {
  auto *header = reinterpret_cast<vmu_hdr_t *>(file);
  header->crc = 0;
  header->crc = net_crc16ccitt(file, size, 0);
}

// Returns null if it can't be read, or if there isn't enough memory
uint8_t *MakeCardFile(const std::filesystem::path &path, const std::string &name, size_t *size) {
  CardHeader header{};
  strcpy(header.name, name.c_str());

  if (!DC_IsSavedGame(path)) {
    std::vector<uint8_t> data, contents;
    if (!ReadFile(path, data) || !Compress(data, contents))
      return nullptr;
    memcpy(header.magic, MAGIC_COMPRESSED, sizeof(header.magic));
    header.size = data.size();
    uint8_t *file = StartCardFile(header, contents.size(), size);
    if (file) {
      memcpy(file + *size - contents.size(), contents.data(), contents.size());
      FinishCardFile(file, *size);
    }
    return file;
  }

  FILE *f = fopen(path.c_str(), "rb");
  if (!f)
    return nullptr;
  fseek(f, 0, SEEK_END);
  const long length = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *file = nullptr;
  if (length > 0) {
    memcpy(header.magic, MAGIC_PLAIN, sizeof(header.magic));
    header.size = length;
    file = StartCardFile(header, length, size);
    if (file && fread(file + *size - length, 1, length, f) == static_cast<size_t>(length)) {
      FinishCardFile(file, *size);
    } else {
      free(file);
      file = nullptr;
    }
  }
  fclose(f);
  return file;
}

bool CardHasFile(maple_device_t *dev, const std::string &card_name) {
  vmu_dir_t *dir = nullptr;
  int entries = 0;
  if (vmufs_readdir(dev, &dir, &entries) < 0)
    return false;
  bool found = false;
  for (int i = 0; i < entries && !found; i++)
    found = !strncmp(dir[i].filename, card_name.c_str(), VMU_FILENAME_SIZE);
  free(dir);
  return found;
}

void WriteRestored(const char *name, const std::vector<uint8_t> &data) {
  const bool saved_game = DC_IsSavedGame(name);
  std::string path = saved_game ? "/ram/" : DC_WritableDirectory();
  if (DC_HaveSdCard() && !saved_game) {
    if (FILE *existing = fopen((path + name).c_str(), "rb")) {
      fclose(existing);
      return;
    }
  }
  path += name;
  FILE *f = fopen(path.c_str(), "wb");
  if (!f)
    return;
  const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
  if (fclose(f) != 0 || !ok) {
    remove(path.c_str());
    LOG_WARNING.printf("No room to restore %s from memory card", name);
    return;
  }
  LOG_INFO.printf("Restored %s from memory card", name);
}

// Only the saved games, or only the others
void RestoreFile(maple_device_t *dev, const char *card_name, bool saved_games) {
  void *raw = nullptr;
  int raw_size = 0;
  if (vmufs_read(dev, card_name, &raw, &raw_size) < 0 || !raw)
    return;

  vmu_pkg_t pkg{};
  CardHeader header;
  if (vmu_pkg_parse(static_cast<uint8_t *>(raw), raw_size, &pkg) == 0 &&
      pkg.data_len > static_cast<int>(sizeof(header))) {
    memcpy(&header, pkg.data, sizeof(header));
    header.name[sizeof(header.name) - 1] = '\0';
    const uint8_t *contents = pkg.data + sizeof(header);
    const size_t length = pkg.data_len - sizeof(header);
    const bool plain = !memcmp(header.magic, MAGIC_PLAIN, sizeof(MAGIC_PLAIN));
    const bool compressed = !memcmp(header.magic, MAGIC_COMPRESSED, sizeof(MAGIC_COMPRESSED));
    if (DC_IsSavedGame(header.name) != saved_games) {
      free(raw);
      return;
    }
    if ((plain || compressed) && header.size <= MAX_FILE_SIZE && !strchr(header.name, '/')) {
      std::vector<uint8_t> data;
      uLongf size = header.size;
      bool ok = false;
      if (compressed) {
        data.resize(header.size);
        ok = uncompress(data.data(), &size, contents, length) == Z_OK && size == header.size;
      } else if (header.size == length) {
        data.assign(contents, contents + length);
        ok = true;
      }
      if (ok)
        WriteRestored(header.name, data);
      else
        LOG_WARNING.printf("%s on the memory card is damaged", header.name);
    }
  }
  free(raw);
}

void RestoreFiles(bool saved_games) {
  // In reverse, so the first card wins if a file is on several
  int count = 0;
  while (Card(count))
    count++;
  for (int n = count - 1; n >= 0; n--) {
    vmu_dir_t *dir = nullptr;
    int entries = 0;
    if (vmufs_readdir(Card(n), &dir, &entries) < 0)
      continue;
    for (int i = 0; i < entries; i++) {
      char name[VMU_FILENAME_SIZE + 1] = {};
      memcpy(name, dir[i].filename, VMU_FILENAME_SIZE);
      if (dir[i].filetype == VMU_FILE_DATA && !strncmp(name, "D3_", 3))
        RestoreFile(Card(n), name, saved_games);
    }
    free(dir);
  }
}

} // namespace

void DC_RestoreFiles() {
  RestoreFiles(false);
  if (DC_HaveSdCard())
    DC_SyncSdCard();
  else
    RestoreFiles(true);
}

void DC_FetchSavedGames() {
  if (DC_HaveSdCard())
    RestoreFiles(true);
}

void DC_DropSavedGames() {
  if (!DC_HaveSdCard())
    return;
  std::error_code error;
  std::vector<std::filesystem::path> files;
  for (const auto &entry : std::filesystem::directory_iterator("/ram", error)) {
    if (DC_IsSavedGame(entry.path()))
      files.push_back(entry.path());
  }
  for (const auto &file : files)
    std::filesystem::remove(file, error);
}

bool DC_SaveFile(const std::filesystem::path &path) {
  if (DC_IsSavedGame(path)) {
    FILE *f = DC_OpenCompressed(path.c_str());
    if (!f)
      return false; // there wasn't room to finish it
    fclose(f);
  }
  if (path.string().rfind("/sd/", 0) == 0)
    return DC_SyncSdCard();

  const std::string name = path.filename().string();
  if (name.empty() || name.size() >= sizeof(CardHeader::name))
    return false;

  size_t file_size = 0;
  uint8_t *file = MakeCardFile(path, name, &file_size);
  if (!file) {
    LOG_WARNING.printf("Unable to prepare %s for the memory card", name.c_str());
    return false;
  }

  // Overwrite the file if a card has it already, else use the first card with room
  const std::string card_name = CardName(name);
  bool saved = false;
  for (int pass = 0; pass < 2 && !saved; pass++) {
    for (int n = 0; Card(n) && !saved; n++) {
      if (pass == 0 && !CardHasFile(Card(n), card_name))
        continue;
      saved = vmufs_write(Card(n), card_name.c_str(), file, file_size, VMUFS_OVERWRITE) == 0;
      // Remove copies which would otherwise come back later
      if (saved && pass == 1) {
        for (int other = 0; Card(other); other++) {
          if (other != n)
            vmufs_delete(Card(other), card_name.c_str());
        }
      }
    }
  }
  free(file);
  if (saved)
    LOG_INFO.printf("Saved %s to memory card, %d blocks", name.c_str(),
                    static_cast<int>((file_size + CARD_BLOCK - 1) / CARD_BLOCK));
  else
    LOG_WARNING.printf("No memory card with room for %s", name.c_str());
  return saved;
}

void DC_DeleteFile(const std::filesystem::path &path) {
  const std::string card_name = CardName(path.filename().string());
  for (int n = 0; Card(n); n++)
    vmufs_delete(Card(n), card_name.c_str());
}
