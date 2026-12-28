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

### 8.1 First-attempt result (commit `7aad4c7`)

Implemented both changes.  Captured a fresh `IFAudio2.cf` + `AFAudio2.flac`
pair on the Pi at the same 162.400 MHz NBFM setup.

Startup log on the Pi showed:

```
PlutoRX: iio_device_set_kernel_buffers_count(16) failed: -16 -- continuing with libiio default
PlutoRX: connected to ip:192.168.2.1, hw_buf=120000 rs_out=30000 rf_buf=30000 pool=5
```

- `pool=5` confirms the preallocation pool is active.
- `-16` is `-EBUSY`.  `iio_device_set_kernel_buffers_count` must be
  called *before* `iio_device_create_buffer()`; libiio refuses to
  resize the kernel ring once a buffer is attached.  My ordering
  was wrong.  Deeper DMA ring never took effect.

Measured outcome with just the pool in place:

| metric                       | before        | after (pool only) |
|------------------------------|---------------|-------------------|
| audio DC offset              | +0.126        | +0.136            |
| audio peak clipping          | 0.37 %        | 0.25 %            |
| audio RMS                    | 0.184         | 0.188             |
| IQ \|z\| > 10x median        | 1.64 %        | 1.39 %            |
| IQ \|z\| > 20x median        | 0.31 %        | 0.91 %            |
| audible symptom              | same          | same              |

The pool removed heap churn (the "impulse rate drops to near zero"
prediction).  It did not.  **Heap-churn was not the dominant cause.**

### 8.2 The periodic signature

Running the IQ-impulse analysis against position-modulo various
candidate periods revealed a sharp structural clue:

```
Impulse-position mod analysis (max/mean ratio, 1.0 = uniform):
  mod 4   : 1.02     mod 8    : 1.02
  mod 16  : 1.05     mod 32   : 1.09
  mod 64  : 1.12     mod 7500 : 3.43
  mod 30000 : 8.24   mod 120000: 21.97
```

Impulses are **not random**.  They cluster strongly at
`mod rf_buf_size (30000)` and `mod hw_buf_size (120000)` -- the
buffer-chunk boundaries -- and inside each 30 000-sample chunk the
positions show a visible ~4000-sample periodicity (peaks near
`mod 4000 = 500`, valleys near `mod 4000 = 1750`).  At 625 kS/s that
period is 6.4 ms (156.25 Hz).

Host-scheduler / allocator jitter would produce random positions.
The structured period says the artifact is **code-triggered**, either
in PlutoRX, in the `ReSampler4to1` cascade, or in the IF NCO.

### 8.3 Fixed the EBUSY ordering (commit `04e2c37`)

Moved `iio_device_set_kernel_buffers_count(dev, 16)` to *before*
`iio_device_create_buffer()`.  Deeper ring will now actually
activate; the next IF capture will tell us whether it has any
effect.  Expectation given the structured signature in 8.2: little
to none, but worth confirming so we can either rule the ring out
or claim a partial win.

### 8.4 Second-attempt result (`IFAudio3.cf` + `AFAudio3.flac` after `04e2c37`)

Startup log confirms both halves of the fix are active (no EBUSY).

| metric                       | Audio1    | Audio2 (pool only) | Audio3 (pool + ring) |
|------------------------------|-----------|--------------------|----------------------|
| audio DC                     | +0.126    | +0.136             | +0.136               |
| audio clipping               | 0.37 %    | 0.25 %             | 0.37 %               |
| above-3kHz / total RMS       | 0.51      | --                 | 0.52                 |
| IQ \|z\| > 10x median        | 1.64 %    | 1.39 %             | 2.51 %               |
| IQ \|z\| > 20x median        | 0.31 %    | 0.91 %             | 1.66 %               |
| mod-30000 max/mean (IQ idx)  | 8.24      | 8.24               | **3.67**             |
| mod-120000 max/mean          | 21.97     | 21.97              | **12.59**            |

The structural buffer-boundary clustering dropped substantially
(mod-30000 8.24 -> 3.67, mod-120000 21.97 -> 12.59) -- so the
deeper DMA ring *is* doing something: part of the periodic
impulses were overflow-correlated.  But absolute impulse rate rose
(probably different RF noise conditions at capture time), and the
audio is indistinguishable.  Audio DC and noise/signal ratio are
unchanged.  **Audibly no better.**

### 8.5 The surviving signature

Inspection of the surviving impulses in `IFAudio3.cf`:

- **Chunk boundaries themselves are clean.**  Samples at the exact
  publish boundaries (positions 29999, 30000, 30001, ... ,
  n*30000 ± 3) are small (|z| < 0.002), well below the impulse
  threshold.  No seam-join artifact.  The clustering at mod-30000
  / mod-120000 is from positions *inside* each chunk, not at
  edges.
- **FFT of the mod-30000 position histogram** shows the dominant
  spatial frequency is `k=15` (period 2000 samples, 3.2 ms,
  312 Hz), with a strong `k=30` harmonic (period 1000) and lesser
  components at `k=5` (6000) and `k=4` (7500).  The periodicity is
  not a single sharp pulse per cycle -- the histogram varies
  smoothly across the chunk.
- 2000 output samples == 8000 input samples == 3.2 ms.  Does not
  line up with USB-2 bulk-packet size (128 samples at 2.5 MS/s),
  USB microframes (125 us == 312 samples), or any resampler block
  I can see (filter lengths are 19 and 55 taps; state carry is
  N-1).  Does not line up with `rf_buf_size` (30000) or
  `hw_buf_size` (120000) either.

Pending clarifying question to the user before further code work:
is the audio DC offset present with the antenna disconnected (so
no real signal), and does it move with the tuned frequency?  That
tells us whether it is a frequency-offset artifact (TCXO drift
beating with a fixed NCO) or a code-side bias (demod
rectification of impulses).

### 8.4 Remaining suspects (open)

Given the mod-4000 / mod-30000 / mod-120000 periodicity, the bug is
inside the Pluto-specific DSP chain.  USRP B200 (which uses
`BaseBandRX` + audio in exactly the same way but skips the 4:1
resampler entirely) is clean.  USRP N3xx would use the same
`ReSampler4to1` as Pluto but has not been tested on this Pi -- it
would be a clean A/B for whether the resampler is implicated.

Remaining suspects, ordered by how close they are to the signature:

- `ReSampler4to1` filter-state preservation at the 120 000-sample
  call boundary (`src/ReSampler4to1.cxx:166-169` carries `state_size`
  tail samples forward; a bug here would produce a transient at a
  predictable offset into each hw buffer).
- `QuadratureOscillator::mulBuffer()` NCO advance
  (`src/QuadratureOscillator.cxx:131-132` renormalises once per
  buffer; any arithmetic edge there is also a "once per hw-buffer"
  artifact).
- The `accu` accumulator in `PlutoRX::downConvert()`
  (`src/PlutoRX.cxx:accu`): resampler output is pushed in, chunks of
  30 000 are drained to `rx_stream`.  If `rs_out` ever delivered an
  off-by-one count relative to `rf_buf_size`, the chunk boundary
  would walk, which is consistent with a visible structure inside
  the published chunk.

Next experiment: take an IF capture with the `04e2c37` build running
and confirm whether the deeper ring moves the needle.  If not,
compare with a `ReSampler4to1` snapshot (publish the resampler's raw
output before the NCO, if feasible) to localise the mod-4000
periodicity to one side or the other of the NCO.

### 8.5 USB pure-tone test (`AFUSB.flac` + `IFUSB.cf` at 144.16143)

Switched to a cleaner probe: an external interferer providing a
stable tone at 144.16143 MHz, USB-demodulated.  Hoped to see the
mod-4000 artifact directly in the audio around the tone.

- Audio: 795 Hz tone, strong carrier, clean background initially
  but with a faint persistent clicking the user could hear.
- IQ: `|z| > 10x median` dropped to 0.000 % (!).  **The IF stream
  is essentially clean at 144 MHz.**  mod-* ratios all `nan` (no
  impulses to cluster).
- Audio spectrum: sidebands at every multiple of 20.83 Hz around
  the tone (-39 dB at ±20.83, -32 dB at ±104), shape of a sharp
  impulse train at the buffer-publish rate.
- Phase-fold at 48 ms: ensemble-average peak 0.003 at sample
  1887 of 2304.  First look convinced me there was a smooth
  per-buffer transient; a proper comparison against the pure-noise
  expectation showed the "peak" was consistent with Gaussian
  noise, not a deterministic feature.  I was over-interpreting a
  noise peak.  **No real per-buffer periodic artifact strong
  enough to be audible.**  The 20.83 Hz sidebands I'd got excited
  about were below the local noise floor around the tone.

### 8.6 Short-time spectrogram found the clicks

Energy above 1.5 kHz (above the tone's immediate neighbourhood),
in 11 ms windows, Pluto vs USRP control:

|                              | Pluto      | USRP      |
|------------------------------|------------|-----------|
| HF median                    | 2.3e-5     | 1.3e-4    |
| HF max                       | 2.0e-4     | 3.6e-4    |
| max / median                 | **8.9**    | 2.9       |
| bursts > 5 x median          | **167/3888 (4.3 %)** | 0 / 3888  |

So the Pluto audio has ~**16 brief (~2.7 ms) HF-energy bursts per
second**; USRP has **none**.  The bursts are quasi-periodic
(spacing median 45 ms, std/mean 0.72) and spectrally shaped as a
filter ring-out (energy peaked below 2.5 kHz, 43 dB down by 3 kHz)
rather than sharp impulses.  Interpretation at that point: a brief
sample-level disturbance in the IF being amplified by the FM /
audio filter cascade into audible clicks.

I spent several more experiments at this level: halving the
hw_buf_size (broke the IF snapshot path), doubling it (lost the
environmental tone, muddling the result), disabling the three
AD9361 self-calibration trackers (no change), lowering RX gain
substantially (no change).  Every one of those suspects got
eliminated, and the clicks stayed.

### 8.7 The user's two-radio experiment -- and the answer

The user then ran the experiment that pinned the mechanism down,
outside SoDaRadio entirely.  Setup:

- **USRP B200 on the Raspberry Pi, Pluto on the Mac.**
- Both tuned to 162.426 MHz USB.
- The B200 and Pluto were on separate RF chains, separate hosts,
  separate antennas.

Observations, in order:

1. B200 on Pi alone: quiet background hiss.
2. Pluto plugged into the Mac USB (not yet mounted): B200's
   background noise went up a notch.
3. Pluto enumerated and appeared as a Finder mount point:
   B200's background noise rose again.
4. Started SoDaRadio on the Mac against the Pluto: **B200 noise
   rose further, and the B200 started audibly clicking on its
   own antenna.**  The same clicks were audible on the Mac
   directly from the Pluto.
5. Retuning the Pluto to different frequencies did not change
   the clicks on the B200.
6. Retuning the **B200** to 144 MHz with the Pluto left at
   162.426 made the B200 clicks disappear.

That is a complete diagnosis.  The clicks are **radiated RF
emissions from the Pluto's own case and USB cable**, landing in
the 160–170 MHz band because of the AD9361 clock-tree harmonics
and USB 2.0 high-speed signaling.  They are audible to *any*
receiver that is tuned into that band, including the Pluto's own
receiver on the same cable.  Pluto has a reputation for this
exact failure mode in the amateur community; it is why metal
enclosures and ferrite chokes on the USB cable are standard
mitigations.

**None of this is addressable in SoDaRadio software.**  Every
host-side DSP suspect we chased (resampler state, NCO phase,
tracker steps, buffer boundaries, heap churn, FM median filter,
gain compression) was downstream of the actual emitter.  The
instrumentation and the earlier fixes to PlutoRX (preallocation
pool, deeper kernel buffer ring, EBUSY ordering, the shutdown /
threading cleanups) are all still good -- they removed real
adjacent issues -- but they do not and cannot reach a radiated
EMI problem on the device itself.

### 8.8 What landed and what did not

Landed on `raspberry_pi_port`, all genuinely useful independent
of the EMI story:

- `7aad4c7` PlutoRX: preallocation pool + initial `iio_device_set_kernel_buffers_count` attempt
- `04e2c37` PlutoRX: fix EBUSY ordering for kernel_buffers_count
- `e7e9ca7` PlutoCtrl: env-controlled toggles for the three AD9361 trackers
  (`SODA_PLUTO_BB_DC_TRACKING`, `SODA_PLUTO_QUAD_TRACKING`,
  `SODA_PLUTO_RF_DC_TRACKING`) -- useful diagnostic plumbing to keep.
- `b002e55` reverted the two temporary hw_buf_size experiments.

Documentation:

- An EMI warning section was added to `README.md` -- so the next
  user who hears clicking on Pluto in the VHF band finds the
  explanation and the hardware mitigations before they go looking
  for a software bug.

The impulse-counter instrumentation in `BaseBandRX` and
`AudioRXListener`, and the `Version.hxx` accessor split, and the
AudioListener/Recorder shutdown-pattern cleanups, and the
mainwindow.hpp forward-declaration sweep -- all unrelated to the
Pluto EMI but all real improvements -- are already in place from
earlier sections.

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
- **Not every audio problem is a software problem.**  The last two
  days of the Pluto hunt chased a radiated-EMI symptom through ten
  different software suspects.  A single ten-minute two-radio
  experiment -- Pluto on one host, B200 on another, listen to each
  other -- would have localised the problem to the Pluto hardware
  in one sitting.  When the Pi-vs-workstation test *doesn't* cleanly
  implicate the host side (clicks worse on Mac than Pi; same code
  path on both), the next question to ask is "is the signal source
  itself part of the physics of the problem?" -- long before
  investigating the Nth DSP block.  A cross-radio experiment is
  cheap and definitive.
