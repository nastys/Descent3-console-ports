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

// Compresses the textures and animations in a HOG or mission file, for make_disc.sh. This runs on the computer that makes the
// disc.
//
//   vq_tool <file.hog> <output.vq>          writes the compressed textures
//   vq_tool -check <file.hog> <directory>   also writes some before and after pictures

#include "vq.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>

namespace {

// lib/bitmap.h
constexpr int TYPE_4444 = 121, TYPE_1555 = 122, TYPE_565_MIPPED = 123, TYPE_565_MIPPED_OLD = 124;
constexpr int PASSES = 12;
// Above this the difference can be seen from up close
constexpr float MAX_ERROR = 170;

struct Source {
  std::string name;
  uint32_t file_size, offset;
  std::vector<uint8_t> data;
};

struct Picture {
  int w, h, levels;
  bool is_4444;
  std::string name;
  std::vector<uint16_t> pixels[9];
  size_t end; // of its data
};

// Reads what bm_tga_alloc_file() does. Returns false for the kinds that aren't textures, or if there is something wrong.
bool ReadPicture(const std::vector<uint8_t> &d, size_t at, Picture *p) {
  if (at + 3 > d.size() || d[at + 1] != 0)
    return false;
  const int type = d[at + 2];
  if (type != TYPE_4444 && type != TYPE_1555 && type != TYPE_565_MIPPED)
    return false;
  const int id_size = d[at];
  size_t pos = at + 3;
  while (pos < d.size() && d[pos])
    p->name += static_cast<char>(d[pos++]);
  pos++;
  if (pos + 1 + 9 + 6 + id_size > d.size())
    return false;
  p->levels = std::max<int>(d[pos++], 1);
  pos += 9;
  p->w = d[pos] | d[pos + 1] << 8;
  p->h = d[pos + 2] | d[pos + 3] << 8;
  pos += 6 + id_size;
  p->is_4444 = type == TYPE_4444;
  if (p->w > 2048 || p->h > 2048 || p->w < 1 || p->h < 1)
    return false;
  for (int m = 0; m < p->levels; m++) {
    const size_t total = std::max(p->w >> m, 1) * std::max(p->h >> m, 1);
    std::vector<uint16_t> pixels;
    while (pixels.size() < total) {
      if (pos + 3 > d.size())
        return false;
      const int command = d[pos];
      uint16_t c = d[pos + 1] | d[pos + 2] << 8;
      pos += 3;
      if (type == TYPE_565_MIPPED)
        c = c == 0x07E0 ? 0 : 0x8000 | c >> 11 << 10 | (c >> 6 & 31) << 5 | (c & 31);
      if (command == 1 || command > 250 || pixels.size() + std::max(command, 1) > total)
        return false;
      pixels.insert(pixels.end(), std::max(command, 1), c);
    }
    if (m < 9)
      p->pixels[m] = pixels;
  }
  p->end = pos;
  return true;
}

std::vector<Source> ReadHog(const char *path) {
  std::vector<Source> files;
  FILE *f = fopen(path, "rb");
  char magic[4];
  uint32_t count = 0, offset = 0;
  if (!f || fread(magic, 4, 1, f) != 1 || memcmp(magic, "HOG2", 4) || fread(&count, 4, 1, f) != 1 ||
      fread(&offset, 4, 1, f) != 1) {
    fprintf(stderr, "%s is not a HOG file\n", path);
    exit(1);
  }
  for (uint32_t i = 0; i < count; i++) {
    struct {
      char name[36];
      uint32_t flags, size, time;
    } entry;
    fseek(f, 68 + i * 48L, SEEK_SET);
    if (fread(&entry, sizeof(entry), 1, f) != 1)
      break;
    entry.name[35] = 0;
    const char *ext = strrchr(entry.name, '.');
    if (ext && (!strcasecmp(ext, ".ogf") || !strcasecmp(ext, ".oaf"))) {
      Source s{entry.name, entry.size, 0, std::vector<uint8_t>(entry.size)};
      fseek(f, offset, SEEK_SET);
      if (fread(s.data.data(), 1, entry.size, f) == entry.size)
        files.push_back(std::move(s));
    }
    offset += entry.size;
  }
  fclose(f);
  return files;
}

struct Result {
  uint32_t key;
  std::vector<uint8_t> data; // empty if it stays as it is
};

struct Total {
  std::atomic<int> done{0}, bad{0}, small{0};
  std::atomic<uint64_t> before{0}, after{0};
} Totals;

void WritePicture(const std::string &path, const Picture &p, const std::vector<uint8_t> &vq);
std::string Check_dir;

void Convert(const Source &s, size_t at, const Picture &p, std::vector<Result> *results) {
  const size_t offset = at;
  Result r{VQ_Key(s.name.c_str(), s.file_size, offset), {}};
  if (!VQ_CanCompress(p.w, p.h)) {
    Totals.small++;
    results->push_back(r);
    return;
  }
  std::vector<uint16_t> made[9];
  const uint16_t *levels[9];
  int n = 0;
  for (int size = p.w; size >= 1; size /= 2, n++) {
    if (p.levels > 1 && n < p.levels && n < 9) {
      levels[n] = p.pixels[n].data();
    } else if (n == 0) {
      levels[0] = p.pixels[0].data();
    } else {
      made[n].resize(size * size);
      VQ_MakeLevel(levels[n - 1], size * 2, made[n].data(), p.is_4444);
      levels[n] = made[n].data();
    }
  }
  std::vector<uint8_t> temp(VQ_TempSize(p.w));
  const char *passes = getenv("VQ_PASSES");
  const float error =
      VQ_Compress(levels, p.w, p.is_4444, p.levels > 1, passes ? atoi(passes) : PASSES, temp.data(), &r.data);
  if (!Check_dir.empty()) {
    printf("%-32s %3d %s %d levels, error %.1f\n", s.name.c_str(), p.w, p.is_4444 ? "4444" : "1555", p.levels, error);
    WritePicture(Check_dir + "/" + std::to_string(static_cast<int>(error)) + "_" + s.name + ".ppm", p, r.data);
  }
  if (error > MAX_ERROR) {
    r.data.clear();
    Totals.bad++;
  } else {
    Totals.done++;
    Totals.before += p.w * p.w * 2 * (p.levels > 1 ? 4 : 3) / 3;
    Totals.after += r.data.size();
  }
  results->push_back(std::move(r));
}

void ConvertFile(const Source &s, std::vector<Result> *results) {
  const char *ext = strrchr(s.name.c_str(), '.');
  if (!strcasecmp(ext, ".oaf")) {
    // See PageInVClip()
    if (s.data.size() < 18)
      return;
    size_t at = s.data[0] == 127 ? 7 : 17;
    const int frames = s.data[0] == 127 ? s.data[2] : s.data[0];
    for (int i = 0; i < frames; i++) {
      Picture p;
      if (!ReadPicture(s.data, at, &p))
        return;
      Convert(s, at, p, results);
      at = p.end;
    }
    return;
  }
  Picture p;
  if (ReadPicture(s.data, 0, &p) && !strcasecmp(p.name.c_str(), s.name.c_str()))
    Convert(s, 0, p, results);
}

void WritePicture(const std::string &path, const Picture &p, const std::vector<uint8_t> &vq) {
  FILE *f = fopen(path.c_str(), "wb");
  if (!f)
    return;
  auto *h = reinterpret_cast<const vq_texture_header *>(vq.data());
  auto *book = reinterpret_cast<const uint16_t *>(h + 1);
  auto *codes = reinterpret_cast<const uint8_t *>(book + h->codes * 4) + VQ_LevelOffset(h->size);
  fprintf(f, "P6 %d %d 255\n", p.w * 2, p.h);
  for (int y = 0; y < p.h; y++) {
    for (int x = 0; x < p.w * 2; x++) {
      uint16_t c;
      if (x < p.w) {
        c = p.pixels[0][y * p.w + x];
      } else {
        const int tx = (x - p.w) / 2, ty = y / 2;
        uint32_t index = 0;
        for (int b = 0; b < 9; b++)
          index |= (tx >> b & 1) << (b * 2 + 1) | (ty >> b & 1) << (b * 2);
        c = book[codes[index] * 4 + ((x & 1) << 1 | (y & 1))];
      }
      if (p.is_4444) {
        for (int shift : {8, 4, 0})
          fputc((c >> shift & 15) * 17, f);
      } else {
        for (int shift : {10, 5, 0})
          fputc((c & 0x8000) ? (c >> shift & 31) * 255 / 31 : 255 * (shift != 5), f);
      }
    }
  }
  fclose(f);
}

} // namespace

int main(int argc, char **argv) {
  const bool check = argc == 4 && !strcmp(argv[1], "-check");
  if (argc != 3 && !check) {
    fprintf(stderr, "usage: vq_tool <file.hog> <output.vq>\n");
    return 1;
  }
  if (check)
    Check_dir = argv[3];
  const std::vector<Source> files = ReadHog(argv[check ? 2 : 1]);

  // The results stay in the order of the original, which is good for reading them one after the other
  std::vector<std::vector<Result>> results(files.size());
  std::atomic<size_t> next{0};
  auto work = [&]() {
    for (size_t i; (i = next++) < files.size();)
      ConvertFile(files[i], &results[i]);
  };
  std::vector<std::thread> threads;
  const int wanted = check ? 1 : std::max(1u, std::thread::hardware_concurrency());
  for (int i = 0; i < wanted; i++)
    threads.emplace_back(work);
  for (auto &t : threads)
    t.join();
  if (check)
    return 0;

  const std::string temp = std::string(argv[2]) + ".tmp";
  FILE *f = fopen(temp.c_str(), "wb");
  if (!f) {
    perror(temp.c_str());
    return 1;
  }
  vq_file_header header = {{'D', 'V', 'Q', '1'}, 0, 0, 0};
  bool ok = fwrite(&header, sizeof(header), 1, f) == 1;
  std::map<uint32_t, uint32_t> table;
  uint32_t offset = sizeof(header);
  for (const auto &file : results) {
    for (const Result &r : file) {
      if (table.count(r.key)) {
        table[r.key] = 0; // two with one key, so neither can be used
        continue;
      }
      table[r.key] = r.data.empty() ? 0 : offset;
      ok &= r.data.empty() || fwrite(r.data.data(), r.data.size(), 1, f) == 1;
      offset += r.data.size();
    }
  }
  header.count = table.size();
  header.table = offset;
  for (const auto &[key, at] : table) {
    const vq_table_entry entry = {key, at};
    ok &= fwrite(&entry, sizeof(entry), 1, f) == 1;
  }
  fseek(f, 0, SEEK_SET);
  ok &= fwrite(&header, sizeof(header), 1, f) == 1;
  ok &= fclose(f) == 0;
  if (!ok || rename(temp.c_str(), argv[2])) {
    perror(argv[2]);
    return 1;
  }
  const char *slash = strrchr(argv[1], '/');
  printf("%s: %d textures compressed, %.1f MB to %.1f MB, and %d left as they are\n", slash ? slash + 1 : argv[1],
         Totals.done.load(), Totals.before / 1048576.0, Totals.after / 1048576.0, Totals.bad + Totals.small);
  return 0;
}
