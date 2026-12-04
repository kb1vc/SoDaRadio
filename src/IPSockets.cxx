/*
  Copyright (c) 2012, 2026 Matthew H. Reilly (kb1vc)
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

#include "IPSockets.hxx"
#include <stdexcept>
#include <iostream>
#include <unistd.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <errno.h>
#include <strings.h>

namespace {
  // Read exactly `nbytes` from `fd` into `ptr`, looping over partial reads.
  //
  // Unlike AF_UNIX SOCK_STREAM (which on Linux delivers small writes as
  // atomic chunks in practice), TCP really does split, merge, and chunk
  // data arbitrarily -- Nagle merges small writes, MSS splits big ones,
  // receiver reads in whatever size the kernel feels like.  The old code
  // was a single read() for the 4-byte length prefix and would happily
  // proceed with 1-3 bytes of length + stack garbage.  readN treats
  // first-call EAGAIN as "nothing yet, come back later" and mid-prefix
  // EAGAIN as "spin until the rest arrives".
  //
  // Returns:
  //   nbytes -- full frame received.
  //   0      -- nothing was available on the very first attempt.
  //   -1     -- hard error, EOF mid-frame, or peer-triggered failure.
  int readN(int fd, void * ptr, unsigned int nbytes)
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
        return (left == nbytes) ? 0 : -1;
      }
      else {
        if(errno == EWOULDBLOCK || errno == EAGAIN) {
          if(left == nbytes) return 0;
          continue;
        }
        return -1;
      }
    }
    return (int) nbytes;
  }
}

SoDa::IP::ServerSocket::ServerSocket(int portnum, TransportType transport)
{
  int stat; 
  // create the socket. 
  if(transport == TCP) {
    server_socket = socket(AF_INET, SOCK_STREAM, 0);
  } 
  else if (transport == UDP) {
    server_socket = socket(AF_INET, SOCK_DGRAM, 0);
  }
    
  if(server_socket < 0) {
    std::cerr << "Failed to create server socket... I quit." << std::endl;
    exit(-1); 
  }

  int x = fcntl(server_socket, F_GETFL, 0);
  fcntl(server_socket, F_SETFL, x | O_NONBLOCK);
  
  // setup the server address.  Bind to the loopback address only -- SoDa's
  // in-tree code does not instantiate IP::ServerSocket today (the live
  // command path uses UD::ServerSocket), but if this class gets wired up
  // later we want it to start out local-only rather than exposing an
  // unauthenticated command port on every interface.  A future "allow
  // external connections" flag should be an opt-in, not the default.
  bzero((char*) &server_address, sizeof(server_address));
  server_address.sin_family = AF_INET;
  server_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  server_address.sin_port = htons(portnum);

  // now bind it
  if (bind(server_socket, (struct sockaddr *) &server_address, sizeof(server_address)) < 0) {
    std::cerr << "Couldn't bind socket at port number " << portnum << " I quit." << std::endl;
    exit(-1); 
  }

  // now let the world know that we're ready for one and only one connection.
  stat = listen(server_socket, 5);
  if(stat < 0) {
    std::cerr << "Couldn't listen on port number " << portnum << " got " << errno << " I quit." << std::endl; 
    exit(-1); 
  }

  // mark the socket as "not ready" for input -- it needs to accept first. 
  ready = false; 
}

SoDa::IP::ClientSocket::ClientSocket(const char * hostname, int portnum, TransportType transport)
{
  if(transport == TCP) {
    conn_socket = socket(AF_INET, SOCK_STREAM, 0);
  }
  else if(transport == UDP) {
    conn_socket = socket(AF_INET, SOCK_DGRAM, 0);
  }

  if(conn_socket < 0) {
    std::cerr << "Failed to create client socket... I quit." << std::endl;
    exit(-1); 
  }

  server = gethostbyname(hostname);
  if(server == NULL) {
    std::cerr << "Couldn't find server named [" << hostname << "]... I quit." << std::endl;
    exit(-1); 
  }

  bzero((char*) &server_address, sizeof(server_address));
  server_address.sin_family = AF_INET;
  bcopy((char *) server->h_addr, (char*) &server_address.sin_addr.s_addr, server->h_length);
  server_address.sin_port = htons(portnum);

  if(connect(conn_socket, (struct sockaddr *) &server_address, sizeof(server_address)) < 0) {
    std::cerr << "Couldn't connect to host [" << hostname << "] at port number " << portnum << " I quit." << std::endl;
    perror("oops.");
    exit(-1); 
  }

  setNonBlocking(); 
}

bool SoDa::IP::ServerSocket::isReady()
{
  if(ready) return true;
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
      fcntl(conn_socket, F_SETFL, x | O_NONBLOCK);
      ready = true; 
    }
  }
  return ready; 
}

int SoDa::IP::NetSocket::loopWrite(int fd, const void * ptr, unsigned int nbytes)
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

int SoDa::IP::NetSocket::put(const void * ptr, unsigned int size)
{
  // we always put a buffer of bytes, preceded by a count of bytes to be sent.
  int stat;
  
  stat = loopWrite(conn_socket, &size, sizeof(unsigned int));
  if(stat < 0) return stat; 

  stat = loopWrite(conn_socket, ptr, size);

  return stat; 
}

int SoDa::IP::NetSocket::get(void * ptr, unsigned int size)
{
  unsigned int rsize;

  // Read the whole 4-byte length prefix.  TCP will happily deliver this
  // across multiple reads; the old single-read code would run with a
  // partial rsize assembled from on-the-wire bytes plus stack garbage.
  int ls = readN(conn_socket, &rsize, sizeof(unsigned int));
  if(ls == 0) return 0;
  if(ls < 0) {
    perror("SoDa::IP::NetSocket::get -- length prefix read failed");
    return -1;
  }

  // `rsize` is attacker-controlled.  The original code used it as the read
  // length for `ptr` (which is `size` bytes), so a peer claiming rsize > size
  // overflowed the caller's buffer.  The old "discard excess" loop also lets
  // a peer who claims a huge rsize and then stops writing park us in a read
  // loop (or EAGAIN busy-spin on a nonblocking fd) forever.  Protocol
  // violation == drop: caller treats a negative return as a hard failure.
  if(rsize != size) {
    std::cerr << "IP::NetSocket::get: oversized/undersized frame "
              << rsize << " (expected " << size << ") -- dropping\n";
    return -1;
  }

  // Payload.  readN handles both the partial-read loop and the mid-frame
  // EAGAIN spin.  Hard error / torn-frame EOF both show up as -1.
  ls = readN(conn_socket, ptr, size);
  if(ls < 0) {
    perror("SoDa::IP::NetSocket::get -- payload read failed");
    return -1;
  }
  // readN only returns 0 when nothing was available on the very first
  // attempt; here we already consumed a length prefix, so the writer is
  // committed to sending `size` bytes.  A 0 at this point means the peer
  // closed between prefix and body -- treat as torn frame.
  if(ls == 0) return -1;

  return size;

}




int SoDa::IP::NetSocket::putRaw(const void * ptr, unsigned int size)
{
  int stat = loopWrite(conn_socket, ptr, size);
  return stat; 
}

int SoDa::IP::NetSocket::getRaw(const void * ptr, unsigned int size, unsigned int usec_timeout)
{

  if(usec_timeout != 0) {
    if(non_blocking_mode) setBlocking(); 
    struct timeval tv; 
    tv.tv_sec = 0; 
    tv.tv_usec = usec_timeout; 
    int stat = setsockopt(conn_socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); 
    if (stat < 0) {
      throw std::runtime_error("Failed to put client socket in timeout mode\n");
    }
  }
  else {
    if(!non_blocking_mode) setNonBlocking(); 
  }

  unsigned int left = size;
  char * bptr = (char*) ptr; 
  int timeout_count = 0; 
  while(left > 0) {
    int ls;
    // ls = read(conn_socket, bptr, left);
    ls = recv(conn_socket, bptr, left, 0);
    if(ls < 0) {
      if((errno == EWOULDBLOCK) || (errno == EAGAIN)) {
        timeout_count++; 
	if(timeout_count > 2) {
	  if(left == size) {
	    throw ReadTimeoutExc("Client");
	  }
	  else return size - (left + ls); 
	}
	continue; 
      }
      else {
	perror("Ooops -- read buffer continued");
	return ls;
      }
    }
    else {
	left -= ls;
	bptr += ls; 
    }
  }
  
  return size; 

}
