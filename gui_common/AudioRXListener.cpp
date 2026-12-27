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

#include "AudioRXListener.hpp"
#include <QMessageBox>
#include <cstring>
#include <QDateTime>
#include <QFileDialog>
#include <QByteArray>

namespace GUISoDa {
  
  AudioRXListener::AudioRXListener(QObject * parent, const QString & _socket_basename, unsigned int _sample_rate, unsigned int _debug_level) : QIODevice(parent) {
    quit = false;
    socket_basename = _socket_basename;
    sample_rate = _sample_rate;
    // Saved for emitStatsIfDue() gating (level >= 5 enables the
    // per-5s AudioRX stats line; 0 keeps it quiet).
    debug_level = _debug_level;

    // allocate a silence buffer for one second's worth of samples; 
    silence = new float[sample_rate]; 
    for(int i = 0; i < sample_rate; i++) {
      silence[i] = 0.0; 
    }

    status_update_count = 0;
    bytes_sent_count = 0;

    // Trigger the destructive cleanBuffer() flush only once the pipeline
    // has drifted well beyond the QAudioSink's own buffer size (set to
    // 0.25 s in initAudio() below).  200 ms was below the sink buffer,
    // so Qt filling its own queue would trip the flush and we'd nuke
    // audio from underneath it — causing the very underruns we were
    // trying to avoid.  500 ms gives Qt's internal buffer plus clock
    // drift headroom; still well under FT8's slot timing budget.
    max_slack_time = 0.5;

    // Instrumentation counters start at zero; the first emit interval
    // begins now so the first stats line represents real elapsed time
    // rather than time-since-the-clock-epoch.
    bytes_in_total = 0;
    bytes_out_real = 0;
    bytes_out_silence = 0;
    readdata_calls = 0;
    readdata_short = 0;
    stats_last_emit = std::chrono::steady_clock::now();
  }

  bool AudioRXListener::init()
  {
    // create the circular buffer -- make it small. This limits 
    // excess latency caused by mismatches between the radio and the audio
    // fast radio vs. slow audio will eventually wrap the circular buffer, 
    // but not in a way that will hurt. 
    // slow radio vs. fast audio will trigger an under-run on occasion. 
    // we will recover in the audioOutputError handler.

    audio_cbuffer_p = new SoDa::CircularBuffer<char>(sample_rate * sizeof(float) * 10); 

    // create the rx input buffer
    rx_in_buf_len = 16 * 1024; // bigger than the largest anticipated packet
    rx_in_buf = new char[rx_in_buf_len]; 

    audio_rx_socket = new QLocalSocket(this);
    QString rx_socket_name = socket_basename + "_rxa"; 

    int wcount = 0; 
    while(!QFile::exists(rx_socket_name)) {
      QThread::sleep(5);
      wcount++; 
      if(wcount > 30) {
	qDebug().noquote() << QString("Waited %1 seconds for socket file [%2] to be created.  Is the radio process dead?").arg(wcount * 5).arg(rx_socket_name);
	emit(fatalError(QString("No socket file [%1] found after timeout of %2 seconds").arg(rx_socket_name).arg(wcount * 5)));
	return false;       
      }
    }

    audio_rx_socket->connectToServer(rx_socket_name);
    while(!audio_rx_socket->waitForConnected(30000)) {
      qDebug().noquote() << QString("AudioRXListener Waited for connection on local socket\n[%1]. Is something wrong?").arg(rx_socket_name);
      qDebug().noquote() << audio_rx_socket->errorString();
      QThread::sleep(5); // sleep for 5 seconds...
    }
    connect(audio_rx_socket, SIGNAL(readyRead()),
	    this, SLOT(processRXAudio()));

    connect(audio_rx_socket, SIGNAL(errorOccurred(QLocalSocket::LocalSocketError)),
	    this, SLOT(audioSocketError(QLocalSocket::LocalSocketError)));

    return true;
  }

  qint64 AudioRXListener::writeData(const char * data, qint64 maxlen) {
    Q_UNUSED(data);
    Q_UNUSED(maxlen);
    return 0; 
  }


  void AudioRXListener::processRXAudio() {
    qint64 len = audio_rx_socket->bytesAvailable();

    while(len > 0) {
      // get the data from the socket
      qint64 tlen = (len > rx_in_buf_len) ? rx_in_buf_len : len;
      qint64 rlen = audio_rx_socket->read(rx_in_buf, tlen);

      if((status_update_count & 0x1f) == 0) {
	float * fp = (float*) rx_in_buf;
	float delay;
	size_t num_elts = audio_cbuffer_p->numElements();
	delay = ((float) (num_elts / sizeof(float))) / ((float) sample_rate); 
	emit(bufferSlack(QString("%1").arg(delay, 4, 'F', 2)));

	if(delay > max_slack_time) {
	  // we may be way too far ahead.  
	  qInfo().noquote() << QString("Audio RX stream has fallen behind -- clearing outbound buffers of [%1] seconds").arg(delay);
	  cleanBuffer();
	}
      }

      status_update_count++;
    
      if(rlen > 0) {
	bytes_sent_count += rlen;
	audio_cbuffer_p->put(rx_in_buf, rlen);
	// Producer-side counter: these are the bytes that landed in the
	// circular buffer this call.  Divide by sizeof(float) later to
	// get samples/sec in the stats line.
	bytes_in_total.fetch_add(rlen, std::memory_order_relaxed);
	// send the buffer to anyone else who is listening.
	emit(pendAudioBuffer((float*) rx_in_buf, rlen / sizeof(float)));
	len = len - rlen;
      }
      else {
	return;
      }
    }

    // We're on the GUI thread here and processRXAudio is called on every
    // socket readyRead burst, i.e. ~48 ms.  That's a fine cadence for a
    // 5-second periodic log emit.
    emitStatsIfDue();
  }

  void AudioRXListener::emitStatsIfDue()
  {
    // Snapshot the counters, compute elapsed time, and if 5 seconds have
    // passed since the last emit, print one stats line to the Qt info
    // log (which lands in SoDaDebug.log alongside the BaseBandRX stats
    // and the "fallen behind" / "under-run" messages).  Counters are
    // reset after emit so the next window measures a fresh interval.
    //
    // Gated on debug_level >= 5 so the log stays clean in normal
    // use; set --debug 5 (or higher) on the GUI command line to
    // turn it back on when diagnosing the audio pipeline.
    if(debug_level < 5) return;
    using namespace std::chrono;
    auto now = steady_clock::now();
    double secs = duration<double>(now - stats_last_emit).count();
    if(secs < 5.0) return;

    // memory_order_relaxed is fine: these are diagnostic counters, we
    // don't synchronise anything else against them.
    uint64_t in_b     = bytes_in_total.exchange(0, std::memory_order_relaxed);
    uint64_t out_r_b  = bytes_out_real.exchange(0, std::memory_order_relaxed);
    uint64_t out_s_b  = bytes_out_silence.exchange(0, std::memory_order_relaxed);
    uint64_t calls    = readdata_calls.exchange(0, std::memory_order_relaxed);
    uint64_t shorts   = readdata_short.exchange(0, std::memory_order_relaxed);
    stats_last_emit = now;

    // Each audio sample is one float.  Dividing bytes/sec by 4 gives
    // samples/sec, which is what we want to compare against the
    // nominal 48000 S/s.  If out_real_rate is noticeably less than
    // in_rate, Qt's sink is genuinely slower than the server's output
    // rate and we have a clock-mismatch problem to solve next.
    const double B_per_sample = (double) sizeof(float);
    double in_rate     = (double) in_b    / B_per_sample / secs;
    double out_r_rate  = (double) out_r_b / B_per_sample / secs;
    double out_s_rate  = (double) out_s_b / B_per_sample / secs;
    size_t cbuf_bytes  = audio_cbuffer_p->numElements();
    double cbuf_secs   = (double)(cbuf_bytes / B_per_sample) / (double) sample_rate;

    qInfo().noquote() << QString(
      "AudioRX stats %1s: in=%2 S/s out_real=%3 S/s out_silence=%4 S/s "
      "short_calls=%5/%6 cbuf=%7 B (%8 s)")
      .arg(secs,       0, 'f', 2)
      .arg(in_rate,    0, 'f', 1)
      .arg(out_r_rate, 0, 'f', 1)
      .arg(out_s_rate, 0, 'f', 1)
      .arg(shorts)
      .arg(calls)
      .arg((qulonglong) cbuf_bytes)
      .arg(cbuf_secs,  0, 'f', 3);
  }


  void AudioRXListener::closeRadio()
  {
    audio_rx_output->stop();
    audio_rx_output->disconnect(this);
  }

  void AudioRXListener::cleanBuffer() 
  {
    audio_cbuffer_p->clear();
  }

  QAudioFormat AudioRXListener::createAudioFormat(unsigned int sample_rate) {
    QAudioFormat format;
    format.setSampleRate(sample_rate);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Float);
    // from qt5 -- now qt6 is all pcm all the time    format.setCodec("audio/pcm");
  
    return format; 
  }

  bool AudioRXListener::initAudio(const QAudioDevice & dev_info)
  {
    QAudioFormat format = createAudioFormat();

    
    if(!dev_info.isFormatSupported(format)) {
      qDebug().noquote() << QString("Sound system will not support [%1] floating point samples/sec").arg(sample_rate); 
    }
    audio_rx_output.reset(new QAudioSink(dev_info, format));
  
    audio_rx_output->setBufferSize((sizeof(float) * sample_rate) >> 2); // buffer up 1/4 second

    // react to errors when they happen. 
    connect(audio_rx_output.data(), SIGNAL(stateChanged(QAudio::State)), 
	    this, SLOT(audioOutError(QAudio::State)));

    // start this IO device -- does this need to be here? 
    this->start(); 

    // tell the audio device where to find the QIODevice.
    audio_rx_output->start(this);
    return true;
  }


  void  AudioRXListener::setAudioGain(float gain)
  {
    audio_rx_output->setVolume(qreal(gain));
  }

  void  AudioRXListener::setRXDevice(const QAudioDevice & dev_info)
  {
    if(audio_rx_output != NULL) {
      audio_rx_output->stop();
      audio_rx_output->disconnect(this); 
    }

    initAudio(dev_info);
  }


  qint64 AudioRXListener::readData(char * data, qint64 max_len)
  {
    // QAudioSink here is started in PULL mode (initAudio() below calls
    // audio_rx_output->start(this)).  In that mode the sink uses the
    // return value to decide whether it still has a live source:
    //   - returning 0            -> treated as end-of-stream, sink moves
    //                               to IdleState and STOPS calling us
    //                               (silent dead radio, cbuffer then
    //                               grows until the slack-flush fires)
    //   - returning < max_len    -> short read, sink's own buffer
    //                               under-fills and we get spurious
    //                               Idle transitions
    //   - returning max_len      -> normal, sink keeps pulling
    //
    // So we hold the invariant "always return exactly max_len bytes."
    // Drain real audio up to min(avail, max_len), then zero-pad the
    // rest with silence so the chunk is always complete.  A short run
    // of silence during a shortfall is just a brief dropout; a stopped
    // sink is a dead radio.
    //
    // (The previous implementation was a half-fix: it padded with
    // silence but also *left the real samples queued*, which starved
    // Qt and let the circular buffer grow until cleanBuffer() nuked
    // it.  The missing piece was draining what we had.)
    size_t avail = audio_cbuffer_p->numElements();
    size_t take = (avail < (size_t)max_len) ? avail : (size_t)max_len;
    qint64 got = 0;
    if(take > 0) {
      got = (qint64) audio_cbuffer_p->get(data, take);
    }
    if(got < max_len) {
      memset(data + got, 0, max_len - got);
    }

    // Consumer-side instrumentation.  bytes_out_real is what Qt really
    // consumed; bytes_out_silence is the padding we had to invent to
    // keep the sink in ActiveState.  If out_silence is non-trivial in
    // steady state, Qt is draining slower than the server produces and
    // we have a clock-mismatch to address.
    readdata_calls.fetch_add(1, std::memory_order_relaxed);
    if((qint64) got < max_len) {
      readdata_short.fetch_add(1, std::memory_order_relaxed);
    }
    bytes_out_real.fetch_add((uint64_t) got, std::memory_order_relaxed);
    bytes_out_silence.fetch_add((uint64_t)(max_len - got), std::memory_order_relaxed);

    return max_len;
  }

  qint64 AudioRXListener::bytesAvailable() const {
    qint64 ret = audio_cbuffer_p->numElements();
    return ret; 
  }

  void AudioRXListener::audioOutError(QAudio::State new_state) {
    if(new_state == QAudio::IdleState) {
      qInfo().noquote() << QString("AudioRXListener under-run.");
    }
    else if(new_state == QAudio::StoppedState) {
      switch (audio_rx_output->error()) {
      case QAudio::IOError:
	qInfo().noquote() << QString("AudioRXListener IO error. Restarting sink.");
	audio_rx_output->start(this);
	break;
      case QAudio::OpenError:
	qFatal("AudioRXListener got a OpenError of some sort on the audio output device.");
	break;
      default:
	audio_rx_output->start(this);
	break;
      }
    }
  }
}
