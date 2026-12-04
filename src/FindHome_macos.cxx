/*
  Copyright (c) 2026 Matthew H. Reilly (kb1vc)
  All rights reserved.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions are
  met:

  Redistributions of source code must retain the above copyright
  notice, this list of conditions and the following disclaimer.
  Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions and the following disclaimer in
  the documentation and/or other materials provided with the
  distribution.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
  HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
  DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
  OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include "FindHome.hxx"
extern "C" {
#include <libgen.h>
#include <limits.h>
#include <stdlib.h>
#include <mach-o/dyld.h>
}

#include <stdexcept>

/**
 * Find the directory in which the calling program resides.
 *
 * macOS has no procfs: ask dyld for the executable path, then resolve
 * any symlinks (e.g. a Homebrew bin/ link) to find the real directory.
 *
 * @return string pointing to the program's directory. 
 */
std::string findHome()
{
  char raw_path[PATH_MAX + 1] = {0};
  uint32_t size = sizeof(raw_path);
  if(_NSGetExecutablePath(raw_path, &size) != 0) {
    throw std::runtime_error("_NSGetExecutablePath: path buffer too small");
  }
  char execution_path[PATH_MAX + 1] = {0};
  if(realpath(raw_path, execution_path) == nullptr) {
    throw std::runtime_error("Couldn't resolve executable path");
  }
  char * mydir = dirname(execution_path);
  return std::string(mydir);
}
