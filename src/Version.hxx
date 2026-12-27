#pragma once
/*
  Copyright (c) 2026 Matthew H. Reilly (kb1vc)
  All rights reserved.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:

  Redistributions of source code must retain the above copyright
  notice, this list of conditions and the following disclaimer.
  Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions and the following disclaimer in the
  documentation and/or other materials provided with the distribution.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
  FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
  COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
  INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
  BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
  LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
  CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN
  ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
  POSSIBILITY OF SUCH DAMAGE.
*/

#include <string>

// SoDaRadio version accessors.
//
// Callers that need the build-time SoDaRadio version or git ID
// strings should include this header and call SoDa::getVersion() /
// SoDa::getGitID() rather than referencing the SoDaRadio_VERSION /
// SoDaRadio_GIT_ID macros from "version.h" directly.  Doing that
// means "version.h" is #include'd in exactly one translation unit
// (Version.cxx), so every `git pull` (which restamps version.h)
// recompiles just Version.cxx -- not every file that happens to want
// to say what version it is.

namespace SoDa {
  /**
   * @brief SoDaRadio semver string, e.g. "12.9.0".
   *
   * Returns a reference to a function-local static, so the first
   * call constructs the string and every subsequent call returns
   * the same object with zero overhead.
   */
  const std::string & getVersion();

  /**
   * @brief Build-time git identifier, e.g. "raspberry_pi_port:cc3352a".
   *
   * Same storage pattern as getVersion().
   */
  const std::string & getGitID();
}
