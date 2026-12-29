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

// Makes a DiscJuggler image (.cdi) of a CD-R that a Dreamcast starts by itself, from the ISO image of its second session.
//
//   cdi_tool <iso image made for sector 11702> <cdi image>
//
// The first session is four seconds of silence, and the second one a data track in CD-ROM XA mode 2 form 1. The file has all
// sectors one after another, then descriptions of the sessions and tracks, and the size of those in the last four bytes. The
// format isn't documented. The values are those that mkdcdisc (https://gitlab.com/simulant/mkdcdisc) writes.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t PREGAP = 150, POSTGAP = 2, SILENCE = 302;   // sectors
constexpr uint32_t DATA_LBA = 4500 + PREGAP + SILENCE + 6750;  // after the lead-in and lead-out of the first session
constexpr uint32_t DISC_SECTORS = 359845;                      // what 80 minute discs hold at least
constexpr size_t DATA = 2048, STORED = 2336, RAW = 2352, HEADER = RAW - STORED, SUBHEADER = 8;
static_assert(DATA_LBA == 11702);

uint32_t Edc_table[256];
uint8_t Gf_times_2[256], Gf_divide_by_3[256];

void MakeTables() {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t edc = i;
    for (int j = 0; j < 8; j++)
      edc = (edc >> 1) ^ (edc & 1 ? 0xD8018001 : 0);
    Edc_table[i] = edc;
    const uint8_t twice = (i << 1) ^ (i & 0x80 ? 0x11D : 0);
    Gf_times_2[i] = twice;
    Gf_divide_by_3[i ^ twice] = i;
  }
}

void PutEdc(uint8_t *data, size_t size) {
  uint32_t edc = 0;
  for (size_t i = 0; i < size; i++)
    edc = (edc >> 8) ^ Edc_table[(edc ^ data[i]) & 0xFF];
  for (int i = 0; i < 4; i++)
    data[size + i] = edc >> (8 * i);
}

// Error correction: a Reed-Solomon code over lines of bytes that are spread over the sector
void PutEcc(const uint8_t *data, uint32_t lines, uint32_t length, uint32_t line_step, uint32_t step, uint8_t *ecc) {
  const uint32_t size = lines * length;
  for (uint32_t line = 0; line < lines; line++) {
    uint32_t index = (line >> 1) * line_step + (line & 1);
    uint8_t a = 0, b = 0;
    for (uint32_t i = 0; i < length; i++) {
      const uint8_t value = data[index];
      index += step;
      if (index >= size)
        index -= size;
      a ^= value;
      b ^= value;
      a = Gf_times_2[a];
    }
    a = Gf_divide_by_3[Gf_times_2[a] ^ b];
    ecc[line] = a;
    ecc[line + lines] = a ^ b;
  }
}

// The whole sector, of which everything but the first 16 bytes is stored. Those count as zeros for the error correction.
using Sector = std::array<uint8_t, RAW>;

void Encode(Sector &sector) {
  uint8_t *stored = sector.data() + HEADER;
  stored[2] = stored[6] = 0x09; // data, end of record
  PutEdc(stored, SUBHEADER + DATA);
  uint8_t *ecc = stored + SUBHEADER + DATA + 4;
  PutEcc(sector.data() + 12, 86, 24, 2, 86, ecc);        // P
  PutEcc(sector.data() + 12, 52, 43, 86, 88, ecc + 172); // Q
}

Sector EmptySector() { // form 2
  Sector sector{};
  sector[HEADER + 2] = sector[HEADER + 6] = 0x20;
  PutEdc(sector.data() + HEADER, SUBHEADER + 2324);
  return sector;
}

struct Writer {
  std::vector<uint8_t> bytes;
  void Put(uint32_t value, int size) {
    for (int i = 0; i < size; i++)
      bytes.push_back(value >> (8 * i));
  }
  void Zeros(int size) { bytes.insert(bytes.end(), size, 0); }
  void Text(const char *text, size_t size, char fill) {
    for (size_t i = 0; i < size; i++)
      bytes.push_back(*text ? *text++ : fill);
  }
};

void PutSession(Writer &out, uint32_t tracks) {
  out.Put(0, 1);
  out.Put(tracks, 2);
  out.Put(0, 4);
}

void PutTrackHeader(Writer &out) {
  for (int i = 0; i < 2; i++) {
    out.Put(0x00010000, 4);
    out.Put(0, 2);
    out.Put(0xFFFFFFFF, 4);
  }
  out.Put(0x1000AB, 3);
  out.Put(2, 1); // tracks on the disc
  out.Put(32, 1);
  out.Text("descent3.cdi", 32, 0);
  out.Zeros(11);
  out.Put(2, 4);
  out.Put(0, 4);
  out.Put(0x80000000, 4);
  out.Put(360000, 4);
  out.Put(0x980000, 4);
}

void PutTrack(Writer &out, uint32_t session, uint32_t lba, uint32_t length, bool audio) {
  PutTrackHeader(out);
  const uint32_t mode = audio ? 0 : 2, total = PREGAP + length;
  out.Put(2, 2); // indexes
  out.Put(PREGAP, 4);
  out.Put(length, 4);
  out.Zeros(6);
  out.Put(mode, 4);
  out.Put(0, 4);
  out.Put(session, 4);
  out.Put(0, 4); // track
  out.Put(lba, 4);
  out.Put(total, 4);
  out.Zeros(16);
  out.Put(audio ? 2 : 1, 4); // sectors of 2352 or 2336 bytes
  out.Put(audio ? 0 : 4, 4);
  out.Put(0, 1);
  out.Put(total, 4);
  out.Zeros(4 + 12 + 4 + 1);
  out.Put(0xFFFFFFFF, 4);
  out.Put(0xFFFFFFFF, 4);
  out.Put(1, 4);
  out.Put(0x80, 4);
  out.Put(2, 4);
  out.Put(0x10, 4);
  out.Put(44100, 4);
  out.Zeros(42);
  out.Put(0xFFFFFFFF, 4);
  out.Zeros(12);
  out.Put(mode, 1);
  out.Zeros(5 + 1 + 1);
  out.Put(lba, 4);
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: cdi_tool <iso image for sector %u> <cdi image>\n", DATA_LBA);
    return 1;
  }
  FILE *in = fopen(argv[1], "rb"), *out = in ? fopen(argv[2], "wb") : nullptr;
  if (!out) {
    perror(in ? argv[2] : argv[1]);
    return 1;
  }
  MakeTables();
  const std::vector<uint8_t> silence((PREGAP + SILENCE) * RAW);
  fwrite(silence.data(), 1, silence.size(), out);

  const Sector empty = EmptySector();
  for (uint32_t i = 0; i < PREGAP; i++)
    fwrite(empty.data() + HEADER, 1, STORED, out);
  uint32_t sectors = 0;
  for (;; sectors++) {
    Sector sector{};
    if (!fread(sector.data() + HEADER + SUBHEADER, 1, DATA, in))
      break;
    Encode(sector);
    fwrite(sector.data() + HEADER, 1, STORED, out);
  }
  for (uint32_t i = 0; i < POSTGAP; i++)
    fwrite(empty.data() + HEADER, 1, STORED, out);

  Writer info;
  info.Put(2, 1);
  PutSession(info, 1);
  PutTrack(info, 0, 0, SILENCE, true);
  PutSession(info, 1);
  PutTrack(info, 1, DATA_LBA, sectors + POSTGAP, false);
  PutSession(info, 0);
  PutTrackHeader(info);
  info.Put(DATA_LBA + 4500 + PREGAP + sectors + POSTGAP + 2250, 4);
  info.Put(32, 1);
  info.Text("DESCENT3", 32, ' ');
  info.Put(0, 1);
  info.Put(1, 4);
  info.Put(1, 4);
  info.Zeros(13 + 4 + 1 + 4 + 4 + 3);
  info.Put(0x80000006, 4); // version 3.5
  info.Put(info.bytes.size() + 4, 4);
  fwrite(info.bytes.data(), 1, info.bytes.size(), out);

  const bool failed = ferror(in) || ferror(out);
  if (fclose(out) || failed || !sectors) {
    fprintf(stderr, "cdi_tool: can't write %s\n", argv[2]);
    return 1;
  }
  if (DATA_LBA + sectors + POSTGAP > DISC_SECTORS)
    fprintf(stderr, "warning: this is %u sectors too long for a CD-R of 80 minutes\n",
            DATA_LBA + sectors + POSTGAP - DISC_SECTORS);
  return 0;
}
