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

// A small dlopen() for KallistiOS, which has no dynamic linker that fits how the engine uses one.
//
// Modules are relocatable objects made with "ld -r" (see dreamcast/CMakeLists.txt). Everything a module needs from
// the main program is looked up in DC_exports, which the build generates from what the modules leave undefined.
// Only the section data stays in memory once a module is loaded.

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include <kos/fs.h>
#include <kos/cache.h>
#include <kos/elf.h>

#include "../hog_io.h"
#include "../virtual_memory.h"
#include "dc_exports.h"
#include "dlfcn.h"

#define DC_STRINGIFY_(x) #x
#define DC_STRINGIFY(x) DC_STRINGIFY_(x)

namespace {

constexpr uint32_t RELOC_NONE = 0;
constexpr uint32_t RELOC_DIR32 = 1;
constexpr uint32_t RELOC_REL32 = 2;
constexpr uint16_t ET_RELOCATABLE = 1;

struct Export {
  char *name;
  void *addr;
};

struct Module {
  uint8_t *image = nullptr;
  std::vector<Export> exports;
  std::vector<void (*)()> destructors;

  ~Module() {
    for (auto &e : exports)
      free(e.name);
    if (!VM_ReturnBlock(image))
      free(image);
  }
};

char Error_text[160];
bool Error_set = false;

void SetError(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vsnprintf(Error_text, sizeof(Error_text), fmt, args);
  va_end(args);
  Error_set = true;
}

void *FindMainSymbol(const char *name) {
  auto *end = DC_exports + DC_num_exports;
  auto *it = std::lower_bound(DC_exports, end, name,
                              [](const DC_export &e, const char *n) { return strcmp(e.name, n) < 0; });
  return it != end && !strcmp(it->name, name) ? it->addr : nullptr;
}

// A module file, read all at once as the disc drive is slow at finding the many parts of one
struct ModuleFile {
  uint8_t *data = nullptr;
  size_t size = 0;

  explicit ModuleFile(const char *filename) {
    const file_t fd = DC_Open(filename);
    if (fd == FILEHND_INVALID)
      return;
    size = fs_total(fd);
    data = static_cast<uint8_t *>(VM_Malloc((size + 31) & ~31));
    if (!data || !DC_Read(fd, data, size))
      Close();
    DC_Close(fd);
  }
  ModuleFile(const ModuleFile &) = delete;
  ModuleFile &operator=(const ModuleFile &) = delete;
  ~ModuleFile() { Close(); }
  void Close() {
    free(data);
    data = nullptr;
    size = 0;
  }
};

bool ReadAt(const ModuleFile &f, uint32_t offset, void *dest, size_t size) {
  if (offset > f.size || size > f.size - offset)
    return false;
  memcpy(dest, f.data + offset, size);
  return true;
}

// Relocation targets aren't always aligned
void AddWord(uint8_t *where, uint32_t value) {
  uint32_t word;
  memcpy(&word, where, sizeof(word));
  word += value;
  memcpy(where, &word, sizeof(word));
}

std::unique_ptr<Module> Load(const char *filename) {
  ModuleFile file(filename);
  if (!file.data) {
    SetError("%s: not found", filename);
    return nullptr;
  }

  elf_hdr_t hdr;
  if (!ReadAt(file, 0, &hdr, sizeof(hdr)) || memcmp(hdr.ident, "\177ELF", 4) != 0 || hdr.machine != EM_SH ||
      hdr.type != ET_RELOCATABLE || hdr.shentsize != sizeof(elf_shdr_t)) {
    SetError("%s: not a Dreamcast module", filename);
    return nullptr;
  }

  std::vector<elf_shdr_t> sections(hdr.shnum);
  if (!ReadAt(file, hdr.shoff, sections.data(), sections.size() * sizeof(elf_shdr_t))) {
    SetError("%s: truncated", filename);
    return nullptr;
  }

  // Lay out the sections which stay in memory
  uint32_t total = 0;
  const elf_shdr_t *symtab_hdr = nullptr;
  for (auto &s : sections) {
    if (s.type == SHT_SYMTAB)
      symtab_hdr = &s;
    if (!(s.flags & SHF_ALLOC))
      continue;
    const uint32_t align = std::max<uint32_t>(s.addralign, 1);
    total = (total + align - 1) & ~(align - 1);
    s.addr = total;
    total += s.size;
  }
  if (!symtab_hdr || symtab_hdr->link >= sections.size()) {
    SetError("%s: no symbols", filename);
    return nullptr;
  }

  auto mod = std::make_unique<Module>();
  // Game modes are too large for what KallistiOS has to itself
  if (total > 64 * 1024)
    mod->image = static_cast<uint8_t *>(VM_TakeBlock(total));
  if (!mod->image)
    mod->image = static_cast<uint8_t *>(aligned_alloc(32, (total + 31) & ~31));
  if (!mod->image) {
    SetError("%s: out of memory (%u bytes)", filename, static_cast<unsigned>(total));
    return nullptr;
  }
  for (const auto &s : sections) {
    if (!(s.flags & SHF_ALLOC))
      continue;
    if (s.type == SHT_NOBITS) {
      memset(mod->image + s.addr, 0, s.size);
    } else if (!ReadAt(file, s.offset, mod->image + s.addr, s.size)) {
      SetError("%s: truncated", filename);
      return nullptr;
    }
  }

  std::vector<elf_sym_t> symbols(symtab_hdr->size / sizeof(elf_sym_t));
  std::vector<char> names(sections[symtab_hdr->link].size + 1, '\0');
  if (!ReadAt(file, symtab_hdr->offset, symbols.data(), symbols.size() * sizeof(elf_sym_t)) ||
      !ReadAt(file, sections[symtab_hdr->link].offset, names.data(), names.size() - 1)) {
    SetError("%s: truncated", filename);
    return nullptr;
  }

  // Turn symbol values into addresses
  for (size_t i = 1; i < symbols.size(); i++) {
    elf_sym_t &sym = symbols[i];
    if (sym.name >= names.size()) {
      SetError("%s: bad symbol", filename);
      return nullptr;
    }
    const char *name = names.data() + sym.name;
    const int bind = ELF32_ST_BIND(sym.info);
    if (sym.shndx == SHN_UNDEF) {
      void *addr = FindMainSymbol(name);
      if (!addr && bind != STB_WEAK) {
        SetError("%s: undefined symbol %s", filename, name);
        return nullptr;
      }
      sym.value = reinterpret_cast<uint32_t>(addr);
    } else if (sym.shndx < sections.size() && (sections[sym.shndx].flags & SHF_ALLOC)) {
      sym.value += reinterpret_cast<uint32_t>(mod->image) + sections[sym.shndx].addr;
      if (bind == STB_GLOBAL && ELF32_ST_TYPE(sym.info) == STT_FUNC)
        mod->exports.push_back({strdup(name), reinterpret_cast<void *>(sym.value)});
    }
  }

  // Relocate, a piece at a time as these tables are large
  std::vector<elf_rela_t> relocs(256);
  for (const auto &s : sections) {
    if (s.type == SHT_REL) {
      SetError("%s: unsupported relocation table", filename);
      return nullptr;
    }
    if (s.type != SHT_RELA || s.info >= sections.size() || !(sections[s.info].flags & SHF_ALLOC))
      continue;
    const elf_shdr_t &target = sections[s.info];
    uint8_t *base = mod->image + target.addr;
    const size_t count = s.size / sizeof(elf_rela_t);
    for (size_t done = 0; done < count;) {
      const size_t n = std::min(count - done, relocs.size());
      if (!ReadAt(file, s.offset + done * sizeof(elf_rela_t), relocs.data(), n * sizeof(elf_rela_t))) {
        SetError("%s: truncated", filename);
        return nullptr;
      }
      for (size_t i = 0; i < n; i++) {
        const elf_rela_t &r = relocs[i];
        const uint32_t type = r.info & 0xFF, sym = r.info >> 8;
        if (type == RELOC_NONE)
          continue;
        if (sym >= symbols.size() || r.offset + 4 > target.size || (type != RELOC_DIR32 && type != RELOC_REL32)) {
          SetError("%s: unsupported relocation %u", filename, static_cast<unsigned>(type));
          return nullptr;
        }
        uint32_t value = symbols[sym].value + r.addend;
        if (type == RELOC_REL32)
          value -= reinterpret_cast<uint32_t>(base + r.offset);
        AddWord(base + r.offset, value);
      }
      done += n;
    }
  }

  icache_sync_range(reinterpret_cast<uintptr_t>(mod->image), total);

  // Constructors run now, destructors when it is closed. .ctors runs backwards, the arrays forwards.
  const char *section_names = nullptr;
  std::vector<char> shstr;
  if (hdr.shstrndx < sections.size()) {
    shstr.resize(sections[hdr.shstrndx].size + 1, '\0');
    if (ReadAt(file, sections[hdr.shstrndx].offset, shstr.data(), shstr.size() - 1))
      section_names = shstr.data();
  }
  file.Close();
  std::vector<void (*)()> constructors;
  for (const auto &s : sections) {
    if (!(s.flags & SHF_ALLOC) || !section_names || s.name >= shstr.size())
      continue;
    auto *first = reinterpret_cast<void (**)()>(mod->image + s.addr);
    auto *last = first + s.size / sizeof(*first);
    const char *name = section_names + s.name;
    if (!strncmp(name, ".init_array", 11))
      constructors.insert(constructors.end(), first, last);
    else if (!strncmp(name, ".ctors", 6))
      constructors.insert(constructors.end(), std::make_reverse_iterator(last), std::make_reverse_iterator(first));
    else if (!strncmp(name, ".fini_array", 11))
      mod->destructors.insert(mod->destructors.end(), std::make_reverse_iterator(last),
                              std::make_reverse_iterator(first));
    else if (!strncmp(name, ".dtors", 6))
      mod->destructors.insert(mod->destructors.end(), first, last);
  }
  for (auto fn : constructors) {
    if (fn && fn != reinterpret_cast<void (*)()>(-1))
      fn();
  }
  return mod;
}

} // namespace

extern "C" void *dlopen(const char *filename, int) { return Load(filename).release(); }

extern "C" void *dlsym(void *handle, const char *symbol) {
  // The compiler adds this to C names
  constexpr const char *prefix = DC_STRINGIFY(__USER_LABEL_PREFIX__);
  const size_t prefix_len = strlen(prefix);
  for (const auto &e : static_cast<Module *>(handle)->exports) {
    if (!strncmp(e.name, prefix, prefix_len) && !strcmp(e.name + prefix_len, symbol))
      return e.addr;
  }
  SetError("undefined symbol %s", symbol);
  return nullptr;
}

extern "C" int dlclose(void *handle) {
  auto *mod = static_cast<Module *>(handle);
  for (auto fn : mod->destructors) {
    if (fn && fn != reinterpret_cast<void (*)()>(-1))
      fn();
  }
  delete mod;
  return 0;
}

extern "C" char *dlerror() {
  if (!Error_set)
    return nullptr;
  Error_set = false;
  return Error_text;
}
