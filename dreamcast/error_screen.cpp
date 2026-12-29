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


// Shows fatal errors on the TV, as there is rarely anything on the serial port to print them to

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cxxabi.h>
#include <initializer_list>

#include <dc/asic.h>
#include <dc/biosfont.h>
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <dc/mmu.h>
#include <dc/pvr.h>
#include <dc/spu.h>
#include <dc/vblank.h>
#include <dc/video.h>
#include <arch/arch.h>
#include <arch/irq.h>
#include <arch/stack.h>
#include <kos/dbgio.h>
#include <kos/dbglog.h>
#include <kos/thread.h>

#include "debug.h"

namespace {

// Writes lines of text on the screen from the top
class Screen {
  static constexpr int COLUMNS = 48, ROWS = 16, LEFT = 32, TOP = 40;

  // The functions of KallistiOS for this can't be used after a crash, as they wait for a lock
  static void Draw(char c, int left, int top) {
    const uint8_t *glyph = bfont_find_char(c); // 12 bits for each row
    for (int y = 0; y < BFONT_HEIGHT; y++) {
      const uint8_t *b = glyph + y / 2 * 3;
      const int bits = (y & 1) ? (b[1] & 0xF) << 8 | b[2] : b[0] << 4 | b[1] >> 4;
      for (int x = 0; x < BFONT_THIN_WIDTH; x++) {
        if (bits & (0x800 >> x))
          vram_s[(top + y) * 640 + left + x] = 0xFFFF;
      }
    }
  }

public:
  int row = 0;

  void Print(const char *text) {
    while (*text && row < ROWS) {
      char line[COLUMNS + 1];
      int n = 0;
      while (text[n] && text[n] != '\n' && n < COLUMNS)
        n++;
      // Break long lines between words if there are any
      if (n == COLUMNS && text[n] && text[n] != '\n') {
        int space = n;
        while (space > 0 && text[space] != ' ')
          space--;
        if (space > 0)
          n = space;
      }
      for (int i = 0; i < n; i++)
        line[i] = text[i] >= ' ' && text[i] < 127 ? text[i] : ' ';
      line[n] = '\0';
      for (int i = 0; i < n; i++)
        Draw(line[i], LEFT + i * BFONT_THIN_WIDTH, TOP + row * BFONT_HEIGHT);
      row++;
      text += n;
      if (*text == '\n' || *text == ' ')
        text++;
    }
  }
  void PrintLast(const char *text) {
    row = ROWS - 1;
    Print(text);
  }
};

extern "C" void irq_dump_regs(int code, irq_t evt); // KallistiOS prints this to the serial port

// Works at any time, even after a crash or while the graphics chip is busy
void TakeDisplay(uint16_t color) {
  PVR_SET(PVR_RESET, PVR_RESET_ALL);
  PVR_SET(PVR_RESET, PVR_RESET_NONE);
  vid_set_mode(DM_640x480, PM_RGB565);
  // vid_clear() needs a lock, which isn't possible here
  for (int i = 0; i < 640 * 480; i++)
    vram_s[i] = color;
}

// Whatever on the stack looks like a return address, as the code keeps no frame pointers
void PrintStack(Screen &screen, uint32_t sp, int most = 20) {
  char text[256];
  int length = snprintf(text, sizeof(text), " \nstack");
  const auto *stack = reinterpret_cast<const uint32_t *>(sp & ~3);
  if (sp >= 0x8c010000 && sp < 0x8d000000 - 4096) {
    for (int i = 0, found = 0; i < 512 && found < most; i++) {
      if (!(stack[i] & 1) && arch_valid_text_address(stack[i])) {
        length += snprintf(text + length, sizeof(text) - length, " %08lX", stack[i]);
        found++;
      }
    }
  }
  screen.Print(text);
}

// Runs when the processor stops the program. Interrupts are off, and other threads don't run anymore.
void ShowCrash(irq_t event, irq_context_t *context, void *) {
  static bool crashed = false;
  if (!crashed) { // or this crashed too
    crashed = true;
    irq_dump_regs(1, event);
    TakeDisplay(8 << 11); // dark red

    Screen screen;
    char text[256];
    const uint32_t *r = context->r;
    snprintf(text, sizeof(text), "Descent 3 has crashed\nPlease note or photograph this:\n \n"
             "error %03X  PC %08lX  PR %08lX\n \n", static_cast<unsigned>(event), context->pc, context->pr);
    screen.Print(text);
    for (int i = 0; i < 16; i += 4) {
      snprintf(text, sizeof(text), "R%-2d %08lX %08lX %08lX %08lX\n", i, r[i], r[i + 1], r[i + 2], r[i + 3]);
      screen.Print(text);
    }
    PrintStack(screen, r[15]);
  }
  for (;;) {
  }
}

// Why the program gives up, if known
char Reason[160];

void NoteFailedCheck(const char *file, int line, const char *expression, const char *message, const char *) {
  const char *name = strrchr(file, '/');
  snprintf(Reason, sizeof(Reason), "%s:%d %s", name ? name + 1 : file, line, message ? message : expression);
  dbglog(DBG_CRITICAL, "Assertion failed: %s\n", Reason);
  abort();
}

// What every thread is doing. If the game hangs, holding A, B, X, Y and Start for two seconds shows it.
void ShowThreads() {
  TakeDisplay(4 << 5); // dark green
  Screen screen;
  screen.Print("Descent 3 was interrupted\nPlease note or photograph this:\n ");
  static uint32_t game_stack = 0;
  thd_each(
      [](kthread_t *thread, void *screen) {
        if (thread == thd_get_idle())
          return 0;
        if (strcmp(thread->label, "game") == 0)
          game_stack = thread->context.r[15];
        char text[128];
        snprintf(text, sizeof(text), "%.12s: %.30s\n  PC %08lX  PR %08lX", thread->label,
                 thread->state == STATE_WAIT && thread->wait_msg ? thread->wait_msg : "running", thread->context.pc,
                 thread->context.pr);
        static_cast<Screen *>(screen)->Print(text);
        return 0;
      },
      &screen);
  PrintStack(screen, game_stack, 15);
  for (;;) {
  }
}

// Runs in an interrupt, once for each picture on the TV
void WatchButtons(uint32_t, void *) {
  constexpr uint32_t ALL = CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START;
  static int held = 0;
  maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
  const auto *state = dev ? static_cast<const cont_state_t *>(maple_dev_status(dev)) : nullptr;
  held = state && (state->buttons & ALL) == ALL ? held + 1 : 0;
  if (held == 120)
    ShowThreads();
}

} // namespace

// The C++ library's own takes 64 KB, only to print the type of an exception that nothing catches in a readable form. When this
// fails, it prints the type's name as it is.
extern "C" char *__cxxabiv1::__cxa_demangle(const char *, char *, size_t *, int *status) {
  if (status)
    *status = -1; // out of memory
  return nullptr;
}

// KallistiOS's own ends the program, which leaves a black screen or restarts the console, without saying why
extern "C" [[noreturn]] void __wrap_arch_abort() {
  irq_disable();
  static bool shown = false;
  if (!shown) {
    shown = true;
    dbgio_printf("Aborted: %s\n", Reason);
    TakeDisplay(8 << 11);
    Screen screen;
    screen.Print("Descent 3 has stopped\nPlease note or photograph this:\n ");
    screen.Print(Reason[0] ? Reason : "abort()");
    char text[64];
    snprintf(text, sizeof(text), " \nPR %08lX", reinterpret_cast<uint32_t>(__builtin_return_address(0)));
    screen.Print(text);
    PrintStack(screen, reinterpret_cast<uint32_t>(__builtin_frame_address(0)));
  }
  for (;;) {
  }
}

extern "C" [[noreturn]] void __wrap_arch_panic(const char *why) {
  snprintf(Reason, sizeof(Reason), "%s", why);
  __wrap_arch_abort();
}

// Only stops the hardware, as arch_abort() does: a proper shutdown has to be done by the first thread
void DC_Restart() {
  PVR_SET(PVR_RESET, PVR_RESET_ALL);
  PVR_SET(PVR_RESET, PVR_RESET_NONE);
  maple_dma_stop();
  spu_disable();
  irq_disable();
  mmu_shutdown_basic(); // see virtual_memory.cpp
  arch_reboot();
}

void DC_ShowCrashes() {
  assert_set_handler(NoteFailedCheck);
  vblank_handler_add(WatchButtons, nullptr);
  irq_set_handler(EXC_UNHANDLED_EXC, ShowCrash, nullptr);
  irq_set_handler(EXC_DOUBLE_FAULT, ShowCrash, nullptr);
}

int Debug_ErrorBox(int, const char *topstring, const char *title, const char *bottomstring) {
  dbglog(DBG_CRITICAL, "%s: %s\n%s\n", title, topstring, bottomstring);

  // Take the display back from the 3D hardware. pvr_shutdown() doesn't return if this is in the middle of a picture.
  for (int event : {ASIC_EVT_PVR_OPAQUEDONE, ASIC_EVT_PVR_TRANSDONE, ASIC_EVT_PVR_PTDONE, ASIC_EVT_PVR_RENDERDONE_TSP}) {
    asic_evt_disable(event, ASIC_IRQ_DEFAULT);
    asic_evt_remove_handler(event);
  }
  thd_sleep(50); // the last finished picture may still be waiting to be shown
  TakeDisplay(64 >> 3); // dark blue

  Screen screen;
  screen.Print(title);
  screen.row++;
  screen.Print(topstring);
  screen.row++;
  screen.Print(bottomstring);
  screen.PrintLast("Press Start to exit");

  auto start_held = [] {
    maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    auto *state = dev ? static_cast<cont_state_t *>(maple_dev_status(dev)) : nullptr;
    return state && (state->buttons & CONT_START);
  };
  while (start_held())
    thd_sleep(20);
  while (!start_held())
    thd_sleep(20);
  return 0;
}

int Debug_MessageBox(int, const char *title, const char *str) { return Debug_ErrorBox(0, str, title, ""); }
