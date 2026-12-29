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
// Nothing here takes up memory, other than the code, until multiplayer is chosen.

#include "network.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include <dc/flashrom.h>

#include <dc/net/broadband_adapter.h>
#include <dc/net/lan_adapter.h>
#include <kos/dbglog.h>
#include <kos/net.h>
#include <kos/thread.h>
#include <ppp/ppp.h>

extern "C" { // which this one leaves out
#include <dc/modem/modem.h>
}

namespace {

std::atomic<DC_NetState> State = DC_NetState::Down;
std::atomic<const char *> Message = "";
bool Is_modem = false;
char Phone_number[64];

const flashrom_ispcfg_t &SavedSettings() {
  static flashrom_ispcfg_t settings;
  static bool read = false;
  if (!read) {
    read = true;
    if (flashrom_get_ispcfg(&settings) != 0)
      memset(&settings, 0, sizeof(settings));
  }
  return settings;
}

// Whether there is a network adapter. The drivers register themselves if so.
bool HaveAdapter() {
  static const bool found = [] {
    bba_init();
    la_init();
    netif_t *n;
    LIST_FOREACH(n, net_get_if_list(), if_list) {
      if (n->if_detect(n) >= 0)
        return true;
    }
    return false;
  }();
  return found;
}

const char *StartAdapter() {
  Message = "Connecting to the network...";
  const flashrom_ispcfg_t &settings = SavedSettings();
  constexpr uint32_t NEEDED = FLASHROM_ISP_IP | FLASHROM_ISP_NETMASK;
  if (settings.method == FLASHROM_ISP_STATIC && (settings.valid_fields & NEEDED) == NEEDED && settings.ip[0]) {
    netif_t *n;
    LIST_FOREACH(n, net_get_if_list(), if_list) {
      memcpy(n->ip_addr, settings.ip, 4);
      memcpy(n->netmask, settings.nm, 4);
      memcpy(n->gateway, settings.gw, 4);
      memcpy(n->dns, settings.dns[0], 4);
      for (int i = 0; i < 4; i++)
        n->broadcast[i] = settings.ip[i] | ~settings.nm[i];
    }
  }
  if (net_init(0) < 0 || !net_default_dev || !net_default_dev->ip_addr[0]) {
    net_shutdown();
    return "The network did not give this console an address.\n\nCheck the cable and the router.";
  }
  return nullptr;
}

const char *StartModem() {
  Message = "Dialing...";
  if (ppp_init() < 0)
    return "The modem could not be started.";
  const flashrom_ispcfg_t &settings = SavedSettings();
  const bool have_login = (settings.valid_fields & FLASHROM_ISP_PPP_USER) && settings.ppp_login[0];
  const int blind = (settings.valid_fields && (settings.flags & FLASHROM_ISP_BLIND_DIAL)) ? 1 : 0;
  int error = ppp_modem_init(Phone_number, blind, nullptr);
  if (error < 0) {
    ppp_shutdown();
    return error == -2 ? "There is no dial tone.\n\nCheck the phone line." : "Nothing answered the call.";
  }
  Message = "Logging in...";
  // What people run at home instead of a provider takes any name
  ppp_set_login(have_login ? settings.ppp_login : "dream", have_login ? settings.ppp_passwd : "cast");
  if (ppp_connect() < 0) {
    modem_disconnect();
    modem_shutdown();
    ppp_shutdown();
    return "The connection was refused after dialing.";
  }
  // This has an address already, so it only sets up sockets
  if (net_init(0) < 0) {
    DC_StopNetwork();
    return "The network could not be started.";
  }
  return nullptr;
}

void *StartThread(void *) {
  const char *error = Is_modem ? StartModem() : StartAdapter();
  if (error)
    Message = error;
  State = error ? DC_NetState::Failed : DC_NetState::Up;
  dbglog(DBG_INFO, "network: %s\n", error ? error : DC_NetworkAddress());
  return nullptr;
}

} // namespace

bool DC_NeedsModem() {
  if (HaveAdapter() || (State == DC_NetState::Up && Is_modem))
    return false;
  static const bool found = [] {
    const bool ok = modem_init() != 0;
    if (ok)
      modem_shutdown();
    return ok;
  }();
  return found;
}

const char *DC_SavedPhoneNumber() {
  const flashrom_ispcfg_t &settings = SavedSettings();
  static char number[sizeof(settings.phone1) + 1];
  if (settings.valid_fields & FLASHROM_ISP_PHONE1)
    memcpy(number, settings.phone1, sizeof(settings.phone1));
  return number;
}

void DC_StartNetwork(const char *phone_number) {
  if (DC_NetworkState() == DC_NetState::Up || State == DC_NetState::Starting)
    return;
  Is_modem = !HaveAdapter();
  if (Is_modem && !DC_NeedsModem()) {
    Message = "There is no Broadband Adapter, LAN Adapter or modem.";
    State = DC_NetState::Failed;
    return;
  }
  snprintf(Phone_number, sizeof(Phone_number), "%s", phone_number ? phone_number : "");
  State = DC_NetState::Starting;
  if (!thd_create(true, StartThread, nullptr)) {
    Message = "Out of memory.";
    State = DC_NetState::Failed;
  }
}

DC_NetState DC_NetworkState() {
  if (State == DC_NetState::Up && Is_modem && !modem_is_connected())
    DC_StopNetwork(); // the other end hung up
  return State;
}

const char *DC_NetworkMessage() { return Message; }

bool DC_NetworkIsModem() { return Is_modem; }

const char *DC_NetworkAddress() {
  static char text[16];
  const uint8_t none[4] = {};
  const uint8_t *ip = net_default_dev ? net_default_dev->ip_addr : none;
  snprintf(text, sizeof(text), "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
  return text;
}

void DC_StopNetwork() {
  if (State == DC_NetState::Starting)
    return;
  net_shutdown();
  if (Is_modem) {
    if (modem_is_connected())
      modem_disconnect();
    modem_shutdown();
    ppp_shutdown();
  }
  State = DC_NetState::Down;
}
