#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio/miniaudio.h>

#include "api/SpscFloatRing.h"
#include "audio/AudioEngine.h"
#include "audio/VirtualGuitarEngine.h"
#include "daw/MiniDawEngine.h"
#include "core/Logger.h"
#include "vst3/Vst3Host.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>

struct AudioEngine::Impl {
    ma_device device{};
    ma_device captureDevice{};
    bool captureRunning = false;
    bool useCapture = false;
    float inputSamples[4096]{};
    std::atomic<bool> testSignalInVst3{false};
    std::atomic<unsigned long long> captureFrames{0};
    ma_device_config config{};
    bool initialized = false;
    bool running = false;
    AudioEngine* engine_ = nullptr;
    AudioMode mode = AudioMode::TestTone;
    double phase = 0.0;
    double sampleRate = 48000.0;
    ma_device_id captureId{};
    ma_device_id playbackId{};
    bool hasCaptureId = false;
    bool hasPlaybackId = false;
    Vst3Host* vst3 = nullptr;
    std::atomic<bool> limiterEnabled{false};
    std::atomic<int> inputConfig{0};
    std::atomic<float> inputGainDb{0.0f};
    std::atomic<float> outputGainDb{0.0f};
    std::atomic<bool> gateEnabled{false};
    std::atomic<float> gateThresholdDb{-70.0f};
    // Fade-in on start to avoid startup crackle (frames remaining).
    std::atomic<std::uint32_t> fadeInRemaining{0};
    // Soft gate state (callback-thread only).
    float gateEnvelope = 1.0f;
    bool gateOpen = true;
    SpscFloatRing* phoneIn = nullptr;
    SpscFloatRing* phoneOut = nullptr;
    std::atomic<bool> phoneActive{false};

    // Metronome (callback-thread state)
    std::atomic<bool> metroEnabled{false};
    std::atomic<float> metroBpm{120.0f};
    std::atomic<float> metroVol{0.35f};
    double metroPhase = 0.0;
    std::uint32_t metroSample = 0;

    // Tapedeck Pre: independent dry-track player (lock-free callback read).
    std::shared_ptr<const std::vector<float>> preBuffer; // interleaved stereo f32
    std::atomic<bool> prePlaying{false};
    std::atomic<bool> preLoop{true};
    std::atomic<float> preGain{1.0f};
    std::atomic<std::uint64_t> preCursorFrames{0};
    std::atomic<std::uint32_t> preSampleRate{48000};
    std::wstring prePathW;
    std::string preError;

    // Tapedeck Post capture ring (callback writes, UI drains)
    SpscFloatRing postRing;
    std::atomic<bool> postEnabled{false};
    std::atomic<std::uint64_t> postCapturedFrames{0};

    // Visualizer taps (callback writes mono, UI drains). Fixed-size, lock-free.
    SpscFloatRing vizInRing;   // mono samples
    SpscFloatRing vizOutRing;  // mono samples
    std::atomic<bool> vizEnabled{false};
    std::atomic<int> vizSource{1}; // 0=in,1=out
    // Tuner tap (always DI/input mono).
    SpscFloatRing tunerRing;
    std::atomic<bool> tunerTapEnabled{true};

    VirtualGuitarEngine virtualGuitar;
    std::atomic<MiniDawEngine*> daw{nullptr};

    static void captureCallback(ma_device* device, void* input, const void*, ma_uint32 frameCount) {
        Impl* self = currentImpl();
        if (!self || !input) return;
        const float* src = static_cast<const float*>(input);
        const ma_uint32 n = (std::min)(frameCount, static_cast<ma_uint32>(4096));
        const unsigned int ch = (device && device->capture.channels > 0)
            ? device->capture.channels : 1;
        for (ma_uint32 i = 0; i < n; ++i) self->inputSamples[i] = src[i * ch];
        self->captureFrames.fetch_add(n, std::memory_order_relaxed);
    }
    static Impl* currentImpl() { return instance_; }
    static Impl* instance_;

    static void dataCallback(ma_device* device, void* output, const void* input,
                              ma_uint32 frameCount) {
        AudioEngine* owner = static_cast<AudioEngine*>(device->pUserData);
        Impl* self = owner ? owner->impl_ : nullptr;
        if (!self) return;
        const auto cbStart = std::chrono::steady_clock::now();
        float* out = static_cast<float*>(output);
        const unsigned int outChannels = device->playback.channels;
        const unsigned int inChannels = device->capture.channels;
        const float* in = (inChannels > 0 && input) ? static_cast<const float*>(input)
                                                    : self->inputSamples;

        if (self->mode == AudioMode::TestTone) {
            const double step = 2.0 * 3.14159265358979323846 *
                                kToneFrequency / self->sampleRate;
            for (ma_uint32 frame = 0; frame < frameCount; ++frame) {
                const float s = static_cast<float>(std::sin(self->phase)) * kToneAmplitude;
                self->phase += step;
                if (self->phase > 2.0 * 3.14159265358979323846) {
                    self->phase -= 2.0 * 3.14159265358979323846;
                }
                for (unsigned int ch = 0; ch < outChannels; ++ch) {
                    out[frame * outChannels + ch] = s;
                }
            }
        } else if (self->mode == AudioMode::Vst3Process && self->vst3) {
            // Fixed buffers, no allocations in the audio callback.
            float inL[512];
            float inR[512];
            float left[512];
            float right[512];
            const int icfg = self->inputConfig.load(std::memory_order_relaxed);
            const float inGain = std::pow(10.0f, self->inputGainDb.load(std::memory_order_relaxed) / 20.0f);
            const float outGain = std::pow(10.0f, self->outputGainDb.load(std::memory_order_relaxed) / 20.0f);
            const bool gateOn = self->gateEnabled.load(std::memory_order_relaxed);
            const float gateThr = std::pow(10.0f, self->gateThresholdDb.load(std::memory_order_relaxed) / 20.0f);
            for (ma_uint32 offset = 0; offset < frameCount; offset += 512) {
                const ma_uint32 n = (std::min)(static_cast<ma_uint32>(512), frameCount - offset);
                float blockPeak = 0.0f;
                // Phone input wins over device/test signal when active.
                // Lock-free ring read only; missing frames are silence.
                float phoneBuf[1024]{};
                const bool usePhone = self->phoneActive.load(std::memory_order_relaxed) &&
                                      self->phoneIn != nullptr;
                const std::size_t phoneFrames =
                    usePhone ? self->phoneIn->readStereo(phoneBuf, n) : 0;
                // Tapedeck Pre: independent dry track source (lock-free snapshot).
                std::shared_ptr<const std::vector<float>> preBuf;
                if (self->prePlaying.load(std::memory_order_relaxed)) {
                    preBuf = std::atomic_load_explicit(&self->preBuffer, std::memory_order_acquire);
                }
                const std::size_t preFramesTotal = (preBuf && preBuf->size() >= 2) ? (preBuf->size() / 2) : 0;
                const bool usePre = preFramesTotal > 0;
                const float preGain = self->preGain.load(std::memory_order_relaxed);
                std::uint64_t preCursor = self->preCursorFrames.load(std::memory_order_relaxed);
                for (ma_uint32 f = 0; f < n; ++f) {
                    float ch0 = 0.0f, ch1 = 0.0f;
                    if (usePre) {
                        if (preCursor >= preFramesTotal) {
                            if (self->preLoop.load(std::memory_order_relaxed)) preCursor = 0;
                            else { self->prePlaying.store(false, std::memory_order_relaxed); }
                        }
                        if (preCursor < preFramesTotal) {
                            const std::size_t idx = static_cast<std::size_t>(preCursor) * 2;
                            ch0 = (*preBuf)[idx] * preGain;
                            ch1 = (*preBuf)[idx + 1] * preGain;
                            ++preCursor;
                        }
                    } else if (usePhone) {
                        if (f < phoneFrames) {
                            ch0 = phoneBuf[f * 2];
                            ch1 = phoneBuf[f * 2 + 1];
                        }
                    } else if (self->testSignalInVst3.load(std::memory_order_relaxed)) {
                        const double tt = (self->captureFrames.load(std::memory_order_relaxed) + offset + f) / self->sampleRate;
                        ch0 = ch1 = static_cast<float>(0.18 * (std::sin(6.283185307179586 * 220.0 * tt) +
                                                               0.7 * std::sin(6.283185307179586 * 330.0 * tt)));
                    } else if (inChannels > 0) {
                        ch0 = in[(offset + f) * inChannels];
                        ch1 = inChannels > 1 ? in[(offset + f) * inChannels + 1] : ch0;
                    } else if ((offset + f) < 4096) {
                        ch0 = ch1 = self->inputSamples[offset + f];
                    }
                    float l = ch0, r = ch1;
                    if (icfg == static_cast<int>(InputConfig::LeftMono)) r = l;
                    else if (icfg == static_cast<int>(InputConfig::RightMono)) l = r;
                    l *= inGain;
                    r *= inGain;
                    inL[f] = l;
                    inR[f] = r;
                    blockPeak = (std::max)(blockPeak, (std::max)((std::fabs)(l), (std::fabs)(r)));
                }
                // Virtual guitar DI mix (lock-free, no alloc) -> goes into VST3 chain.
                self->virtualGuitar.renderAdd(inL, inR, static_cast<int>(n), self->sampleRate);
                // Recompute peak after virtual guitar mix.
                for (ma_uint32 f = 0; f < n; ++f) {
                    blockPeak = (std::max)(blockPeak, (std::max)((std::fabs)(inL[f]), (std::fabs)(inR[f])));
                }

                // Taps for UI widgets (lock-free, mono). No alloc.
                if (self->tunerTapEnabled.load(std::memory_order_relaxed)) {
                    // push mono DI/input
                    self->tunerRing.write(inL, n);
                }
                if (self->vizEnabled.load(std::memory_order_relaxed)) {
                    self->vizInRing.write(inL, n);
                }

                // Tuner pitch estimate: zero crossings of the (pre-gate)
                // mono input block. Cheap, allocation-free, smoothed.
                {
                    int crossings = 0;
                    float prev = inL[0];
                    for (ma_uint32 f = 1; f < n; ++f) {
                        if ((prev < 0.0f && inL[f] >= 0.0f) || (prev >= 0.0f && inL[f] < 0.0f))
                            ++crossings;
                        prev = inL[f];
                    }
                    std::atomic<float>& tf = self->engine_->tunerFreq_;
                    if (crossings >= 4 && blockPeak > 0.01f) {
                        const float est = 0.5f * static_cast<float>(crossings) *
                                          static_cast<float>(self->sampleRate) /
                                          static_cast<float>(n);
                        const float old = tf.load(std::memory_order_relaxed);
                        tf.store(old > 1.0f ? old * 0.7f + est * 0.3f : est,
                                 std::memory_order_relaxed);
                    } else {
                        tf.store(tf.load(std::memory_order_relaxed) * 0.9f,
                                 std::memory_order_relaxed);
                    }
                }
                // Soft gate (optional). Transparent when disabled: signal passes 1:1.
                if (gateOn) {
                    const float openThr = gateThr;
                    const float closeThr = openThr * 0.5f; // hysteresis ~6 dB
                    if (self->gateOpen) {
                        if (blockPeak < closeThr) self->gateOpen = false;
                    } else {
                        if (blockPeak >= openThr) self->gateOpen = true;
                    }
                    const float attack = 1.0f / (std::max)(1.0f, static_cast<float>(self->sampleRate) * 0.005f);  // 5 ms
                    const float release = 1.0f / (std::max)(1.0f, static_cast<float>(self->sampleRate) * 0.200f); // 200 ms
                    for (ma_uint32 f = 0; f < n; ++f) {
                        const float target = self->gateOpen ? 1.0f : 0.0f;
                        if (self->gateEnvelope < target) self->gateEnvelope = (std::min)(target, self->gateEnvelope + attack);
                        else if (self->gateEnvelope > target) self->gateEnvelope = (std::max)(target, self->gateEnvelope - release);
                        inL[f] *= self->gateEnvelope;
                        inR[f] *= self->gateEnvelope;
                    }
                    self->engine_->gateActive_.store((!self->gateOpen) || self->gateEnvelope < 0.999f, std::memory_order_relaxed);
                } else {
                    self->gateEnvelope = 1.0f;
                    self->gateOpen = true;
                    self->engine_->gateActive_.store(false, std::memory_order_relaxed);
                }
                self->vst3->processBlockStereo(inL, inR, left, right, static_cast<std::int32_t>(n));
                const bool limit = self->limiterEnabled.load(std::memory_order_relaxed);
                float outBuf[1024]{};
                for (ma_uint32 f = 0; f < n; ++f) {
                    float l = left[f] * outGain, r = right[f] * outGain;
                    if (limit) {
                        l = clampOutputSample(l);
                        r = clampOutputSample(r);
                    } else {
                        if (std::isnan(l)) l = 0.0f;
                        if (std::isnan(r)) r = 0.0f;
                    }
                    outBuf[f * 2] = l;
                    outBuf[f * 2 + 1] = r;
                }
                // Metronome click (simple accented pulse), mixed into output.
                if (self->metroEnabled.load(std::memory_order_relaxed)) {
                    const float bpm = (std::max)(30.0f, (std::min)(300.0f, self->metroBpm.load(std::memory_order_relaxed)));
                    const float vol = (std::max)(0.0f, (std::min)(1.0f, self->metroVol.load(std::memory_order_relaxed)));
                    const double samplesPerBeat = self->sampleRate * 60.0 / static_cast<double>(bpm);
                    for (ma_uint32 f = 0; f < n; ++f) {
                        const double pos = std::fmod(static_cast<double>(self->metroSample + f), samplesPerBeat);
                        const double beat = static_cast<double>(self->metroSample + f) / samplesPerBeat;
                        const int beatIdx = static_cast<int>(std::floor(beat)) % 4;
                        const double clickLen = self->sampleRate * 0.003; // 3ms
                        if (pos < clickLen) {
                            const float accent = (beatIdx == 0) ? 1.0f : 0.65f;
                            const float env = 1.0f - static_cast<float>(pos / clickLen);
                            const float s = (static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 1800.0 * pos / self->sampleRate)) * 0.6f +
                                             (pos < clickLen * 0.3f ? 0.4f : 0.0f)) * env * accent * vol;
                            outBuf[f * 2] = clampOutputSample(outBuf[f * 2] + s);
                            outBuf[f * 2 + 1] = clampOutputSample(outBuf[f * 2 + 1] + s);
                        }
                    }
                    self->metroSample += n;
                }
                // Startup fade-in (25ms) to avoid crackle.
                {
                    std::uint32_t fadeRem = self->fadeInRemaining.load(std::memory_order_relaxed);
                    if (fadeRem > 0) {
                        const std::uint32_t fadeTotal = static_cast<std::uint32_t>(self->sampleRate * 0.025);
                        const std::uint32_t total = (std::max<std::uint32_t>)(1u, fadeTotal);
                        for (ma_uint32 f = 0; f < n && fadeRem > 0; ++f) {
                            const std::uint32_t done = total - fadeRem;
                            const float g = static_cast<float>(done) / static_cast<float>(total);
                            outBuf[f * 2] *= g;
                            outBuf[f * 2 + 1] *= g;
                            --fadeRem;
                        }
                        self->fadeInRemaining.store(fadeRem, std::memory_order_relaxed);
                    }
                }
                // Visualizer output tap (mono mix).
                if (self->vizEnabled.load(std::memory_order_relaxed)) {
                    float vizOut[512];
                    for (ma_uint32 f = 0; f < n; ++f) vizOut[f] = 0.5f * (outBuf[f * 2] + outBuf[f * 2 + 1]);
                    self->vizOutRing.write(vizOut, n);
                }
                // Mini-DAW playback/record (lock-free).
                {
                    MiniDawEngine* daw = self->daw.load(std::memory_order_acquire);
                    if (daw) {
                        const bool playing = daw->isPlaying();
                        const bool recording = daw->isRecording();
                        if (playing) {
                            auto snap = daw->snapshot();
                            if (snap) {
                                MiniDawEngine::MixSnapshot(*snap, daw->positionSec(), outBuf, (int)n, self->sampleRate, recording);
                            }
                            daw->advancePosition((double)n / self->sampleRate);
                        }
                        if (recording) {
                            const int srcMode = (int)daw->recSource();
                            float recTmp[1024];
                            const float* recBuf = outBuf;
                            if (srcMode == (int)RecSource::GuitarDI || srcMode == (int)RecSource::VocalMic) {
                                for (ma_uint32 f=0; f<n && f<512; ++f) { recTmp[f*2]=inL[f]; recTmp[f*2+1]=inR[f]; }
                                recBuf = recTmp;
                            }
                            daw->recRing().write(recBuf, n);
                            float mn=1.0f, mx=-1.0f;
                            for (ma_uint32 f=0; f<n; ++f) { float s=0.5f*(recBuf[f*2]+recBuf[f*2+1]); mn=(std::min)(mn,s); mx=(std::max)(mx,s); }
                            daw->oscRing().push(PeakMinMax{mn,mx});
                        }
                    }
                }
                // Tapedeck Post capture (lock-free ring).
                if (self->postEnabled.load(std::memory_order_relaxed)) {
                    self->postRing.writeStereo(outBuf, n);
                    self->postCapturedFrames.fetch_add(n, std::memory_order_relaxed);
                }
                for (ma_uint32 f = 0; f < n; ++f) {
                    const float l = outBuf[f * 2];
                    const float r = outBuf[f * 2 + 1];
                    if (outChannels > 0) out[(offset + f) * outChannels] = l;
                    if (outChannels > 1) out[(offset + f) * outChannels + 1] = r;
                }
                if (self->phoneActive.load(std::memory_order_relaxed) && self->phoneOut) {
                    self->phoneOut->writeStereo(outBuf, n);
                }
                if (usePre) self->preCursorFrames.store(preCursor, std::memory_order_relaxed);
            }
        } else {
            // Passthrough/bypass: clean input to output (no VST3 processing),
            // respecting the selected input config (L/R/Stereo).
            const int icfg = self->inputConfig.load(std::memory_order_relaxed);
            for (ma_uint32 frame = 0; frame < frameCount; ++frame) {
                float ch0 = 0.0f, ch1 = 0.0f;
                if (inChannels > 0) {
                    ch0 = in[frame * inChannels];
                    ch1 = inChannels > 1 ? in[frame * inChannels + 1] : ch0;
                } else if (frame < 4096) {
                    ch0 = ch1 = self->inputSamples[frame];
                }
                float l = ch0, r = ch1;
                if (icfg == static_cast<int>(InputConfig::LeftMono)) r = l;
                else if (icfg == static_cast<int>(InputConfig::RightMono)) l = r;
                if (outChannels > 0) out[frame * outChannels] = l;
                if (outChannels > 1) out[frame * outChannels + 1] = r;
                for (unsigned int ch = 2; ch < outChannels; ++ch) out[frame * outChannels + ch] = 0.5f * (l + r);
            }
        }
        float inPeak = 0.0f;
        float outPeak = 0.0f;
        for (ma_uint32 frame = 0; frame < frameCount; ++frame) {
            for (unsigned int ch = 0; ch < outChannels; ++ch) {
                outPeak = (std::max)(outPeak, (std::fabs)(out[frame * outChannels + ch]));
            }
            if (inChannels > 0) {
                inPeak = (std::max)(inPeak, (std::fabs)(in[frame * inChannels]));
            }
        }
        auto toDb = [](float peak) -> float {
            return static_cast<float>(20.0 * std::log10((std::max)(peak, 1e-7f)));
        };
        self->engine_->inputLevelDb_.store(toDb(inPeak));
        self->engine_->outputLevelDb_.store(toDb(outPeak));
        self->engine_->inputPeak_.store(inPeak);
        self->engine_->outputPeak_.store(outPeak);
        {
            const double elapsedUs = static_cast<double>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - cbStart).count());
            const double periodUs = self->sampleRate > 0.0
                ? (static_cast<double>(frameCount) / self->sampleRate) * 1.0e6 : 0.0;
            float load = periodUs > 0.0
                ? static_cast<float>(std::clamp(elapsedUs / periodUs * 100.0, 0.0, 100.0)) : 0.0f;
            const float prev = self->engine_->loadPercent_.load(std::memory_order_relaxed);
            self->engine_->loadPercent_.store(prev * 0.8f + load * 0.2f,
                                               std::memory_order_relaxed);
        }
    }
};

AudioEngine::Impl* AudioEngine::Impl::instance_ = nullptr;

AudioEngine::AudioEngine() : impl_(new Impl()) { impl_->engine_ = this; Impl::instance_ = impl_; }
AudioEngine::~AudioEngine() { stop(); delete impl_; }

bool AudioEngine::initialize() { impl_->initialized = true; return true; }

std::vector<DeviceInfo> AudioEngine::enumerateDevices() const {
    std::vector<DeviceInfo> result;
    ma_context context;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) return result;
    ma_device_info* playback = nullptr;
    ma_device_info* capture = nullptr;
    ma_uint32 playbackCount = 0, captureCount = 0;
    if (ma_context_get_devices(&context, &playback, &playbackCount,
                               &capture, &captureCount) == MA_SUCCESS) {
        auto max_channels = [](const ma_device_info& info) -> unsigned int {
            unsigned int max = 0;
            for (ma_uint32 f = 0; f < info.nativeDataFormatCount; ++f) {
                max = (std::max)(max, info.nativeDataFormats[f].channels);
            }
            return max == 0 ? 2 : max;
        };
        for (ma_uint32 i = 0; i < playbackCount; ++i) {
            result.push_back({playback[i].name, 0, max_channels(playback[i]), 48000});
        }
        for (ma_uint32 i = 0; i < captureCount; ++i) {
            result.push_back({capture[i].name, max_channels(capture[i]), 0, 48000});
        }
    }
    ma_context_uninit(&context);
    return result;
}

bool AudioEngine::selectDevice(const std::string& name) {
    riglog::info("AudioEngine::selectDevice name=" + name);
    ma_context context;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) return false;
    ma_device_info* playback = nullptr;
    ma_device_info* capture = nullptr;
    ma_uint32 playbackCount = 0, captureCount = 0;
    ma_context_get_devices(&context, &playback, &playbackCount, &capture, &captureCount);
    bool found = false;
    for (ma_uint32 i = 0; i < playbackCount; ++i) {
        if (name == playback[i].name) {
            impl_->playbackId = playback[i].id;
            impl_->hasPlaybackId = true;
            found = true;
        }
    }
    for (ma_uint32 i = 0; i < captureCount; ++i) {
        if (name == capture[i].name) {
            impl_->captureId = capture[i].id;
            impl_->hasCaptureId = true;
            found = true;
        }
    }
    ma_context_uninit(&context);
    return found;
}

bool AudioEngine::start(AudioMode mode, unsigned int sampleRate, unsigned int bufferSize) {
    riglog::setLastStage("audio:start");
    riglog::info("AudioEngine::start mode=" + std::to_string(static_cast<int>(mode)) + " sr=" + std::to_string(sampleRate) + " buf=" + std::to_string(bufferSize));
    if (impl_->running) stop();
    impl_->mode = mode;
    impl_->sampleRate = static_cast<double>(sampleRate);
    impl_->phase = 0.0;
    impl_->fadeInRemaining.store(static_cast<std::uint32_t>(impl_->sampleRate * 0.025), std::memory_order_relaxed);
    impl_->gateEnvelope = 1.0f;
    impl_->gateOpen = true;

    const bool separateCapture = impl_->useCapture && impl_->hasCaptureId;

    // Default path (no explicitly selected input): duplex on the default
    // devices so a guitar/interface input reaches the plugin without extra
    // steps. Falls back to playback-only when no duplex device opens.
    if (!separateCapture) {
        ma_device_config dc = ma_device_config_init(ma_device_type_duplex);
        dc.capture.format = ma_format_f32;
        dc.capture.channels = 2;
        dc.playback.format = ma_format_f32;
        dc.playback.channels = 2;
        dc.sampleRate = sampleRate;
        dc.periodSizeInFrames = bufferSize;
        dc.periods = 1;
        dc.dataCallback = Impl::dataCallback;
        dc.pUserData = this;
        if (impl_->hasPlaybackId) dc.playback.pDeviceID = &impl_->playbackId;
        ma_result rInit = ma_device_init(nullptr, &dc, &impl_->device);
        if (rInit == MA_SUCCESS) {
            ma_result rStart = ma_device_start(&impl_->device);
            if (rStart == MA_SUCCESS) {
                impl_->running = true;
                riglog::info("AudioEngine: duplex started (default in/out) sr=" + std::to_string(sampleRate) + " buf=" + std::to_string(bufferSize));
                return true;
            }
            riglog::warn("AudioEngine: duplex start failed code=" + std::to_string((int)rStart) + ", falling back to playback+capture");
            ma_device_uninit(&impl_->device);
        } else {
            riglog::warn("AudioEngine: duplex init failed code=" + std::to_string((int)rInit) + ", falling back to playback+capture");
        }
    }

    // Playback-only fallback (also used with a separately selected capture
    // device): works with A2DP headphones and shows up in the Windows
    // Volume Mixer even when no capture device is available.
    impl_->config = ma_device_config_init(ma_device_type_playback);
    impl_->config.playback.format = ma_format_f32;
    impl_->config.playback.channels = 2;
    impl_->config.sampleRate = sampleRate;
    impl_->config.periodSizeInFrames = bufferSize;
    impl_->config.periods = 1;
    impl_->config.dataCallback = Impl::dataCallback;
    impl_->config.pUserData = this;
    if (impl_->hasPlaybackId) impl_->config.playback.pDeviceID = &impl_->playbackId;

    // Always try to open capture so tuner/guitar input works even when duplex failed.
    // If a specific input was selected use it; otherwise open default capture device.
    {
        ma_device_config cap = ma_device_config_init(ma_device_type_capture);
        cap.capture.format = ma_format_f32;
        cap.capture.channels = 2;
        cap.sampleRate = sampleRate;
        cap.periodSizeInFrames = bufferSize;
        cap.dataCallback = Impl::captureCallback;
        cap.pUserData = this;
        if (impl_->useCapture && impl_->hasCaptureId) cap.capture.pDeviceID = &impl_->captureId;
        ma_result capInit = ma_device_init(nullptr, &cap, &impl_->captureDevice);
        if (capInit == MA_SUCCESS) {
            ma_result capStart = ma_device_start(&impl_->captureDevice);
            if (capStart == MA_SUCCESS) {
                impl_->captureRunning = true;
                riglog::info(std::string("AudioEngine: capture started (") + ((impl_->useCapture && impl_->hasCaptureId) ? "selected" : "default") + ") sr=" + std::to_string(sampleRate));
            } else {
                riglog::warn("AudioEngine: capture start failed code=" + std::to_string((int)capStart));
                ma_device_uninit(&impl_->captureDevice);
            }
        } else {
            riglog::warn("AudioEngine: capture init failed code=" + std::to_string((int)capInit) + " (no input device?)");
        }
    }

    if (ma_device_init(nullptr, &impl_->config, &impl_->device) != MA_SUCCESS) {
        riglog::error("AudioEngine: playback init failed");
        return false;
    }
    if (ma_device_start(&impl_->device) != MA_SUCCESS) {
        riglog::error("AudioEngine: playback start failed");
        ma_device_uninit(&impl_->device);
        return false;
    }
    impl_->running = true;
    riglog::info(std::string("AudioEngine: playback started (fallback mode) capture=") + (impl_->captureRunning ? "yes" : "no") + " sr=" + std::to_string(sampleRate) + " buf=" + std::to_string(bufferSize));
    return true;
}

void AudioEngine::stop() {
    riglog::info("AudioEngine::stop");
    if (impl_->running) {
        ma_device_stop(&impl_->device);
        ma_device_uninit(&impl_->device);
        impl_->running = false;
        if (impl_->captureRunning) {
            ma_device_stop(&impl_->captureDevice);
            ma_device_uninit(&impl_->captureDevice);
            impl_->captureRunning = false;
        }
    }
}

bool AudioEngine::selectInputDevice(const std::string& name) {
    riglog::info("AudioEngine::selectInputDevice name=" + name);
    ma_context context;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) return false;
    ma_device_info* playback = nullptr;
    ma_device_info* capture = nullptr;
    ma_uint32 pc = 0, cc = 0;
    ma_context_get_devices(&context, &playback, &pc, &capture, &cc);
    for (ma_uint32 i = 0; i < cc; ++i) {
        if (name == capture[i].name) {
            impl_->captureId = capture[i].id;
            impl_->hasCaptureId = true;
            impl_->useCapture = true;
            ma_context_uninit(&context);
            return true;
        }
    }
    ma_context_uninit(&context);
    return false;
}

void AudioEngine::clearInputDevice() { impl_->useCapture = false; }

void AudioEngine::setVst3Host(Vst3Host* host) { impl_->vst3 = host; }

void AudioEngine::setPhoneAudioRings(SpscFloatRing* inRing, SpscFloatRing* outRing) {
    impl_->phoneIn = inRing;
    impl_->phoneOut = outRing;
}
void AudioEngine::setPhoneAudioActive(bool on) {
    impl_->phoneActive.store(on, std::memory_order_relaxed);
}
bool AudioEngine::phoneAudioActive() const {
    return impl_->phoneActive.load(std::memory_order_relaxed);
}

bool AudioEngine::loadTapedeckPreFile(const std::wstring& path) {
    riglog::setLastStage("tapedeck_pre:load");
    {
        std::string p8(path.begin(), path.end());
        riglog::info("TapedeckPre load: " + p8);
    }
    const ma_uint32 targetRate = static_cast<ma_uint32>(impl_->sampleRate > 0 ? impl_->sampleRate : 48000.0);
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, targetRate);
    ma_decoder dec;
    ma_result res = ma_decoder_init_file_w(path.c_str(), &cfg, &dec);
    if (res != MA_SUCCESS) {
        impl_->preError = "ma_decoder_init_file_w failed: code=" + std::to_string(static_cast<int>(res));
        riglog::error("TapedeckPre load failed: " + impl_->preError);
        return false;
    }
    ma_uint64 totalFrames = 0;
    ma_result lenRes = ma_decoder_get_length_in_pcm_frames(&dec, &totalFrames);
    std::vector<float> data;
    if (lenRes == MA_SUCCESS && totalFrames > 0) {
        data.resize(static_cast<size_t>(totalFrames) * 2);
        ma_uint64 framesRead = 0;
        res = ma_decoder_read_pcm_frames(&dec, data.data(), totalFrames, &framesRead);
        data.resize(static_cast<size_t>(framesRead) * 2);
    } else {
        float chunk[4096 * 2];
        for (;;) {
            ma_uint64 framesRead = 0;
            res = ma_decoder_read_pcm_frames(&dec, chunk, 4096, &framesRead);
            if (framesRead == 0) break;
            data.insert(data.end(), chunk, chunk + static_cast<size_t>(framesRead) * 2);
            if (data.size() > static_cast<size_t>(targetRate) * 2 * 60 * 30) break; // 30 min cap
        }
    }
    ma_decoder_uninit(&dec);
    if (data.empty()) {
        impl_->preError = "decoded audio is empty";
        riglog::error("TapedeckPre load failed: empty decode");
        return false;
    }
    auto buf = std::make_shared<const std::vector<float>>(std::move(data));
    std::atomic_store_explicit(&impl_->preBuffer, std::shared_ptr<const std::vector<float>>(buf), std::memory_order_release);
    impl_->preCursorFrames.store(0, std::memory_order_relaxed);
    impl_->prePathW = path;
    impl_->preError.clear();
    riglog::info("TapedeckPre loaded frames=" + std::to_string(buf->size() / 2) + " rate=" + std::to_string(targetRate));
    return true;
}
std::string AudioEngine::tapedeckPreError() const { return impl_->preError; }
void AudioEngine::setTapedeckPrePlaying(bool on) {
    impl_->prePlaying.store(on, std::memory_order_relaxed);
    riglog::info(std::string("TapedeckPre playing=") + (on ? "1" : "0"));
}
bool AudioEngine::tapedeckPrePlaying() const { return impl_->prePlaying.load(std::memory_order_relaxed); }
void AudioEngine::setTapedeckPreLoop(bool on) { impl_->preLoop.store(on, std::memory_order_relaxed); }
bool AudioEngine::tapedeckPreLoop() const { return impl_->preLoop.load(std::memory_order_relaxed); }
void AudioEngine::setTapedeckPreGain(float g) { impl_->preGain.store(g, std::memory_order_relaxed); }
void AudioEngine::seekTapedeckPreSeconds(double seconds) {
    auto buf = std::atomic_load_explicit(&impl_->preBuffer, std::memory_order_acquire);
    const std::size_t frames = (buf && buf->size() >= 2) ? (buf->size() / 2) : 0;
    if (frames == 0) { impl_->preCursorFrames.store(0, std::memory_order_relaxed); return; }
    const double sr = impl_->sampleRate > 0 ? impl_->sampleRate : 48000.0;
    long long f = static_cast<long long>(seconds * sr);
    if (f < 0) f = 0;
    if (static_cast<std::size_t>(f) >= frames) f = static_cast<long long>(frames - 1);
    impl_->preCursorFrames.store(static_cast<std::uint64_t>(f), std::memory_order_relaxed);
}
double AudioEngine::tapedeckPrePositionSeconds() const {
    const double sr = impl_->sampleRate > 0 ? impl_->sampleRate : 48000.0;
    return static_cast<double>(impl_->preCursorFrames.load(std::memory_order_relaxed)) / sr;
}
double AudioEngine::tapedeckPreDurationSeconds() const {
    auto buf = std::atomic_load_explicit(&impl_->preBuffer, std::memory_order_acquire);
    const std::size_t frames = (buf && buf->size() >= 2) ? (buf->size() / 2) : 0;
    const double sr = impl_->sampleRate > 0 ? impl_->sampleRate : 48000.0;
    return static_cast<double>(frames) / sr;
}
std::wstring AudioEngine::tapedeckPrePath() const { return impl_->prePathW; }

void AudioEngine::setTapedeckPostEnabled(bool on) {
    if (on) impl_->postCapturedFrames.store(0, std::memory_order_relaxed);
    impl_->postEnabled.store(on, std::memory_order_relaxed);
    riglog::info(std::string("TapedeckPost record=") + (on ? "1" : "0"));
}
bool AudioEngine::tapedeckPostEnabled() const { return impl_->postEnabled.load(std::memory_order_relaxed); }
std::vector<float> AudioEngine::takeTapedeckPost() {
    std::vector<float> out;
    float buf[4096];
    for (;;) {
        const std::size_t n = impl_->postRing.readStereo(buf, 2048);
        if (n == 0) break;
        out.insert(out.end(), buf, buf + n * 2);
        if (out.size() > 48000 * 2 * 600) break;
    }
    return out;
}
double AudioEngine::tapedeckPostCapturedSeconds() const {
    const double sr = impl_->sampleRate > 0 ? impl_->sampleRate : 48000.0;
    return static_cast<double>(impl_->postCapturedFrames.load(std::memory_order_relaxed)) / sr;
}

void AudioEngine::setMetronomeEnabled(bool on) { impl_->metroEnabled.store(on, std::memory_order_relaxed); }
bool AudioEngine::metronomeEnabled() const { return impl_->metroEnabled.load(std::memory_order_relaxed); }
void AudioEngine::setMetronomeBpm(float bpm) { impl_->metroBpm.store(bpm, std::memory_order_relaxed); }
void AudioEngine::setMetronomeVolume(float vol) { impl_->metroVol.store(vol, std::memory_order_relaxed); }
void AudioEngine::metronomeTapTempo() { /* handled in UI */ }

void AudioEngine::setVisualizerTapEnabled(bool on, int source) {
    impl_->vizSource.store(source, std::memory_order_relaxed);
    impl_->vizEnabled.store(on, std::memory_order_relaxed);
}
std::size_t AudioEngine::drainVisualizerMono(float* dst, std::size_t maxSamples) {
    const int src = impl_->vizSource.load(std::memory_order_relaxed);
    SpscFloatRing& ring = (src == 0) ? impl_->vizInRing : impl_->vizOutRing;
    // drain stale samples, keep the most recent window
    float tmp[1024];
    std::size_t avail = ring.availableRead();
    while (avail > maxSamples + 1024) {
        const std::size_t n = ring.read(tmp, (std::min<std::size_t>)(1024, avail - maxSamples));
        if (n == 0) break;
        avail -= n;
    }
    return ring.read(dst, maxSamples);
}
std::size_t AudioEngine::drainTunerMono(float* dst, std::size_t maxSamples) {
    float tmp[1024];
    std::size_t avail = impl_->tunerRing.availableRead();
    while (avail > maxSamples + 1024) {
        const std::size_t n = impl_->tunerRing.read(tmp, (std::min<std::size_t>)(1024, avail - maxSamples));
        if (n == 0) break;
        avail -= n;
    }
    return impl_->tunerRing.read(dst, maxSamples);
}
double AudioEngine::sampleRate() const { return impl_->sampleRate > 0 ? impl_->sampleRate : 48000.0; }

void AudioEngine::virtualGuitarNoteOn(int stringIdx, int fret, int midiPitch, float velocity) {
    (void)fret;
    GuitarCmd c; c.type = GuitarCmd::NoteOn; c.stringIdx = stringIdx; c.fret = fret; c.midiPitch = midiPitch; c.velocity = velocity;
    impl_->virtualGuitar.pushCommand(c);
}
void AudioEngine::virtualGuitarNoteOff(int stringIdx) {
    GuitarCmd c; c.type = GuitarCmd::NoteOff; c.stringIdx = stringIdx;
    impl_->virtualGuitar.pushCommand(c);
}
void AudioEngine::virtualGuitarAllOff() {
    GuitarCmd c; c.type = GuitarCmd::AllOff;
    impl_->virtualGuitar.pushCommand(c);
}
void AudioEngine::setVirtualGuitarEnabled(bool on) { impl_->virtualGuitar.setEnabled(on); }
void AudioEngine::setVirtualGuitarGain(float g) { impl_->virtualGuitar.setGain(g); }

void AudioEngine::setDawEngine(MiniDawEngine* daw) { impl_->daw.store(daw, std::memory_order_release); }
void AudioEngine::setLimiterEnabled(bool enabled) {
    impl_->limiterEnabled.store(enabled, std::memory_order_relaxed);
}
bool AudioEngine::limiterEnabled() const {
    return impl_->limiterEnabled.load(std::memory_order_relaxed);
}
void AudioEngine::setInputConfig(InputConfig config) {
    impl_->inputConfig.store(static_cast<int>(config), std::memory_order_relaxed);
}
InputConfig AudioEngine::inputConfig() const {
    return static_cast<InputConfig>(impl_->inputConfig.load(std::memory_order_relaxed));
}
void AudioEngine::setInputGainDb(float db) {
    impl_->inputGainDb.store(std::clamp(db, -20.0f, 20.0f), std::memory_order_relaxed);
}
float AudioEngine::inputGainDb() const {
    return impl_->inputGainDb.load(std::memory_order_relaxed);
}
void AudioEngine::setOutputGainDb(float db) {
    impl_->outputGainDb.store(std::clamp(db, -70.0f, 6.0f), std::memory_order_relaxed);
}
float AudioEngine::outputGainDb() const {
    return impl_->outputGainDb.load(std::memory_order_relaxed);
}
void AudioEngine::setGateEnabled(bool enabled) {
    impl_->gateEnabled.store(enabled, std::memory_order_relaxed);
}
bool AudioEngine::gateEnabled() const {
    return impl_->gateEnabled.load(std::memory_order_relaxed);
}
void AudioEngine::setGateThresholdDb(float db) {
    impl_->gateThresholdDb.store(std::clamp(db, -80.0f, 0.0f), std::memory_order_relaxed);
}
float AudioEngine::gateThresholdDb() const {
    return impl_->gateThresholdDb.load(std::memory_order_relaxed);
}
void AudioEngine::setTestSignalInVst3(bool enabled) {
    impl_->testSignalInVst3.store(enabled, std::memory_order_relaxed);
}
bool AudioEngine::testSignalInVst3() const {
    return impl_->testSignalInVst3.load(std::memory_order_relaxed);
}
unsigned long long AudioEngine::captureFrames() const {
    return impl_->captureFrames.load(std::memory_order_relaxed);
}

bool AudioEngine::isRunning() const { return impl_->running; }
AudioMode AudioEngine::mode() const { return impl_->mode; }
