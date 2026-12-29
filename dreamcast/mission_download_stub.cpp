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


// Stands in for Descent3/mission_download.cpp, which needs an HTTP client. Missions come from the disc.

#include <cstdint>
#include <cstdio>
#include <filesystem>

#include "cfile.h"
#include "crossplat.h"
#include "networking.h"
#include "mission_download.h" // needs the ones before
#include "newui.h"
#include "stringtable.h"

int Got_url;
msn_urls Net_msn_URLs;

void msn_DoAskForURL(uint8_t *, network_address *) {}
void msn_DoCurrMsnURLs(uint8_t *, network_address *) {}
int msn_CheckGetMission(network_address *, const char *filename) {
  // Multiplayer games can take place in the levels of single player missions too, and an SD card may have more missions
  if (cfexist(cf_LocatePath(std::filesystem::path("missions") / filename)))
    return 1;
  char text[200];
  snprintf(text, sizeof(text), "This disc doesn't have the mission of this game, %s.\n\nAn SD card can hold more missions.",
           filename);
  DoMessageBox(TXT_ERROR, text, MSGBOX_OK);
  return 0;
}
int msn_ShowDownloadChoices(msn_urls *) { return 0; }
bool msn_DownloadWithStatus(const char *, const std::filesystem::path &) { return false; }
void msn_ClipURLToWidth(int, char *) {}
int ModDownloadWithStatus(char *, char *) { return 0; }
int CheckGetD3M(char *) { return 0; }
