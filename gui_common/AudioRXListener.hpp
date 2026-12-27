#pragma once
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


#include <QObject>
#include <QIODevice>
#include <QAudioDevice>
#include <QAudioOutput>
#include <QAudioSink>
#include <QString>
#include <QtNetwork/QtNetwork>

#include <atomic>
#include <chrono>
#include <iostream>
#include <fstream>
#include <errno.h>
#include "../common/CircularBuffer.hxx"

namespace GUISoDa {
  /**
   * @brief class to listen on a socket carrying audio samples, and
   * pass them to a Qt audio device. 
   */
  class AudioRXListener : public QIODevice {
    Q_OBJECT

  public:
    static const unsigned int DEFAULT_SAMPLE_RATE = 48000;
    // debug_level controls diagnostic verbosity.  The periodic
    // AudioRX stats line (see emitStatsIfDue() in the .cpp) emits
    // only when debug_level >= 5, matching --debug 5 on the server
    // side.  0 is the normal, quiet, user-facing setting.
    AudioRXListener(QObject * parent = 0, const QString & socket_basename = "tmp",
		    unsigned int _sample_rate = DEFAULT_SAMPLE_RATE,
		    unsigned int _debug_level = 0);

    ~AudioRXListener() {
      delete audio_rx_socket;
    }

    /**
     * @brief connect to radio server sockets and initialize listener state
     * 
     * @return true on success, false on some fatal problem. 
     */
    bool init();   

    /**
     * @brief initialize audio interface
     * @return true on success, false on some fatal problem 
     */
    bool initAudio(const QAudioDevice & dev_info);

    /*
     * This is a QIODevice, so it must implement some means of providing data 
     * to a reader and sinking data from a writer.  This is a read-only device, 
     * so the writer part is easy
     */

    /**
     * @brief write method for a read only device
     *
     * @param data a buffer that we will ignore
     * @param len the length of the buffer that we just ignored
     * @return 0 all the time. 
     */
    qint64 writeData(const char * data, qint64 len) override;
    
    /**
     * @brief read method to supply a sequence of samples to the audio 
     * device. 
     *
     * @param data buffer to be filled from enqueued samples
     * @param maxlen length of the buffer (in bytes). 
     *
     * @return the number of bytes written to the buffer
     */
    qint64 readData(char * data, qint64 maxlen) override; 

    /**
     * @brief how many bytes are ready for reading
     */
    qint64 bytesAvailable() const override; 

    /**
     * @brief implementation of QIODevice start method -- announce that we're open for business
     */
    void start() {
      open(QIODevice::ReadOnly); 
    }
    
    /**
     * @brief shut down the QIODevice. 
     */
    void stop() {
      close();
    }

    static QAudioFormat createAudioFormat(unsigned int sample_rate = DEFAULT_SAMPLE_RATE);

  signals:    
    // share the audio data with other objects (like the recorder). 
    void pendAudioBuffer(float *, qint64 len);
    void fatalError(const QString & error_string);
    void bufferSlack(const QString & slack);
					   
  public slots:
    void setAudioGain(float gain); 
    void setRXDevice(const QAudioDevice & dev_info);
    void closeRadio();
    void audioOutError(QAudio::State new_state);

  protected slots:
    void processRXAudio();
    void audioSocketError(QLocalSocket::LocalSocketError err) {
      // PeerClosedError (enum value 1) is what we always see at
      // shutdown when SoDaServer tears down its end of the socket
      // first.  It is not an error we need to shout about -- the
      // GUI is already on its way out.  Treat it as an info-level
      // event; everything else still gets a warning.
      if (err == QLocalSocket::PeerClosedError) {
	qInfo() << "Audio RX socket: peer closed (server exit)";
      } else {
	qWarning() << QString("Audio Listener Error [%1]").arg(err);
      }
    }
  
  private:
    void cleanBuffer();
    
    QString socket_basename; 
    QLocalSocket * audio_rx_socket;     
    bool quit; 

    QScopedPointer<QAudioSink> audio_rx_output;; 
    
    // the audio samples arrive as floats, but
    // the packets move back and forth as bytes
    SoDa::CircularBuffer<char> * audio_cbuffer_p;

    // we need a reasonably large input buffer for the 
    // rx socket interface. 
    char * rx_in_buf;
    qint64 rx_in_buf_len; 
    qint64 sample_rate; ///< Audio output samples per second.

    
    // a buffer of silence
    float * silence; 
    
    qint64 status_update_count;

    qint64 bytes_sent_count; 

    // what is the longest delay that we'll tolerate?
    float max_slack_time;

    // Diagnostic verbosity, threaded in from the --debug command
    // line via GuiParams through the AudioListener ctor.  Checked
    // in emitStatsIfDue() in the .cpp.
    unsigned int debug_level;

    // --- instrumentation (temporary: diagnosis of GUI-side drain rate) ---
    // readData() runs on Qt's audio thread; processRXAudio() runs on the
    // GUI thread.  Both update these counters, so they must be atomic.
    // emitStats() is called from the GUI thread via processRXAudio().
    std::atomic<uint64_t> bytes_in_total;      // bytes put into cbuffer from the socket
    std::atomic<uint64_t> bytes_out_real;      // bytes drained by readData() as real audio
    std::atomic<uint64_t> bytes_out_silence;   // bytes returned by readData() as silence padding
    std::atomic<uint64_t> readdata_calls;      // total readData() invocations
    std::atomic<uint64_t> readdata_short;      // readData() invocations where avail < max_len
    std::chrono::steady_clock::time_point stats_last_emit;
    void emitStatsIfDue();
  };
}
