/*
  Copyright (c) 2015, 2025 Matthew H. Reilly (kb1vc)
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

#include "SerialDev.hxx"

#include <math.h>
#include <stdexcept>

#include <SoDa/Format.hxx>

#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>
#include <time.h>

namespace SoDa
{


  SerialDev::SerialDev(const std::string & devname,
		       unsigned int speed, 
		       bool par_ena, 
		       bool par_even)
  {
    port = open(devname.c_str(), O_RDWR | O_NOCTTY | O_NDELAY);

    if(port == -1) {
      // failed to open the port.  Throw an exception
      throw std::runtime_error(SoDa::Format("Failed to open serial port [%0]\n")
			       .addS(devname)
			       .str());
    }

    // now set the speeds and such. 
    fcntl(port, F_SETFL, 0);

    struct termios port_settings;

    cfsetispeed(&port_settings, getSpeed(speed));
    cfsetospeed(&port_settings, getSpeed(speed));

    cfmakeraw(&port_settings);
    
    if(par_ena) {
      port_settings.c_cflag |= PARENB;
      if(par_even) {
	port_settings.c_cflag &= ~PARODD;
      }
      else {
	port_settings.c_cflag |= PARODD;
      }
    }
    else port_settings.c_cflag &= ~PARENB;

    
    
    port_settings.c_cflag &= ~CSTOPB;
    port_settings.c_cflag &= ~CSIZE;
    port_settings.c_cflag |= CS8; 

    port_settings.c_lflag &= ~ECHO;
    // port_settings.c_lflag &= ~ECHOK;
    // port_settings.c_lflag &= ~ECHOE;
    // port_settings.c_lflag &= ~ECHONL;
    // port_settings.c_lflag &= ~NOFLSH;
    // port_settings.c_lflag &= ~XCASE;
    // port_settings.c_lflag &= ~TOSTOP;
    // port_settings.c_lflag &= ~ECHOPRT;
    // port_settings.c_lflag &= ~ECHOCTL;
    // port_settings.c_lflag &= ~ECHOKE;

    port_settings.c_lflag &= ~ICANON;

    port_settings.c_cc[VMIN] = 0;
    port_settings.c_cc[VTIME] = 0;

    tcsetattr(port, TCSANOW, &port_settings);
  }


  bool SerialDev::putString(const std::string & str)
  {
    if(!serial_port_open) return false;

    ssize_t s = write(port, str.c_str(), str.size());

    return s >= 0; 
  }

  bool SerialDev::getString(std::string & str, unsigned int maxlen)
  {
    if(!serial_port_open) return false;

    // Honor the caller-supplied cap.  Previously maxlen was ignored and a
    // malfunctioning or malicious serial device that never emitted '\n'
    // could drive str.size() without bound until the process OOM'd.
    // A zero or absurdly-large value would be meaningless, so clamp.
    if(maxlen == 0) maxlen = 1024;

    str = std::string("");
    char c;
    int itercount = 0;
    while(1) {
      int len;
      c = '\000';
      len = read(port, &c, 1);
      if(len == 1) {
	switch(c) {
	case '\r': break;
	case '\n': return true;
	default: str += c;
	}
	if(str.size() >= maxlen) {
	  std::cerr << SoDa::Format("SerialDev::getString: line exceeded maxlen (%0 bytes) with no newline -- dropping\n")
	    .addI(maxlen);
	  return false;
	}
	itercount = 0;
      }
      else if(len < 0) {
	std::cerr << SoDa::Format("read returned %0  errno = %1\n")
	  .addI(len)
	  .addI(errno);
      }
      else if(len == 0) {
	usleep(1000);
	itercount++;
	if (itercount > 100000) {
	  std::cerr << itercount << std::endl;
	  return false;
	}
      }
    }
  }

  int SerialDev::getSpeed(int sp) 
  {
    switch(sp) {
    case 9600: return B9600;
    case 2400: return B2400;
    case 4800: return B4800;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    default: return B9600;
    }
  }


  bool SerialDev::flushInput() { 
    tcflush(port, TCIFLUSH); 
    return true; 
  }

  bool SerialDev::flushOutput() { 
    tcflush(port, TCOFLUSH); 
    return true; 
  }


  bool SerialDev::palindromeCommand(std::string & str) 
  {
    std::string resp;
    int stlen = str.size(); 

    std::string exp = SoDa::Format("OK [%0]").addS(str.substr(0, stlen-1)).str();

    putString(str); 
    int i; 
    for(i = 0; i < 10; i++) { // 10 retries
      std::cerr << SoDa::Format("loop %0 start\n").addI(i); 
      while(!getString(resp, stlen + 5)) {
	usleep(1000);
      }
      int v; 
      if((v = exp.compare(0, stlen + 3, resp)) == 0) {
	std::cerr << "YAY!" << std::endl; 
	return true; 
      }
      else {
	std::cerr << SoDa::Format("Expected [%0] got [%1]. stlen = %2 compare = %3\n")
	  .addS(exp)
	  .addS(resp)
	  .addI(stlen)
	  .addI(v); 
	int j; 
	for(j = 0; j < stlen+5; j++) {
	  int cmp = (exp[i] == resp[i]); 
	  std::cerr << SoDa::Format("%0 %1 (%2 %3) =? %4\n")
	    .addC(exp[j])
	    .addC(resp[j])
	    .addI((int) exp[j])
	    .addI((int) resp[j])
	    .addI(cmp);
	}
	flushInput();
	if(resp.compare(0, 3, "BAD") == 0) {
	  std::cerr << "flushing input buffer" << std::endl; 
	  flushInput(); 
	}
	std::cerr << SoDa::Format("Resend [%0]\n").addS(str);
	putString(str); 	
	std::cerr << SoDa::Format("loop %0 end\n").addI(i); 
      }
    }

    return false; 
  }
}
