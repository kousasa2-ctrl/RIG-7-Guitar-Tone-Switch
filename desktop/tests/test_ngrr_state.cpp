#include <catch_amalgamated.hpp>

#include "presets/NgrrLoader.h"
#include "vst3/Vst3Host.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <vector>

namespace {
struct Signal {
    std::vector<float> l, r;
};

Signal render(Vst3Host& host, int blocks = 40) {
    Signal out;
    std::vector<float> in(512);
    for (std::size_t i = 0; i < in.size(); ++i) {
        const double t = static_cast<double>(i) / 44100.0;
        // chord + decaying impulse: exposes gate, amp and cabinet differences
        in[i] = static_cast<float>(0.18 * (std::sin(6.283185307179586 * 110.0 * t) +
                                            0.7 * std::sin(6.283185307179586 * 164.81 * t) +
                                            0.5 * std::sin(6.283185307179586 * 220.0 * t)) +
                                   (i < 16 ? 0.35f * (1.0f - i / 16.0f) : 0.0f));
    }
    out.l.assign(static_cast<std::size_t>(blocks) * 512, 0.0f);
    out.r.assign(static_cast<std::size_t>(blocks) * 512, 0.0f);
    for (int b = 0; b < blocks; ++b) {
        std::vector<float> l(512), r(512);
        REQUIRE(host.processBlockRET(in.data(), l.data(), r.data(), 512) == 0);
        for (std::size_t i = 0; i < 512; ++i) {
            out.l[static_cast<std::size_t>(b) * 512 + i] = l[i];
            out.r[static_cast<std::size_t>(b) * 512 + i] = r[i];
        }
    }
    return out;
}

double rmsLast(const Signal& s, int blocks) {
    double sum = 0.0;
    const std::size_t begin = s.l.size() - static_cast<std::size_t>(blocks) * 512;
    for (std::size_t i = begin; i < s.l.size(); ++i) sum += s.l[i] * s.l[i];
    return std::sqrt(sum / (static_cast<double>(s.l.size() - begin)));
}

double bandEnergy(const Signal& s, std::size_t from, std::size_t to) {
    // crude one-pole low-band energy difference (no FFT dependency)
    double lo = 0.0, hi = 0.0;
    float prev = 0.0f;
    for (std::size_t i = from; i < to; ++i) {
        const float x = s.l[i];
        prev = 0.75f * prev + 0.25f * x;
        lo += prev * prev;
        hi += (x - prev) * (x - prev);
    }
    return lo / (hi + 1e-12);
}
}  // namespace

TEST_CASE("NgrrLoader extracts valid NI state stream") {
    const char* envDir = std::getenv("RIG_TEST_DATA_DIR");
    if (!envDir || !*envDir) {
        SKIP("RIG_TEST_DATA_DIR not set — skipping ngrr extraction test");
    }
    const std::string p = std::string(envDir) + "/plugins/presets7/Guitar Rig 7/Rack Presets/12 Bit Blues.ngrr";
    if (!std::filesystem::exists(p)) {
        SKIP("Test preset not found — skipping");
    }
    std::vector<char> blob;
    REQUIRE(NgrrLoader::extractState(p, blob));
    REQUIRE(blob.size() > 1000);
    REQUIRE(std::memcmp(blob.data() + 12, "hsin", 4) == 0);
}

TEST_CASE("NgrrLoader extracts audible parameters from preset XML") {
    const char* envDir = std::getenv("RIG_TEST_DATA_DIR");
    if (!envDir || !*envDir) {
        SKIP("RIG_TEST_DATA_DIR not set — skipping parameter extraction test");
    }
    const std::string p = std::string(envDir) + "/plugins/presets7/Guitar Rig 7/Rack Presets/12 Bit Blues.ngrr";
    if (!std::filesystem::exists(p)) {
        SKIP("Test preset not found — skipping");
    }
    const auto params = NgrrLoader::extractParameters(p);
    const auto find = [&](const std::string& id) {
        for (const auto& param : params) if (param.id == id) return param.value;
        return -1.0;
    };
    REQUIRE(params.size() > 80);
    REQUIRE(find("A") == Catch::Approx(0.895).margin(1e-6));
    REQUIRE(find("MV") == Catch::Approx(1.0).margin(1e-6));
}

TEST_CASE("Different ngrr presets change rendered audio (strict)") {
    const char* envDir = std::getenv("RIG_TEST_DATA_DIR");
    if (!envDir || !*envDir) {
        SKIP("RIG_TEST_DATA_DIR not set — skipping preset audio comparison test");
    }
    Vst3Host host;
    std::string pluginPath = std::string(envDir) + "/plugins/Guitar Rig 7.vst3";
    if (!host.load(pluginPath, 44100.0, 256)) {
        pluginPath = R"(C:\Program Files\Common Files\VST3\Native Instruments\Guitar Rig 7.vst3)";
        if (!host.load(pluginPath, 44100.0, 256)) {
            SKIP("Guitar Rig 7 VST3 not found — skipping preset audio comparison test");
        }
    }
    const std::string dir = std::string(envDir) + "/plugins/presets7/Guitar Rig 7/Rack Presets";
    std::string a, b;
    for (const auto& p : NgrrLoader::scan(dir)) {
        const auto n = std::filesystem::path(p).stem().string();
        if (n == "12 Bit Blues") a = p;
        if (n == "Michaels Delight") b = p;
    }
    if (a.empty() || b.empty()) return;

    REQUIRE(host.loadPreset(a));
    REQUIRE(host.lastSetStateOk());
    REQUIRE(host.lastPresetParamCount() >= 2);
    const Signal s1 = render(host);
    REQUIRE(host.loadPreset(b));
    REQUIRE(host.lastSetStateOk());
    REQUIRE(host.lastPresetParamCount() >= 2);
    const Signal s2 = render(host);

    const double r1 = rmsLast(s1, 10), r2 = rmsLast(s2, 10);
    double se = 0.0, maxd = 0.0;
    for (std::size_t i = 0; i < s1.l.size(); ++i) {
        const float d = s1.l[i] - s2.l[i];
        se += d * d;
        if ((std::fabs)(d) > maxd) maxd = (std::fabs)(d);
    }
    const double rmse = std::sqrt(se / s1.l.size());
    const std::size_t begin = s1.l.size() - 10 * 512;
    const double band1 = bandEnergy(s1, begin, s1.l.size());
    const double band2 = bandEnergy(s2, begin, s2.l.size());

    WARN("METRICS rms=" + std::to_string(r1) + "/" + std::to_string(r2) +
         " max_abs_diff=" + std::to_string(maxd) +
         " rmse=" + std::to_string(rmse) +
         " band=" + std::to_string(band1) + "/" + std::to_string(band2) +
         " processResult=" + std::to_string(host.lastProcessResult()) +
         " setStateResult=" + std::to_string(host.lastSetStateResult()) +
         " presetParams=" + std::to_string(host.lastPresetParamCount()));
    REQUIRE(r1 > 0.0);
    REQUIRE(r2 > 0.0);
    REQUIRE(maxd > 1e-3);
    REQUIRE(rmse > 1e-4);
    const bool bandChanged = (std::fabs)(r1 - r2) > 1e-3 || (std::fabs)(band1 - band2) > 1e-3;
    REQUIRE(bandChanged);
}
