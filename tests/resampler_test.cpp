/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Unit tests for apps/audio_fw/resampler.c: passband gain, stopband and image
 * rejection, DC gain, saturation, linear phase, and that strides and the
 * split of the input into calls don't change the output.
 *
 * Tones are measured over exactly one second, so every tone at a whole
 * number of hertz completes whole cycles and its amplitude is a plain
 * projection onto sine and cosine.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "resampler.h"

static constexpr unsigned int CODEC_RATE = 48000;
static constexpr double AMPLITUDE = 16000.0;
static constexpr double PASSBAND_TOLERANCE_DB = 0.1;
static constexpr double REJECTION_DB = 60.0;

static std::vector<int16_t> tone(double freq, unsigned int rate, size_t count, double amplitude)
{
    std::vector<int16_t> v(count);
    for (size_t n = 0; n < count; n++)
        v[n] = (int16_t)std::lround(amplitude * std::sin(2.0 * M_PI * freq * n / rate));
    return v;
}

/* Amplitude of the tone at freq in the last `rate` samples (one second). */
static double toneAmplitude(const std::vector<int16_t> &v, double freq, unsigned int rate)
{
    const size_t start = v.size() - rate;
    double s = 0.0, c = 0.0;
    for (size_t n = start; n < v.size(); n++) {
        double w = 2.0 * M_PI * freq * n / rate;
        s += v[n] * std::sin(w);
        c += v[n] * std::cos(w);
    }
    return 2.0 * std::hypot(s, c) / rate;
}

/* RMS of the last `rate` samples, after removing the tone at freq (0: none). */
static double residualRms(const std::vector<int16_t> &v, double freq, unsigned int rate)
{
    const size_t start = v.size() - rate;
    double s = 0.0, c = 0.0;
    for (size_t n = start; n < v.size(); n++) {
        double w = 2.0 * M_PI * freq * n / rate;
        s += v[n] * std::sin(w);
        c += v[n] * std::cos(w);
    }
    s *= 2.0 / rate;
    c *= 2.0 / rate;

    double sum = 0.0;
    for (size_t n = start; n < v.size(); n++) {
        double w = 2.0 * M_PI * freq * n / rate;
        double r = v[n] - s * std::sin(w) - c * std::cos(w);
        sum += r * r;
    }
    return std::sqrt(sum / rate);
}

static double toDb(double ratio)
{
    return 20.0 * std::log10(ratio);
}

/* Decimate count samples of `in`, one block. */
static std::vector<int16_t> decimate(unsigned int factor, const std::vector<int16_t> &in)
{
    struct resampler r;
    REQUIRE(resampler_init(&r, RESAMPLER_DECIMATE, factor) == 0);
    std::vector<int16_t> out(in.size() / factor);
    REQUIRE(resampler_decimate(&r, in.data(), 1, in.size(), out.data(), 1) == out.size());
    return out;
}

static std::vector<int16_t> interpolate(unsigned int factor, const std::vector<int16_t> &in)
{
    struct resampler r;
    REQUIRE(resampler_init(&r, RESAMPLER_INTERPOLATE, factor) == 0);
    std::vector<int16_t> out(in.size() * factor);
    REQUIRE(resampler_interpolate(&r, in.data(), 1, in.size(), out.data(), 1) == out.size());
    return out;
}

/* Two seconds of input: the first settles the filter, the second is measured. */
static size_t inputCount(unsigned int rate)
{
    return 2 * rate;
}

TEST_CASE("Resampler rejects unsupported factors", "[resampler]")
{
    struct resampler r;
    unsigned int factor = GENERATE(0u, 4u, 5u, 8u);
    REQUIRE_FALSE(resampler_factor_supported(factor));
    REQUIRE(resampler_init(&r, RESAMPLER_DECIMATE, factor) == -1);
    REQUIRE(resampler_init(&r, RESAMPLER_INTERPOLATE, factor) == -1);
}

TEST_CASE("Resampler accepts factors 1, 2, 3 and 6", "[resampler]")
{
    struct resampler r;
    unsigned int factor = GENERATE(1u, 2u, 3u, 6u);
    REQUIRE(resampler_factor_supported(factor));
    REQUIRE(resampler_init(&r, RESAMPLER_DECIMATE, factor) == 0);
    REQUIRE(resampler_init(&r, RESAMPLER_INTERPOLATE, factor) == 0);
}

TEST_CASE("Resampler prototypes are linear phase with unity DC gain", "[resampler]")
{
    struct {
        const float *taps;
        size_t count;
        unsigned int factor;
    } prototypes[] = {
        { resampler_taps_2, RESAMPLER_TAPS_2, 2 },
        { resampler_taps_3, RESAMPLER_TAPS_3, 3 },
        { resampler_taps_6, RESAMPLER_TAPS_6, 6 },
    };

    for (const auto &p : prototypes) {
        REQUIRE(p.count % p.factor == 0);
        double sum = 0.0;
        for (size_t k = 0; k < p.count; k++) {
            REQUIRE(p.taps[k] == p.taps[p.count - 1 - k]);
            sum += p.taps[k];
        }
        REQUIRE(std::fabs(sum - 1.0) < 1e-6);
    }
}

// Copy c (0 plain, 1 shifted by one sample) of a filter, `len` taps.
static void requireCopies(const float *table, size_t len, const float *filter, size_t count,
                          float gain)
{
    REQUIRE(len % 2 == 0);
    REQUIRE(len >= count + 1);
    REQUIRE(reinterpret_cast<uintptr_t>(table) % 8 == 0);
    for (size_t k = 0; k < len; k++) {
        const float plain = k < count ? filter[k] * gain : 0.0f;
        const float shifted = k >= 1 && k <= count ? filter[k - 1] * gain : 0.0f;
        REQUIRE(table[k] == plain);
        REQUIRE(table[k + len] == shifted);
    }
}

TEST_CASE("Decimator tables are the prototype, plain and shifted", "[resampler]")
{
    requireCopies(resampler_dec_2, RESAMPLER_DEC_LEN_2, resampler_taps_2, RESAMPLER_TAPS_2, 1.0f);
    requireCopies(resampler_dec_3, RESAMPLER_DEC_LEN_3, resampler_taps_3, RESAMPLER_TAPS_3, 1.0f);
    requireCopies(resampler_dec_6, RESAMPLER_DEC_LEN_6, resampler_taps_6, RESAMPLER_TAPS_6, 1.0f);
}

TEST_CASE("Interpolator tables are the branches times the factor, plain and shifted",
          "[resampler]")
{
    struct {
        const float *taps, *table;
        size_t count, len;
        unsigned int factor;
    } tables[] = {
        { resampler_taps_2, resampler_int_2, RESAMPLER_TAPS_2, RESAMPLER_INT_LEN_2, 2 },
        { resampler_taps_3, resampler_int_3, RESAMPLER_TAPS_3, RESAMPLER_INT_LEN_3, 3 },
        { resampler_taps_6, resampler_int_6, RESAMPLER_TAPS_6, RESAMPLER_INT_LEN_6, 6 },
    };

    for (const auto &t : tables) {
        const size_t hlen = t.count / t.factor;
        for (unsigned int p = 0; p < t.factor; p++) {
            std::vector<float> branch;
            for (size_t k = 0; k < hlen; k++)
                branch.push_back(t.taps[p + k * t.factor]);
            // Plain copies first, then the shifted ones: shifted copy p is
            // factor * len after plain copy p.
            const float *plain = t.table + p * t.len;
            for (size_t k = 0; k < t.len; k++) {
                const float want = k < hlen ? branch[k] * t.factor : 0.0f;
                const float want_shifted = k >= 1 && k <= hlen ? branch[k - 1] * t.factor : 0.0f;
                // Scaled in double by the generator, in float here.
                REQUIRE(std::fabs(plain[k] - want) <= 1e-6f * std::fabs(want));
                REQUIRE(std::fabs(plain[k + t.factor * t.len] - want_shifted) <=
                        1e-6f * std::fabs(want_shifted));
            }
        }
    }
}

TEST_CASE("Resampler with factor 1 copies samples", "[resampler]")
{
    struct resampler r;
    const int16_t in[] = { 1, -2, 3, -4, 5, -6, 32767, -32768 };
    int16_t out[8] = {};

    REQUIRE(resampler_init(&r, RESAMPLER_DECIMATE, 1) == 0);
    REQUIRE(resampler_decimate(&r, in, 2, 4, out, 1) == 4);
    REQUIRE(out[0] == 1);
    REQUIRE(out[1] == 3);
    REQUIRE(out[2] == 5);
    REQUIRE(out[3] == 32767);

    REQUIRE(resampler_init(&r, RESAMPLER_INTERPOLATE, 1) == 0);
    REQUIRE(resampler_interpolate(&r, in, 1, 4, out, 2) == 4);
    REQUIRE(out[0] == 1);
    REQUIRE(out[2] == -2);
    REQUIRE(out[4] == 3);
    REQUIRE(out[6] == -4);
}

TEST_CASE("Decimator passes the passband", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    unsigned int rate = CODEC_RATE / factor;
    double fraction = GENERATE(0.01, 0.1, 0.2, 0.3, 0.4);
    double freq = std::round(fraction * rate);

    auto out = decimate(factor, tone(freq, CODEC_RATE, inputCount(CODEC_RATE), AMPLITUDE));
    double gain = toDb(toneAmplitude(out, freq, rate) / AMPLITUDE);
    INFO("factor " << factor << ", " << freq << " Hz: " << gain << " dB");
    REQUIRE(std::fabs(gain) < PASSBAND_TOLERANCE_DB);
}

TEST_CASE("Decimator rejects the stopband", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    unsigned int rate = CODEC_RATE / factor;
    /* From the stopband edge (the stream's Nyquist) to the codec's. */
    double position = GENERATE(0.0, 0.01, 0.1, 0.3, 0.6, 0.99);
    double edge = rate / 2.0;
    double freq = std::round(edge + position * (CODEC_RATE / 2.0 - edge));

    auto out = decimate(factor, tone(freq, CODEC_RATE, inputCount(CODEC_RATE), AMPLITUDE));
    /* Whatever aliases lands somewhere in the band: measure all of it. */
    double level = toDb(residualRms(out, 0.0, rate) * std::sqrt(2.0) / AMPLITUDE);
    INFO("factor " << factor << ", " << freq << " Hz: " << level << " dB");
    REQUIRE(level < -REJECTION_DB);
}

TEST_CASE("Interpolator passes the passband", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    unsigned int rate = CODEC_RATE / factor;
    double fraction = GENERATE(0.01, 0.1, 0.2, 0.3, 0.4);
    double freq = std::round(fraction * rate);

    auto out = interpolate(factor, tone(freq, rate, inputCount(rate), AMPLITUDE));
    double gain = toDb(toneAmplitude(out, freq, CODEC_RATE) / AMPLITUDE);
    INFO("factor " << factor << ", " << freq << " Hz: " << gain << " dB");
    REQUIRE(std::fabs(gain) < PASSBAND_TOLERANCE_DB);
}

TEST_CASE("Interpolator rejects the images", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    unsigned int rate = CODEC_RATE / factor;
    double fraction = GENERATE(0.01, 0.1, 0.2, 0.3, 0.4);
    double freq = std::round(fraction * rate);

    auto out = interpolate(factor, tone(freq, rate, inputCount(rate), AMPLITUDE));
    /* Everything but the tone itself: the images at k * rate +- freq. */
    double level = toDb(residualRms(out, freq, CODEC_RATE) * std::sqrt(2.0) / AMPLITUDE);
    INFO("factor " << factor << ", " << freq << " Hz: " << level << " dB");
    REQUIRE(level < -REJECTION_DB);
}

TEST_CASE("Resampler keeps DC exactly", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    std::vector<int16_t> in(CODEC_RATE / 10, 10000);

    const size_t settled = RESAMPLER_TAPS_6;    // the longest prototype
    auto down = decimate(factor, in);
    auto up = interpolate(factor, in);
    for (size_t n = settled; n < down.size(); n++)
        REQUIRE(down[n] == 10000);
    for (size_t n = settled; n < up.size(); n++)
        REQUIRE(up[n] == 10000);
}

TEST_CASE("Resampler saturates instead of wrapping", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    /* Full-scale square wave: the filter's overshoot exceeds 16 bits. */
    std::vector<int16_t> in(CODEC_RATE / 10);
    for (size_t n = 0; n < in.size(); n++)
        in[n] = (n / 2400) % 2 ? -32768 : 32767;

    auto check = [](const std::vector<int16_t> &out, size_t period) {
        /* In the middle of each half period the output has the input's sign. */
        for (size_t n = period / 4; n < out.size(); n += period / 2) {
            bool high = (n / (period / 2)) % 2 == 0;
            REQUIRE((high ? out[n] > 30000 : out[n] < -30000));
        }
    };
    check(decimate(factor, in), 4800 / factor);
    check(interpolate(factor, in), 4800 * factor);

    /* And the peaks really are clipped, not wrapped around. */
    auto up = interpolate(factor, in);
    bool clipped = false;
    for (int16_t v : up)
        clipped = clipped || v == 32767 || v == -32768;
    REQUIRE(clipped);
}

TEST_CASE("Resampler output doesn't depend on strides or call sizes", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    size_t chunk = GENERATE(1u, 5u, 480u);

    std::srand(1);
    std::vector<int16_t> noise(CODEC_RATE / 10);
    for (int16_t &v : noise)
        v = (int16_t)(std::rand() % 65536 - 32768);

    /* Interleave the noise into the left channel of a stereo frame. */
    std::vector<int16_t> stereo(2 * noise.size());
    for (size_t n = 0; n < noise.size(); n++) {
        stereo[2 * n] = noise[n];
        stereo[2 * n + 1] = -12345;
    }

    SECTION("decimator")
    {
        auto reference = decimate(factor, noise);
        struct resampler r;
        REQUIRE(resampler_init(&r, RESAMPLER_DECIMATE, factor) == 0);
        std::vector<int16_t> out(2 * reference.size(), 0);
        size_t written = 0;
        for (size_t n = 0; n < noise.size(); n += chunk) {
            size_t count = std::min(chunk, noise.size() - n);
            written += resampler_decimate(&r, &stereo[2 * n], 2, count, &out[2 * written], 2);
        }
        REQUIRE(written == reference.size());
        for (size_t n = 0; n < reference.size(); n++)
            REQUIRE(out[2 * n] == reference[n]);
    }

    SECTION("interpolator")
    {
        auto reference = interpolate(factor, noise);
        struct resampler r;
        REQUIRE(resampler_init(&r, RESAMPLER_INTERPOLATE, factor) == 0);
        std::vector<int16_t> out(2 * reference.size(), 0);
        size_t written = 0;
        for (size_t n = 0; n < noise.size(); n += chunk) {
            size_t count = std::min(chunk, noise.size() - n);
            written += resampler_interpolate(&r, &stereo[2 * n], 2, count, &out[2 * written], 2);
        }
        REQUIRE(written == reference.size());
        for (size_t n = 0; n < reference.size(); n++)
            REQUIRE(out[2 * n] == reference[n]);
    }
}

TEST_CASE("Resampler reset clears the history", "[resampler]")
{
    unsigned int factor = GENERATE(2u, 3u, 6u);
    auto in = tone(1000.0, CODEC_RATE, CODEC_RATE / 10, AMPLITUDE);

    struct resampler r;
    REQUIRE(resampler_init(&r, RESAMPLER_DECIMATE, factor) == 0);
    std::vector<int16_t> first(in.size() / factor), second(in.size() / factor);
    resampler_decimate(&r, in.data(), 1, in.size(), first.data(), 1);
    resampler_reset(&r);
    resampler_decimate(&r, in.data(), 1, in.size(), second.data(), 1);
    REQUIRE(first == second);
}
