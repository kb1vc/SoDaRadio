/*
  Copyright (c) 2026 Matthew H. Reilly (kb1vc)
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
// Substantial parts written or modified by Claude Sonnet 4.6 (claude-sonnet-4-6)

#include "PlutoRX.hxx"
#include <SoDa/Format.hxx>
#include <cmath>
#include <cstring>
#include <algorithm>

namespace SoDa {

  // ---------------------------------------------------------------
  // Helpers
  // ---------------------------------------------------------------

  static std::string buildPlutoURI(const std::string & args) {
    if (args.find(':') != std::string::npos) return args;
    if (!args.empty())                        return "ip:" + args;
    return "ip:192.168.2.1";
  }

  // ---------------------------------------------------------------
  // Constructor
  // ---------------------------------------------------------------

  PlutoRX::PlutoRX(ParamsPtr params)
    : RadioRX(params),
      ctx(nullptr), dev(nullptr),
      rx_i_chan(nullptr), rx_q_chan(nullptr),
      rxbuf(nullptr),
      rx_sample_rate(params->getRXRate()),
      streaming(false),
      if_streaming_enabled(true),
      IF_osc(params->getRFBufferSize())
  {
    std::string uri = buildPlutoURI(params->getRadioArgs());

    // Build the 2.5 MSPS → 625 kSPS resampler.  This is an exact 4:1 ratio,
    // so use the halfband-cascade implementation rather than the general
    // FFT-based SoDa::ReSampler — it avoids the FFTs that dominated the
    // Pluto path in profiling (apply_dit.lto_priv at ~14% of runtime).
    rf_buf_size  = params->getRFBufferSize();             // 30000
    // EXPERIMENT (not for merge): DOUBLE the hw-buffer size so we can
    // tell whether the ~20.8/sec audible click rate on Pi+Pluto
    // tracks the libiio/hardware refill boundary (in which case the
    // click rate should HALVE to ~10.4/sec) or stays pinned to the
    // 30 000-sample rx_stream publish rate (in which case it stays
    // at 20.8/sec regardless).  Must remain a multiple of 4 so each
    // 2:1 halfband stage produces an integer count of outputs; 240 000
    // and 60 000 both satisfy that.
    //
    // (An earlier attempt HALVED this to 60 000 instead, which broke
    // the pre-mixer IF snapshot: its 15 000-sample resampler output
    // was smaller than the spectrogram's 16 384-point FFT and
    // generated a storm of "Input vector is shorter than FFT buffer"
    // warnings.  Doubling sidesteps that -- 60 000 > 16 384.)
    //
    // Restore the original multiplier (2.5e6/0.625e6 = 4, no factor)
    // once the diagnosis is done.
    uint32_t sample_bufsize = uint32_t(rf_buf_size * 2.5e6 / 0.625e6 * 2);
    hw_resampler = SoDa::ReSampler4to1::make(sample_bufsize);

    hw_buf_size  = hw_resampler->getInputBufferSize();   // samples at 2.5 MSPS
    rs_out_size  = hw_resampler->getOutputBufferSize();  // samples at 625 kSPS

    rs_out.resize(rs_out_size);

    ctx = iio_create_context_from_uri(uri.c_str());
    if (!ctx)
      throw SDR::Exception(
        SoDa::Format("PlutoRX: cannot open IIO context at [%0]\n").addS(uri),
        self.lock());

    dev = iio_context_find_device(ctx, "cf-ad9361-lpc");
    if (!dev) {
      iio_context_destroy(ctx); ctx = nullptr;
      throw SDR::Exception(
        SoDa::Format("PlutoRX: cf-ad9361-lpc not found at [%0]\n").addS(uri),
        self.lock());
    }

    rx_i_chan = iio_device_find_channel(dev, "voltage0", false);
    rx_q_chan = iio_device_find_channel(dev, "voltage1", false);
    if (!rx_i_chan || !rx_q_chan) {
      iio_context_destroy(ctx); ctx = nullptr;
      throw SDR::Exception(
        SoDa::Format("PlutoRX: voltage0/voltage1 input channels not found\n"),
        self.lock());
    }

    iio_channel_enable(rx_i_chan);
    iio_channel_enable(rx_q_chan);

    // Raise the Pluto-side kernel DMA ring from the libiio default of
    // 4 buffers to 16.  Each buffer is hw_buf_size × 4 bytes at 2.5 MSPS
    // = 480 kB; 16 × 48 ms = ~760 ms of host-stall tolerance.  On a
    // workstation this is academic (host never stalls that long), but
    // on a Pi 4 it absorbs the occasional scheduler/allocator hiccup
    // that would otherwise cause ring overflow.
    //
    // Must be called BEFORE iio_device_create_buffer -- the first
    // attempt placed it afterwards and got -EBUSY ("Device or resource
    // busy") because libiio refuses to resize the kernel ring once a
    // buffer has been attached to the device.  Any failure is logged
    // but non-fatal; we'd rather run with the old default than refuse
    // to start.
    int kbuf_err = iio_device_set_kernel_buffers_count(dev, 16);
    if (kbuf_err) {
      debugMsg(SoDa::Format("PlutoRX: iio_device_set_kernel_buffers_count(16) failed: %0 -- continuing with libiio default\n")
               .addI(kbuf_err));
    }

    // Non-cyclic buffer at 2.5 MSPS — sized to match the resampler's input.
    rxbuf = iio_device_create_buffer(dev, hw_buf_size, false);
    if (!rxbuf) {
      iio_context_destroy(ctx); ctx = nullptr;
      throw SDR::Exception(
        SoDa::Format("PlutoRX: failed to create IIO RX buffer (size=%0)\n")
          .addI((int)hw_buf_size),
        self.lock());
    }

    // Pre-allocate the conversion-buffer pool.  Every element of
    // buf_pool is a hw_buf_size-sized vector allocated exactly once
    // here.  The refill thread pops a pointer out of free_queue,
    // overwrites the buffer in place, and pushes the pointer onto
    // hw_buf_queue; the consumer (downConvert) does the mirror
    // operation.  This completely removes the 480 kB/refill
    // allocate/free cycle that was starving the refill thread on the
    // Pi 4.  Pointers into buf_pool stay valid because we never
    // resize buf_pool after this init; std::vector guarantees
    // pointer stability under those conditions.
    buf_pool.resize(BUF_POOL_SIZE);
    for (auto & v : buf_pool) {
      v.assign(hw_buf_size, std::complex<float>(0.0f, 0.0f));
      free_queue.push(&v);
    }

    debugMsg(SoDa::Format("PlutoRX: connected to %0, hw_buf=%1 rs_out=%2 rf_buf=%3 pool=%4\n")
             .addS(uri).addI((int)hw_buf_size)
             .addI((int)rs_out_size).addI((int)rf_buf_size)
             .addI((int)BUF_POOL_SIZE));

    // Start the dedicated refill thread now that all IIO objects are ready.
    refill_running = true;
    refill_thread = std::thread(&PlutoRX::refillLoop, this);
  }

  PlutoRX::~PlutoRX()
  {
    // Stop the refill thread before touching any IIO objects.
    refill_running = false;
    if (rxbuf) iio_buffer_cancel(rxbuf);   // unblocks any pending iio_buffer_refill()
    refill_cv.notify_all();                // unblocks refillLoop if waiting on queue full
    if (refill_thread.joinable()) refill_thread.join();

    if (rxbuf)    { iio_buffer_destroy(rxbuf);       rxbuf    = nullptr; }
    if (rx_i_chan){ iio_channel_disable(rx_i_chan);   rx_i_chan = nullptr; }
    if (rx_q_chan){ iio_channel_disable(rx_q_chan);   rx_q_chan = nullptr; }
    if (ctx)      { iio_context_destroy(ctx);         ctx      = nullptr; }
  }

  // ---------------------------------------------------------------
  // IF NCO
  // ---------------------------------------------------------------

  void PlutoRX::setNCOFreq(double freq)
  {
    IF_osc.setPhaseIncr(freq * 2.0 * M_PI / rx_sample_rate);
    debugMsg(SoDa::Format("PlutoRX: IF NCO set to %0 Hz\n").addF(freq, 'e'));
    cmd_stream->put(Command::make(Command::REP, Command::RX_IF_FREQ, freq));
  }

  // ---------------------------------------------------------------
  // Streaming control
  // ---------------------------------------------------------------

  void PlutoRX::startStream()  { streaming = true;  }
  void PlutoRX::stopStream()   { streaming = false; }
  bool PlutoRX::streamEnabled(){ return streaming;  }

  void PlutoRX::enableIFStreamer(bool enable) { if_streaming_enabled = enable; }

  // ---------------------------------------------------------------
  // Per-sample IF mixer
  // ---------------------------------------------------------------

  void PlutoRX::doMixer(std::vector<std::complex<float>> & buf)
  {
    IF_osc.mulBuffer(buf);
  }

  // ---------------------------------------------------------------
  // Refill thread: runs iio_buffer_refill() + sc16→float concurrently
  // with the downConvert() processing loop.
  // ---------------------------------------------------------------

  void PlutoRX::refillLoop()
  {
    while (refill_running) {
      // Reserve an empty buffer from the pool first.  Blocks if the
      // consumer hasn't returned anything yet, which is the same
      // back-pressure behaviour the old code achieved by waiting on
      // hw_buf_queue.size() < REFILL_QUEUE_DEPTH -- just expressed
      // through the companion free_queue instead.
      std::vector<std::complex<float>> * buf;
      {
        std::unique_lock<std::mutex> lock(refill_mutex);
        refill_cv.wait(lock, [this] {
          return !free_queue.empty() || !refill_running;
        });
        if (!refill_running) break;
        buf = free_queue.front();
        free_queue.pop();
      }

      ssize_t nbytes = iio_buffer_refill(rxbuf);
      if (nbytes < 0) {
        // Return the unused buffer so it isn't lost; without this the
        // consumer would eventually time out but the pool would leak.
        {
          std::unique_lock<std::mutex> lock(refill_mutex);
          free_queue.push(buf);
        }
        refill_cv.notify_all();
        if (refill_running)
          debugMsg(SoDa::Format("PlutoRX: refill error %0\n").addI((int)nbytes));
        break;
      }

      // Convert sc16 interleaved samples → complex<float> at 2.5 MSPS,
      // directly into the pre-allocated pool buffer.  No allocation on
      // this hot path -- which is the whole point of the pool.
      char    * i_ptr = (char *)iio_buffer_first(rxbuf, rx_i_chan);
      char    * q_ptr = (char *)iio_buffer_first(rxbuf, rx_q_chan);
      ptrdiff_t step  = iio_buffer_step(rxbuf);
      auto & v = *buf;
      for (unsigned int idx = 0; idx < hw_buf_size; idx++) {
        v[idx] = std::complex<float>(
          *(const int16_t *)(i_ptr + idx * step) / 32768.0f,
          *(const int16_t *)(q_ptr + idx * step) / 32768.0f);
      }

      // Hand the pointer to the consumer.
      {
        std::unique_lock<std::mutex> lock(refill_mutex);
        hw_buf_queue.push(buf);
      }
      refill_cv.notify_one();
    }
  }

  // ---------------------------------------------------------------
  // Main sample pump
  // ---------------------------------------------------------------

  bool PlutoRX::downConvert()
  {
    // Pull the next converted hardware buffer from the refill thread.
    // The refill thread runs iio_buffer_refill() concurrently, so this
    // should almost never block for more than a few milliseconds.  We
    // get a raw pointer into buf_pool rather than ownership -- the
    // pool owns the storage, we borrow it just long enough to feed
    // the resampler, then return the pointer to free_queue.
    std::vector<std::complex<float>> * hw_cf_p;
    {
      std::unique_lock<std::mutex> lock(refill_mutex);
      bool got = refill_cv.wait_for(lock, std::chrono::milliseconds(200),
                                    [this] { return !hw_buf_queue.empty(); });
      if (!got || hw_buf_queue.empty()) return false;
      hw_cf_p = hw_buf_queue.front();
      hw_buf_queue.pop();
    }

    // RAII guard: return the buffer to free_queue when this function
    // returns, no matter which path.  Keeps ownership obvious even on
    // an exception path, and means we can early-return below without
    // leaking the pool slot or wedging the refill thread.
    struct PoolReturner {
      PlutoRX * self;
      std::vector<std::complex<float>> * p;
      ~PoolReturner() {
        {
          std::unique_lock<std::mutex> lock(self->refill_mutex);
          self->free_queue.push(p);
        }
        self->refill_cv.notify_one();
      }
    } returner{this, hw_cf_p};

    if (!streaming) return false;

    // Decimate 4:1 to 625 kSPS.
    hw_resampler->apply(*hw_cf_p, rs_out);

    // Forward pre-mixer IF snapshot to the spectrogram stream.
    if (if_streaming_enabled && if_stream->subscriberCount() > 0) {
      CBufPtr if_buf = SoDa::CBuf::make(rs_out_size);
      auto & if_data = if_buf->getBuf();
      std::copy(rs_out.begin(), rs_out.end(), if_data.begin());
      if_stream->put(if_buf);
    }

    // Apply IF NCO mixer.
    doMixer(rs_out);

    // Accumulate resampler output, then publish in rf_buf_size-sample chunks.
    accu.insert(accu.end(), rs_out.begin(), rs_out.end());

    bool published = false;
    while (accu.size() >= rf_buf_size) {
      CBufPtr buf = SoDa::CBuf::make(rf_buf_size);
      auto & data = buf->getBuf();
      std::copy(accu.begin(), accu.begin() + rf_buf_size, data.begin());
      accu.erase(accu.begin(), accu.begin() + rf_buf_size);
      rx_stream->put(buf);
      published = true;
    }

    return published;
  }

} // namespace SoDa
