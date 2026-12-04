/*
  Copyright (c) 2012, 2025, 2026 Matthew H. Reilly (kb1vc)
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

#include "UDSockets.hxx"

#include <iostream>
#include <unistd.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <SoDa/Format.hxx>

namespace SoDa {

  // Read exactly `nbytes` from `fd` into `ptr`, looping over partial reads.
  //
  // AF_UNIX SOCK_STREAM is a byte stream (POSIX), not a message protocol --
  // we don't get explicit boundaries.  In practice on Linux small writes
  // come out atomic in a single read, and that's what the surrounding code
  // has always leaned on.  But "in practice" is not a guarantee, and once
  // this helper is shared with IPSockets (TCP) partial reads become routine.
  // So treat mid-frame EAGAIN as "spin, the rest is coming" and first-call
  // EAGAIN as "nothing is here yet, caller should poll".
  //
  // Returns:
  //   nbytes       -- full frame received.
  //   0            -- nothing was available on the very first attempt.
  //   -1           -- hard error, EOF mid-frame, or peer-triggered failure.
  static int readN(int fd, void * ptr, unsigned int nbytes)
  {
    char * bptr = (char *) ptr;
    unsigned int left = nbytes;
    while(left > 0) {
      int ls = read(fd, bptr, left);
      if(ls > 0) {
        left -= ls;
        bptr += ls;
      }
      else if(ls == 0) {
        // Peer closed.  If we hadn't read anything yet, this is just
        // "nothing here"; otherwise we're mid-frame and sync is lost.
        return (left == nbytes) ? 0 : -1;
      }
      else {
        if(errno == EWOULDBLOCK || errno == EAGAIN) {
          // Nothing available at all => caller polls later.
          if(left == nbytes) return 0;
          // Mid-frame: the writer has started this frame and will
          // finish.  Spin until the kernel buffer catches up.
          continue;
        }
        // Real error.
        return -1;
      }
    }
    return (int) nbytes;
  }

  UD::ServerSocket::ServerSocket(const std::string & path)
  {
    int stat; 
    // create the socket. 
    server_socket = socket(AF_UNIX, SOCK_STREAM, 0);
  
    // init the debug flag  
    debug = false; 
  
    if(server_socket < 0) {
      std::cerr << "Failed to create server socket... I quit." << std::endl;
      exit(-1); 
    }

    int x = fcntl(server_socket, F_GETFL, 0);
    fcntl(server_socket, F_SETFL, x | O_NONBLOCK);
  
    // setup the server address
    bzero((char*) &server_address, sizeof(server_address));
    server_address.sun_family = AF_UNIX;
    // sun_path is a fixed-size buffer (108 bytes on Linux glibc).  The
    // previous strncpy used path.size() as the limit, which is the
    // source length and therefore does not prevent overflow -- a
    // --uds_name longer than sun_path would clobber the stack.  Bound
    // against the destination capacity before copying.
    if (path.size() >= sizeof(server_address.sun_path)) {
      throw SoDa::Exception(SoDa::Format("socket path [%0] too long (%1 bytes) for the name of a unix domain socket. (%2 bytes)")
			    .addS(path)
			    .addI(path.size())
			    .addI(sizeof(server_address.sun_path))
			    .str()
			    );
    }
    memcpy(server_address.sun_path, path.c_str(), path.size());
    server_address.sun_path[path.size()] = '\0';

    // Defense in depth before the unlink/bind sequence: if something
    // already occupies this path, refuse to touch it unless it's a
    // socket we own.  With the default server_sock_basename now living
    // in a 0700 per-user directory (see Params::Params), reaching this
    // branch with an attacker-planted file requires a compromise of the
    // owning account -- but the check is cheap and protects anyone who
    // overrode --uds_name to a less-private location.
    {
      struct stat st;
      if(lstat(path.c_str(), &st) == 0) {
        if(!S_ISSOCK(st.st_mode)) {
          std::cerr << "UD::ServerSocket: refusing to unlink non-socket at ["
                    << path << "] -- aborting" << std::endl;
          exit(-1);
        }
        if(st.st_uid != getuid()) {
          std::cerr << "UD::ServerSocket: refusing to unlink socket owned "
                    << "by uid " << st.st_uid << " at [" << path
                    << "] -- aborting" << std::endl;
          exit(-1);
        }
      }
      // else ENOENT (or other) -- unlink below will do its usual thing.
    }
    unlink(path.c_str());
    int len = sizeof(server_address); // strlen(server_address.sun_path) + sizeof(server_address.sun_family);

    mailbox_pathname = path; 

    // now bind it
    if (bind(server_socket, (struct sockaddr *) &server_address, len) < 0) {
      std::cerr << "Couldn't bind Unix domain socket at path " << path << " I quit." << std::endl;
      exit(-1); 
    }

    // now let the world know that we're ready for one and only one connection.
    stat = listen(server_socket, 1);
    if(stat < 0) {
      std::cerr << "Couldn't listen on Unix socket  " << path << " got " << errno << " I quit." << std::endl; 
      exit(-1); 
    }

    // mark the socket as "not ready" for input -- it needs to accept first.
    ready = false; 
  }

  UD::ClientSocket::ClientSocket(const std::string & path, int startup_timeout_count)
  {
    int retry_count;
    conn_socket = socket(AF_UNIX, SOCK_STREAM, 0);
    if(conn_socket < 0) {
      std::cerr << Format("Failed to create client socket on [%0]... I quit.\n")
	.addS(path); 
      exit(-1); 
    }

    mailbox_pathname = path;

    server_address.sun_family = AF_UNIX;
    // Same bounds concern as ServerSocket ctor: path.size() is the
    // source length, not the destination capacity.  Bound against
    // sizeof(sun_path) before copying.
    if (path.size() >= sizeof(server_address.sun_path)) {
      throw SoDa::Exception(SoDa::Format("socket path [%0] too long (%1 bytes) for the name of a unix domain socket. (%2 bytes)")
			    .addS(path)
			    .addI(path.size())
			    .addI(sizeof(server_address.sun_path))
			    .str()
			    );

    }
    memcpy(server_address.sun_path, path.c_str(), path.size());
    server_address.sun_path[path.size()] = '\0';
    int len = sizeof(server_address);

    int stat; 
    for(retry_count = 0; retry_count < startup_timeout_count; retry_count++) {
      stat = connect(conn_socket, (struct sockaddr *) &server_address, len);
      if(stat >= 0) break;
      else {
	// we should wait a little while before we give up.
	sleep(1);
      }
    }

    if(stat < 0) {
      std::cerr << "Client couldn't connect to UNIX socket [" << path << "].  I quit." << std::endl;
      perror("oops.");
      exit(-1); 
    }

    int x = fcntl(conn_socket, F_GETFL, 0);
    fcntl(conn_socket, F_SETFL, x | O_NONBLOCK);

    std::cerr << "Created client socket [" << mailbox_pathname << "]\n";  
  }

  bool UD::ServerSocket::isReady(size_t required_len)
  {
    if(ready) {
      // is the socket still open? 
      char buf[32];
      if(recv(conn_socket, buf, required_len, MSG_PEEK | MSG_DONTWAIT) == 0) {
	// connection has been closed. -- though this never seems to trigger
	close(conn_socket);
	ready = false;
	return false;
      }
      return true;
    }
    else {
      socklen_t ca_len = sizeof(client_address);
      // note that we've set the server_socket to non-block, so if nobody is here,
      // we should get an EAGAIN or EWOULDBLOCK. 
      int ns = accept(server_socket, (struct sockaddr *) & client_address, &ca_len);
    
      if(ns < 0) {
	ready = false; 
      }
      else {
	conn_socket = ns;
	int x = fcntl(conn_socket, F_GETFL, 0);
	int stat = fcntl(conn_socket, F_SETFL, x | O_NONBLOCK);
	char buf[32];
	ready = (recv(conn_socket, buf, required_len, MSG_PEEK | MSG_DONTWAIT) != 0);
      }
    }
    return ready; 
  }

  int UD::NetSocket::loopWrite(int fd, const void * ptr, unsigned int nbytes)
  {
    char * bptr = (char*) ptr;
    int left = nbytes;
    int stat;
    while(left > 0) {
      stat = write(fd, bptr, left);
      if(stat < 0) {
	if((errno == EWOULDBLOCK) || (errno == EAGAIN)) {
	  continue; 
	}
	else {
	  return stat; 
	}
      }
      else {
	left -= stat;
	bptr += stat; 
      }
    }
    return 0; 
  }

  int UD::NetSocket::put(const void * ptr, unsigned int size, bool len_prefix)
  {
    // we always put a buffer of bytes, preceded by a count of bytes to be sent.
    int stat;
  
    if(len_prefix) {
      stat = loopWrite(conn_socket, &size, sizeof(unsigned int));
      if(stat < 0) return stat; 
    }

    stat = loopWrite(conn_socket, ptr, size);

    return stat; 
  }

  int UD::NetSocket::get(void * ptr, unsigned int size, bool len_prefix)
  {
    int stat;
    unsigned int rsize;
    unsigned int ret_size = 0; 

    int left = size; 

    if(len_prefix) {
      // Read the whole 4-byte length prefix before interpreting it.  The
      // old code used a single read() and just checked <= 0, which could
      // return with a partial rsize (1-3 bytes received, the rest stack
      // garbage) and then feed the garbage to the data read.  readN
      // treats first-call EAGAIN as "nothing yet, come back later" and
      // mid-prefix EAGAIN as "spin until the rest arrives".
      int ls = readN(conn_socket, &rsize, sizeof(unsigned int));
      if(ls == 0) return 0;
      if(ls < 0) {
        perror("UD::NetSocket::get -- length prefix read failed");
        return -1;
      }

      // `rsize` is attacker-controlled -- it comes straight off the wire.
      // The only caller of length-prefixed get() sends fixed-size Command
      // structs, so any size != `size` is a protocol violation.  Reject
      // without draining: a peer that claimed a huge rsize and then stopped
      // writing could otherwise park us in the drain loop below forever.
      // Caller treats a negative return as a hard socket failure and will
      // tear the connection down.
      if(rsize != size) {
	std::cerr << "UD::NetSocket::get: oversized/undersized frame "
		  << rsize << " (expected " << size << ") -- dropping\n";
	return -1;
      }
      left = rsize;
    }

    char * bptr = (char*) ptr;
    while(left > 0) {
      int ls = read(conn_socket, bptr, left);
      if(ls < 0) {
	if((errno == EWOULDBLOCK) || (errno == EAGAIN)) {
	  // For length-prefixed messages we must finish the message once we
	  // started it, so spin until the rest arrives.  For raw streaming
	  // (len_prefix=false) the caller knows how to accumulate partials --
	  // return what we have so the caller can poll for other work (like
	  // a STOP command) instead of spinning here.
	  if(len_prefix) continue;
	  return ret_size;
	}
	else {
	  perror("Ooops -- read buffer continued");
	  return ls;
	}
      }
      else if(ls == 0) {
	// EOF -- peer has closed the connection.  Returning ret_size (which
	// may be 0) prevents the read loop from spinning forever on a dead
	// socket.
	return ret_size;
      }
      else {
	left -= ls;
	bptr += ls;
	ret_size += ls;
      }
    }

    return ret_size;

  }
}
