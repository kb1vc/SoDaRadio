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

#include <QThread>
#include <QMutex>
#include <QString>
#include <QWidget>
#include <FLAC/stream_encoder.h>
#include "../common/CircularBuffer.hxx"

namespace GUISoDa {

  // Records received audio to a FLAC file.  Runs in its own thread so a
  // slow filesystem write can't stall the GUI.
  class AudioRecorder : public QThread {
    Q_OBJECT

  public:
    AudioRecorder(int _sample_rate);
    ~AudioRecorder();

    // Explicit, bounded, caller-visible shutdown of this QThread.
    // Call from the GUI's close path (through
    // AudioListener::shutdown() in practice) before the recorder is
    // destroyed.  Owns the blocking quit()+wait() so the destructor
    // can stay non-blocking -- same pattern as AudioListener.  Safe
    // to call from any thread other than this one; a caller that
    // invoked it from the recorder thread itself would self-
    // deadlock on wait().
    void shutdown();

  public slots:
    // Owned by MainWindow (which reads/writes QSettings); push-only
    // from here.  Used as the parent directory of the auto-generated
    // SoDaAF_<timestamp>.flac filename.
    void setRecordDirectory(const QString & dir);

    // Buffer audio continuously; flush to file when recording is active.
    void saveData(float * buf, qint64 len);

    // Start (on=true) or stop (on=false) recording.
    void record(bool on);

  protected:
    void openFlacFile(const QString & fname);
    void finalizeFlacFile();
    void writeSamples(const float * buf, int len);

    QString record_directory;

    FLAC__StreamEncoder * flac_encoder;
    int     sample_rate;

    SoDa::CircularBuffer<float> * rec_buffer;

    // Serializes access to flac_encoder, rec_buffer, and record_directory.
    // record() runs on the GUI thread; saveData() runs on the audio thread
    // (producer).  Without the lock, record(false) could delete the
    // encoder (finalizeFlacFile) between saveData's null check and
    // writeSamples' FLAC__stream_encoder_process_interleaved call -- a
    // use-after-free on a live-encoding C handle.  The three entry-point
    // slots (record, saveData, setRecordDirectory) hold the lock for
    // their duration; the protected helpers (openFlacFile,
    // finalizeFlacFile, writeSamples) assume it is already held by
    // their caller.
    QMutex m_lock;
  };
}
