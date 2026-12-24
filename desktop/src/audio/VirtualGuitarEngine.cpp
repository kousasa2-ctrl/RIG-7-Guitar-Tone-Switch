#include "audio/VirtualGuitarEngine.h"
#include <cstring>

VirtualGuitarEngine::VirtualGuitarEngine() {
    for (auto& v : voices_) { v = Voice{}; }
}

bool VirtualGuitarEngine::pushCommand(const GuitarCmd& c) {
    const uint32_t head = qHead_.load(std::memory_order_relaxed);
    const uint32_t next = (head + 1u) % (uint32_t)kCmdCap;
    if (next == qTail_.load(std::memory_order_acquire)) return false; // full
    q_[head] = c;
    qHead_.store(next, std::memory_order_release);
    return true;
}

int VirtualGuitarEngine::activeVoiceCount() const {
    int n=0; for (auto& v: voices_) if (v.active) ++n; return n;
}

void VirtualGuitarEngine::noteOff(int stringIdx) {
    for (auto& v : voices_) {
        if (v.active && v.stringIdx == stringIdx) {
            // damp
            v.decay = 0.92f;
            v.ksDamp = 0.25f;
        }
    }
}

void VirtualGuitarEngine::noteOn(int stringIdx, int midiPitch, float velocity, double sampleRate) {
    // reuse voice on same string, else free, else oldest (first active)
    Voice* target = nullptr;
    for (auto& v : voices_) if (v.active && v.stringIdx == stringIdx) { target = &v; break; }
    if (!target) { for (auto& v : voices_) if (!v.active) { target = &v; break; } }
    if (!target) target = &voices_[0];

    *target = Voice{};
    target->active = true;
    target->stringIdx = stringIdx;
    target->midiPitch = midiPitch;
    const double freq = 440.0 * std::pow(2.0, (double)(midiPitch - 69) / 12.0);
    const int dlen = std::clamp((int)std::lround(sampleRate / std::max(20.0, freq)), 2, (int)target->delay.size()-1);
    target->delayLen = dlen;
    target->delayPos = 0;
    target->pluckGain = std::clamp(velocity, 0.05f, 1.0f) * 0.6f;
    target->env = 1.0f;
    target->decay = 0.99992f;
    target->ksDamp = 0.48f;
    target->filterMem = 0.0f;

    // fill delay with noise burst
    for (int i=0;i<dlen;++i) {
        noiseState_ = noiseState_ * 1664525u + 1013904223u;
        const float r = ((int)(noiseState_ >> 9) / (float)(0x7fffff)) * 2.0f - 1.0f;
        target->delay[(size_t)i] = r * target->pluckGain;
    }
}

void VirtualGuitarEngine::handleCmd(const GuitarCmd& c, double sampleRate) {
    switch (c.type) {
        case GuitarCmd::NoteOn: noteOn(c.stringIdx, c.midiPitch, c.velocity, sampleRate); break;
        case GuitarCmd::NoteOff: noteOff(c.stringIdx); break;
        case GuitarCmd::AllOff:
            for (auto& v : voices_) { v.decay = 0.85f; v.ksDamp = 0.2f; }
            break;
        default: break;
    }
}

void VirtualGuitarEngine::renderAdd(float* outL, float* outR, int n, double sampleRate) {
    if (!enabled_.load(std::memory_order_relaxed)) {
        // still drain queue to avoid stuck commands
        for (;;) {
            const uint32_t tail = qTail_.load(std::memory_order_relaxed);
            if (tail == qHead_.load(std::memory_order_acquire)) break;
            qTail_.store((tail + 1u) % (uint32_t)kCmdCap, std::memory_order_release);
        }
        return;
    }

    // drain commands
    for (;;) {
        const uint32_t tail = qTail_.load(std::memory_order_relaxed);
        if (tail == qHead_.load(std::memory_order_acquire)) break;
        const GuitarCmd c = q_[tail];
        qTail_.store((tail + 1u) % (uint32_t)kCmdCap, std::memory_order_release);
        handleCmd(c, sampleRate);
    }

    const float g = gain_.load(std::memory_order_relaxed);
    for (int i=0;i<n;++i) {
        float s = 0.0f;
        for (auto& v : voices_) {
            if (!v.active) continue;
            const int pos = v.delayPos;
            const int next = (pos + 1) % v.delayLen;
            const float cur = v.delay[(size_t)pos];
            const float nxt = v.delay[(size_t)next];
            // lowpass in feedback (Karplus-Strong)
            const float filtered = v.ksDamp * cur + (1.0f - v.ksDamp) * v.filterMem;
            v.filterMem = filtered;
            v.delay[(size_t)pos] = filtered * v.decay;
            v.delayPos = next;
            s += cur;
            v.env *= v.decay;
            if (v.env < 0.0001f) v.active = false;
        }
        const float out = s * g;
        outL[i] += out;
        outR[i] += out;
    }
}
