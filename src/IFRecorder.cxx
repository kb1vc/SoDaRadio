/*
  Copyright (c) 2018, 2025 Matthew H. Reilly (kb1vc)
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

#include "IFRecorder.hxx"
#include <fstream>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <SoDa/Format.hxx>

namespace SoDa {
  IFRecorder::IFRecorder(ParamsPtr params) : Thread("IFRecorder")
  {
    // setup the streams
    rx_stream = NULL;
    cmd_stream = NULL;

    // what is the default sample rate and buffer size?
    rf_sample_rate = params->getRXRate();
    rf_buffer_size = params->getRFBufferSize();

    // we aren't recording right now
    write_stream_on = false;

    // we don't know the current center frequency
    current_rx_center_freq = 0.0;
  }



  void SoDa::IFRecorder::execRepCommand(SoDa::CommandPtr cmd)
  {
    switch (cmd->target) {
    case SoDa::Command::RX_TUNE_FREQ:
      current_rx_center_freq = cmd->dparms[0];
      break;
    default:
      // do nothing. 
      break; 
    }
  }

  void IFRecorder::execSetCommand(CommandPtr cmd)
  {
    Command::AudioFilterBW fbw;
    Command::ModulationType txmod;
    switch (cmd->target) {
    case Command::RF_RECORD_START:
      openOutStream(cmd->sparm);
      break;
    case Command::RF_RECORD_STOP:
      closeOutStream();
      break;
    case Command::RF_RECORD_DIR_CLEAR:
      record_dir.clear();
      // DIAG: remove once RF record-dir plumbing is confirmed working.
      std::cerr << "IFRecorder: RF_RECORD_DIR_CLEAR -- record_dir is now empty\n";
      break;
    case Command::RF_RECORD_DIR_APPEND:
      {
	// sparm is a 64-byte buffer (see Command.hxx:821), not a C
	// string -- cap the scan with strnlen so a producer that forgot
	// the NUL can't run us off the end.  The total-length cap guards
	// against a stream of append chunks never being followed by a
	// START (leaving the server with an unbounded string).  PATH_MAX
	// on Linux is 4096; a path longer than that wouldn't be openable
	// anyway.
	static constexpr size_t kMaxRecordDirLen = 4096;
	size_t chunk_len = strnlen(cmd->sparm, 64);
	if(record_dir.size() + chunk_len > kMaxRecordDirLen) {
	  std::cerr << Format("IFRecorder: RF_RECORD_DIR_APPEND would exceed %0 bytes -- discarding partial dir\n")
	    .addI((int)kMaxRecordDirLen);
	  record_dir.clear();
	  break;
	}
	record_dir.append(cmd->sparm, chunk_len);
	// DIAG: dump the chunk + resulting record_dir so we can see what
	// the server actually received.  Print each sparm byte as its
	// numeric value too, in case there's a non-printable surprise.
	std::cerr << "IFRecorder: RF_RECORD_DIR_APPEND chunk_len=" << chunk_len
		  << " sparm=[";
	for(size_t i = 0; i < chunk_len; i++) {
	  unsigned char b = (unsigned char) cmd->sparm[i];
	  if(b >= 0x20 && b < 0x7f) std::cerr << (char) b;
	  else std::cerr << "\\x" << std::hex << (int) b << std::dec;
	}
	std::cerr << "] record_dir now=[" << record_dir << "] ("
		  << record_dir.size() << " bytes)\n";
      }
      break;
    default:
      break;
    }
  }

  void IFRecorder::execGetCommand(CommandPtr cmd)
  {
    (void) cmd;
  }


  void IFRecorder::run()
  {
    bool exitflag = false;
    CBufPtr rxbuf;
    CommandPtr cmd; 

    if((cmd_stream == NULL) || (rx_stream == NULL)) {
      throw SDR::Exception(std::string("Missing a stream connection.\n"), 
			     getSelfPtr());	
    }
  
  
    while(!exitflag) {
      bool did_work = false;

      if(cmd_stream->get(cmd_subs, cmd)) {
	// process the command.
	execCommand(cmd);
	did_work = true; 
	exitflag |= (cmd->target == Command::STOP); 
      }

      // now look for incoming buffers from the rx_stream.
      // but keep it to two buffers before we look back at the cmd stream 
      int bcount = 0; 
      for(bcount = 0; (bcount < 2) && rx_stream->get(rx_subs, rxbuf); bcount++) {
	if(rxbuf == NULL) break; 
	did_work = true; 
      
	if(write_stream_on) {
	  auto & cbuf = rxbuf->getBuf(); 
	  ostr.write((char*) cbuf.data(), cbuf.size() * sizeof(std::complex<float>));
	}
      }

      if(!did_work) {
	usleep(1000); 
      }
    }

    // we get here when the server tells us the game is over... (we get a STOP command)
    if(write_stream_on) {
      ostr.close();
    }
  }

  void IFRecorder::openOutStream(char * ofile_name)
  {
    // `ofile_name` is `cmd->sparm`, a 64-byte field that arrives from the
    // GUI over the per-user UDS command channel.  Since the UDS lives in
    // a 0700 per-user directory, only processes running as this user can
    // deliver this command -- which means writing wherever the user can
    // write is their prerogative, not something the server should
    // second-guess.  Two minimal sanity checks remain:
    //
    //   * empty string -- not a filename; ofstream::open would silently
    //     fail anyway, but we'd rather log a clear diagnostic.
    //   * `sparm` is a 64-byte buffer, not a C string; a producer that
    //     fails to NUL-terminate within the window would cause us to run
    //     off the end into adjacent Command fields.  strnlen caps the
    //     scan and the subsequent std::string ctor stops at the NUL that
    //     strnlen proved exists.
    if(ofile_name == NULL || ofile_name[0] == '\0') {
      std::cerr << "IFRecorder: refusing empty recording filename\n";
      return;
    }
    size_t name_len = strnlen(ofile_name, 64);
    if(name_len == 64) {
      std::cerr << "IFRecorder: recording filename not NUL-terminated within 64 bytes -- rejected\n";
      return;
    }

    // DIAG: dump inputs so we can see which branch picks the full
    // path.  Remove with the RF_RECORD_DIR diagnostic once confirmed.
    std::cerr << "IFRecorder: openOutStream ofile_name=[" << ofile_name
	      << "] record_dir=[" << record_dir << "] ("
	      << record_dir.size() << " bytes)\n";

    // Absolute paths pass through; relative paths resolve against
    // record_dir (set earlier via RF_RECORD_DIR messages).  If
    // record_dir is empty, the filename is opened as-is which falls
    // back to the server's CWD.
    std::string full_path;
    if(ofile_name[0] == '/' || record_dir.empty()) {
      full_path = ofile_name;
    } else {
      full_path = record_dir;
      if(full_path.back() != '/') full_path += '/';
      full_path += ofile_name;
    }

    std::cerr << Format("IFRecorder: about to open file [%0] for writing\n")
      .addS(full_path);
    if(ostr.is_open()) {
      ostr.close();
    }
    ostr.open(full_path.c_str(), std::ofstream::out | std::ofstream::binary);
    if(!ostr.is_open()) {
      std::cerr << Format("IFRecorder: failed to open [%0]: %1\n")
	.addS(full_path).addS(strerror(errno));
      return;
    }

    // write the RX front end frequency
    ostr.write((char*) &current_rx_center_freq, sizeof(double));
    write_stream_on = true;
  }

  void IFRecorder::closeOutStream()
  {
    std::cerr << "IFRecorder: closing RF file" << std::endl; 
    if(ostr.is_open()) {
      ostr.close();
    }
    write_stream_on = false;
  }

  /// implement the subscription method
  void IFRecorder::subscribeToMailBoxes(const std::vector<MailBoxBasePtr> & mailboxes)
  {
    for(auto mbox_p : mailboxes) {
      MailBoxBase::connect<MailBox<CommandPtr>>(mbox_p,
						"CMDstream",
						cmd_stream); 
      MailBoxBase::connect<MailBox<CBufPtr>>(mbox_p,
					     "RXstream",
					     rx_stream); 
    }
  
    if(cmd_stream == nullptr) {
      throw MissingMailBox("CMD", getSelfPtr());
    }
    else {
      cmd_subs = cmd_stream->subscribe();      
    }
    
    if(rx_stream == nullptr) {
      throw MissingMailBox("RX", getSelfPtr());
    }
    else {
      rx_subs = rx_stream->subscribe();      
    }
  }
}
