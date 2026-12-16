// SPDX-License-Identifier: MIT
/*
 * tonewire_nam — see tonewire_nam.h.
 */
#include "tonewire_nam.h"

#include "NAM/dsp.h"
#include "NAM/get_dsp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

/* NAM's own plugin normalizes a model's typical output to this level. */
constexpr double kTargetLoudnessDb = -18.0;

bool ends_with_wav(const std::string &path) {
    if (path.size() < 4) return false;
    std::string ext = path.substr(path.size() - 4);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return ext == ".wav";
}

void copy_error(const std::string &message, char *error, int capacity) {
    if (!error || capacity <= 0) return;
    const size_t n = std::min(message.size(), (size_t)capacity - 1);
    std::memcpy(error, message.data(), n);
    error[n] = '\0';
}

} // namespace

struct tonewire_nam {
    std::unique_ptr<nam::DSP> dsp;
    int max_frames = 0;
    double sample_rate = 0;
    bool impulse_response = false;
    /* NAM works in double; these are the conversion buffers, sized once at load. */
    std::vector<NAM_SAMPLE> in;
    std::vector<std::vector<NAM_SAMPLE>> out;
    std::vector<NAM_SAMPLE *> out_ptrs;
};

extern "C" tonewire_nam *tonewire_nam_load(const char *path, double sample_rate, int max_frames,
                                       char *error, int error_capacity) {
    if (!path || sample_rate <= 0 || max_frames <= 0) {
        copy_error("invalid arguments", error, error_capacity);
        return nullptr;
    }
    try {
        auto model = std::make_unique<tonewire_nam>();
        model->dsp = nam::get_dsp(std::filesystem::path(path));
        if (!model->dsp) {
            copy_error("the file did not produce a model", error, error_capacity);
            return nullptr;
        }
        if (model->dsp->NumInputChannels() != 1) {
            copy_error("only mono-input models are supported", error, error_capacity);
            return nullptr;
        }
        model->impulse_response = ends_with_wav(path);
        model->sample_rate = sample_rate;
        model->max_frames = max_frames;
        /* Reset prewarms by default: the model settles here, not in the first blocks heard. */
        model->dsp->Reset(sample_rate, max_frames);

        model->in.assign((size_t)max_frames, 0.0);
        const int outs = std::max(1, model->dsp->NumOutputChannels());
        model->out.assign((size_t)outs, std::vector<NAM_SAMPLE>((size_t)max_frames, 0.0));
        for (auto &channel : model->out) model->out_ptrs.push_back(channel.data());
        return model.release();
    } catch (const std::exception &e) {
        copy_error(e.what(), error, error_capacity);
    } catch (...) {
        copy_error("unknown error loading the model", error, error_capacity);
    }
    return nullptr;
}

extern "C" void tonewire_nam_free(tonewire_nam *model) {
    delete model;
}

extern "C" void tonewire_nam_process(tonewire_nam *model, float *samples, int frames) {
    if (!model || !samples || frames <= 0) return;
    int done = 0;
    while (done < frames) {
        const int n = std::min(frames - done, model->max_frames);
        NAM_SAMPLE *in = model->in.data();
        for (int i = 0; i < n; i++) in[i] = (NAM_SAMPLE)samples[done + i];
        NAM_SAMPLE *in_ptrs[1] = {in};
        model->dsp->process(in_ptrs, model->out_ptrs.data(), n);
        const NAM_SAMPLE *out = model->out_ptrs[0];
        for (int i = 0; i < n; i++) {
            const float s = (float)out[i];
            /* A model fed something it was never trained on can blow up; never pass that on. */
            samples[done + i] = std::isfinite(s) ? s : 0.f;
        }
        done += n;
    }
}

extern "C" double tonewire_nam_expected_rate(const tonewire_nam *model) {
    return model ? model->dsp->GetExpectedSampleRate() : -1;
}

extern "C" int tonewire_nam_rate_ok(const tonewire_nam *model) {
    if (!model) return 0;
    if (model->dsp->SupportsArbitrarySampleRate()) return 1;
    const double expected = model->dsp->GetExpectedSampleRate();
    /* Unknown means an old file; NAM has always trained at 48 kHz. */
    const double rate = expected > 0 ? expected : 48000.0;
    return std::fabs(rate - model->sample_rate) < 1.0 ? 1 : 0;
}

extern "C" int tonewire_nam_is_impulse_response(const tonewire_nam *model) {
    return model && model->impulse_response ? 1 : 0;
}

extern "C" float tonewire_nam_normalizing_gain(const tonewire_nam *model) {
    if (!model || !model->dsp->HasLoudness()) return 1.f;
    const double loudness = model->dsp->GetLoudness();
    return (float)std::pow(10.0, (kTargetLoudnessDb - loudness) / 20.0);
}
