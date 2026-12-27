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

#include "AudioListener.hpp"
#include <QMessageBox>
#include <cstring>
#include <QDateTime>
#include <QFileDialog>
#include <QByteArray>

namespace GUISoDa {
  AudioListener::AudioListener(QObject * parent,
			       const QString & socket_basename,
			       unsigned int _sample_rate,
			       unsigned int _debug_level) : QThread(parent) {
    // Note: rx_listener is created with a NULL parent on purpose.  If
    // we parented it to `parent` (the MainWindow) it would acquire
    // the main GUI thread's affinity, and moveToThread() in init()
    // below would refuse to move it (Qt only lets you move an object
    // whose parent lives on the same thread you're moving it to, or
    // that has no parent).  The AudioListener destructor explicitly
    // deletes rx_listener so there's no ownership leak.
    //
    // _debug_level flows through to the listener's stats emit (level
    // 5 enables the per-5s AudioRX stats line, 0 keeps it quiet).
    rx_listener = new AudioRXListener(nullptr, socket_basename, _sample_rate, _debug_level);
    rx_recorder = new AudioRecorder(_sample_rate);

    // rx_recorder stays on the caller's (main GUI) thread -- its slot
    // is invoked via a queued cross-thread signal from rx_listener
    // (which, after init(), runs on *this* QThread), and its file I/O
    // does not have to keep pace with 48 kS/s audio.
    connect(rx_listener, SIGNAL(pendAudioBuffer(float*, qint64)),
	    rx_recorder, SLOT(saveData(float*, qint64)));
    this->setObjectName(QString("GUISoDa::AudioListener"));
  }
}
