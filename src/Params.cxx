/*
Copyright (c) 2013, Matthew H. Reilly (kb1vc)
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

#include "Params.hxx"
#include <iostream>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <SoDa/Format.hxx>
#include <SoDa/Utils.hxx>

SoDa::Params::Params(int argc, char * argv[])
{

  cmd
    .addV<std::string>(&load_list, "load", 'l',
     "one or more shared library objects, each containing a SoDa::Thread object")
    .add<std::string>(&radio_args, "devargs", 'u', "",
     "extra parameters to pass to device creator (e.g. device id, address, type)")
    .add<std::string>(&config_filename, "config", 'c', "~/.soda/config.xml",
     "configuration file for initial settings")
    .add<std::string>(&server_sock_basename, "uds_name", 'S', "",
     "unix domain socket basename for server to UI client message channels.  "
     "Default: computed under $XDG_RUNTIME_DIR/soda/ (preferred) or "
     "/tmp/soda_<uid>/ (fallback); both created 0700 per-user to keep the "
     "UDS endpoints out of a world-writable directory.")
    .add<std::string>(&audio_portname, "audio", 'a', "default",
     "Audio device name for ALSA audio.")
    .addP(&force_integer_N_mode, "intN", 'N',
     "Force Integer-N synthesis for front-end local oscillators")
    .addP(&force_frac_N_mode, "fracN", 'F', 
     "Force Fractional-N synthesis for front-end local oscillators")
    .add<unsigned int>(&debug_level, "debug", 'D', 0,
     "Enable debug messages for value > 0.  Higher values may produce more detail.")
    .addP(&no_parent_watch, "no-parent-watch", 'W',
     "Keep running when the parent process exits (macOS; on Linux the GUI controls this)")
    ;


  // do we need a help message?
  if(!cmd.parse(argc, argv)) exit(-1);

  if(cmd.numPosArgs() < 1) {
    std::cerr << "Usage: " << argv[0] << " <radio-type> [options]\n"
              << "  radio-type: USRP, Pluto, RTLSDR\n";
    exit(-1);
  }
  radio_type = cmd.getPosArg(0);

  hw_sample_rate = 625000.0;

  // set the present variables
  if(!force_integer_N_mode && !force_frac_N_mode) {
    force_integer_N_mode = true;
  }
  // when we're asked for loadable modules, we also scan the SODA_LOAD_LIBS env variable.
  load_list_env_appended = false;

  // If --uds_name was not specified, pick a per-user directory and put the
  // sockets there.  The previous default (/tmp/SoDa_) put UDS endpoints
  // directly in /tmp, which is 1777/world-writable.  That let any local
  // user bind to the predictable path before we did (DoS), and racing
  // between our unlink() and bind() exposed a TOCTOU window.  Moving the
  // sockets into a 0700 per-user directory closes both.  qtgui /
  // shortgui launchers pass --uds_name explicitly via QTemporaryDir and
  // are unaffected.
  if(server_sock_basename.empty()) {
    std::string dir;
    const char * xdg = getenv("XDG_RUNTIME_DIR");
    if(xdg != NULL && xdg[0] != '\0') {
      dir = std::string(xdg) + "/soda";
    } else {
      dir = SoDa::Format("/tmp/soda_%0").addI((int)getuid()).str();
    }

    if(mkdir(dir.c_str(), 0700) < 0 && errno != EEXIST) {
      std::cerr << "Params: cannot create socket directory [" << dir
                << "]: " << strerror(errno) << std::endl;
      exit(-1);
    }

    // Verify the directory is a real dir, owned by us, and not group/other
    // writable.  lstat (not stat) so we never follow a symlink that an
    // attacker could have planted at the dir path.
    struct stat st;
    if(lstat(dir.c_str(), &st) < 0) {
      std::cerr << "Params: cannot lstat socket directory [" << dir
                << "]: " << strerror(errno) << std::endl;
      exit(-1);
    }
    if(!S_ISDIR(st.st_mode)) {
      std::cerr << "Params: socket directory [" << dir
                << "] is not a directory (maybe a symlink)" << std::endl;
      exit(-1);
    }
    if(st.st_uid != getuid()) {
      std::cerr << "Params: socket directory [" << dir
                << "] is owned by uid " << st.st_uid
                << ", not us (" << getuid() << ")" << std::endl;
      exit(-1);
    }
    if((st.st_mode & 0077) != 0) {
      // Pre-existing dir with wider perms.  Tighten it (we already proved
      // we own it) rather than leave the sockets exposed.
      if(chmod(dir.c_str(), 0700) < 0) {
        std::cerr << "Params: cannot tighten perms on socket directory ["
                  << dir << "]: " << strerror(errno) << std::endl;
        exit(-1);
      }
    }

    // Pick the basename.  Default is `<dir>/soda_`.  If another
    // SoDaServer is already listening at that path, fall back to a
    // PID-suffixed basename so a second standalone instance "just
    // works" instead of fighting over the same socket.  Each
    // candidate basename produces two sockets at <base>_cmd and
    // <base>_wfall; we only probe _cmd because the two are always
    // created together.
    std::string candidate = dir + "/soda_";
    {
      std::string probe_path = candidate + "_cmd";
      if(probe_path.size() < sizeof(((struct sockaddr_un*)0)->sun_path)) {
        int probe_fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if(probe_fd >= 0) {
          struct sockaddr_un pa;
          memset(&pa, 0, sizeof(pa));
          pa.sun_family = AF_UNIX;
          memcpy(pa.sun_path, probe_path.c_str(), probe_path.size());
          // connect() against a non-blocking UDS is synchronous enough
          // in practice -- we're on the local box, no DNS, no routing.
          if(connect(probe_fd, (struct sockaddr *)&pa, sizeof(pa)) == 0) {
            // A live SoDaServer is already bound here.  Switch to a
            // PID-suffixed basename so we don't trample on its socket.
            candidate = SoDa::Format("%0/soda_%1_").addS(dir).addI((int)getpid()).str();
          }
          // ECONNREFUSED / ENOENT / anything else => no live server,
          // keep the default candidate.
          close(probe_fd);
        }
      }
    }
    server_sock_basename = candidate;
    std::cerr << "SoDaServer: UDS basename = " << server_sock_basename
              << std::endl;
  }
}


const std::vector<std::string> & SoDa::Params::getLibs() {
  // note that this will append
  if(!load_list_env_appended) {
    // did we set an env variable
    char * envlibs_str = getenv("SODA_LOAD_LIBS");
    if(envlibs_str != NULL) {
      std::string envlibs(envlibs_str);
      std::list<std::string> spl;
      spl = SoDa::split(envlibs, ", ");
      for(auto e : spl) {
	load_list.push_back(e);
      }
    }
  }
  load_list_env_appended = true;
  return load_list; 
}
