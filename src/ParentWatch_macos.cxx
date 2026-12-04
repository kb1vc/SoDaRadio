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

#include "ParentWatch.hxx"

#include <sys/types.h>
#include <sys/event.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>

#include <iostream>
#include <thread>

// macOS has no PR_SET_PDEATHSIG.  Ask the kernel (kqueue EVFILT_PROC /
// NOTE_EXIT) to tell us when our parent exits, and then do what the Linux
// kernel would have done: send ourselves SIGTERM.  SoDaServer installs no
// SIGTERM handler, so the default action terminates the process -- the
// same outcome as on Linux.
void SoDa::ParentWatch::start() {
  pid_t parent = getppid();

  // Parent pid 1 means we were started by launchd (or were already
  // orphaned); either way there is no meaningful parent to watch.
  if (parent == 1) return;

  int kq = kqueue();
  if (kq < 0) {
    std::cerr << "SoDa::ParentWatch: kqueue() failed; server will not exit with its parent\n";
    return;
  }

  struct kevent ev;
  EV_SET(&ev, parent, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
  if (kevent(kq, &ev, 1, nullptr, 0, nullptr) < 0) {
    int err = errno;
    close(kq);
    if (err == ESRCH) {
      // The parent exited between getppid() and registering the watch.
      kill(getpid(), SIGTERM);
    }
    else {
      std::cerr << "SoDa::ParentWatch: kevent() failed; server will not exit with its parent\n";
    }
    return;
  }

  std::thread([kq]() {
    struct kevent out;
    for (;;) {
      int n = kevent(kq, nullptr, 0, &out, 1, nullptr);
      if (n > 0) break;                       // parent exited
      if (n < 0 && errno != EINTR) {          // unexpected: stop watching
        close(kq);
        return;
      }
    }
    close(kq);
    kill(getpid(), SIGTERM);
  }).detach();
}
