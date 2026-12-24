#pragma once
#include <cstddef>
#include <vector>
#include <cmath>
#include <algorithm>

// Simple YIN pitch detector (mono). Returns frequency in Hz, or 0 if not found.
// minFreq/maxFreq bound the search (e.g. 28..1200 Hz).
class PitchDetectorYin {
public:
    struct Result {
        float frequencyHz = 0.0f;
        float confidence = 0.0f; // 0..1 (1 = confident)
        float midiNote = 0.0f;
        int midiNoteRounded = -1;
        float cents = 0.0f; // deviation from rounded note
    };

    explicit PitchDetectorYin(int sampleRate = 48000, int bufferSize = 2048)
        : sr_(sampleRate), bufSize_(bufferSize), yin_(static_cast<std::size_t>(bufferSize / 2), 0.0f) {}

    void setSampleRate(int sr) { sr_ = sr; }
    void setBufferSize(int n) { bufSize_ = n; yin_.assign(static_cast<std::size_t>(n / 2), 0.0f); }

    Result detect(const float* samples, std::size_t count, float minFreq = 28.0f, float maxFreq = 1200.0f) const {
        Result r;
        if (!samples || count < 64 || sr_ <= 0) return r;
        const int n = static_cast<int>((std::min<std::size_t>)(count, static_cast<std::size_t>(bufSize_)));
        const int maxTau = (std::min)(n / 2, static_cast<int>(static_cast<float>(sr_) / minFreq));
        const int minTau = (std::max)(2, static_cast<int>(static_cast<float>(sr_) / maxFreq));
        if (maxTau <= minTau + 2) return r;

        // RMS gate (noise floor)
        double rms = 0.0;
        for (int i = 0; i < n; ++i) rms += static_cast<double>(samples[i]) * samples[i];
        rms = std::sqrt(rms / n);
        if (rms < 0.0015) return r;

        // Low-pass ~900 Hz before YIN to suppress upper harmonics.
        std::vector<float> filtered(static_cast<std::size_t>(n));
        const float fc = 900.0f;
        const float a = 1.0f - std::exp(-2.0f * 3.14159265358979323846f * fc / static_cast<float>(sr_));
        float lp = samples[0];
        for (int i = 0; i < n; ++i) { lp += a * (samples[i] - lp); filtered[static_cast<std::size_t>(i)] = lp; }
        const float* sIn = filtered.data();

        // Difference function d(tau)
        std::vector<float> d(static_cast<std::size_t>(maxTau + 1), 0.0f);
        for (int tau = 1; tau <= maxTau; ++tau) {
            double sum = 0.0;
            const int limit = n - tau;
            for (int j = 0; j < limit; ++j) {
                const double delta = static_cast<double>(sIn[j]) - static_cast<double>(sIn[j + tau]);
                sum += delta * delta;
            }
            d[static_cast<std::size_t>(tau)] = static_cast<float>(sum);
        }

        // CMND
        std::vector<float> cmnd(static_cast<std::size_t>(maxTau + 1), 1.0f);
        double runningSum = 0.0;
        for (int tau = 1; tau <= maxTau; ++tau) {
            runningSum += d[static_cast<std::size_t>(tau)];
            cmnd[static_cast<std::size_t>(tau)] = (runningSum > 0.0)
                ? static_cast<float>(d[static_cast<std::size_t>(tau)] * tau / runningSum)
                : 1.0f;
        }

        // Absolute threshold
        const float threshold = 0.15f;
        int tauEstimate = -1;
        for (int tau = minTau; tau < maxTau; ++tau) {
            if (cmnd[static_cast<std::size_t>(tau)] < threshold) {
                while (tau + 1 < maxTau && cmnd[static_cast<std::size_t>(tau + 1)] < cmnd[static_cast<std::size_t>(tau)]) ++tau;
                tauEstimate = tau;
                break;
            }
        }
        if (tauEstimate < 0) {
            // fallback: global min
            float best = 1e9f; int bestTau = -1;
            for (int tau = minTau; tau < maxTau; ++tau) {
                if (cmnd[static_cast<std::size_t>(tau)] < best) { best = cmnd[static_cast<std::size_t>(tau)]; bestTau = tau; }
            }
            if (bestTau < 0 || best > 0.35f) return r;
            tauEstimate = bestTau;
        }

        // Parabolic interpolation
        const int t = tauEstimate;
        float betterTau = static_cast<float>(t);
        if (t > 1 && t + 1 <= maxTau) {
            const float s0 = cmnd[static_cast<std::size_t>(t - 1)];
            const float s1 = cmnd[static_cast<std::size_t>(t)];
            const float s2 = cmnd[static_cast<std::size_t>(t + 1)];
            const float denom = (2.0f * s1 - s2 - s0);
            if (std::fabs(denom) > 1e-9f) betterTau = static_cast<float>(t) + (s2 - s0) / (2.0f * denom);
        }
        if (betterTau <= 0.0f) return r;
        r.frequencyHz = static_cast<float>(sr_) / betterTau;
        r.confidence = 1.0f - std::clamp(cmnd[static_cast<std::size_t>(tauEstimate)], 0.0f, 1.0f);
        r.midiNote = 69.0f + 12.0f * std::log2(r.frequencyHz / 440.0f);
        r.midiNoteRounded = static_cast<int>(std::lround(r.midiNote));
        r.cents = (r.midiNote - static_cast<float>(r.midiNoteRounded)) * 100.0f;
        return r;
    }

private:
    int sr_ = 48000;
    int bufSize_ = 2048;
    mutable std::vector<float> yin_;
};
