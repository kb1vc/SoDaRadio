# SoDaRadio on Raspberry Pi 4 — Investigation and Fix Report

Branch: `raspberry_pi_port`. All work since the start of the Pi-4 audio
investigation, roughly in order.

## 1. Starting problem

SoDaRadio built cleanly on a Pi 4 but produced "many audio under-runs"
across every supported SDR back-end (Ettus B200, PLUTO, RTL-SDR).
The same code on a Linux workstation was fine.

## 2. Diagnostic instrumentation (BaseBandRX)

Before changing anything, added a `BaseBandRX stats` line emitted every
5 s on stderr from the run loop in `src/BaseBandRX.cxx`.  Counters:
RF buffers consumed, drain-cap hits (loop's `bcount < 5` ceiling),
max bcount, idle sleeps, null-TX pends, commands handled.  Expected-rate
baseline is `rf_sample_rate / rf_buffer_size = 20.8 bufs/s`.

The log told a very specific story for the USRP B200 case:

```
rf = 20.8/s (exactly matching expect)
drain_cap_hits = 0
max_bcount = 1
idle_sleeps = ~870/s   (loop idling ~87% of the time)
```

Server-side DSP wasn't CPU-starved and wasn't falling behind.
**The server was innocent.**  The underruns had to be downstream.

Commit: `86546cb`.

## 3. Audio pipeline — the real bug was in the GUI

Reading the same log more carefully:

```
Audio RX stream has fallen behind -- clearing outbound buffers of [0.21-0.49] seconds
AudioRXListener under-run.
```

These are from `gui_common/AudioRXListener.cpp`.  Two compounding bugs
in `readData()` and in configuration:

1. `readData()` returned `max_len / 4` bytes of **silence** when the
   cbuffer had less than Qt asked for, *and left the queued real samples
   un-drained*.  Any time Qt's chunk exceeded cbuffer occupancy (easy,
   because the server pushes in ~48 ms bursts), the real audio piled up
   while Qt was being handed silence — so the cbuffer grew.
2. `max_slack_time = 0.2` sec was *below* the `QAudioSink` buffer size
   of 0.25 sec.  Qt filling its own internal queue was enough to trip
   the destructive `cleanBuffer()` flush, which wiped the backlog out
   from under a running sink — producing the Idle-state under-run we
   were trying to avoid.

Fix (`cc3352a`, superseded by `72a2dc5` after one wrong turn):

- `readData()` now holds the invariant "always return `max_len` bytes":
  drain real samples up to `min(avail, max_len)` then pad the remainder
  with silence.  Zero bytes to the sink stops the pull-mode `QAudioSink`;
  short reads mis-fill its internal queue.  Both had to go.
- Added atomic in/out counters (bytes in from socket, bytes out as real
  audio, bytes out as silence, short-call counts, cbuffer occupancy in
  seconds) and a periodic `AudioRX stats` line.  This was crucial for
  confirming the clock-mismatch hypothesis was wrong: in-rate and
  out-rate both hovered at 48 000 S/s and silence padding stayed near
  zero in steady state.
- `max_slack_time` raised to 0.5 s.

After this round, underrun rate dropped from ~15/min to ~2 per 4 min,
which was still too high.

## 4. The design-intent-but-not-implemented thread (the real win)

`GuiSoDa::AudioListener` is declared `: public QThread` with a comment
reading *"the event loop for audio and network ports lives in its own
thread."*  But `AudioListener.cpp` constructed its `AudioRXListener`
with `parent = MainWindow`.  QObject thread affinity inherits from
parent — so the listener's `QLocalSocket`, and hence the
`readyRead -> processRXAudio` connection, ran on **the main GUI thread
all along**.

On a workstation, Qt paints finish in a few ms and the socket is always
serviced in time.  On a Pi 4 with software-rendered Qt and a waterfall
+ spectrum display, a single paint cycle can easily be tens-to-hundreds
of ms — during which no socket reads happen, the cbuffer drains, and
we get a real underrun.

Fix (`dbada46`):

- `AudioListener::AudioListener` constructs `rx_listener` with `nullptr`
  parent (so Qt will let us move it).
- `AudioListener::init()` starts the QThread, moves the listener onto
  it, and invokes `rx_listener->init()` there via
  `QMetaObject::invokeMethod(..., Qt::BlockingQueuedConnection)` so the
  socket is created on the worker thread.
- `AudioListener::setRXDevice()` marshals the same way so the
  `QAudioSink` is constructed on the worker thread, giving it the
  correct thread affinity.

Result on the Pi: USRP B200 produced no under-runs.

## 5. Shutdown orchestration (iterative)

Three rounds landed a clean pattern:

- **First attempt (`a498802`)**: `~AudioListener` did `deleteLater()` +
  `quit()` + `wait()`.  Matches the documented Qt idiom but is a bad
  shape: blocks in a destructor, no reader of `delete audio_listener`
  expects a blocking wait, deadlock risk if ever destroyed from the
  wrong thread.
- **Second attempt (`0d86e8a`)**: introduced explicit
  `AudioListener::shutdown()`, called from `MainWindow::closeEvent`.
  Destructor is cheap (just warns on `isRunning()`).  Blocking is now
  at a well-defined point in the close path.
- **Third attempt (`ba80a8f`)**: `AudioRecorder` is also a `QThread`
  subclass, and `rx_recorder->start()` is called inside
  `AudioListener::init()`.  The second attempt was reaching across to
  call `rx_recorder->quit()` directly from `AudioListener::shutdown()`,
  which broke the symmetry: each `QThread` subclass should own its own
  lifecycle.  Extracted `AudioRecorder::shutdown()` with the same
  pattern; `AudioListener::shutdown()` just delegates.

Also in `ba80a8f`: three socket-error handlers (`AudioRXListener`,
`RadioListener` cmd + spectrum, `AudioTXServer`) now demote
`QLocalSocket::PeerClosedError` (enum value 1) from a stderr warning
to a `qInfo()` note — because that error code at shutdown is expected
(peer is SoDaServer tearing down first), not a problem.

And in `a498802`: `sodaMessageFilter` in both GUI `main_*.cpp` files
now also drops the `Qt6CTPlatformTheme` palette/hint spam coming from
Fedora's qt6ct plugin.

## 6. Build-system / rebuild-fanout work

Independent track, triggered by the slow Pi rebuild after every
`git pull`.

- **`61cc978`** — `-DNO_GIT_VERSION_UPDATE=ON` CMake option.  Adds
  `ONLY_IF_MISSING` mode to `gen_version.cmake` so `version.h` is
  created on a fresh build dir but never *restamped* when the git hash
  moves.
- **`244bb25`** — `SoDaThread.hxx`'s ctor had
  `const std::string & version = std::string(SoDaRadio_VERSION)` as a
  default argument.  Default arguments must appear at the declaration,
  so every one of the ~20 files that transitively included
  `SoDaThread.hxx` was expanding the macro and depending on
  `version.h`.  Split into two overloads; one-arg form defined in
  `SoDaThread.cxx` (which already includes `version.h`).  Fanout:
  20+ files -> 5.
- **`4da9e9c`** — Introduced `src/Version.hxx` / `src/Version.cxx` with
  accessor functions `SoDa::getVersion()` and `SoDa::getGitID()`.  Now
  exactly one translation unit includes `"version.h"`.  Fanout:
  5 -> 1 (`Version.cxx`, compiled into three binaries but same source).
- **`a4bff00`** — `mainwindow.hpp` was including nine implementation
  headers; only `BandMap` was used by value.  Replaced the eight
  pointer-only includes with forward declarations, moved the full
  includes into `mainwindow.cpp` and to the three `main_setup_*.cpp`
  files that genuinely used the types.  Moved `closeEvent()` body out
  of the header.  Fanout on an `AudioListener.hpp` touch: 9 files -> 2.

Net: a `git pull` on the Pi that only changes the hash now causes a
single `Version.cxx` recompile and some relinks.  Any touch to
`AudioListener.hpp` recompiles two files instead of nine.

## 7. Stats emits gated behind debug level 5

Once the pipeline was healthy the diagnostic lines were just log noise.
`7fb3903` moves `BaseBandRX stats` through `debugMsg(fmt, 5)` (uses the
existing `SoDa::Debug` threshold machinery).  GUI side threads
`getDebugLevel()` through `GuiParams -> MainWindow -> AudioListener ->
AudioRXListener`; `emitStatsIfDue()` returns early if
`debug_level < 5`.  Default is silent; `--debug 5` brings both back on.

## 8. Pluto — in progress

USRP side is solved.  Pluto on the same Pi exhibits a different
problem: audio contains persistent broadband noise with a stable
positive DC offset, strong enough to be clipping at times.  No
underruns — the audio pipeline is pristine.

Analysed two audio samples and two IQ (`.cf`) captures the user
provided (post-decimator / post-NCO snapshots):

- **IQ DC and balance are perfect** (I-mean, Q-mean = 0.00000; std ratio
  1.001).  So neither the Pluto center-frequency DC spur nor IQ
  imbalance is responsible.
- **Impulses in the IQ are the culprit**: 1.6% of samples > 10x median
  magnitude (signal present) and 2.2%/1.6% > 10x/20x median (empty
  antenna — *more* impulses relative to the floor without a signal).
  Rate is 300-800 events/sec, spacing is not clock-regular (std/mean
  5-8), event widths include 30+ consecutive samples.  Consistent with
  occasional **host-side scheduler/allocator jitter** letting Pluto's
  DMA ring overflow.
- Root-cause hypothesis identified: `PlutoRX::refillLoop()` at
  `src/PlutoRX.cxx:183` does
  `std::vector<std::complex<float>> buf(hw_buf_size);` **every USB
  refill** — ~21 allocations/sec of 960 KB each.  On a workstation
  glibc handles it; on a Pi the arena lock contested by Qt and
  UHD/libiio threads can stall the refill thread long enough for
  Pluto's 4-buffer kernel ring to overflow.  Also noted:
  `iio_device_set_kernel_buffers_count()` is never called, so
  Pluto-side ring stays at the libiio default of 4.
- Why doesn't the workstation see it?  Same Pluto, same code.  The
  workstation absorbs both the allocation jitter and the USB-interrupt
  latency inside the Pluto's default 4-buffer ring.  The Pi has
  neither margin.

Proposed fix (two small changes, not yet implemented):

1. Preallocate the conversion buffer once; reuse via a small
   buffer-pointer pool between the refill thread and `downConvert()`.
   No per-iteration heap.
2. Call `iio_device_set_kernel_buffers_count(dev, 16)` after
   `iio_device_create_buffer()`.  Raises Pluto-side ring from 4 -> 16
   buffers; absorbs ~800 ms of host-side stall at the cost of modest
   Pluto RAM.

Harmless on the workstation; targeted at the Pi mechanism.

## Patterns worth noting for next time

- **Instrument before guessing.**  The two counters we added
  (BaseBandRX + AudioRX) cut the diagnostic time dramatically, and
  more importantly gave us unambiguous evidence that the server side
  wasn't the problem (which would otherwise have been a very plausible
  wrong turn).
- **`quit() + wait()` in a destructor is a documented Qt idiom but a
  code smell.**  Explicit `shutdown()` method, destructor warns on
  `isRunning()`.  Each `QThread` subclass owns its own shutdown.
- **Header hygiene is a performance feature on slow targets.**  On a
  Pi 4, every transitive `#include` in a widely-included header costs
  real build time after every `git pull`.  Forward-declare types used
  only as `T*` or `T&`.
- **Workstations lie by being too fast to notice problems.**  The
  real-time properties of audio on a Pi 4 (and the allocator behaviour,
  and the USB-interrupt latency) have a much tighter envelope than a
  desktop.  Fixes aimed at the mechanism (not the symptom) on Pi tend
  to be free wins on the workstation too.
