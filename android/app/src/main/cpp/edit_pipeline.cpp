// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
// Android scan-side edits. Tone order follows SpektraLab Canvas/Shaders.metal;
// this mobile path grades encoded sRGB, using the sRGB mid-grey pivot.
#include "edit_pipeline.hpp"
#include "film_border.hpp"
#include "output.hpp"
#include "platform.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>
#include <zlib.h>

namespace mobile {
namespace {
constexpr float pi = 3.14159265358979323846f;
float sat(float x) { return std::clamp(x, 0.f, 1.f); }
float num(const spk::Json &j, const char *k, float def = 0, float lo = -1e6f, float hi = 1e6f) {
    return std::clamp(float(j.at(k).as_double(def)), lo, hi);
}
float smooth(float a, float b, float x) {
    float t = sat((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
float luma(const float c[3]) { return c[0] * .2126f + c[1] * .7152f + c[2] * .0722f; }
float tonepos(float x) {
    return x <= .4614f ? .5f * x / .4614f : .5f + .5f * (x - .4614f) / (1 - .4614f);
}
struct SilverEdrLut {
    static constexpr int kSize = 4096;
    static constexpr float kLinLow = .05f;
    std::array<float, kSize + 1> srgb_lin{};
    std::array<float, kSize + 1> lin_srgb{};
    std::array<float, kSize + 1> shoulder_scale{};

    SilverEdrLut() {
        constexpr float kShoulder = .40f;
        constexpr float kPaperWhite = .7292f;
        constexpr float kTargetWhite = .96f;
        constexpr float kExtra = kTargetWhite - kPaperWhite;
        constexpr float kPower = 2.3f;
        constexpr float kSlope = 1.f + kExtra * kPower / (kPaperWhite - kShoulder);
        constexpr float kHead = 1.f - kTargetWhite;
        for (int i = 0; i <= kSize; ++i) {
            const float t = float(i) / float(kSize);
            srgb_lin[i] = t <= .040449936f ? t / 12.92f : std::pow((t + .055f) / 1.055f, 2.4f);
            const float yl = kLinLow + t * (1.f - kLinLow);
            lin_srgb[i] = 1.055f * std::pow(yl, 1.f / 2.4f) - .055f;
            const float y = kShoulder + t * (1.f - kShoulder);
            float mapped;
            if (y <= kPaperWhite) {
                const float u = (y - kShoulder) / (kPaperWhite - kShoulder);
                mapped = y + kExtra * std::pow(u, kPower);
            } else {
                mapped = kTargetWhite + kHead * (1.f - std::exp(-kSlope * (y - kPaperWhite) / kHead));
            }
            shoulder_scale[i] = mapped / (y + 1e-10f);
        }
    }

    static float sample(const std::array<float, kSize + 1> &table, float t) {
        const float pos = sat(t) * float(kSize);
        const int idx = std::min(int(pos), kSize - 1);
        const float frac = pos - float(idx);
        return table[idx] + (table[idx + 1] - table[idx]) * frac;
    }

    float to_lin(float v) const { return sample(srgb_lin, v); }

    float to_srgb(float y) const {
        y = sat(y);
        if (y < kLinLow)
            return y <= .0031308f ? 12.92f * y : 1.055f * std::pow(y, 1.f / 2.4f) - .055f;
        return sample(lin_srgb, (y - kLinLow) / (1.f - kLinLow));
    }

    float scale_for(float y) const {
        return sample(shoulder_scale, (y - .40f) / (1.f - .40f));
    }
};

const SilverEdrLut &silver_edr_lut() {
    static const SilverEdrLut lut;
    return lut;
}

// Highlight shoulder expansion for monochrome silver paper (Ilford Multigrade IV RC),
// which has no calibrated upstream edr_tone_map. Leaves shadows/midtones (Y <= 0.40)
// strictly untouched and expands the CAM16-compressed paper white (Y ~ 0.7292, sRGB ~ 222)
// smoothly to Y ~ 0.96 (sRGB ~ 250) with C1 continuity and soft roll-off toward 1.0.
void apply_silver_highlight_edr(float c[3]) {
    if (std::max({c[0], c[1], c[2]}) <= .665f) return;
    const auto &lut = silver_edr_lut();
    constexpr float kShoulder = .40f;
    if (c[0] == c[1] && c[1] == c[2]) {
        const float y = lut.to_lin(c[0]);
        if (y <= kShoulder) return;
        const float out = lut.to_srgb(y * lut.scale_for(y));
        c[0] = c[1] = c[2] = out;
        return;
    }
    const float r = lut.to_lin(c[0]), g = lut.to_lin(c[1]), b = lut.to_lin(c[2]);
    const float y = r * .2126f + g * .7152f + b * .0722f;
    if (y <= kShoulder) return;
    const float scale = lut.scale_for(y);
    c[0] = lut.to_srgb(r * scale);
    c[1] = lut.to_srgb(g * scale);
    c[2] = lut.to_srgb(b * scale);
}

void linear_srgb_to_oklab(float r, float g, float b, float &L, float &a, float &b_out) {
    const float l = std::cbrt(std::max(0.f, 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b));
    const float m = std::cbrt(std::max(0.f, 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b));
    const float s = std::cbrt(std::max(0.f, 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b));
    L = 0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s;
    a = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s;
    b_out = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s;
}

void oklab_to_linear_srgb(float L, float a, float b_in, float &r, float &g, float &b) {
    const float l_ = L + 0.3963377774f * a + 0.2158037573f * b_in;
    const float m_ = L - 0.1055613458f * a - 0.0638541728f * b_in;
    const float s_ = L - 0.0894841775f * a - 1.2914855480f * b_in;
    const float l = l_ * l_ * l_;
    const float m = m_ * m_ * m_;
    const float s = s_ * s_ * s_;
    r = +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
    g = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
    b = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;
}

constexpr float kFoliageHueMin = 102.f;
constexpr float kFoliageHueSpan = 70.f; // [102, 172] deg in Oklab

bool sample_foliage_gate(const FoliageGateMap &gate, double sx, double sy, uint32_t w, uint32_t h,
                         float &w_src, float &h_src) {
    const float gx = std::clamp(float((sx + .5) * double(gate.width) / double(w) - .5),
                                0.f, float(gate.width - 1));
    const float gy = std::clamp(float((sy + .5) * double(gate.height) / double(h) - .5),
                                0.f, float(gate.height - 1));
    const uint32_t x0 = uint32_t(gx), y0 = uint32_t(gy);
    const uint32_t x1 = std::min(x0 + 1, gate.width - 1);
    const uint32_t y1 = std::min(y0 + 1, gate.height - 1);
    const float fx = gx - float(x0), fy = gy - float(y0);
    const float w00 = (1.f - fx) * (1.f - fy);
    const float w10 = fx * (1.f - fy);
    const float w01 = (1.f - fx) * fy;
    const float w11 = fx * fy;
    const uint8_t *p00 = &gate.data[(size_t(y0) * gate.width + x0) * 2];
    const uint8_t *p10 = &gate.data[(size_t(y0) * gate.width + x1) * 2];
    const uint8_t *p01 = &gate.data[(size_t(y1) * gate.width + x0) * 2];
    const uint8_t *p11 = &gate.data[(size_t(y1) * gate.width + x1) * 2];
    const float g00 = w00 * p00[0], g10 = w10 * p10[0], g01 = w01 * p01[0], g11 = w11 * p11[0];
    const float gsum = g00 + g10 + g01 + g11;
    if (gsum <= .5f) return false;
    w_src = gsum * (1.f / 255.f);
    const float h_q = (g00 * p00[1] + g10 * p10[1] + g01 * p01[1] + g11 * p11[1]) / gsum;
    h_src = kFoliageHueMin + h_q * (kFoliageHueSpan / 255.f);
    return true;
}

// Source-hue gated Oklab foliage protection (built-in standard alpha=0.78):
// Only pixels whose original scene hue lies in the natural foliage band (Oklab 102..172 deg)
// AND whose film-simulated hue was dragged clockwise toward yellow/mustard are smoothly rotated
// back toward natural green, preserving film luminance, tone curve, skin, yellow flowers & sky.
void apply_foliage_guard_pixel(float c[3], float w_src, float h_src) {
    const auto &lut = silver_edr_lut();
    const float r = lut.to_lin(c[0]);
    const float g = lut.to_lin(c[1]);
    const float b = lut.to_lin(c[2]);
    float L_o, a_o, b_o;
    linear_srgb_to_oklab(r, g, b, L_o, a_o, b_o);
    const float c_o = std::hypot(a_o, b_o);
    if (c_o <= .018f) return;
    const float gate = w_src * smooth(.018f, .050f, c_o);
    if (gate <= 1e-5f) return;
    float h_o = std::atan2(b_o, a_o) * (180.f / pi);
    if (h_o < 0.f) h_o += 360.f;
    float drift = h_o - h_src;
    if (drift > 180.f) drift -= 360.f;
    else if (drift < -180.f) drift += 360.f;
    const float yellow_shift = -(drift + 2.0f);
    if (yellow_shift <= 0.f) return;
    const float rot_deg = std::min(34.0f, 0.78f * yellow_shift) * gate;
    const float rad = rot_deg * (pi / 180.f);
    const float ca = std::cos(rad), sa = std::sin(rad);
    const float scale = 1.f - 0.06f * std::min(1.f, yellow_shift / 35.0f) * gate;
    const float a_new = (a_o * ca - b_o * sa) * scale;
    const float b_new = (a_o * sa + b_o * ca) * scale;
    float r_out, g_out, b_out;
    oklab_to_linear_srgb(L_o, a_new, b_new, r_out, g_out, b_out);
    c[0] = lut.to_srgb(r_out);
    c[1] = lut.to_srgb(g_out);
    c[2] = lut.to_srgb(b_out);
}
uint16_t quant(float x) { return uint16_t(std::lround(sat(x) * 65535.f)); }

// Full-size exports run these pixel loops over 24-50 MP on the CPU, and every row of those
// loops is independent. Keep previews and thumbnails on the calling thread so a slider drag
// never pays for a pool, and cap the workers so a phone does not fan out to every little core.
template <typename Fn>
static void for_each_row(uint32_t rows, uint32_t width, Fn fn) {
    const unsigned cores = std::thread::hardware_concurrency();
    const uint32_t workers = std::min<uint32_t>(8, cores ? cores : 1);
    if (uint64_t(rows) * width < 2000000ull || workers <= 1 || rows < 64) {
        for (uint32_t y = 0; y < rows; ++y) fn(y);
        return;
    }
    const uint32_t count = std::min(workers, rows);
    std::atomic<uint32_t> next{0};
    auto work = [&] {
        for (;;) {
            const uint32_t y = next.fetch_add(1, std::memory_order_relaxed);
            if (y >= rows) return;
            fn(y);
        }
    };
    std::vector<std::thread> pool;
    pool.reserve(count - 1);
    for (uint32_t i = 1; i < count; ++i) {
        try {
            pool.emplace_back(work);
        } catch (const std::system_error &) {
            // Out of threads under memory pressure: the calling thread finishes the rows.
            break;
        }
    }
    work();
    for (auto &thread : pool) thread.join();
}

// Scan-side light added to the developed image. Legacy recipes keep their
// seeded strength-and-shape render; the fixed presets use a placement slot so
// "换一个" always changes the picture without a strength slider.
struct LightLeak {
    enum class Mode { Color, FirstRoll, TopColorGlow, LeaderBurn };
    float amount;
    bool monochrome;
    Mode mode;
    int placement;
    uint32_t seed;

    explicit LightLeak(const spk::Json &edits)
        : amount(num(edits, "light_leak_amount", 0, 0, 100) / 100),
          monochrome(edits.at("light_leak_monochrome").as_bool()),
          mode(Mode::Color),
          placement(std::clamp(edits.at("light_leak_placement").as_int(), 0, 63)),
          seed(0) {
        const auto name = edits.at("light_leak_mode").as_string();
        if (name == "first_roll") mode = Mode::FirstRoll;
        if (name == "top_color_glow") mode = Mode::TopColorGlow;
        if (name == "leader_burn") mode = Mode::LeaderBurn;
        double saved = edits.at("light_leak_seed").as_double();
        if (saved >= 0 && saved <= std::numeric_limits<int32_t>::max())
            seed = static_cast<uint32_t>(saved);
    }

    bool active() const { return amount > 0; }

    void apply(Image16 &out, int left, int top, int width, int height, bool filmBorder) const {
        if (!active()) return;
        if (mode == Mode::TopColorGlow || mode == Mode::LeaderBurn) {
            applyPreset(out, left, top, width, height, filmBorder);
            return;
        }
        // A fixed integer generator keeps stored recipes independent of the
        // platform's standard-library distribution implementations.
        uint32_t state = seed;
        const auto next = [&state]() {
            uint32_t bits = (state += 0x9e3779b9u);
            bits = (bits ^ (bits >> 16)) * 0x21f0aaadu;
            bits = (bits ^ (bits >> 15)) * 0x735a2d97u;
            return float((bits ^ (bits >> 15)) >> 8) / 16777216.f;
        };
        const bool firstRoll = mode == Mode::FirstRoll;
        const int edge = int(next() * (firstRoll ? 2 : 4));
        if (firstRoll) {
            const float widthFraction = .19f + .09f * next();
            const float phase = next() * 2 * pi;
            applyFirstRoll(out, left, top, width, height, filmBorder, edge != 0, widthFraction, phase);
            return;
        }
        // The slider uses a square-root response so low values reach a visible
        // fog earlier while 0/100 stay fixed. The saved seed rebuilds the same
        // shape, and resizing evaluates the normalized profiles at new pixel
        // centers.
        const float strength = std::sqrt(amount);
        const bool sideEdge = edge < 2;  // Left/right, then top/bottom.
        const bool farEdge = (edge & 1) != 0;
        const float center = .08f + .84f * next();
        // A broad, low-frequency veil covers the whole frame. The core stays
        // near the chosen edge, so the leak still has a believable entry point
        // instead of reading as a flat graduated filter.
        const float lateralWidth = .42f + .16f * next();
        const float coreDepth = .26f + .10f * next();
        const float coreWidth = .34f + .12f * next();
        const float fogGreen = .80f + .08f * next();
        const float fogBlue = .68f + .14f * next();
        const uint16_t fogGreen16 = uint16_t(std::lround(fogGreen * 65535));
        const uint16_t fogBlue16 = uint16_t(std::lround(fogBlue * 65535));
        const int outW = int(out.width), outH = int(out.height);
        std::vector<float> veilX(outW), coreX(outW), lateralX(outW), coreAlongX(outW);
        std::vector<float> veilY(outH), coreY(outH), lateralY(outH), coreAlongY(outH);
        for (int x = 0; x < outW; ++x) {
            const float u = (x - left + .5f) / width;
            const float across = farEdge ? 1 - u : u;
            veilX[x] = .08f + .52f * (1 - smooth(0, 1, across));
            coreX[x] = 1 - smooth(0, coreDepth, across);
            lateralX[x] = 1 - .45f * smooth(0, 1, std::fabs(u - center) / lateralWidth);
            coreAlongX[x] = 1 - smooth(0, coreWidth, std::fabs(u - center));
        }
        for (int y = 0; y < outH; ++y) {
            const float v = (y - top + .5f) / height;
            const float across = farEdge ? 1 - v : v;
            veilY[y] = .08f + .52f * (1 - smooth(0, 1, across));
            coreY[y] = 1 - smooth(0, coreDepth, across);
            lateralY[y] = 1 - .45f * smooth(0, 1, std::fabs(v - center) / lateralWidth);
            coreAlongY[y] = 1 - smooth(0, coreWidth, std::fabs(v - center));
        }
        const int xBegin = filmBorder ? 0 : left;
        const int xEnd = filmBorder ? outW : left + int(width);
        const int yBegin = filmBorder ? 0 : top;
        const int yEnd = filmBorder ? outH : top + int(height);
        if (xEnd <= xBegin || yEnd <= yBegin) return;
        for_each_row(uint32_t(yEnd - yBegin), uint32_t(xEnd - xBegin), [&](uint32_t row) {
            const int y = yBegin + int(row);
            for (int x = xBegin; x < xEnd; ++x) {
                const float veil = sideEdge ? veilX[x] * lateralY[y] : veilY[y] * lateralX[x];
                const float core = sideEdge ? coreX[x] * coreAlongY[y] : coreY[y] * coreAlongX[x];
                const float fog = std::min(.86f, strength * (veil + .25f * core));
                auto *pixel = &out.rgba[(size_t(y) * out.width + x) * 4];
                const float floor = std::min({pixel[0], pixel[1], pixel[2]}) / 65535.f;
                const float keep = floor < .97f ? 1.f : std::max(0.f, (1.f - floor) / .03f);
                // Keep deep blacks clean: the veil is most visible over the
                // lit part of the frame, as in the reference scan. The film
                // base lies outside the photo, so it takes the full veil and
                // visibly continues the leak past the gate.
                const bool inside = x >= left && x < left + int(width)
                                 && y >= top && y < top + int(height);
                const float luma = (pixel[0] * .2126f + pixel[1] * .7152f
                                    + pixel[2] * .0722f) / 65535.f;
                const float lift = inside ? smooth(.03f, .38f, luma) : 1.f;
                const float mix = fog * keep * lift;
                pixel[0] = blend(pixel[0], 65535, mix);
                pixel[1] = blend(pixel[1], monochrome ? 65535 : fogGreen16, mix);
                pixel[2] = blend(pixel[2], monochrome ? 65535 : fogBlue16, mix);
            }
        });
    }

    static uint16_t blend(uint16_t from, uint16_t to, float mix) {
        return uint16_t(std::lround(from + (int(to) - from) * mix));
    }

    /**
     * Both presets are drawn from a placement slot so that "换一个" always changes the picture.
     * Colour wash: 32 original arrangements plus 12 crimson, 12 amber and 8 blue-white.
     * Leader burn: 16 arrangements (depth, wave, rim) and it always crosses the frame from the
     * left, the way a partly loaded roll does.
     */
    void applyPreset(Image16 &out, int left, int top, int width, int height,
                     bool filmBorder) const {
        const bool color = mode == Mode::TopColorGlow;
        const int slot = color ? placement : (placement & 15);
        const bool crimson = color && slot >= 32 && slot < 44;
        const bool amber = color && slot >= 44 && slot < 56;
        const bool blueWhite = color && slot >= 56;
        const bool alternate = crimson || amber || blueWhite;
        const int geometry = crimson ? slot - 32 : amber ? slot - 44 : blueWhite ? slot - 56 : slot;
        const bool sideways = color && (geometry & 1) != 0;
        const bool opposite = color && (geometry & 2) != 0;
        const bool mirror = color && (geometry & 4) != 0;
        const bool wide = color && (geometry & 8) != 0;
        const bool cool = color && (slot & 16) != 0;
        static const float kLeaderDepth[4] = {.260f, .335f, .190f, .142f};
        const float depth = kLeaderDepth[slot & 3];
        const bool roughWave = (slot & 4) != 0;
        const bool warmRim = (slot & 8) != 0;
        const float hue[3] = {crimson ? .86f : amber ? 1.f : .47f,
                              crimson ? .052f : amber ? .58f : .69f,
                              crimson ? .075f : amber ? .13f : .94f};
        const float light[3] = {crimson ? 1.f : amber ? 1.f : .89f,
                                crimson ? .25f : amber ? .96f : .95f,
                                crimson ? .18f : amber ? .72f : 1.f};

        int xBegin = filmBorder ? -left : 0;
        int yBegin = filmBorder ? -top : 0;
        int xEnd = filmBorder ? int(out.width) - left : width;
        int yEnd = filmBorder ? int(out.height) - top : height;
        const bool alongY = color && !sideways;
        const int acrossSize = alongY ? height : width;
        const float fade = crimson ? (wide ? .22f : .16f) : amber ? (wide ? .60f : .49f)
            : blueWhite ? .53f : (wide ? .72f : .65f);
        if (color) {
            const int reach = int(std::ceil(fade * acrossSize));
            if (opposite) (alongY ? yBegin : xBegin) = acrossSize - reach;
            else (alongY ? yEnd : xEnd) = reach;
        }

        // The same gradient enters from a camera seam; mirroring moves the
        // warm corner along that seam without altering its color or exposure.
        std::vector<float> corner;
        std::vector<std::array<float, 2>> veil;
        const int start = sideways ? yBegin : xBegin;
        const int end = sideways ? yEnd : xEnd;
        const int span = sideways ? height : width;
        const int depthStart = alongY ? yBegin : xBegin;
        const int depthEnd = alongY ? yEnd : xEnd;
        if (color) {
            const float outer = wide ? .26f : .19f;
            const float glowDepth = wide ? .24f : .205f;
            veil.reserve(depthEnd - depthStart);
            for (int i = depthStart; i < depthEnd; ++i) {
                const float d = ((opposite ? acrossSize - 1 - i : i) + .5f) / acrossSize;
                if (alternate) {
                    const float shoulder = crimson ? .015f : amber ? .055f : .025f;
                    const float coreDepth = crimson ? .036f : amber ? .13f : .20f;
                    veil.push_back({1 - smooth(shoulder, fade, d), 1 - smooth(0, coreDepth, d)});
                } else {
                    veil.push_back({smooth(-.035f, .16f, d) * (1 - smooth(outer, fade, d)),
                                    .94f * (1 - smooth(.005f, glowDepth, d))});
                }
            }
            corner.reserve(end - start);
            for (int i = start; i < end; ++i) {
                const float u = ((mirror ? span - 1 - i : i) + .5f) / span;
                corner.push_back(alternate ? smooth(.06f, .96f, u)
                    : .80f * smooth(.63f, 1, u) + .20f * (1 - smooth(0, .24f, u)));
            }
        }

        constexpr float leaderFeather = .052f;
        if (xEnd <= xBegin || yEnd <= yBegin) return;
        for_each_row(uint32_t(yEnd - yBegin), uint32_t(xEnd - xBegin), [&](uint32_t row) {
            const int y = yBegin + int(row);
            const float v = (y + .5f) / height;
            // The exposed leader crosses from just one end of the film. Its loading depth and
            // the ragged edge of the burn carry the variation instead of a hidden phase shift.
            const float amp1 = roughWave ? .026f : .012f;
            const float amp2 = roughWave ? .014f : .006f;
            const float boundary = color ? 0.f : depth + .045f * (v - .5f)
                + amp1 * std::sin(7 * v + .7f) + amp2 * std::sin(25 * v - 1);
            const int rowEnd = color ? xEnd
                : std::min(xEnd, int(std::ceil((boundary + leaderFeather) * width)));
            auto *pixel = out.rgba.data() + (size_t(y + top) * out.width + left + xBegin) * 4;
            for (int x = xBegin; x < rowEnd; ++x, pixel += 4) {
                float opacity;
                float tint[3];
                if (color) {
                    const auto [warm, pale] = veil[(alongY ? y : x) - depthStart];
                    const float heat = corner[(sideways ? y : x) - start];
                    if (alternate) {
                        opacity = warm * (crimson ? .18f + .63f * heat
                            : amber ? .08f + .66f * heat : .20f + .39f * heat);
                        const float core = pale * (crimson ? .32f : amber ? .74f : .82f);
                        for (int k = 0; k < 3; ++k)
                            tint[k] = opacity * std::lerp(hue[k], light[k], core);
                    } else {
                        const float wash = warm * (.22f + .64f * heat);
                        const float glow = pale * (1 - .40f * heat);
                        const float redWash = wash * (1 - glow);
                        opacity = redWash + glow;
                        tint[0] = redWash * .996f + glow * .997f;
                        tint[1] = redWash * ((cool ? .71f : .58f) - .28f * heat) + glow * .982f;
                        tint[2] = redWash * ((cool ? .63f : .44f) - .32f * heat) + glow * .913f;
                    }
                } else {
                    const float d = (x + .5f) / width - boundary;
                    // Brightest where the leader met the light, thinning towards the frame so the
                    // block reads as a burn instead of a flat cream stripe.
                    const float depthT =
                        std::clamp(((x + .5f) / width) / std::max(boundary, .02f), 0.f, 1.f);
                    // Falloff only over the last third, so the burnt core stays solid.
                    opacity =
                        (1 - smooth(-.006f, leaderFeather, d)) * (1.f - .20f * smooth(.62f, 1.f, depthT));
                    const float yellow = smooth(-.060f, -.010f, d);
                    tint[0] = opacity * std::lerp(.976f, 1.f, yellow);
                    tint[1] = opacity * std::lerp(.947f, warmRim ? .885f : .929f, yellow);
                    tint[2] = opacity * std::lerp(.866f, warmRim ? .075f : .16f, yellow);
                }
                if (opacity <= 0) continue;
                if (monochrome) tint[0] = tint[1] = tint[2] = luma(tint);
                for (int k = 0; k < 3; ++k)
                    pixel[k] = uint16_t(std::lround(pixel[k] * (1 - opacity) + 65535.f * tint[k]));
            }
        });
    }

    void applyFirstRoll(Image16 &out, int left, int top, int width, int height,
                        bool filmBorder, bool fromRight, float widthFraction, float phase) const {
        const float strength = smooth(0, .81f, amount);
        const float feather = .085f;
        const int right = int(out.width) - width - left;
        const int entry = filmBorder ? (fromRight ? right : left) : 0;
        const int opposite = filmBorder ? (fromRight ? left : right) : 0;
        const int yBegin = filmBorder ? -top : 0;
        const int yEnd = filmBorder ? int(out.height) - top : height;
        for (int y = yBegin; y < yEnd; ++y) {
            const float t = (y + .5f) / height;
            const float wave = .012f * std::sin(2 * pi * t + phase)
                             + .005f * std::sin(6 * pi * t - phase);
            const float boundary = widthFraction * (.56f + .44f * amount) + wave;
            const int limit = std::min(width + opposite, int(std::ceil(double(boundary + feather) * width)));
            for (int inward = -entry; inward < limit; ++inward) {
                const float distance = (inward + .5f) / width - boundary;
                const float mix = strength * (1 - smooth(-.012f, feather, distance));
                const float rim = smooth(-.032f, .024f, distance);
                const int x = fromRight ? width - 1 - inward : inward;
                auto *pixel = &out.rgba[(size_t(y + top) * out.width + x + left) * 4];
                const uint16_t green = monochrome ? 65535 : uint16_t(63600 - 8200 * rim);
                const uint16_t blue = monochrome ? 65535 : uint16_t(57500 - 47900 * rim);
                pixel[0] = blend(pixel[0], 65535, mix);
                pixel[1] = blend(pixel[1], green, mix);
                pixel[2] = blend(pixel[2], blue, mix);
            }
        }
    }
};

struct Curve {
    float v[1025];
    bool active = false;
    explicit Curve(const spk::Json &points) {
        std::vector<std::pair<float, float>> p;
        for (const auto &pair : points.items())
            if (pair.items().size() == 2)
                p.emplace_back(sat(pair.items()[0].as_double()), sat(pair.items()[1].as_double()));
        if (p.size() < 2)
            p = {{0, 0}, {1, 1}};
        std::sort(p.begin(), p.end());
        p.erase(std::unique(p.begin(), p.end(),
                            [](auto a, auto b) { return std::fabs(a.first - b.first) < .0001f; }),
                p.end());
        if (p.size() < 2)
            p = {{0, 0}, {1, 1}};
        std::vector<float> d(p.size() - 1), m(p.size());
        for (size_t i = 0; i < d.size(); i++)
            d[i] = (p[i + 1].second - p[i].second) / (p[i + 1].first - p[i].first);
        m.front() = d.front();
        m.back() = d.back();
        for (size_t i = 1; i + 1 < p.size(); i++)
            m[i] = d[i - 1] * d[i] <= 0 ? 0 : 2 * d[i - 1] * d[i] / (d[i - 1] + d[i]);
        for (int i = 0; i <= 1024; i++) {
            float x = i / 1024.f, y;
            auto it = std::upper_bound(p.begin(), p.end(), x,
                                       [](float f, auto a) { return f < a.first; });
            if (it == p.begin())
                y = p.front().second;
            else if (it == p.end())
                y = p.back().second;
            else {
                size_t k = size_t(it - p.begin() - 1);
                float h = p[k + 1].first - p[k].first, t = (x - p[k].first) / h, t2 = t * t,
                      t3 = t2 * t;
                y = (2 * t3 - 3 * t2 + 1) * p[k].second + (t3 - 2 * t2 + t) * h * m[k] +
                    (-2 * t3 + 3 * t2) * p[k + 1].second + (t3 - t2) * h * m[k + 1];
            }
            v[i] = sat(y);
            active |= std::fabs(v[i] - x) > 1e-5f;
        }
    }
    float apply(float x) const {
        float f = sat(x) * 1024;
        int a = std::min(1023, int(f));
        return v[a] + (v[a + 1] - v[a]) * (f - a);
    }
};

struct CubeLut {
    int size3d = 0;
    int size1d = 0;
    float dmin[3] = {0.f, 0.f, 0.f};
    float dmax[3] = {1.f, 1.f, 1.f};
    std::vector<float> data; // 3 values (RGB) per entry

    bool valid() const {
        return (size3d >= 2 && data.size() == size_t(size3d) * size3d * size3d * 3) ||
               (size1d >= 2 && data.size() == size_t(size1d) * 3);
    }

    static inline bool parse_float_ascii(const char *&p, const char *end, float &out) {
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
        if (p >= end) return false;
        bool neg = false;
        if (*p == '-') { neg = true; ++p; }
        else if (*p == '+') { ++p; }
        double val = 0.0;
        bool any = false;
        while (p < end && *p >= '0' && *p <= '9') {
            val = val * 10.0 + (*p - '0');
            ++p;
            any = true;
        }
        if (p < end && *p == '.') {
            ++p;
            double frac = 0.1;
            while (p < end && *p >= '0' && *p <= '9') {
                val += (*p - '0') * frac;
                frac *= 0.1;
                ++p;
                any = true;
            }
        }
        if (!any) return false;
        if (p < end && (*p == 'e' || *p == 'E')) {
            ++p;
            bool eneg = false;
            if (p < end && *p == '-') { eneg = true; ++p; }
            else if (p < end && *p == '+') { ++p; }
            int exp = 0;
            while (p < end && *p >= '0' && *p <= '9') {
                exp = exp * 10 + (*p - '0');
                ++p;
            }
            val *= std::pow(10.0, eneg ? -exp : exp);
        }
        out = float(neg ? -val : val);
        return std::isfinite(out);
    }

    static bool load_from_file(const std::string &path, CubeLut &out) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        out = {};
        const char *cur = text.data(), *end = text.data() + text.size();
        while (cur < end) {
            const char *eol = static_cast<const char *>(std::memchr(cur, '\n', size_t(end - cur)));
            const char *line_end = eol ? eol : end;
            while (line_end > cur && (line_end[-1] == '\r' || line_end[-1] == ' ' || line_end[-1] == '\t'))
                --line_end;
            while (cur < line_end && (*cur == ' ' || *cur == '\t')) ++cur;
            if (cur < line_end && *cur != '#') {
                std::string_view line(cur, size_t(line_end - cur));
                auto starts = [&](std::string_view kw) {
                    return line.size() > kw.size() && line.substr(0, kw.size()) == kw &&
                           (line[kw.size()] == ' ' || line[kw.size()] == '\t');
                };
                if (starts("LUT_3D_SIZE")) {
                    const char *p = line.data() + 11;
                    float n = 0;
                    if (parse_float_ascii(p, line_end, n)) out.size3d = int(std::lround(n));
                    if (out.size3d >= 2 && out.size3d <= 128)
                        out.data.reserve(size_t(out.size3d) * out.size3d * out.size3d * 3);
                } else if (starts("LUT_1D_SIZE")) {
                    const char *p = line.data() + 11;
                    float n = 0;
                    if (parse_float_ascii(p, line_end, n)) out.size1d = int(std::lround(n));
                    if (out.size1d >= 2 && out.size1d <= 65536)
                        out.data.reserve(size_t(out.size1d) * 3);
                } else if (starts("DOMAIN_MIN")) {
                    const char *p = line.data() + 10;
                    float a, b, c;
                    if (parse_float_ascii(p, line_end, a) && parse_float_ascii(p, line_end, b) &&
                        parse_float_ascii(p, line_end, c)) {
                        out.dmin[0] = a; out.dmin[1] = b; out.dmin[2] = c;
                    }
                } else if (starts("DOMAIN_MAX")) {
                    const char *p = line.data() + 10;
                    float a, b, c;
                    if (parse_float_ascii(p, line_end, a) && parse_float_ascii(p, line_end, b) &&
                        parse_float_ascii(p, line_end, c)) {
                        out.dmax[0] = a; out.dmax[1] = b; out.dmax[2] = c;
                    }
                } else if ((*cur >= '0' && *cur <= '9') || *cur == '-' || *cur == '+' || *cur == '.') {
                    const char *p = cur;
                    float r, g, b;
                    if (parse_float_ascii(p, line_end, r) && parse_float_ascii(p, line_end, g) &&
                        parse_float_ascii(p, line_end, b)) {
                        out.data.push_back(r);
                        out.data.push_back(g);
                        out.data.push_back(b);
                    }
                }
            }
            cur = eol ? (eol + 1) : end;
        }
        return out.valid();
    }

    void apply(float c[3], float strength) const {
        if (strength <= 0.f) return;
        float nr = std::clamp((c[0] - dmin[0]) / std::max(1e-6f, dmax[0] - dmin[0]), 0.f, 1.f);
        float ng = std::clamp((c[1] - dmin[1]) / std::max(1e-6f, dmax[1] - dmin[1]), 0.f, 1.f);
        float nb = std::clamp((c[2] - dmin[2]) / std::max(1e-6f, dmax[2] - dmin[2]), 0.f, 1.f);
        float out[3] = {c[0], c[1], c[2]};
        if (size3d >= 2) {
            const int n = size3d;
            const float rx = nr * float(n - 1), gx = ng * float(n - 1), bx = nb * float(n - 1);
            const int r0 = std::min(int(rx), n - 2), g0 = std::min(int(gx), n - 2),
                      b0 = std::min(int(bx), n - 2);
            const float fr = rx - r0, fg = gx - g0, fb = bx - b0;
            auto ptr = [&](int r, int g, int b) -> const float * {
                return &data[(size_t(b * n + g) * n + r) * 3];
            };
            const float *c000 = ptr(r0, g0, b0), *c111 = ptr(r0 + 1, g0 + 1, b0 + 1);
            const float *ca, *cb;
            float w0, wa, wb, w1;
            if (fr >= fg) {
                if (fg >= fb) {
                    ca = ptr(r0 + 1, g0, b0); cb = ptr(r0 + 1, g0 + 1, b0);
                    w0 = 1.f - fr; wa = fr - fg; wb = fg - fb; w1 = fb;
                } else if (fr >= fb) {
                    ca = ptr(r0 + 1, g0, b0); cb = ptr(r0 + 1, g0, b0 + 1);
                    w0 = 1.f - fr; wa = fr - fb; wb = fb - fg; w1 = fg;
                } else {
                    ca = ptr(r0, g0, b0 + 1); cb = ptr(r0 + 1, g0, b0 + 1);
                    w0 = 1.f - fb; wa = fb - fr; wb = fr - fg; w1 = fg;
                }
            } else {
                if (fb >= fg) {
                    ca = ptr(r0, g0, b0 + 1); cb = ptr(r0, g0 + 1, b0 + 1);
                    w0 = 1.f - fb; wa = fb - fg; wb = fg - fr; w1 = fr;
                } else if (fb >= fr) {
                    ca = ptr(r0, g0 + 1, b0); cb = ptr(r0, g0 + 1, b0 + 1);
                    w0 = 1.f - fg; wa = fg - fb; wb = fb - fr; w1 = fr;
                } else {
                    ca = ptr(r0, g0 + 1, b0); cb = ptr(r0 + 1, g0 + 1, b0);
                    w0 = 1.f - fg; wa = fg - fr; wb = fr - fb; w1 = fb;
                }
            }
            for (int k = 0; k < 3; ++k)
                out[k] = w0 * c000[k] + wa * ca[k] + wb * cb[k] + w1 * c111[k];
        } else if (size1d >= 2) {
            const float coords[3] = {nr, ng, nb};
            for (int k = 0; k < 3; ++k) {
                const float x = coords[k] * float(size1d - 1);
                const int i0 = std::min(int(x), size1d - 2);
                const float f = x - i0;
                out[k] = data[size_t(i0) * 3 + k] * (1.f - f) + data[size_t(i0 + 1) * 3 + k] * f;
            }
        }
        for (int k = 0; k < 3; ++k)
            c[k] = sat(c[k] + strength * (sat(out[k]) - c[k]));
    }
};

struct LutCache {
    struct Entry {
        std::string key;
        std::shared_ptr<const CubeLut> lut;
    };
    std::mutex mutex;
    std::list<Entry> lru;
    static constexpr size_t kMaxEntries = 8;

    std::shared_ptr<const CubeLut> get(const std::string &path) {
        if (path.empty()) return nullptr;
        std::error_code ec;
        const auto sz = std::filesystem::file_size(path, ec);
        if (ec || sz == 0) return nullptr;
        const auto mt = std::filesystem::last_write_time(path, ec).time_since_epoch().count();
        const std::string key =
            path + "|" + std::to_string(static_cast<unsigned long long>(sz)) + "|" +
            std::to_string(static_cast<long long>(mt));
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (auto it = lru.begin(); it != lru.end(); ++it) {
                if (it->key == key) {
                    lru.splice(lru.begin(), lru, it);
                    return it->lut;
                }
            }
        }
        auto loaded = std::make_shared<CubeLut>();
        if (!CubeLut::load_from_file(path, *loaded)) return nullptr;
        std::lock_guard<std::mutex> lock(mutex);
        for (auto it = lru.begin(); it != lru.end(); ++it) {
            if (it->key == key) {
                lru.splice(lru.begin(), lru, it);
                return it->lut;
            }
        }
        lru.push_front({key, loaded});
        while (lru.size() > kMaxEntries) lru.pop_back();
        return loaded;
    }
};

LutCache &lut_cache() {
    static LutCache cache;
    return cache;
}

std::shared_ptr<const CubeLut> resolve_lut(const spk::Json &j, const std::string &resources,
                                           float &strength) {
    strength = num(j, "lut_strength", 100, 0, 100) / 100.f;
    if (strength <= 1e-5f) return nullptr;
    if (!j.at("lut_enabled").as_bool(true)) return nullptr;
    if (j.at("color_mode").as_string() != "lut") return nullptr;
    const std::string lut_id = j.at("lut_id").as_string();
    if (lut_id.empty() || lut_id == "none") return nullptr;
    std::string path = j.at("lut_path").as_string();
    if (path.empty() && !resources.empty())
        path = (std::filesystem::path(resources) / "luts" / (lut_id + ".cube")).string();
    auto lut = lut_cache().get(path);
    if (!lut && !resources.empty() && !path.empty()) {
        std::string fallback = (std::filesystem::path(resources) / "luts" / (lut_id + ".cube")).string();
        if (fallback != path) lut = lut_cache().get(fallback);
    }
    return lut;
}

struct Grade {
    bool enabled = true, curves = false, hsl = false;
    float wb[3], gain, contrast, brightness, shadows, highlights, black, white, saturation,
        vibrance, vignette, midpoint;
    float balance[4][3]{}, lum[4]{}, hues[8]{}, sats[8]{}, lights[8]{};
    Curve rgb, yl, r, g, b;
    explicit Grade(const spk::Json &j)
        : rgb(j.at("curve_rgb")), yl(j.at("curve_luma")), r(j.at("curve_r")), g(j.at("curve_g")),
          b(j.at("curve_b")) {
        enabled = j.at("grade_enabled").as_bool(true);
        float temp = num(j, "grade_temperature", 0, -100, 100) / 100,
              tint = num(j, "grade_tint", 0, -100, 100) / 100;
        wb[0] = 1 + temp * .18f + tint * .06f;
        wb[1] = 1 - tint * .12f;
        wb[2] = 1 - temp * .18f + tint * .06f;
        gain = std::pow(2.f, num(j, "grade_exposure", 0, -5, 5) / 2.2f);
        contrast = num(j, "grade_contrast", 0, -50, 50) / 100;
        brightness = num(j, "grade_brightness", 0, -50, 50) / 100;
        shadows = num(j, "grade_shadows", 0, -100, 100) / 100;
        highlights = num(j, "grade_highlights", 0, -100, 100) / 100;
        black = num(j, "grade_black", 0, 0, 50) / 100;
        white = num(j, "grade_white", 0, 0, 50) / 100;
        saturation = 1 + num(j, "grade_saturation", 0, -100, 100) / 100;
        vibrance = num(j, "grade_vibrance", 0, -100, 100) / 100;
        vignette = num(j, "grade_vignette", 0, -100, 100) / 100;
        midpoint = num(j, "grade_vignette_midpoint", 50, 0, 100) / 100;
        curves = rgb.active || yl.active || r.active || g.active || b.active;
        const char *zones[] = {"master", "shadows", "midtones", "highlights"};
        for (int i = 0; i < 4; i++) {
            std::string root = "balance_" + std::string(zones[i]);
            float h = num(j, (root + "_hue").c_str(), 0, 0, 360) * pi / 180;
            float s = num(j, (root + "_saturation").c_str(), 0, 0, 100) / 400;
            lum[i] = num(j, (root + "_luminance").c_str(), 0, -100, 100) / 400;
            for (int k = 0; k < 3; k++)
                balance[i][k] = std::cos(h - k * 2 * pi / 3) * s;
        }
        const char *bands[] = {"red",  "orange", "yellow", "green",
                               "cyan", "blue",   "purple", "magenta"};
        for (int i = 0; i < 8; i++) {
            std::string root = "hsl_" + std::string(bands[i]);
            hues[i] = num(j, (root + "_hue").c_str(), 0, -100, 100) / 100;
            sats[i] = num(j, (root + "_saturation").c_str(), 0, -100, 100) / 100;
            lights[i] = num(j, (root + "_luminance").c_str(), 0, -100, 100) / 100;
            hsl |= hues[i] != 0 || sats[i] != 0 || lights[i] != 0;
        }
    }
    /**
     * True when every grade control is at its neutral value. The export path can then copy the
     * engine result instead of resampling and grading a second full-size 16-bit image.
     */
    bool identity() const {
        if (!enabled) return true;
        if (curves || hsl) return false;
        if (std::fabs(wb[0] - 1) > 1e-6f || std::fabs(wb[1] - 1) > 1e-6f ||
            std::fabs(wb[2] - 1) > 1e-6f) return false;
        if (std::fabs(gain - 1) > 1e-6f || std::fabs(contrast) > 1e-6f ||
            std::fabs(brightness) > 1e-6f || std::fabs(shadows) > 1e-6f ||
            std::fabs(highlights) > 1e-6f || std::fabs(black) > 1e-6f ||
            std::fabs(white) > 1e-6f || std::fabs(saturation - 1) > 1e-6f ||
            std::fabs(vibrance) > 1e-6f || std::fabs(vignette) > 1e-6f) return false;
        for (int i = 0; i < 4; i++) {
            if (std::fabs(lum[i]) > 1e-6f) return false;
            for (int k = 0; k < 3; k++)
                if (std::fabs(balance[i][k]) > 1e-6f) return false;
        }
        return true;
    }

    void apply(float c[3], float u, float v) const {
        if (!enabled)
            return;
        for (int k = 0; k < 3; k++) {
            c[k] *= wb[k] * gain;
            if (contrast != 0)
                c[k] = (c[k] - .4614f) * (1 + contrast * 1.2f) + .4614f;
            if (brightness != 0)
                c[k] = std::pow(std::max(0.f, c[k]), 1 / (1 + brightness * .8f));
        }
        float pos = sat(tonepos(luma(c))), ws = (1 - pos) * (1 - pos), wh = pos * pos;
        float wh_lift = smooth(.45f, .95f, pos);
        for (int k = 0; k < 3; k++) {
            c[k] += shadows * .25f * ws * std::max(0.f, 1 - c[k]);
            c[k] += highlights > 0
                        ? highlights * .78f * wh_lift * std::max(0.f, 1 - c[k])
                        : highlights * .25f * wh * c[k];
            c[k] = (c[k] - black) / std::max(1 - black - white, .05f);
        }
        float l = luma(c);
        pos = sat(tonepos(l));
        ws = (1 - pos) * (1 - pos);
        wh = pos * pos;
        float wm = std::max(1 - ws - wh, 0.f);
        for (int k = 0; k < 3; k++) {
            c[k] = l + (c[k] - l) * saturation;
            c[k] += balance[0][k] + balance[1][k] * ws + balance[2][k] * wm + balance[3][k] * wh;
            c[k] *= 1 + lum[0] + lum[1] * ws + lum[2] * wm + lum[3] * wh;
        }
        if (vibrance != 0) {
            const float mx = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]});
            const float sat_px = mx > 1e-5f ? std::clamp((mx - mn) / mx, 0.f, 1.f) : 0.f;
            float skin = 1.f;
            if (vibrance > 0 && c[0] > c[1] && c[1] > c[2] && (c[0] - c[2]) > 1e-5f) {
                const float h_or = (c[1] - c[2]) / (c[0] - c[2]); // ~0.2..0.7 covers warm skin
                const float d = std::fabs(h_or - .42f) / .35f;
                skin = 1.f - .55f * std::max(0.f, 1.f - d * d);
            }
            const float lv = luma(c);
            const float vgain = std::max(0.f, 1.f + vibrance * (1.f - sat_px) * skin * .85f);
            for (int k = 0; k < 3; ++k) c[k] = lv + (c[k] - lv) * vgain;
        }
        if (hsl) {
            for (int k = 0; k < 3; k++)
                c[k] = sat(c[k]);
            float mx = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]}),
                  delta = mx - mn;
            if (delta > 1e-6f) {
                float hue = (mx == c[0]   ? std::fmod((c[1] - c[2]) / delta + 6, 6)
                             : mx == c[1] ? (c[2] - c[0]) / delta + 2
                                          : (c[0] - c[1]) / delta + 4) *
                            60;
                float light = (mx + mn) * .5f,
                      s = delta / std::max(1 - std::fabs(2 * light - 1), .0001f), dh = 0, ds = 0,
                      dl = 0;
                const float centres[] = {0, 30, 60, 120, 180, 240, 285, 330};
                for (int i = 0; i < 8; i++) {
                    float d = std::fabs(hue - centres[i]);
                    d = std::min(d, 360 - d);
                    float weight = std::max(0.f, 1 - d / 50);
                    weight *= weight;
                    dh += hues[i] * weight * 35;
                    ds += sats[i] * weight;
                    dl += lights[i] * weight * .25f;
                }
                hue = std::fmod(hue + dh + 360, 360);
                s = sat(s * (1 + ds));
                light = sat(light + dl);
                float ch = (1 - std::fabs(2 * light - 1)) * s,
                      x = ch * (1 - std::fabs(std::fmod(hue / 60, 2) - 1)), m = light - ch * .5f;
                float q[3]{};
                int sector = int(hue / 60);
                switch (sector) {
                case 0:
                    q[0] = ch;
                    q[1] = x;
                    break;
                case 1:
                    q[0] = x;
                    q[1] = ch;
                    break;
                case 2:
                    q[1] = ch;
                    q[2] = x;
                    break;
                case 3:
                    q[1] = x;
                    q[2] = ch;
                    break;
                case 4:
                    q[0] = x;
                    q[2] = ch;
                    break;
                default:
                    q[0] = ch;
                    q[2] = x;
                }
                for (int k = 0; k < 3; k++)
                    c[k] = q[k] + m;
            }
        }
        if (curves) {
            for (int k = 0; k < 3; k++)
                c[k] = sat(c[k]);
            float y = luma(c), yy = yl.apply(y);
            for (int k = 0; k < 3; k++)
                c[k] = rgb.apply(sat(y > 1e-4f ? c[k] * yy / y : yy));
            c[0] = r.apply(c[0]);
            c[1] = g.apply(c[1]);
            c[2] = b.apply(c[2]);
        }
        if (vignette != 0) {
            float dx = (u - .5f) * 2, dy = (v - .5f) * 2;
            float f = smooth(midpoint * 1.2f, 1.5f, std::sqrt(dx * dx + dy * dy));
            for (int k = 0; k < 3; k++)
                c[k] *= 1 + vignette * f * .9f;
        }
    }
};

void rect(Image16 &im, int x, int y, int w, int h, const float c[3], float alpha = 1) {
    int x0 = std::max(x, 0), y0 = std::max(y, 0), x1 = std::min(int(im.width), x + w),
        y1 = std::min(int(im.height), y + h);
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) {
            auto *p = &im.rgba[(size_t(yy) * im.width + xx) * 4];
            for (int k = 0; k < 3; k++)
                p[k] = quant(p[k] / 65535.f * (1 - alpha) + c[k] * alpha);
        }
}
uint64_t glyph(char c) {
    const char *letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-./ ";
    static const uint64_t bitmap[] = {
        0x0e11111f111111ULL, 0x1e11111e11111eULL, 0x0e11101010110eULL, 0x1e11111111111eULL,
        0x1f10101e10101fULL, 0x1f10101e101010ULL, 0x0e11101711110fULL, 0x1111111f111111ULL,
        0x0e04040404040eULL, 0x0702020212120cULL, 0x11121418141211ULL, 0x1010101010101fULL,
        0x111b1515111111ULL, 0x11191513111111ULL, 0x0e11111111110eULL, 0x1e11111e101010ULL,
        0x0e11111115120dULL, 0x1e11111e141211ULL, 0x0f10100e01011eULL, 0x1f040404040404ULL,
        0x1111111111110eULL, 0x11111111110a04ULL, 0x11111115151b11ULL, 0x11110a040a1111ULL,
        0x11110a04040404ULL, 0x1f01020408101fULL, 0x0e11131519110eULL, 0x040c040404040eULL,
        0x0e11010204081fULL, 0x1e01010e01011eULL, 0x02060a121f0202ULL, 0x1f10101e01011eULL,
        0x0e10101e11110eULL, 0x1f010204080808ULL, 0x0e11110e11110eULL, 0x0e11110f01010eULL,
        0x0000001f000000ULL, 0x00000000000c0cULL, 0x01010204081010ULL, 0};
    char upper = char(std::toupper(static_cast<unsigned char>(c)));
    const char *p = std::strchr(letters, upper);
    return p ? bitmap[p - letters] : 0;
}
void text(Image16 &im, const std::string &value, int x, int y, int size, const float c[3],
          float opacity) {
    for (char ch : value) {
        uint64_t bits = glyph(ch);
        for (int row = 0; row < 7; row++) {
            int mask = int((bits >> ((6 - row) * 8)) & 31);
            for (int col = 0; col < 5; col++)
                if (mask & (1 << (4 - col)))
                    rect(im, x + col * size, y + row * size, size, size, c, opacity);
        }
        x += 6 * size;
    }
}
// ---- 日期背（quartz date）---------------------------------------------------
// 真实日期背是一排 LED 段把日期曝光到底片上，光在乳剂里散射，所以数字边缘是软
// 的、周围有一圈同色的晕。字形也不是字体，是七段数码管（廉价机型用点阵）。
// Upright date-back segments in glyph coordinates (up from the baseline).
struct SegRect {
    float x0, up, w, hh;
};

constexpr float kDateStroke = .12f;
constexpr float kDateDigitWidth = .54f;
constexpr float kDateTracking = .23f;

float date_advance(char ch) {
    if (ch >= '0' && ch <= '9') return kDateDigitWidth + kDateTracking;
    if (ch == '\'') return .34f;
    if (ch == '.' || ch == ',') return .40f;
    return .55f;
}

void add_seven_seg(const std::string &value, float h, float penX, std::vector<SegRect> &out) {
    static const char *kSeg[10] = {"abcdef", "bc", "abged", "abgcd", "fgbc",
                                   "afgcd", "afgedc", "abc", "abcdefg", "abcdfg"};
    const float w = kDateDigitWidth * h, th = kDateStroke * h, gap = .035f * h;
    float x = penX;
    auto box = [&](float bx, float up, float bw, float bh) {
        out.push_back(SegRect{bx, up, bw, bh});
    };
    for (char ch : value) {
        if (ch == '\'') {
            box(x, .68f * h, th, .25f * h);
        } else if (ch == '.' || ch == ',') {
            box(x, 0, th, th);
        } else if (ch == '1') {
            const float middle = x + (w - th) * .5f;
            box(middle, 0, th, .5f * h - gap * .5f);
            box(middle, .5f * h + gap * .5f, th, .5f * h - gap * .5f);
        } else if (ch >= '0' && ch <= '9') {
            const char *segments = kSeg[ch - '0'];
            const float upper = .5f * (h + th);
            const float upperEnd = std::strchr(segments, 'a') ? h - th * .5f - gap : h;
            const float lower = std::strchr(segments, 'd') ? th * .5f + gap : 0;
            const float lowerLength = .5f * (h - th) - lower;
            for (const char *seg = segments; *seg; ++seg) {
                switch (*seg) {
                    case 'a': box(x + th * .5f, h - th, w - th, th); break;
                    case 'g': box(x + th * .5f, .5f * (h - th), w - th, th); break;
                    case 'd': box(x + th * .5f, 0, w - th, th); break;
                    case 'f': box(x, upper, th, upperEnd - upper); break;
                    case 'b': box(x + w - th, upper, th, upperEnd - upper); break;
                    case 'e': box(x, lower, th, lowerLength); break;
                    case 'c': box(x + w - th, lower, th, lowerLength); break;
                    default: break;
                }
            }
        }
        x += date_advance(ch) * h;
    }
}

float seven_seg_width(const std::string &value, float h) {
    float x = 0;
    for (char ch : value) x += date_advance(ch) * h;
    return std::max(0.f, x - kDateTracking * h);
}

// Intersect the segment rectangle with its four diagonal end cuts.
float date_segment_distance(float x, float y, const SegRect &s) {
    const float dx = std::fabs(x - (s.x0 + s.w * .5f)) - s.w * .5f;
    const float dy = std::fabs(y - (s.up + s.hh * .5f)) - s.hh * .5f;
    const float chamfer = std::min(s.w, s.hh) * .36f;
    return std::max({dx, dy, (dx + dy + chamfer) * .70710678f});
}

/**
 * 单方向盒式模糊，前缀和实现：每行只扫两遍，代价与半径无关。
 * 边缘按「窗口截断后取平均」处理，和原来的 count 归一一致。
 */
void blur_axis(std::vector<float> &v, int w, int h, int r, bool horizontal) {
    int lines = horizontal ? h : w, n = horizontal ? w : h;
    for_each_row(uint32_t(lines), uint32_t(n), [&](uint32_t line) {
        std::vector<double> prefix(size_t(n) + 1);
        prefix[0] = 0;
        for (int i = 0; i < n; i++)
            prefix[i + 1] =
                prefix[i] + (horizontal ? v[size_t(line) * w + i] : v[size_t(i) * w + line]);
        for (int i = 0; i < n; i++) {
            int lo = std::max(0, i - r), hi = std::min(n - 1, i + r);
            float value = float((prefix[hi + 1] - prefix[lo]) / double(hi - lo + 1));
            if (horizontal) v[size_t(line) * w + i] = value;
            else v[size_t(i) * w + line] = value;
        }
    });
}

/**
 * 可分离盒式模糊。passes 次同半径的盒式模糊 ≈ 高斯：一次是平顶、在 r 处
 * 硬切；两次是三角，三次已经很像高斯。光晕要的是后者——尾巴一路淡出去，
 * 而不是在某个半径上突然收住。
 */
void blur(std::vector<float> &v, int w, int h, int r, int passes = 1) {
    if (r < 1) return;
    for (int pass = 0; pass < passes; pass++) {
        blur_axis(v, w, h, r, true);
        blur_axis(v, w, h, r, false);
    }
}

void downsample_plane(const std::vector<float> &src, int w, int h,
                      std::vector<float> &dst, int &sw, int &sh, int ds) {
    sw = std::max(1, (w + ds - 1) / ds);
    sh = std::max(1, (h + ds - 1) / ds);
    dst.resize(size_t(sw) * sh);
    for_each_row(uint32_t(sh), uint32_t(sw), [&](uint32_t sy) {
        const int y0 = int(sy) * ds, y1 = std::min(h, y0 + ds);
        for (int sx = 0; sx < sw; ++sx) {
            const int x0 = sx * ds, x1 = std::min(w, x0 + ds);
            float sum = 0.f;
            int cnt = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) {
                    sum += src[size_t(y) * w + x];
                    ++cnt;
                }
            dst[size_t(sy) * sw + sx] = sum / float(std::max(1, cnt));
        }
    });
}

// Fast edge-preserving Guided Filter (downsampled statistics + full-res apply).
std::vector<float> guided_filter_plane(const std::vector<float> &guide,
                                       const std::vector<float> &src,
                                       int w, int h, int radius, float eps) {
    const int ds = std::clamp(std::max(w, h) / 1024, 1, 4);
    int sw = w, sh = h;
    std::vector<float> gi_s, p_s;
    const bool same = (&guide == &src);
    if (ds > 1) {
        downsample_plane(guide, w, h, gi_s, sw, sh, ds);
        if (!same) downsample_plane(src, w, h, p_s, sw, sh, ds);
    }
    const std::vector<float> &I_s = ds > 1 ? gi_s : guide;
    const std::vector<float> &P_s = same ? I_s : (ds > 1 ? p_s : src);
    const int sr = std::max(1, int(std::lround(double(radius) / ds)));
    const size_t n = size_t(sw) * sh;

    std::vector<float> mean_I = I_s;
    blur(mean_I, sw, sh, sr, 1);

    std::vector<float> mean_II(n);
    for (size_t i = 0; i < n; ++i) mean_II[i] = I_s[i] * I_s[i];
    blur(mean_II, sw, sh, sr, 1);

    std::vector<float> mean_p, mean_Ip;
    if (!same) {
        mean_p = P_s;
        blur(mean_p, sw, sh, sr, 1);
        mean_Ip.resize(n);
        for (size_t i = 0; i < n; ++i) mean_Ip[i] = I_s[i] * P_s[i];
        blur(mean_Ip, sw, sh, sr, 1);
    }

    std::vector<float> a(n), b(n);
    for (size_t i = 0; i < n; ++i) {
        const float var_I = std::max(0.f, mean_II[i] - mean_I[i] * mean_I[i]);
        const float cov_Ip = same ? var_I : (mean_Ip[i] - mean_I[i] * mean_p[i]);
        const float ak = cov_Ip / (var_I + eps);
        a[i] = ak;
        b[i] = (same ? mean_I[i] : mean_p[i]) - ak * mean_I[i];
    }
    blur(a, sw, sh, sr, 1);
    blur(b, sw, sh, sr, 1);

    std::vector<float> out(size_t(w) * h);
    for_each_row(uint32_t(h), uint32_t(w), [&](uint32_t y) {
        const float fy_pos = ds > 1 ? std::clamp((float(y) + .5f) / ds - .5f, 0.f, float(sh - 1)) : float(y);
        const int y0 = int(fy_pos), y1 = std::min(y0 + 1, sh - 1);
        const float wy = fy_pos - y0;
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * w + x;
            float ak, bk;
            if (ds == 1) {
                ak = a[idx];
                bk = b[idx];
            } else {
                const float fx_pos = std::clamp((float(x) + .5f) / ds - .5f, 0.f, float(sw - 1));
                const int x0 = int(fx_pos), x1 = std::min(x0 + 1, sw - 1);
                const float wx = fx_pos - x0;
                const size_t i00 = size_t(y0) * sw + x0, i10 = size_t(y0) * sw + x1;
                const size_t i01 = size_t(y1) * sw + x0, i11 = size_t(y1) * sw + x1;
                ak = (a[i00] * (1 - wx) + a[i10] * wx) * (1 - wy) + (a[i01] * (1 - wx) + a[i11] * wx) * wy;
                bk = (b[i00] * (1 - wx) + b[i10] * wx) * (1 - wy) + (b[i01] * (1 - wx) + b[i11] * wx) * wy;
            }
            out[idx] = ak * guide[idx] + bk;
        }
    });
    return out;
}

void apply_denoise(Image16 &im, int ox, int oy, int pw, int ph, float denoise) {
    if (denoise <= 0.f || pw < 4 || ph < 4) return;
    const float t = std::clamp(denoise / 100.f, 0.f, 1.f);
    const float scale = std::max(1.f, float(std::max(pw, ph)) / 1024.f);
    const size_t total = size_t(pw) * ph;
    constexpr float inv65535 = 1.f / 65535.f;
    std::vector<float> y_plane(total), cb(total), cr(total);
    for_each_row(uint32_t(ph), uint32_t(pw), [&](uint32_t py) {
        const auto *row = &im.rgba[(size_t(oy + int(py)) * im.width + ox) * 4];
        for (int px = 0; px < pw; ++px) {
            const float r = row[px * 4 + 0] * inv65535;
            const float g = row[px * 4 + 1] * inv65535;
            const float b = row[px * 4 + 2] * inv65535;
            const float yv = .2126f * r + .7152f * g + .0722f * b;
            const size_t i = size_t(py) * pw + px;
            y_plane[i] = yv;
            cb[i] = b - yv;
            cr[i] = r - yv;
        }
    });

    const int r_y = std::max(2, int(std::lround(4.f * scale)));
    const int r_c = std::max(4, int(std::lround(10.f * scale)));
    const float eps_y = 0.0004f + t * t * 0.0032f;
    const float eps_c = 0.0012f + t * t * 0.012f;

    std::vector<float> y_sm = guided_filter_plane(y_plane, y_plane, pw, ph, r_y, eps_y);
    std::vector<float> cb_sm = guided_filter_plane(y_plane, cb, pw, ph, r_c, eps_c);
    std::vector<float> cr_sm = guided_filter_plane(y_plane, cr, pw, ph, r_c, eps_c);
    const float wc = std::min(1.f, t * 1.15f);

    for_each_row(uint32_t(ph), uint32_t(pw), [&](uint32_t py) {
        auto *row = &im.rgba[(size_t(oy + int(py)) * im.width + ox) * 4];
        for (int px = 0; px < pw; ++px) {
            const size_t i = size_t(py) * pw + px;
            const float y0 = y_plane[i];
            const float wy = t * (.42f + .58f * (1.f - smooth(.15f, .75f, y0)));
            const float y1 = sat(y0 + wy * (y_sm[i] - y0));
            const float cb1 = cb[i] + wc * (cb_sm[i] - cb[i]);
            const float cr1 = cr[i] + wc * (cr_sm[i] - cr[i]);
            const float r = sat(y1 + cr1);
            const float b = sat(y1 + cb1);
            const float g = sat((y1 - .2126f * r - .0722f * b) / .7152f);
            row[px * 4 + 0] = quant(r);
            row[px * 4 + 1] = quant(g);
            row[px * 4 + 2] = quant(b);
        }
    });
}

void apply_clarity_sharpen(Image16 &im, int ox, int oy, int pw, int ph,
                           float clarity, float sharpen) {
    if ((std::fabs(clarity) < 1e-4f && sharpen <= 0.f) || pw < 4 || ph < 4) return;
    const float scale = std::max(1.f, float(std::max(pw, ph)) / 1024.f);
    const size_t total = size_t(pw) * ph;
    constexpr float inv65535 = 1.f / 65535.f;
    std::vector<float> y_plane(total);
    for_each_row(uint32_t(ph), uint32_t(pw), [&](uint32_t py) {
        const auto *row = &im.rgba[(size_t(oy + int(py)) * im.width + ox) * 4];
        for (int px = 0; px < pw; ++px) {
            const float r = row[px * 4 + 0] * inv65535;
            const float g = row[px * 4 + 1] * inv65535;
            const float b = row[px * 4 + 2] * inv65535;
            y_plane[size_t(py) * pw + px] = .2126f * r + .7152f * g + .0722f * b;
        }
    });

    std::vector<float> y_cl_base;
    if (std::fabs(clarity) >= 1e-4f) {
        const int r_cl = std::max(6, int(std::lround(18.f * scale)));
        y_cl_base = guided_filter_plane(y_plane, y_plane, pw, ph, r_cl, 0.015f);
    }

    std::vector<float> y_sh_blur;
    if (sharpen > 0.f) {
        const int r_sh = std::max(1, int(std::lround(1.1f * scale)));
        y_sh_blur = y_plane;
        blur(y_sh_blur, pw, ph, r_sh, 2);
    }

    const float tc = std::clamp(clarity / 100.f, -1.f, 1.f);
    const float ts = std::clamp(sharpen / 100.f, 0.f, 1.f);
    for_each_row(uint32_t(ph), uint32_t(pw), [&](uint32_t py) {
        auto *row = &im.rgba[(size_t(oy + int(py)) * im.width + ox) * 4];
        for (int px = 0; px < pw; ++px) {
            const size_t i = size_t(py) * pw + px;
            const float y0 = y_plane[i];
            float y1 = y0;
            if (!y_cl_base.empty()) {
                const float w_mid = .25f + .75f * (4.f * y0 * (1.f - y0));
                y1 += tc * 1.10f * w_mid * (y0 - y_cl_base[i]);
            }
            if (!y_sh_blur.empty()) {
                float dy = y0 - y_sh_blur[i];
                const float ady = std::fabs(dy);
                const float core = ady > .004f ? (ady - .004f) / ady : 0.f;
                dy = std::clamp(dy * core, -.14f, .14f);
                y1 += ts * 1.65f * dy;
            }
            y1 = sat(y1);
            const float r0 = row[px * 4 + 0] * inv65535;
            const float g0 = row[px * 4 + 1] * inv65535;
            const float b0 = row[px * 4 + 2] * inv65535;
            if (y0 > 1e-4f) {
                const float ratio = std::clamp(y1 / y0, 0.f, 2.5f);
                const float delta = y1 - y0;
                // Blend ratio scaling with small additive luma lift when scaling would saturate highlights.
                const float r_sc = sat(r0 * ratio), g_sc = sat(g0 * ratio), b_sc = sat(b0 * ratio);
                const float peak = std::max({r0 * ratio, g0 * ratio, b0 * ratio});
                if (peak > 1.f) {
                    row[px * 4 + 0] = quant(r0 + delta);
                    row[px * 4 + 1] = quant(g0 + delta);
                    row[px * 4 + 2] = quant(b0 + delta);
                } else {
                    row[px * 4 + 0] = quant(r_sc);
                    row[px * 4 + 1] = quant(g_sc);
                    row[px * 4 + 2] = quant(b_sc);
                }
            } else {
                const float delta = y1 - y0;
                row[px * 4 + 0] = quant(r0 + delta);
                row[px * 4 + 1] = quant(g0 + delta);
                row[px * 4 + 2] = quant(b0 + delta);
            }
        }
    });
}

void date(Image16 &im, const spk::Json &j, int ix, int iy, int iw, int ih) {
    if (!j.at("date_enabled").as_bool())
        return;
    std::string value = j.at("date_text").as_string();
    if (value.empty())
        return;
    const std::string curly = "’";
    for (size_t pos = value.find(curly); pos != std::string::npos; pos = value.find(curly, pos + 1))
        value.replace(pos, curly.size(), 1, '\'');
    value = value.substr(0, 24);
    int size =
        std::max(1, int(std::lround(std::min(iw, ih) * .004f * num(j, "date_size", 1, .5, 3))));
    int inset = std::max(4, int(std::min(iw, ih) * .035f));
    if (iw <= 2 * inset) return;
    float h = 7.f * size;
    float w = seven_seg_width(value, h);
    float avail = float(iw - 2 * inset);
    if (w > avail && w > 1) {
        h *= avail / w;
        w = seven_seg_width(value, h);
    }
    std::string corner = j.at("date_corner").as_string();
    float left = corner.find("left") != std::string::npos;
    float top = corner.find("top") != std::string::npos;
    float x0 = left ? ix + inset : ix + iw - inset - w;
    float baseline = top ? iy + inset + h : iy + ih - inset;

    std::vector<SegRect> segs;
    add_seven_seg(value, h, x0, segs);
    if (segs.empty()) return;

    const bool white_date = j.at("date_color").as_string() == "white";
    // Incandescent LED filament core + 3-stage optical emulsion halation (orange -> crimson red).
    const float c_core[3] = {1.f, white_date ? .96f : .56f, white_date ? .90f : .22f};
    const float c_near[3] = {1.f, white_date ? .93f : .34f, white_date ? .84f : .08f};
    const float c_mid[3]  = {1.f, white_date ? .88f : .20f, white_date ? .76f : .04f};
    const float c_far[3]  = {white_date ? .98f : .96f, white_date ? .82f : .12f,
                             white_date ? .68f : .02f};
    const float strength = num(j, "date_intensity", 1, .1, 2) * .8f;

    // 掩膜：以水印为中心留出远晕余量。最外层 0.62h 做两次盒式模糊，支持域约 1.24h，
    // 缓冲留足 1.45h 保证尾巴一路平滑衰减到零、不出现矩形切边。
    int pad = std::max(8, int(std::ceil(h * 1.45f)));
    int mw = int(std::ceil(w)) + pad * 2 + 3, mh = int(h) + pad * 2 + 3;
    int ox = int(std::floor(x0)) - pad, oy = int(std::floor(baseline - h)) - pad;
    std::vector<float> mask(size_t(mw) * mh, 0.f);

    // Continuous coverage preserves cut ends at export size and anti-aliases the preview.
    for (const SegRect &s : segs) {
        int px0 = std::max(0, int(std::floor(s.x0)) - ox - 1);
        int px1 = std::min(mw - 1, int(std::ceil(s.x0 + s.w)) - ox + 1);
        int py0 = std::max(0, int(std::floor(baseline - s.up - s.hh)) - oy - 1);
        int py1 = std::min(mh - 1, int(std::ceil(baseline - s.up)) - oy + 1);
        for (int py = py0; py <= py1; py++) {
            float iy = float(py + oy) + .5f, up = baseline - iy;
            for (int px = px0; px <= px1; px++) {
                float d = date_segment_distance(float(px + ox) + .5f, up, s);
                float cover = std::clamp(.5f - d, 0.f, 1.f);
                if (cover <= 0.f) continue;
                float &cell = mask[size_t(py) * mw + px];
                cell = std::min(1.f, cell + cover);
            }
        }
    }
    // Only soften the core when the output has enough pixels to keep segment gaps.
    if (kDateStroke * h >= 5.f) blur(mask, mw, mh, 1);

    // 三层乳剂散射 PSF（方案 B · 经典石英日期背）：近晕贴笔画、中晕红橙过渡、远晕宽幅铺开。
    std::vector<float> near_glow = mask;
    blur(near_glow, mw, mh, std::max(1, int(h * .13f)), 2);
    for (float &value : near_glow) value *= 1.45f;
    std::vector<float> mid_glow = mask;
    blur(mid_glow, mw, mh, std::max(2, int(h * .30f)), 2);
    for (float &value : mid_glow) value *= 1.40f;
    std::vector<float> far_glow = mask;
    blur(far_glow, mw, mh, std::max(4, int(h * .62f)), 2);
    for (float &value : far_glow) value *= 1.15f;

    constexpr float kHaloCap = .78f;
    constexpr float inv65535 = 1.f / 65535.f;
    const float core_strength = std::min(1.f, strength * 1.12f);
    for (int py = 0; py < mh; py++) {
        int y = oy + py;
        if (y < 0 || y >= int(im.height)) continue;
        for (int px = 0; px < mw; px++) {
            int x = ox + px;
            if (x < 0 || x >= int(im.width)) continue;
            const size_t i = size_t(py) * mw + px;
            const float core = mask[i];
            const float gn = near_glow[i], gm = mid_glow[i], gf = far_glow[i];
            const float g_raw = gn + gm + gf;
            if (core <= .001f && g_raw <= .002f) continue;
            // Smooth exponential shoulder keeps outer halation luminous without flat-clipping.
            const float halo_e = g_raw > 1e-6f
                ? kHaloCap * (1.f - std::exp(-(g_raw * strength) / kHaloCap)) : 0.f;
            const float inv_g = g_raw > 1e-6f ? 1.f / g_raw : 0.f;
            const float core_a = std::min(1.f, core * core_strength);
            auto *p = &im.rgba[(size_t(y) * im.width + x) * 4];
            for (int k = 0; k < 3; k++) {
                const float halo_c = (gn * c_near[k] + gm * c_mid[k] + gf * c_far[k]) * inv_g;
                const float bg = p[k] * inv65535;
                // Screen blend for emitted emulsion halation, then crisp LED filament core on top.
                const float lit = 1.f - (1.f - bg) * (1.f - halo_c * halo_e);
                p[k] = quant(lit * (1.f - core_a) + c_core[k] * core_a);
            }
        }
    }
}
void paper_caption(Image16 &im, const FrameLayout &f, const spk::Json &j, uint32_t ih) {
    if (f.style == "instant") {
        std::string caption = j.at("edge_caption").as_string();
        if (!caption.empty()) {
            int size = std::max(1, int(f.top) / 13);
            float gray[3] = {.22f, .22f, .22f};
            text(im, caption.substr(0, 42), int(f.left), int(f.top + ih + f.bottom / 2), size,
                 gray, 1);
        }
    }
}
void png_chunk(std::vector<uint8_t> &out, const char *type, const uint8_t *data, size_t n) {
    auto be = [&](uint32_t v) {
        out.push_back(uint8_t(v >> 24));
        out.push_back(uint8_t(v >> 16));
        out.push_back(uint8_t(v >> 8));
        out.push_back(uint8_t(v));
    };
    be(uint32_t(n));
    size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    if (n)
        out.insert(out.end(), data, data + n);
    be(uint32_t(crc32(0, out.data() + start, uInt(n + 4))));
}
} // namespace

Geometry::Geometry(const spk::Json &j, uint32_t sw, uint32_t sh) : source_w(sw), source_h(sh) {
    x = num(j, "geo_x", 0, 0, .999);
    y = num(j, "geo_y", 0, 0, .999);
    w = num(j, "geo_w", 1, .001, 1);
    h = num(j, "geo_h", 1, .001, 1);
    uint32_t left = std::min(sw - 1, uint32_t(std::lround(x * sw))),
             top = std::min(sh - 1, uint32_t(std::lround(y * sh)));
    uint32_t right = std::clamp(uint32_t(std::lround(std::min(1., x + w) * sw)), left + 1, sw),
             bottom = std::clamp(uint32_t(std::lround(std::min(1., y + h) * sh)), top + 1, sh);
    x = double(left);
    y = double(top);
    crop_w = right - left;
    crop_h = bottom - top;
    angle = num(j, "geo_angle", 0, -45, 45) * pi / 180;
    cos_a = std::cos(angle);
    sin_a = std::sin(angle);
    turns = ((j.at("geo_turns").as_int() % 4) + 4) % 4;
    flip_h = j.at("geo_flip_h").as_bool();
    flip_v = j.at("geo_flip_v").as_bool();
    out_w = turns % 2 ? crop_h : crop_w;
    out_h = turns % 2 ? crop_w : crop_h;
    const double abs_cos = std::fabs(cos_a), abs_sin = std::fabs(sin_a);
    fit = std::max(abs_cos + abs_sin * double(crop_h) / crop_w,
                   abs_cos + abs_sin * double(crop_w) / crop_h);
}
void Geometry::sample(uint32_t ox, uint32_t oy, double &sx, double &sy) const {
    double u = (ox + .5) / out_w, v = (oy + .5) / out_h;
    if (flip_h)
        u = 1 - u;
    if (flip_v)
        v = 1 - v;
    double a = u, b = v;
    if (turns == 1) {
        a = v;
        b = 1 - u;
    } else if (turns == 2) {
        a = 1 - u;
        b = 1 - v;
    } else if (turns == 3) {
        a = 1 - v;
        b = u;
    }
    double dx = (a - .5) * crop_w / fit, dy = (b - .5) * crop_h / fit;
    sx = x + crop_w * .5 + cos_a * dx + sin_a * dy - .5;
    sy = y + crop_h * .5 - sin_a * dx + cos_a * dy - .5;
}
namespace {
bool identity_geometry(const Geometry &geo) {
    return geo.x == 0 && geo.y == 0 && geo.crop_w == geo.source_w && geo.crop_h == geo.source_h &&
           geo.out_w == geo.source_w && geo.out_h == geo.source_h && geo.angle == 0 &&
           geo.turns == 0 && !geo.flip_h && !geo.flip_v;
}
bool date_active(const spk::Json &edits) {
    return edits.at("date_enabled").as_bool() && !edits.at("date_text").as_string().empty();
}
}  // namespace

FoliageGateMap build_foliage_gate(const float *rgb, uint32_t width, uint32_t height,
                                  bool linear_prophoto) {
    FoliageGateMap map;
    if (!rgb || !width || !height) return map;
    constexpr uint32_t kMaxGateEdge = 2048;
    const uint32_t long_edge = std::max(width, height);
    uint32_t gw = width, gh = height;
    if (long_edge > kMaxGateEdge) {
        const double scale = double(kMaxGateEdge) / double(long_edge);
        gw = std::max<uint32_t>(1, uint32_t(std::lround(width * scale)));
        gh = std::max<uint32_t>(1, uint32_t(std::lround(height * scale)));
    }
    map.width = gw;
    map.height = gh;
    map.data.assign(size_t(gw) * gh * 2, 0);
    const auto &lut = silver_edr_lut();
    const bool exact = (gw == width && gh == height);
    for (uint32_t gy = 0; gy < gh; ++gy) {
        const uint32_t sy = exact ? gy : std::min(height - 1, uint32_t((gy + .5) * double(height) / double(gh)));
        const float *src_row = rgb + size_t(sy) * width * 3;
        uint8_t *dst_row = &map.data[size_t(gy) * gw * 2];
        for (uint32_t gx = 0; gx < gw; ++gx) {
            const uint32_t sx = exact ? gx : std::min(width - 1, uint32_t((gx + .5) * double(width) / double(gw)));
            const float *p = src_row + size_t(sx) * 3;
            float r, g, b;
            if (linear_prophoto) {
                // Exact SpektraLab ProPhoto RGB -> linear sRGB matrix (Bradford D50 -> D65).
                const float pr = p[0], pg = p[1], pb = p[2];
                r = std::max(0.f,  2.03649172f * pr - 0.73759065f * pg - 0.29925987f * pb);
                g = std::max(0.f, -0.22571798f * pr + 1.22317653f * pg + 0.00272522f * pb);
                b = std::max(0.f, -0.01054513f * pr - 0.13487985f * pg + 1.14521015f * pb);
            } else {
                r = lut.to_lin(p[0]);
                g = lut.to_lin(p[1]);
                b = lut.to_lin(p[2]);
            }
            float L_s, a_s, b_s;
            linear_srgb_to_oklab(r, g, b, L_s, a_s, b_s);
            const float c_s = std::hypot(a_s, b_s);
            if (c_s <= .018f) continue;
            float h_s = std::atan2(b_s, a_s) * (180.f / pi);
            if (h_s < 0.f) h_s += 360.f;
            if (h_s <= kFoliageHueMin || h_s >= kFoliageHueMin + kFoliageHueSpan) continue;
            const float w_hue = smooth(102.f, 114.f, h_s) * (1.f - smooth(152.f, 172.f, h_s));
            const float w_src = w_hue * smooth(.018f, .055f, c_s);
            const int gq = int(std::lround(sat(w_src) * 255.f));
            if (gq <= 0) continue;
            const int hq = int(std::lround(sat((h_s - kFoliageHueMin) / kFoliageHueSpan) * 255.f));
            dst_row[size_t(gx) * 2] = uint8_t(gq);
            dst_row[size_t(gx) * 2 + 1] = uint8_t(hq);
            map.has_green = true;
        }
    }
    if (!map.has_green) map.clear();
    return map;
}

/**
 * Bins the sRGB photo inside the composed preview. Frame base, perforations, captions and the
 * date watermark sit outside this rectangle, so they never enter the histogram.
 */
static void analyze_photo(PreviewAnalysis &analysis, const Image16 &image,
                          uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
    auto &data = analysis.data;
    std::fill(data.begin(), data.end(), 0);
    data[0] = int32_t(left);
    data[1] = int32_t(top);
    data[2] = int32_t(width);
    data[3] = int32_t(height);
    for (uint32_t y = 0; y < height; ++y) {
        const auto *pixel = image.rgba.data() + (size_t(y + top) * image.width + left) * 4;
        for (uint32_t x = 0; x < width; ++x, pixel += 4)
            for (size_t c = 0; c < 3; ++c)
                ++data[PreviewAnalysis::bin_offset + PreviewAnalysis::bin_count * c
                       + (uint32_t(pixel[c]) + 128) / 257];
    }
}

Image16 apply_edits(const uint16_t *pixels, uint32_t w, uint32_t h, uint32_t stride,
                    const spk::Json &edits, bool transparent_frame,
                    const FoliageGateMap *foliage_gate, const std::string &resources,
                    PreviewAnalysis *analysis, bool analysis_only) {
    if (!w || !h || !pixels)
        throw std::runtime_error("No rendered pixels");
    Geometry geo(edits, w, h);
    Grade grade(edits);
    FrameLayout f(geo.out_w, geo.out_h, edits);
    LightLeak leak(edits);
    float lut_strength = 1.f;
    const auto lut = resolve_lut(edits, resources, lut_strength);
    const float denoise = grade.enabled ? num(edits, "grade_denoise", 0, 0, 100) : 0.f;
    const float clarity = grade.enabled ? num(edits, "grade_clarity", 0, -100, 100) : 0.f;
    const float sharpen = grade.enabled ? num(edits, "grade_sharpen", 0, 0, 100) : 0.f;
    const bool silver_edr = edits.at("silver_highlight_edr").as_bool();
    const bool guard = !silver_edr && foliage_gate && foliage_gate->active();
    if (uint64_t(f.width) * f.height > 300000000ull)
        throw std::runtime_error("Edited output exceeds 300 megapixels");
    // Keep this predicate in sync with every visual key consumed below. A new overlay or
    // crop field must make identity() false, otherwise the fast path would silently skip it.
    if (identity_geometry(geo) && !silver_edr && !guard && !lut && denoise <= 0.f
        && std::fabs(clarity) < 1e-4f && sharpen <= 0.f && grade.identity() && f.identity()
        && !date_active(edits) && !leak.active()) {
        Image16 out;
        out.width = w;
        out.height = h;
        out.rgba.resize(size_t(w) * h * 4);
        const size_t row_pixels = size_t(w) * 4;
        for_each_row(h, w, [&](uint32_t y) {
            auto *row = &out.rgba[size_t(y) * row_pixels];
            std::memcpy(row, pixels + size_t(y) * stride * 4,
                        row_pixels * sizeof(uint16_t));
            // The slow path always writes opaque output; preserve that for editBitmap inputs
            // that may still carry an alpha channel.
            for (uint32_t x = 0; x < w; x++) row[size_t(x) * 4 + 3] = 65535;
        });
        if (analysis) analyze_photo(*analysis, out, 0, 0, w, h);
        return out;
    }
    Image16 out;
    out.width = f.width;
    out.height = f.height;
    out.rgba.resize(size_t(f.width) * f.height * 4);
    float base[3] = {.008f, .008f, .008f};
    if (f.style == "clean_white" || f.style == "instant")
        base[0] = base[1] = base[2] = .96f;
    else if (f.film_card()) {
        if (f.plate_dark) {
            base[0] = 15.f / 255.f;
            base[1] = 15.f / 255.f;
            base[2] = 18.f / 255.f;
        } else {
            base[0] = 248.f / 255.f;
            base[1] = 247.f / 255.f;
            base[2] = 244.f / 255.f;
        }
    }
    const uint16_t base_q[4] = {quant(base[0]), quant(base[1]), quant(base[2]), 65535};
    auto fill_span = [&](uint32_t y, uint32_t x_begin, uint32_t x_end) {
        auto *row = &out.rgba[(size_t(y) * out.width + x_begin) * 4];
        for (uint32_t x = x_begin; x < x_end; ++x, row += 4) {
            row[0] = base_q[0];
            row[1] = base_q[1];
            row[2] = base_q[2];
            row[3] = 65535;
        }
    };
    if (!f.identity()) {
        for (uint32_t y = 0; y < f.top; ++y) fill_span(y, 0, out.width);
        for (uint32_t y = f.top; y < f.top + geo.out_h; ++y) {
            if (f.left > 0) fill_span(y, 0, f.left);
            if (f.left + geo.out_w < out.width) fill_span(y, f.left + geo.out_w, out.width);
        }
        for (uint32_t y = f.top + geo.out_h; y < out.height; ++y) fill_span(y, 0, out.width);
    }
    const bool id_geo = identity_geometry(geo);
    const bool defer_grade = (lut != nullptr) || (denoise > 0.f);
    if (id_geo && !silver_edr && !guard && !defer_grade && grade.identity()) {
        const size_t row_values = size_t(w) * 4;
        for_each_row(h, w, [&](uint32_t y) {
            auto *dst = &out.rgba[(size_t(y + f.top) * out.width + f.left) * 4];
            std::memcpy(dst, pixels + size_t(y) * stride * 4, row_values * sizeof(uint16_t));
            for (size_t i = 3; i < row_values; i += 4) dst[i] = 65535;
        });
    } else if (id_geo) {
        constexpr float inv65535 = 1.f / 65535.f;
        const float inv_w = 1.f / float(w), inv_h = 1.f / float(h);
        const bool exact_gate = guard && foliage_gate->width == w && foliage_gate->height == h;
        for_each_row(h, w, [&](uint32_t y) {
            const float ny = (y + .5f) * inv_h;
            const auto *src = pixels + size_t(y) * stride * 4;
            auto *dst = &out.rgba[(size_t(y + f.top) * out.width + f.left) * 4];
            const uint8_t *gate_row = exact_gate ? &foliage_gate->data[size_t(y) * w * 2] : nullptr;
            for (uint32_t x = 0; x < w; ++x, src += 4, dst += 4) {
                float c[3] = {src[0] * inv65535, src[1] * inv65535, src[2] * inv65535};
                if (silver_edr) apply_silver_highlight_edr(c);
                if (exact_gate) {
                    const uint8_t gq = gate_row[size_t(x) * 2];
                    if (gq > 0) {
                        apply_foliage_guard_pixel(
                            c, gq * (1.f / 255.f),
                            kFoliageHueMin + gate_row[size_t(x) * 2 + 1] * (kFoliageHueSpan / 255.f));
                    }
                } else if (guard) {
                    float w_src, h_src;
                    if (sample_foliage_gate(*foliage_gate, double(x), double(y), w, h, w_src, h_src))
                        apply_foliage_guard_pixel(c, w_src, h_src);
                }
                if (!defer_grade) grade.apply(c, (x + .5f) * inv_w, ny);
                dst[0] = quant(c[0]);
                dst[1] = quant(c[1]);
                dst[2] = quant(c[2]);
                dst[3] = 65535;
            }
        });
    } else {
        const float inv_w = 1.f / float(geo.out_w), inv_h = 1.f / float(geo.out_h);
        for_each_row(geo.out_h, geo.out_w, [&](uint32_t y) {
            const float ny = (y + .5f) * inv_h;
            auto *dst = &out.rgba[(size_t(y + f.top) * out.width + f.left) * 4];
            for (uint32_t x = 0; x < geo.out_w; x++, dst += 4) {
                double sx, sy;
                geo.sample(x, y, sx, sy);
                sx = std::clamp(sx, 0., double(w - 1));
                sy = std::clamp(sy, 0., double(h - 1));
                uint32_t x0 = uint32_t(sx), y0 = uint32_t(sy), x1 = std::min(x0 + 1, w - 1),
                         y1 = std::min(y0 + 1, h - 1);
                float fx = float(sx - x0), fy = float(sy - y0), c[3];
                const auto *p00 = pixels + (size_t(y0) * stride + x0) * 4;
                const auto *p10 = pixels + (size_t(y0) * stride + x1) * 4;
                const auto *p01 = pixels + (size_t(y1) * stride + x0) * 4;
                const auto *p11 = pixels + (size_t(y1) * stride + x1) * 4;
                for (int k = 0; k < 3; k++) {
                    float a = p00[k] * (1 - fx) + p10[k] * fx;
                    float b = p01[k] * (1 - fx) + p11[k] * fx;
                    c[k] = (a * (1 - fy) + b * fy) / 65535.f;
                }
                if (silver_edr) apply_silver_highlight_edr(c);
                if (guard) {
                    float w_src, h_src;
                    if (sample_foliage_gate(*foliage_gate, sx, sy, w, h, w_src, h_src))
                        apply_foliage_guard_pixel(c, w_src, h_src);
                }
                if (!defer_grade) grade.apply(c, (x + .5f) * inv_w, ny);
                dst[0] = quant(c[0]);
                dst[1] = quant(c[1]);
                dst[2] = quant(c[2]);
                dst[3] = 65535;
            }
        });
    }
    if (denoise > 0.f) {
        apply_denoise(out, int(f.left), int(f.top), int(geo.out_w), int(geo.out_h), denoise);
    }
    if (defer_grade && (lut || !grade.identity())) {
        constexpr float inv65535 = 1.f / 65535.f;
        const float inv_w = 1.f / float(geo.out_w), inv_h = 1.f / float(geo.out_h);
        for_each_row(geo.out_h, geo.out_w, [&](uint32_t y) {
            const float ny = (y + .5f) * inv_h;
            auto *dst = &out.rgba[(size_t(y + f.top) * out.width + f.left) * 4];
            for (uint32_t x = 0; x < geo.out_w; ++x, dst += 4) {
                float c[3] = {dst[0] * inv65535, dst[1] * inv65535, dst[2] * inv65535};
                if (lut) lut->apply(c, lut_strength);
                grade.apply(c, (x + .5f) * inv_w, ny);
                dst[0] = quant(c[0]);
                dst[1] = quant(c[1]);
                dst[2] = quant(c[2]);
            }
        });
    }
    if (std::fabs(clarity) >= 1e-4f || sharpen > 0.f) {
        apply_clarity_sharpen(out, int(f.left), int(f.top), int(geo.out_w), int(geo.out_h),
                              clarity, sharpen);
    }
    // When the caller only wants histogram statistics (opening the histogram panel), apply the
    // light leak strictly inside the photo frame in-place, analyze, and skip all border/date work.
    if (analysis && analysis_only) {
        if (leak.active()) leak.apply(out, f.left, f.top, geo.out_w, geo.out_h, false);
        analyze_photo(*analysis, out, f.left, f.top, geo.out_w, geo.out_h);
        return {};
    }
    // Physical film gates alter the very edge of the photo. Analyze before painting them,
    // applying the same light leak to the undecorated copy when both effects are active.
    const bool film_edge = f.film != FilmBorder::None;
    if (analysis && film_edge) {
        if (leak.active()) {
            auto bare = out;
            leak.apply(bare, f.left, f.top, geo.out_w, geo.out_h, false);
            analyze_photo(*analysis, bare, f.left, f.top, geo.out_w, geo.out_h);
        } else {
            analyze_photo(*analysis, out, f.left, f.top, geo.out_w, geo.out_h);
        }
    }
    if (film_edge) paint_film_base(out, f);
    // The leak exposes the acetate before the perforations and optical lettering are applied.
    leak.apply(out, f.left, f.top, geo.out_w, geo.out_h, f.acetate());
    if (analysis && !film_edge)
        analyze_photo(*analysis, out, f.left, f.top, geo.out_w, geo.out_h);
    if (!f.has_plate()) paper_caption(out, f, edits, geo.out_h);
    date(out, edits, f.left, f.top, geo.out_w, geo.out_h);
    if (f.film != FilmBorder::None) finish_film_border(out, f, edits, transparent_frame);
    if (f.has_plate()) finish_film_card(out, f, edits, resources);
    return out;
}
spk::Json output_dimensions(uint32_t w, uint32_t h, const spk::Json &edits) {
    Geometry geo(edits, w, h);
    FrameLayout frame(geo.out_w, geo.out_h, edits);
    spk::Json j = spk::Json::object();
    j.set("width", spk::Json(double(frame.width)));
    j.set("height", spk::Json(double(frame.height)));
    return j;
}
void write_image(const Image16 &im, const std::string &path, const std::string &format,
                 const std::string &resources, const spk::Json &edits) {
    std::vector<uint8_t> icc, out;
    std::string error;
    if (!spkhost::icc_for("sRGB", std::filesystem::path(resources), icc, error))
        throw std::runtime_error(error);
    spkhost::Exif exif;
    exif.make = edits.at("source_make").as_string();
    exif.model = edits.at("source_model").as_string();
    exif.datetime_original = edits.at("source_datetime").as_string();
    exif.iso = edits.at("source_iso").as_double();
    exif.aperture = edits.at("source_aperture").as_double();
    exif.shutter_s = edits.at("source_shutter").as_double();
    exif.focal_mm = edits.at("source_focal_mm").as_double();
    const double equivalent = edits.at("source_focal_35mm").as_double();
    if (equivalent >= 1 && equivalent <= std::numeric_limits<uint16_t>::max())
        exif.focal_35mm = uint16_t(std::lround(equivalent));
    if (format == "tiff") {
        std::vector<uint16_t> rgb(size_t(im.width) * im.height * 3);
        for_each_row(im.height, im.width, [&](uint32_t y) {
            const uint16_t *src = &im.rgba[size_t(y) * im.width * 4];
            uint16_t *dst = &rgb[size_t(y) * im.width * 3];
            for (size_t x = 0; x < size_t(im.width); ++x, src += 4, dst += 3) {
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
            }
        });
        if (!spkhost::encode_tiff(rgb.data(), im.width, im.height, 16, icc, out, error, &exif))
            throw std::runtime_error(error);
    } else if (format == "png") {
        size_t stride = size_t(im.width) * 6;
        std::vector<uint8_t> raw((stride + 1) * im.height);
        for_each_row(im.height, im.width, [&](uint32_t y) {
            auto *dst = &raw[size_t(y) * (stride + 1) + 1];
            const uint16_t *src = &im.rgba[size_t(y) * im.width * 4];
            for (uint32_t x = 0; x < im.width; ++x, src += 4, dst += 6) {
                dst[0] = uint8_t(src[0] >> 8);
                dst[1] = uint8_t(src[0]);
                dst[2] = uint8_t(src[1] >> 8);
                dst[3] = uint8_t(src[1]);
                dst[4] = uint8_t(src[2] >> 8);
                dst[5] = uint8_t(src[2]);
            }
        });
        uLongf count = compressBound(raw.size());
        std::vector<uint8_t> compressed(count);
        int status = compress2(compressed.data(), &count, raw.data(), raw.size(), 3);
        if (status != Z_OK)
            throw std::runtime_error("PNG16 compression failed");
        out = {137, 80, 78, 71, 13, 10, 26, 10};
        uint8_t header[13] = {uint8_t(im.width >> 24),
                              uint8_t(im.width >> 16),
                              uint8_t(im.width >> 8),
                              uint8_t(im.width),
                              uint8_t(im.height >> 24),
                              uint8_t(im.height >> 16),
                              uint8_t(im.height >> 8),
                              uint8_t(im.height),
                              16,
                              2,
                              0,
                              0,
                              0};
        png_chunk(out, "IHDR", header, 13);
        uint8_t intent = 0;
        png_chunk(out, "sRGB", &intent, 1);
        auto block = spkhost::exif_block(exif, im.width, im.height);
        png_chunk(out, "eXIf", block.data(), block.size());
        png_chunk(out, "IDAT", compressed.data(), count);
        png_chunk(out, "IEND", nullptr, 0);
    } else {
        std::vector<uint8_t> rgb(size_t(im.width) * im.height * 3);
        for_each_row(im.height, im.width, [&](uint32_t y) {
            const uint16_t *src = &im.rgba[size_t(y) * im.width * 4];
            uint8_t *dst = &rgb[size_t(y) * im.width * 3];
            for (uint32_t x = 0; x < im.width; ++x, src += 4, dst += 3) {
                dst[0] = uint8_t((uint32_t(src[0]) + 128) / 257);
                dst[1] = uint8_t((uint32_t(src[1]) + 128) / 257);
                dst[2] = uint8_t((uint32_t(src[2]) + 128) / 257);
            }
        });
        if (!spkhost::encode_jpeg(rgb.data(), im.width, im.height,
                                  int(num(edits, "export_quality", 96, 70, 100)), icc, out, error,
                                  &exif))
            throw std::runtime_error(error);
    }
    if (!spkhost::write_file_atomic(std::filesystem::path(path), out, false, error))
        throw std::runtime_error(error);
}
} // namespace mobile
