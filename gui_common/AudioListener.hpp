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
#include <QAudioOutput>
#include <QString>
#include <QtNetwork/QtNetwork>

#include <iostream>
#include <fstream>
#include <errno.h>
#include "../common/CircularBuffer.hxx"

#include "AudioRXListener.hpp"
#include "AudioRecorder.hpp"

namespace GUISoDa {

  // The event loop for the audio-RX socket lives in its own QThread
  // (this class IS that QThread).  The socket readyRead -> slot
  // handler must not share the main GUI thread, or Qt paint events
  // will block socket reads long enough to drain the audio pipeline
  // buffer and cause under-runs.  On a workstation the paints are
  // cheap enough that this never shows up; on a Raspberry Pi 4 with
  // software-rendered Qt + waterfall/spectrum displays, a single
  // paint cycle can easily exceed the buffer depth, and every such
  // stall produces an audible drop.
  class AudioListener : public QThread {
  public:
    AudioListener(QObject * parent = 0,
		  const QString & socket_basename = "tmp",
		  unsigned int _sample_rate = AudioRXListener::DEFAULT_SAMPLE_RATE);

    ~AudioListener() {
      // rx_listener was moved to *this* QThread in init(), so it
      // (and the QAudioSink it owns, whose internal timers live on
      // this thread) must be destroyed from this thread -- not
      // from whichever thread happens to run the destructor.
      // Qt's parent-child teardown on main-thread exit would
      // otherwise emit:
      //   QBasicTimer::stop: Failed. Possibly trying to stop from
      //   a different thread
      //   QThread: Destroyed while thread is still running
      //
      // Sequence:
      //   1. deleteLater() posts a deferred-delete event to
      //      rx_listener's own thread (this QThread's event loop).
      //      Setting the pointer to nullptr afterwards guards the
      //      rare case of the destructor running twice.
      //   2. quit() asks the event loop to drain pending events --
      //      including the deferred delete -- and then exit.
      //   3. wait() blocks the caller until the thread finishes.
      //      By the time it returns, the QAudioSink has been
      //      destroyed on the correct thread and all its timers
      //      stopped cleanly.
      if (rx_listener) {
	rx_listener->deleteLater();
	rx_listener = nullptr;
      }
      quit();
      wait();
      delete rx_recorder;
    }

    // Bring the whole audio-RX pipeline up:
    //   1. Start the QThread's event loop (so there's something for
    //      cross-thread invokeMethod() calls below to post to).
    //   2. Move the AudioRXListener onto this thread.  After this,
    //      the socket created inside rx_listener->init() will be
    //      owned by this thread, and its readyRead signal fires its
    //      slot here -- never on the main GUI thread.
    //   3. Call rx_listener->init() on the new thread via a blocking
    //      queued call, so when this function returns the socket is
    //      connected and ready, just like before.
    //   4. Start the recorder on the caller's thread as before.
    void init() {
      this->start();
      rx_listener->moveToThread(this);
      // BlockingQueuedConnection posts the call to this thread's event
      // loop and blocks the caller until it returns, so the caller
      // observes the same synchronous semantics as the previous
      // direct call.  Functor form (no Q_INVOKABLE needed).
      QMetaObject::invokeMethod(rx_listener,
	[this]() { rx_listener->init(); },
	Qt::BlockingQueuedConnection);
      rx_recorder->start();
    }

    // Thread-safe wrapper for rx_listener->setRXDevice().  The
    // listener now lives on this QThread, so callers on the main GUI
    // thread must not touch its methods directly -- doing so would
    // construct the QAudioSink on the wrong thread.  Marshal through
    // a queued invocation instead.  Blocking matches the old
    // synchronous semantics expected by the GUI's device-change path.
    void setRXDevice(const QAudioDevice & dev) {
      QMetaObject::invokeMethod(rx_listener,
	[this, dev]() { rx_listener->setRXDevice(dev); },
	Qt::BlockingQueuedConnection);
    }

    AudioRXListener * getRX() const { return rx_listener; }
    AudioRecorder * getRec() const { return rx_recorder; }

  private:
    AudioRXListener * rx_listener;
    AudioRecorder * rx_recorder;
  };
}
