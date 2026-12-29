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


// Replacements for C library functions, put in place with the linker's --wrap option (see CMakeLists.txt)

#include <cerrno>
#include <dirent.h>
#include <sys/stat.h>

extern "C" struct dirent *__real_readdir(DIR *dir);

// The RAM disk sets errno to EBADF at the end of a directory, which std::filesystem takes for a failure
extern "C" struct dirent *__wrap_readdir(DIR *dir) {
  const int saved = errno;
  struct dirent *entry = __real_readdir(dir);
  if (!entry && dir && errno == EBADF)
    errno = saved;
  return entry;
}

extern "C" int __real_stat(const char *path, struct stat *buf);

// Without a disc the drive reports ENODEV, for which std::filesystem::exists() throws. There just is no such file.
extern "C" int __wrap_stat(const char *path, struct stat *buf) {
  const int result = __real_stat(path, buf);
  if (result != 0 && (errno == ENODEV || errno == ENXIO))
    errno = ENOENT;
  return result;
}
