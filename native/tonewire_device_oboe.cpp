// SPDX-License-Identifier: MIT
/*
 * The Android output device, on Oboe: AAudio where the phone has it, OpenSL ES below.
 *
 * Low-latency, exclusive where granted, float stereo at the engine's rate (Oboe resamples
 * if the hardware runs at another). Oboe hands the callback interleaved frames in bursts
 * of its choosing; the engine mixes planar, so each burst is rendered in pieces of at most
 * `max_frames` into two scratch channels and interleaved on the way out.
 *
 * A stream dies when its route goes away - headphones pulled, a Bluetooth speaker lost.
 * Oboe reports that after closing it; the device then opens a new one on a thread of its
 * own (never from the callback) and carries on, so playback follows the new route.
 */

#include "tonewire_device.h"

#include <oboe/Oboe.h>

#include <android/log.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#define LOG_TAG "tonewire"

struct tonewire_device : public oboe::AudioStreamDataCallback, public oboe::AudioStreamErrorCallback {
    tonewire_device_render_fn render = nullptr;
    void *user = nullptr;
    int max_frames = 0;
    double sample_rate = 0.0;
    std::vector<float> left;
    std::vector<float> right;

    std::mutex lock; // guards the stream against the restart thread
    std::shared_ptr<oboe::AudioStream> stream;
    std::unique_ptr<oboe::LatencyTuner> tuner;
    std::atomic<bool> wanted{false}; // started and not stopped since
    std::thread restarter;
    std::atomic<int> recoveries{0};

    bool open_stream() {
        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Output)
            ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
            ->setSharingMode(oboe::SharingMode::Exclusive)
            ->setFormat(oboe::AudioFormat::Float)
            ->setFormatConversionAllowed(true)
            ->setChannelCount(oboe::ChannelCount::Stereo)
            ->setChannelConversionAllowed(true)
            ->setSampleRate(static_cast<int32_t>(sample_rate))
            ->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium)
            ->setDataCallback(this)
            ->setErrorCallback(this);
        if (builder.openStream(stream) != oboe::Result::OK) {
            stream.reset();
            return false;
        }
        tuner = std::make_unique<oboe::LatencyTuner>(*stream);
        return true;
    }

    void close_stream() {
        tuner.reset();
        if (stream) {
            stream->stop();
            stream->close();
            stream.reset();
        }
    }

    oboe::DataCallbackResult onAudioReady(oboe::AudioStream *s, void *data, int32_t frames) override {
        if (tuner) tuner->tune();
        float *out = static_cast<float *>(data);
        const int channels = s->getChannelCount();
        int done = 0;
        while (done < frames) {
            int n = frames - done;
            if (n > max_frames) n = max_frames;
            render(user, left.data(), right.data(), n);
            float *dst = out + static_cast<size_t>(done) * channels;
            if (channels >= 2) {
                for (int i = 0; i < n; i++) {
                    dst[i * channels] = left[i];
                    dst[i * channels + 1] = right[i];
                    for (int c = 2; c < channels; c++) dst[i * channels + c] = 0.0f;
                }
            } else {
                for (int i = 0; i < n; i++) dst[i] = 0.5f * (left[i] + right[i]);
            }
            done += n;
        }
        return oboe::DataCallbackResult::Continue;
    }

    void onErrorAfterClose(oboe::AudioStream *, oboe::Result error) override {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "output stream closed: %s",
                            oboe::convertToText(error));
        if (error != oboe::Result::ErrorDisconnected || !wanted.load()) return;
        if (restarter.joinable()) restarter.join();
        restarter = std::thread([this]() {
            std::lock_guard<std::mutex> guard(lock);
            if (!wanted.load()) return;
            close_stream();
            if (open_stream() && stream->requestStart() == oboe::Result::OK) {
                recoveries.fetch_add(1);
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "output stream reopened");
            } else {
                __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "output stream could not be reopened");
                close_stream();
            }
        });
    }
};

extern "C" {

tonewire_device *tonewire_device_open(double sample_rate, int max_frames,
                                      tonewire_device_render_fn render, void *user) {
    if (!render || max_frames <= 0 || sample_rate <= 0.0) return nullptr;
    auto *d = new (std::nothrow) tonewire_device();
    if (!d) return nullptr;
    d->render = render;
    d->user = user;
    d->max_frames = max_frames;
    d->sample_rate = sample_rate;
    d->left.assign(static_cast<size_t>(max_frames), 0.0f);
    d->right.assign(static_cast<size_t>(max_frames), 0.0f);
    std::lock_guard<std::mutex> guard(d->lock);
    if (!d->open_stream()) {
        delete d;
        return nullptr;
    }
    return d;
}

int tonewire_device_start(tonewire_device *d) {
    if (!d) return -1;
    std::lock_guard<std::mutex> guard(d->lock);
    if (!d->stream) return -1;
    d->wanted.store(true);
    if (d->stream->requestStart() != oboe::Result::OK) {
        d->wanted.store(false);
        return -1;
    }
    return 0;
}

void tonewire_device_stop(tonewire_device *d) {
    if (!d) return;
    d->wanted.store(false);
    if (d->restarter.joinable()) d->restarter.join();
    std::lock_guard<std::mutex> guard(d->lock);
    // stop() blocks until the callback has returned for the last time.
    if (d->stream) d->stream->stop();
}

void tonewire_device_close(tonewire_device *d) {
    if (!d) return;
    tonewire_device_stop(d);
    {
        std::lock_guard<std::mutex> guard(d->lock);
        d->close_stream();
    }
    delete d;
}

int tonewire_device_recoveries(tonewire_device *d) {
    return d ? d->recoveries.load() : 0;
}

/* Oboe counts the underruns itself - the gaps a listener hears - so that is the answer. */
int64_t tonewire_device_late_blocks(tonewire_device *d) {
    if (!d) return 0;
    std::lock_guard<std::mutex> hold(d->lock);
    if (!d->stream) return 0;
    auto xruns = d->stream->getXRunCount();
    return xruns ? (int64_t)xruns.value() : 0;
}

/* Not timed here: Oboe reports underruns, not how close each block came. */
int tonewire_device_peak_load(tonewire_device *d, int reset) {
    (void)d;
    (void)reset;
    return 0;
}

/* Oboe reports a lost stream itself (ErrorDisconnected); there is no stall to stage. */
void tonewire_device_test_stall(tonewire_device *) {}

double tonewire_device_latency_ms(tonewire_device *d) {
    if (!d) return -1.0;
    std::lock_guard<std::mutex> guard(d->lock);
    if (!d->stream) return -1.0;
    // Needs a timestamp, which a stream that has only just started cannot give yet.
    auto latency = d->stream->calculateLatencyMillis();
    return latency ? latency.value() : -1.0;
}

} // extern "C"
