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


#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#include <dc/sci.h>
#include <dc/sd.h>
#include <fat/fs_fat.h>
#include <kos/dbgio.h>
#include <kos/dbglog.h>
#include <kos/thread.h>

#include "sd_card.h"

namespace {

enum class State { Unknown, Missing, NoFat, ReadOnly, Writable } Sd_state = State::Unknown;

// Whether files can be made there, as cards can be locked or full
bool CanWrite(const char *directory) {
  char path[64];
  snprintf(path, sizeof(path), "%swrite.tst", directory);
  FILE *f = fopen(path, "wb");
  if (!f)
    return false;
  bool ok = fwrite("test", 1, 4, f) == 4;
  ok = fclose(f) == 0 && ok;
  remove(path);
  return ok && fs_fat_sync("/sd") == 0;
}

// The SCI driver waits for data for as long as it takes, which is forever where the port isn't emulated. Sends a byte
// to see if one comes back; the port receives whenever it sends, with or without a card.
bool SciWorks() {
  if (sci_init(SCI_SPI_BAUD_INIT, SCI_MODE_SPI, SCI_CLK_INT, 512) != SCI_OK)
    return false;
  auto &control = *reinterpret_cast<volatile uint8_t *>(0xFFE00008);
  auto &transmit = *reinterpret_cast<volatile uint8_t *>(0xFFE0000C);
  auto &status = *reinterpret_cast<volatile uint8_t *>(0xFFE00010);
  constexpr uint8_t TRANSMIT_EMPTY = 0x80, RECEIVE_FULL = 0x40, ENABLE = 0x30;

  control = control | ENABLE;
  transmit = 0xFF;
  status = status & ~TRANSMIT_EMPTY;
  bool received = false;
  for (int ms = 0; ms < 20 && !received; ms++) {
    thd_sleep(1);
    received = status & RECEIVE_FULL;
  }
  control = control & ~ENABLE;
  sci_shutdown();
  return received;
}

State Mount() {
  static kos_blockdev_t device; // the filesystem keeps a pointer to this

  // This fails by itself if the serial port is in use by dcload. Some cards take a moment after power on.
  sd_init_params_t params = {SD_IF_SCIF, true};
  bool found = sd_init_ex(&params) == 0;
  for (int i = 0; i < 3 && !found; i++) {
    thd_sleep(100);
    found = sd_init_ex(&params) == 0;
  }
  if (!found) {
    params.interface = SD_IF_SCI;
    if (!SciWorks() || sd_init_ex(&params) != 0)
      return State::Missing;
  }

  // Debug messages go to the serial port unless told otherwise, where the card now is
  if (params.interface == SD_IF_SCIF) {
    const char *console = dbgio_dev_get();
    if (console && !strcmp(console, "scif"))
      dbgio_dev_select("null");
  }

  // Cards are usually partitioned, but may not be
  uint8_t type;
  fs_fat_init();
  if ((sd_blockdev_for_partition(0, &device, &type) != 0 ||
       fs_fat_mount("/sd", &device, FS_FAT_MOUNT_READWRITE) != 0) &&
      (sd_blockdev_for_device(&device) != 0 || fs_fat_mount("/sd", &device, FS_FAT_MOUNT_READWRITE) != 0)) {
    dbglog(DBG_WARNING, "SD card found, but it has no FAT filesystem\n");
    sd_shutdown();
    return State::NoFat;
  }

  mkdir("/sd/descent3", 0777); // fails if it exists
  if (!CanWrite("/sd/descent3/")) {
    dbglog(DBG_WARNING, "Can't write to the SD card\n");
    return State::ReadOnly;
  }
  return State::Writable;
}

} // namespace

bool DC_HaveSdCard() {
  if (Sd_state == State::Unknown)
    Sd_state = Mount();
  return Sd_state == State::Writable;
}

const char *DC_WritableDirectory() { return DC_HaveSdCard() ? "/sd/descent3/" : "/ram/"; }

const char *DC_SaveLocation(bool use_sd_card) {
  if (DC_HaveSdCard())
    return use_sd_card ? "Now showing: SD card" : "Now showing: memory card";
  switch (Sd_state) {
  case State::NoFat:
    return "Using the memory card: the SD card isn't FAT16 or FAT32.";
  case State::ReadOnly:
    return "Using the memory card: can't write to the SD card.";
  default:
    return "Using the memory card: no SD card found at power on.";
  }
}

bool DC_SyncSdCard() { return fs_fat_sync("/sd") == 0; }
