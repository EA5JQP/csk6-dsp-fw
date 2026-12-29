/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Unit tests for apps/audio_fw/aa_ns.c: the features against a direct DFT in
 * double precision, reconstruction with unity gains, the gain floor, that the
 * gains act on the right frequencies, and reset. The network itself and the
 * whole chain are checked in c62-nn (examples/fm_nr/check_dsp.py).
 */
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <random>
#include <vector>

#include "aa_ns.h"

static const int CENTRES[AA_NS_BANDS] = { 0,  1,  2,  3,  4,  5,  6,  7,  8,  10, 11,
                                          13, 15, 17, 20, 23, 26, 29, 32, 36, 41, 45,
                                          50, 56, 62, 69, 77, 85, 94, 104, 115, 127 };

static std::vector<float> noise(size_t n, float amplitude)
{
    std::mt19937 gen(1);
    std::uniform_real_distribution<float> d(-amplitude, amplitude);
    std::vector<float> v(n);
    std::generate(v.begin(), v.end(), [&] { return d(gen); });
    return v;
}

/* Runs x through analysis and synthesis with the same gains in every frame. */
static std::vector<float> process(const std::vector<float> &x, const std::vector<float> &gains,
                                  float floor)
{
    aa_ns s;
    float features[AA_NS_FEATURES];
    std::vector<float> y(x.size());

    aa_ns_init();
    aa_ns_reset(&s);
    for (size_t i = 0; i + AA_NS_FRAME <= x.size(); i += AA_NS_FRAME) {
        aa_ns_analyze(&s, &x[i], 1.0f, features);
        aa_ns_synthesize(&s, gains.data(), floor, &y[i]);
    }
    return y;
}

static double rms(const std::vector<float> &v, size_t from)
{
    double e = 0.0;
    for (size_t i = from; i < v.size(); i++)
        e += (double)v[i] * v[i];
    return std::sqrt(e / (v.size() - from));
}

TEST_CASE("Unity gains give the input back, one frame later", "[aa_ns]")
{
    const auto x = noise(100 * AA_NS_FRAME, 0.9f);
    const auto y = process(x, std::vector<float>(AA_NS_BANDS, 1.0f), 0.0f);
    /* The missing Nyquist bin is part of the error: 1/256 of white noise. */
    double e = 0.0, p = 0.0;
    for (size_t i = 2 * AA_NS_FRAME; i < x.size(); i++) {
        e += std::pow(y[i] - x[i - AA_NS_FRAME], 2);
        p += std::pow(x[i - AA_NS_FRAME], 2);
    }
    CHECK(10 * std::log10(p / e) > 20.0);

    /* Without energy near Nyquist there is none. */
    std::vector<float> t(100 * AA_NS_FRAME);
    for (size_t i = 0; i < t.size(); i++)
        t[i] = 0.5f * std::sin(2 * M_PI * 1000 * i / 8000) + 0.2f * std::sin(2 * M_PI * 333 * i / 8000);
    const auto z = process(t, std::vector<float>(AA_NS_BANDS, 1.0f), 0.0f);
    float worst = 0.0f;
    for (size_t i = 2 * AA_NS_FRAME; i < t.size(); i++)
        worst = std::max(worst, std::fabs(z[i] - t[i - AA_NS_FRAME]));
    CHECK(worst < 1e-3f);
}

TEST_CASE("Features are the log energies of the bands and their changes", "[aa_ns]")
{
    const float input_gain = 2.5f;
    auto x = noise(12 * AA_NS_FRAME, 0.5f);
    aa_ns s;
    float f[AA_NS_FEATURES];
    std::array<double, AA_NS_BANDS> previous{};
    double worst = 0.0;

    std::fill(x.begin() + 4 * AA_NS_FRAME, x.begin() + 6 * AA_NS_FRAME, 0.0f); /* silence */
    aa_ns_init();
    aa_ns_reset(&s);
    for (int t = 0; t < 12; t++) {
        aa_ns_analyze(&s, &x[t * AA_NS_FRAME], input_gain, f);

        std::array<double, AA_NS_BANDS> energy{};
        for (int k = 0; k < AA_NS_BINS; k++) {
            std::complex<double> X = 0.0;
            for (int n = 0; n < 2 * AA_NS_FRAME; n++) {
                const int i = (t - 1) * AA_NS_FRAME + n;
                X += (i < 0 ? 0.0 : (double)x[i]) * std::sin(M_PI * (n + 0.5) / 160) *
                     std::polar(1.0, -2 * M_PI * k * n / 256);
            }
            for (int b = 0; b + 1 < AA_NS_BANDS; b++)
                if (k >= CENTRES[b] && k < CENTRES[b + 1]) {
                    const double w = (double)(k - CENTRES[b]) / (CENTRES[b + 1] - CENTRES[b]);
                    energy[b] += (1 - w) * std::norm(X);
                    energy[b + 1] += w * std::norm(X);
                }
            if (k == CENTRES[AA_NS_BANDS - 1])
                energy[AA_NS_BANDS - 1] += std::norm(X);
        }
        for (int b = 0; b < AA_NS_BANDS; b++) {
            const double e = std::log10(energy[b] * input_gain + 1e-5);
            worst = std::max(worst, std::fabs(f[b] - e));
            worst = std::max(worst, std::fabs(f[AA_NS_BANDS + b] - (t == 0 ? 0.0 : e - previous[b])));
            previous[b] = e;
        }
    }
    /* The network's input step is 1/32. */
    CHECK(worst < 1e-3);
}

TEST_CASE("The floor limits the suppression", "[aa_ns]")
{
    const auto x = noise(100 * AA_NS_FRAME, 0.9f);
    const auto full = process(x, std::vector<float>(AA_NS_BANDS, 1.0f), 0.0f);
    const auto cut = process(x, std::vector<float>(AA_NS_BANDS, 0.0f), 0.1f);
    const auto off = process(x, std::vector<float>(AA_NS_BANDS, 0.0f), 0.0f);

    CHECK(std::fabs(20 * std::log10(rms(full, 160) / rms(cut, 160)) - 20.0) < 0.01);
    CHECK(rms(off, 0) == 0.0);
}

TEST_CASE("A band's gain acts on its frequencies", "[aa_ns]")
{
    std::vector<float> gains(AA_NS_BANDS, 0.0f);
    gains[18] = 1.0f; /* bin 32: 1000 Hz */
    auto level = [&](double hz) {
        std::vector<float> t(100 * AA_NS_FRAME);
        for (size_t i = 0; i < t.size(); i++)
            t[i] = 0.5f * std::sin(2 * M_PI * hz * i / 8000);
        return 20 * std::log10(rms(process(t, gains, 0.0f), 160) / rms(t, 160));
    };
    CHECK(level(1000) > -4.0);
    CHECK(level(300) < -30.0);
    CHECK(level(3000) < -30.0);
}

TEST_CASE("Reset forgets earlier audio", "[aa_ns]")
{
    const auto x = noise(AA_NS_FRAME, 0.5f);
    const std::vector<float> gains(AA_NS_BANDS, 1.0f);
    aa_ns s;
    float a[AA_NS_FEATURES], b[AA_NS_FEATURES], out[AA_NS_FRAME], out2[AA_NS_FRAME];

    aa_ns_init();
    aa_ns_reset(&s);
    aa_ns_analyze(&s, x.data(), 1.0f, a);
    aa_ns_synthesize(&s, gains.data(), 0.0f, out);
    aa_ns_analyze(&s, x.data(), 1.0f, b);
    aa_ns_reset(&s);
    aa_ns_analyze(&s, x.data(), 1.0f, b);
    aa_ns_synthesize(&s, gains.data(), 0.0f, out2);
    CHECK(std::equal(a, a + AA_NS_FEATURES, b));
    CHECK(std::equal(out, out + AA_NS_FRAME, out2));
}
