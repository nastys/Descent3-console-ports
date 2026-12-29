/*
* Descent 3
* Copyright (C) 2024 Parallax Software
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

--- HISTORICAL COMMENTS FOLLOW ---

 *
 * Linux Main and any Linux specific code that MUST be in the main application
 * goes here.
 * $NoKeywords: $
 */

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>

#ifndef WIN32
#include <unistd.h>
#include <csignal>
#endif

#include <SDL3/SDL.h>

#include "gameloop.h"
#include "appdatabase.h"
#include "application.h"
#include "args.h"
#include "d3_version.h"
#include "ddio.h"
#include "descent.h"
#include "dedicated_server.h"
#include "init.h"
#include "log.h"
#include "config.h"
#include "pilot.h"

#ifdef WIN32
#include "debug.h"
#endif

#ifdef __DREAMCAST__
#include <arch/arch.h>
#include <arch/mmu.h>
#include <arch/irq.h>
#include <dc/fs_dcload.h>
#include <dc/maple.h>
#include <dc/pvr.h>
#include <dc/spu.h>
#include "sd_card.h"
#endif

std::filesystem::path orig_pwd;

static volatile char already_tried_signal_cleanup = 0;

void just_exit() {
  ddio_InternalClose(); // try to reset serial port.

  SDL_Quit();
#if defined(POSIX) && !defined(__DREAMCAST__)
  sync(); // just in case.
#endif
#ifdef __DREAMCAST__
  if (DC_HaveSdCard())
    DC_SyncSdCard();
  // Without dcload there is nothing to return to, and doing so would hang. Start the console again instead.
  if (dcload_type == DCLOAD_TYPE_NONE) {
    DC_Restart();
  }
#endif
  _exit(0);
}

#if defined(__DREAMCAST__)
#include <exception>
#include <new>
#include <kos/dbglog.h>
#include <kos/thread.h>
#include "debug.h"
#include "pserror.h"
#include "gamesequence.h"
#include "memory_card.h"
#include "../dreamcast/hog_io.h"

// The controller works the menus whenever the player isn't flying
bool DC_ControllerIsForPlaying = false;

static bool ControllerDrivesMenus() {
  if (DC_ControllerIsForPlaying) // while a button is being chosen for something
    return false;
  if (GetFunctionMode() != GAME_MODE || GetGameState() != GAMESTATE_LVLPLAYING) {
    DC_CloseNetgameScreen();
    return true;
  }
  return Game_interface_mode != GAME_INTERFACE || DC_NetgameScreenIsOpen();
}

// Uncaught exceptions would otherwise restart the console without a word
static void ShowUncaughtException() {
  const char *message = "Unknown exception";
  try {
    if (std::current_exception())
      throw;
  } catch (const std::bad_alloc &) {
    message = "Out of memory";
  } catch (const std::exception &e) {
    message = e.what();
  } catch (...) {
  }
  Debug_MessageBox(OSMBOX_OK, "Descent 3 has stopped", message);
  DC_Restart();
}

void install_signal_handlers() {
  DC_ControllerDrivesMenus = ControllerDrivesMenus;
  std::set_terminate(ShowUncaughtException);
}
#elif defined(POSIX)
void fatal_signal_handler(int signum) {
  switch (signum) {
  case SIGHUP:
  case SIGTRAP:
  case SIGABRT:
  case SIGBUS:
  case SIGFPE:
  case SIGILL:
  case SIGQUIT:
  case SIGSEGV:
  case SIGTERM:
  case SIGVTALRM:
  case SIGINT:
    if (already_tried_signal_cleanup)
      LOG_WARNING << "Recursive signal cleanup! Hard exit! AHHGGGG!";
    else {
      already_tried_signal_cleanup = 1;
      LOG_WARNING.printf("SIGNAL %d caught, aborting", signum);
      just_exit();
    } // else
    break;
  default:
    break;
  }

  _exit(-10);
}

void install_signal_handlers() {
  struct sigaction fact{};

  memset(&fact, 0, sizeof(fact));
  fact.sa_handler = fatal_signal_handler;

  const std::map<int, std::string> signals = {
      {SIGHUP, "SIGHUP"},
      {SIGABRT, "SIGABRT"},
      {SIGINT, "SIGINT"},
      {SIGBUS, "SIGBUS"},
      {SIGFPE, "SIGFPE"},
      {SIGILL, "SIGILL"},
      {SIGQUIT, "SIGQUIT"},
      {SIGSEGV, "SIGSEGV"},
      {SIGTERM, "SIGTERM"},
      {SIGXCPU, "SIGXCPU"},
      {SIGXFSZ, "SIGXFSZ"},
      {SIGVTALRM, "SIGVTALRM"},
      {SIGTRAP, "SIGTRAP"},
  };

  for (const auto &signal : signals) {
    if (sigaction(signal.first, &fact, nullptr) != 0) {
      LOG_WARNING << "SIG: Unable to install " << signal.second;
    }
  }
}
#else
void install_signal_handlers() { SetUnhandledExceptionFilter(RecordExceptionInfo); }
#endif

//	---------------------------------------------------------------------------
//	Define our operating system specific extensions to the gameos system
//	---------------------------------------------------------------------------
class oeD3LnxApp final : public oeLnxApplication {
  bool shutdown, final_shutdown;
  int old_screen_mode;

public:
  oeD3LnxApp(unsigned flags) : oeLnxApplication(flags) {
    Descent = this;
    shutdown = false;
    final_shutdown = false;
  }
  virtual ~oeD3LnxApp() { final_shutdown = true; };

  void run() { Descent3(); };
};

class oeD3LnxDatabase final : public oeLnxAppDatabase {
public:
  oeD3LnxDatabase() {
    char path[_MAX_PATH];
    char netpath[_MAX_PATH];

    // put directories into database

#ifdef EDITOR
    create_record("D3Edit");
#else
    create_record("Descent3");
#endif

    char *dir = getenv("D3_LOCAL");
    char *netdir = getenv("D3_DIR");

    if (!dir)
      strcpy(path, "");
    else
      strcpy(path, dir);

    if (!netdir)
      strcpy(netpath, "");
    else
      strcpy(netpath, netdir);

    write("local directory", path, strlen(path) + 1);
    write("net directory", netpath, strlen(netpath) + 1);
    Database = this;
  }
};

//	---------------------------------------------------------------------------
//	Main
//		creates all the OS objects and then runs Descent 3.
//		this is all this function should do.
//	---------------------------------------------------------------------------
#ifdef WIN32
int PASCAL WinMain(HINSTANCE hInst, HINSTANCE hPrevInst, LPSTR szCmdLine, int nCmdShow) {
  strupr(szCmdLine);
  GatherArgs(szCmdLine);
  bool enable_winconsole = FindArg("-winconsole");
#else
#ifdef __DREAMCAST__
static int GameMain(char *argv[]);

// The game needs more stack than programs are given at first
int main(int argc, char *argv[]) {
  static char *no_args[] = {const_cast<char *>("descent3"), nullptr};
  kthread_attr_t attr = {};
  attr.stack_size = 192 * 1024;
  attr.prio = PRIO_DEFAULT;
  attr.label = "game";
  kthread_t *thread = thd_create_ex(
      &attr, [](void *args) -> void * { return reinterpret_cast<void *>(GameMain(static_cast<char **>(args))); },
      argc > 0 && argv ? argv : no_args);
  if (thread)
    thd_join(thread, nullptr);
  return 0;
}

extern void DC_ShowCrashes(); // dreamcast/error_screen.cpp

static int GameMain(char *argv[]) {
  DC_ShowCrashes();
#else
int main(int argc, char *argv[]) {
#endif
  GatherArgs(argv);
#ifdef __DREAMCAST__
  // There is no command line, so options can be put in a file next to the game data
  if (FILE *args_file = DC_OpenFile((std::filesystem::path(SDL_GetBasePath()) / "args.txt").c_str())) {
    char line[256];
    if (fgets(line, sizeof(line), args_file)) {
      line[strcspn(line, "\r\n")] = '\0';
      if (line[0])
        GatherArgs(line);
    }
    fclose(args_file);
  }
#endif
  bool enable_winconsole = true;
#endif

  orig_pwd = std::filesystem::current_path();

  /* Set up the logging system */
#ifdef RELEASE
  plog::Severity log_level = plog::info;
#else
  plog::Severity log_level = plog::debug;
#endif

  int loglevel_farg = FindArg("-loglevel");
  if (loglevel_farg) {
    log_level = plog::severityFromString(GameArgs[loglevel_farg + 1]);
  }
#ifdef __DREAMCAST__
  else
    log_level = plog::fatal; // see below: some warnings come in every frame
#endif
  InitLog(log_level, FindArg("-logfile"), enable_winconsole);
#ifdef __DREAMCAST__
  // KallistiOS writes a message each time video, sound or main memory is full, although the game expects that. The serial
  // port takes 6 ms for each, whether anything is connected or not.
  if (!loglevel_farg)
    dbglog_set_level(DBG_CRITICAL);
#endif

  LOG_INFO.printf("Welcome to Descent 3 v%d.%d.%d %s", D3_MAJORVER, D3_MINORVER, D3_BUILD, D3_GIT_HASH);

#ifdef DEDICATED
  setenv("SDL_VIDEODRIVER", "dummy", 1);
#endif

  int rc = SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO);
  if (!rc) {
    LOG_FATAL.printf("SDL: SDL_Init() failed: %d: %s!", rc, SDL_GetError());
    return (0);
  }

  install_signal_handlers();

#ifdef __DREAMCAST__
  DC_RestoreFiles();
#endif

  // Initialize our OS Object.  This could be a game dependant OS object, or a default OS object.
  // Once we create it, if successful, we can start the game.
  int flags = 0;

  if (!FindArgChar("-dedicated", 'd')) {
#ifndef DEDICATED
    // check for a renderer

    if (FindArgChar("-nomousegrab", 'm')) {
      flags |= APPFLAG_NOMOUSECAPTURE;
    ddio_MouseSetGrab(false);
      }

    if (!FindArg("-sharedmemory")) {
      flags |= APPFLAG_NOSHAREDMEMORY;
    }
    flags |= APPFLAG_WINDOWEDMODE;


#else
    LOG_FATAL << "Error: \"--dedicated\" or \"-d\" flag required";
    return 0;
#endif

  } else {
    // Dedicated Server Mode
    flags |= OEAPP_CONSOLE;

    // service flag overrides others here in the group
    if (FindArg("-service")) {
      flags |= APPFLAG_USESERVICE;
    }
  }

  bool run_d3 = true;
#if defined(POSIX) && !defined(__DREAMCAST__)
  if (flags & APPFLAG_USESERVICE) {
    run_d3 = false;
    pid_t np = fork();
    if (np == -1) {
      LOG_WARNING << "Unable to fork process";
    }
    if (np == 0) {
      run_d3 = true;
      np = setsid();
      pid_t pp = getpid();
      LOG_INFO.printf("Successfully forked process [new sid=%d pid=%d]", np, pp);
    }
  }
#endif

  if (run_d3) {
    oeD3LnxApp d3(flags);
    oeD3LnxDatabase dbase;
    StartDedicatedServer();
    PreInitD3Systems();

    d3.init();
    d3.run();
  }

  just_exit();
  return 0;
}
