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
    // _debug_level is passed straight through to the AudioRXListener
    // so its periodic stats emit can honor --debug 5 the same way
    // the BaseBandRX server-side stats line does.
    AudioListener(QObject * parent = 0,
		  const QString & socket_basename = "tmp",
		  unsigned int _sample_rate = AudioRXListener::DEFAULT_SAMPLE_RATE,
		  unsigned int _debug_level = 0);

    ~AudioListener() {
      // The destructor must NOT block.  If the owner (MainWindow)
      // called shutdown() during window-close, as it is contracted
      // to do, both worker threads are already stopped, rx_listener
      // has been deleted on its own thread, and rx_recorder's event
      // loop has exited; the destructor's only remaining job is to
      // reclaim memory.  If shutdown() was NOT called -- a caller
      // misuse -- flag it loudly rather than papering it over with
      // a wait() that could hang the program or self-deadlock from
      // the wrong thread.  We check both this QThread (the
      // rx_listener's host) and rx_recorder, which is a separate
      // QThread.
      if (isRunning()) {
	qWarning() << "AudioListener destroyed before shutdown() -- "
		      "owner must call audio_listener->shutdown() before "
		      "dropping its handle.  rx_listener worker thread "
		      "will leak.";
      }
      if (rx_recorder && rx_recorder->isRunning()) {
	qWarning() << "AudioListener destroyed before shutdown() -- "
		      "rx_recorder QThread still running.  Qt will now "
		      "emit \"QThread: Destroyed while thread is still "
		      "running\".";
      }
      delete rx_recorder;
    }

    // Explicit, bounded, caller-visible shutdown of the audio-RX
    // pipeline.  Call from the GUI's close path (MainWindow::closeEvent)
    // before the AudioListener is destroyed.  Separates "release
    // memory" (destructor) from "orchestrate graceful thread
    // shutdown" (here), so blocking happens at a well-defined point
    // in the shutdown sequence rather than in a destructor where no
    // reader would expect it.
    //
    // Sequence:
    //   1. deleteLater() posts a deferred-delete event to
    //      rx_listener's own thread (this QThread's event loop),
    //      which is where rx_listener (and its QAudioSink, whose
    //      internal timers live on that thread) must be destroyed
    //      from.  Setting the pointer to nullptr afterwards guards
    //      the rare case of shutdown() being called twice.
    //   2. quit() asks the event loop to drain pending events --
    //      including the deferred delete -- and then exit.
    //   3. wait() blocks until the thread finishes.  By the time
    //      it returns, the QAudioSink has been destroyed on the
    //      correct thread and all its timers stopped cleanly.
    void shutdown() {
      if (rx_listener) {
	rx_listener->deleteLater();
	rx_listener = nullptr;
      }
      quit();
      wait();
      // Stop the FLAC-encoding recorder too.  It's a separate
      // QThread with the default event-loop run(), started from
      // init(); without this, ~AudioListener's `delete rx_recorder`
      // would destroy a still-running QThread and Qt would emit
      // "QThread: Destroyed while thread is still running".
      // Safe to quit/wait from here: shutdown() is called from the
      // main thread (MainWindow::closeEvent), not from the recorder
      // thread itself, so there is no self-deadlock risk.
      if (rx_recorder) {
	rx_recorder->quit();
	rx_recorder->wait();
      }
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
