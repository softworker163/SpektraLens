// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
#include "film_border.hpp"
#include "stb_image.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mobile {
namespace {
using Color = std::array<float, 3>;
struct Point { float x, y; };

constexpr Color backing = {223 / 255.f, 216 / 255.f, 204 / 255.f};
constexpr Color amber = {.95f, .65f, .32f};
constexpr Color silver = {.85f, .89f, .94f};
constexpr Color olive = {.78f, .68f, .47f};

FilmBorder film_style(std::string_view id) {
    if (id == "135_black") return FilmBorder::Black135;
    if (id == "135_warm") return FilmBorder::Warm135;
    if (id == "135_bw_silver") return FilmBorder::Silver135;
    if (id == "slide_mount") return FilmBorder::Slide;
    if (id == "120_medium") return FilmBorder::Medium120;
    if (id == "4x5_sheet") return FilmBorder::Sheet;
    return FilmBorder::None;
}

bool strip(FilmBorder film) {
    return film == FilmBorder::Black135 || film == FilmBorder::Warm135
        || film == FilmBorder::Silver135;
}

float unit(float value) { return std::clamp(value, 0.f, 1.f); }
uint16_t channel(float value) { return uint16_t(std::lround(unit(value) * 65535.f)); }

uint16_t *pixel(Image16 &image, int x, int y) {
    return &image.rgba[(size_t(y) * image.width + x) * 4];
}

void tint(uint16_t *p, const Color &rgb, float opacity) {
    for (int k = 0; k < 3; ++k)
        p[k] = channel(std::lerp(p[k] / 65535.f, rgb[k], opacity));
}

float rounded_box(float x, float y, float half_width, float half_height, float radius) {
    const float dx = std::abs(x) - half_width + radius;
    const float dy = std::abs(y) - half_height + radius;
    const float ox = std::max(0.f, dx), oy = std::max(0.f, dy);
    return std::sqrt(ox * ox + oy * oy) + std::min(0.f, std::max(dx, dy)) - radius;
}

float grain(int x, int y) {
    uint32_t bits = uint32_t(x) * 0x9e3779b9u ^ uint32_t(y) * 0x85ebca6bu;
    bits = (bits ^ (bits >> 16)) * 0x7feb352du;
    return float(bits >> 24) / 255.f - .5f;
}

struct BorderPainter {
    Image16 &image;
    const bool rotated;
    const int canvas_w;
    const int width, height;

    BorderPainter(Image16 &image, int cw, int ch, bool rotated = false)
        : image(image), rotated(rotated), canvas_w(cw),
          width(rotated ? ch : cw), height(rotated ? cw : ch) {}

    // Keep the strip decoration in landscape coordinates. A portrait photo rotates only the
    // strip artwork, independently of the image's crop/rotation.
    uint16_t *at(int u, int v) const {
        return rotated ? pixel(image, canvas_w - 1 - v, u) : pixel(image, u, v);
    }

    template <typename Draw>
    void sample(float x0, float y0, float x1, float y1, const Draw &draw) const {
        const int left = std::max(0, int(std::floor(x0)));
        const int top = std::max(0, int(std::floor(y0)));
        const int right = std::min(width, int(std::ceil(x1)));
        const int bottom = std::min(height, int(std::ceil(y1)));
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x)
                draw(at(x, y), x + .5f, y + .5f);
    }

    void bar(float x, float y, float w, float h, const Color &ink, float opacity) const {
        sample(x, y, x + w, y + h, [&](uint16_t *p, float u, float v) {
            const float dx = std::min(u + .5f, x + w) - std::max(u - .5f, x);
            const float dy = std::min(v + .5f, y + h) - std::max(v - .5f, y);
            tint(p, ink, opacity * unit(dx) * unit(dy));
        });
    }

    template <typename Distance>
    void cut(float x, float y, float half_w, float half_h, float rim, const Distance &distance) const {
        sample(x - half_w - rim - 1, y - half_h - rim - 1,
               x + half_w + rim + 1, y + half_h + rim + 1,
               [&](uint16_t *p, float u, float v) {
            const float d = distance(u - x, v - y);
            if (d >= rim + .5f) return;
            const float keep = unit(d + .5f);
            p[3] = uint16_t(std::lround(p[3] * keep));
            const float light = unit(1.f - std::max(0.f, d) / rim);
            tint(p, backing, .25f * light * keep);
        });
    }

    void opening(float x, float y, float w, float h, float radius, float rim) const {
        cut(x, y, w * .5f, h * .5f, rim, [&](float u, float v) {
            return rounded_box(u, v, w * .5f, h * .5f, radius);
        });
    }
};

// Single-stroke edge lettering. Each path encodes points on a 4-by-6 grid, with
// '/' lifting the pen. Optical coverage and the halo are sampled at output resolution.
constexpr char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-./";
constexpr std::string_view strokes[] = {
    "06 20 46/14 34", "06 00 30 41 42 33 03/33 44 45 36 06", "41 30 10 01 05 16 36 45",
    "06 00 20 41 45 26 06", "40 00 06 46/03 33", "40 00 06/03 33",
    "41 30 10 01 05 16 36 45 43 23", "00 06/40 46/03 43",
    "10 30/20 26/16 36", "40 45 36 16 05", "00 06/40 03 46", "00 06 46",
    "06 00 23 40 46", "06 00 46 40", "10 30 41 45 36 16 05 01 10",
    "06 00 30 41 42 33 03", "10 30 41 45 36 16 05 01 10/24 46",
    "06 00 30 41 42 33 03/23 46", "41 30 10 01 02 13 33 44 45 36 16 05",
    "00 40/20 26", "00 05 16 36 45 40", "00 26 40", "00 16 23 36 40",
    "00 46/40 06", "00 23 40/23 26", "00 40 06 46",
    "10 30 41 45 36 16 05 01 10/14 32", "11 20 26/16 36",
    "01 10 30 41 42 06 46", "00 30 41 32 23 33 44 45 36 16 05",
    "30 04 44/30 36", "40 00 03 33 44 45 36 16 05",
    "41 30 10 01 05 16 36 45 44 33 13 03", "00 40 16",
    "13 02 01 10 30 41 42 33 13 04 05 16 36 45 44 33",
    "43 33 13 02 01 10 30 41 45 36 16 05", "13 33", "26 26", "06 40"};
static_assert(std::size(strokes) + 1 == std::size(letters));

struct Segment {
    Point a, b;
    float distance(Point p) const {
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float t = unit(((p.x - a.x) * dx + (p.y - a.y) * dy)
                             / std::max(.0001f, dx * dx + dy * dy));
        const float px = p.x - a.x - t * dx, py = p.y - a.y - t * dy;
        return px * px + py * py;
    }
};

void glyph(const BorderPainter &p, std::string_view line, float x, float y, float h,
           const Color &color, float opacity, bool glow) {
    std::array<Segment, 16> segments{};
    size_t count = 0;
    for (size_t i = 0; i + 4 < line.size(); i += 3) {
        if (line[i + 2] == '/') continue;
        auto point = [&](size_t pos) {
            return Point{x + (line[pos] - '0') * h * .163f, y + (line[pos + 1] - '0') * h / 6};
        };
        segments[count++] = {point(i), point(i + 3)};
    }
    const float radius = .075f * h;
    const float blur = glow ? h * .12f : 0.f;
    const float pad = radius + blur + .5f;
    p.sample(x - pad, y - pad, x + .652f * h + pad, y + h + pad,
             [&](uint16_t *target, float u, float v) {
        float squared = pad * pad;
        for (size_t n = 0; n < count; ++n)
            squared = std::min(squared, segments[n].distance({u, v}));
        const float d = std::sqrt(squared);
        const float core = unit(radius + .5f - d);
        const float bloom = glow ? .27f * unit(1.f - (d - radius) / blur) * (1.f - core) : 0.f;
        tint(target, color, (core + bloom) * opacity);
    });
}

void imprint(const BorderPainter &p, std::string_view label, float x, float cy, float h,
             float max_width, const Color &color, float opacity, bool right = false,
             bool glow = true) {
    if (label.empty() || max_width <= 0.f) return;
    h = std::min(h, max_width / (.9f * label.size()));
    if (h < .75f) return;
    if (right) x -= .9f * h * label.size();
    for (unsigned char ch : label) {
        const char *found = std::strchr(letters, std::toupper(ch));
        if (ch && found) glyph(p, strokes[found - letters], x, cy - .5f * h, h, color, opacity, glow);
        x += .9f * h;
    }
}

void decorate_strip(Image16 &image, const FrameLayout &f, const std::string &label,
                    const std::string &number) {
    const bool rotate = f.photo_height > f.photo_width;
    const bool bw = f.film == FilmBorder::Silver135;
    const BorderPainter p(image, int(image.width), f.film_height(), rotate);
    const float rail = rotate ? f.left : f.top;
    const float end = rotate ? f.top : f.left;
    const float length = rotate ? f.photo_height : f.photo_width;
    const float pitch = length / 8.f;
    const float w = std::min(.39f * rail, .42f * pitch), h = .52f * rail;
    for (int side = 0; side < 2; ++side) {
        const float row = side == 0 ? .43f * rail : p.height - .43f * rail;
        for (int i = 0; i < 8; ++i)
            p.opening(end + (i + .5f) * pitch, row, w, h, w * .24f, std::max(.55f, rail * .047f));
    }

    const Color mark = bw ? silver : amber;
    constexpr std::string_view dx = "1011010011101011001011010100110110101";
    const float step = length / 58.f;
    if (bw) {
        for (int i = 0; i < 12; ++i)
            p.bar(end + (i + 1) * length / 14.f, .082f * rail, (i % 3 == 0 ? 2.f : .65f) * step,
                  .06f * rail, mark, .52f);
    } else {
        // A decorative two-track edge code, using an original pattern.
        for (size_t i = 0; i < dx.size(); ++i) {
            const float x = end + (i + 2) * step;
            if (i % 2 == 0) p.bar(x, .035f * rail, .51f * step, .046f * rail, mark, .86f);
            if (dx[i] == '1') p.bar(x, .095f * rail, .66f * step, .063f * rail, mark, .88f);
        }
    }

    const float text_h = std::min(.182f * rail, length / 100.f);
    const float inset = end + length * .027f;
    const float inner = .837f * rail;
    const std::string half_frame = number + "A";
    imprint(p, number, inset, inner, text_h, length * .15f, mark, .82f);
    imprint(p, half_frame, inset + .55f * length, inner, text_h, length * .15f, mark, .86f);
    imprint(p, label, inset, p.height - inner, text_h, length * .73f, mark, .9f);
    imprint(p, half_frame, p.width - inset, p.height - inner, text_h, length * .16f, mark, .86f, true);
}

void decorate_slide(const BorderPainter &p, const FrameLayout &f, const std::string &number) {
    const float pad = std::min({f.left, f.right, f.top, f.bottom});
    const float rim_w = std::max(1.f, pad * .048f);
    const float lip = std::max(1.f, pad * .27f);
    const float groove_end = lip + 2.4f * rim_w;
    const float bevel = std::max(1.f, .19f * pad);
    const float band = std::max(0.f, f.top - bevel - groove_end);
    const float em = std::min(pad * .20f, band * .45f);
    const float half_glyph = .575f * em;
    const float highlight_shift = std::max(.65f, em * .095f);
    const float min_center = groove_end + half_glyph + highlight_shift + std::max(1.f, .06f * pad);
    const float mid_center = groove_end + .5f * band;
    const float y_top = std::min(mid_center, std::max(.43f * f.top, min_center));
    const float y_bot = p.height - y_top;
    const float r = std::min(pad * .105f, em * .56f);
    const float inset = std::max(pad * .53f, groove_end + std::max(1.f, .09f * pad));
    const float dot_x = inset + r;
    constexpr Color stamp = {.66f, .23f, .17f};
    constexpr Color deboss = {.43f, .39f, .34f};
    constexpr Color highlight = {.99f, .97f, .93f};
    imprint(p, "SPEKTRA", inset, y_top, em, p.width * .32f, stamp, .8f, false, false);
    imprint(p, number, p.width - inset, y_top, em, p.width * .16f, deboss, .78f, true, false);

    p.sample(dot_x - r - 1.f, y_bot - r - 1.f, dot_x + r + 1.f, y_bot + r + 1.f,
             [&](uint16_t *target, float u, float v) {
        const float d = std::hypot(u - dot_x, v - y_bot);
        tint(target, stamp, .92f * unit(r + .5f - d));
    });
    imprint(p, "E-6 SLIDE", p.width - inset, y_bot + highlight_shift,
            em, p.width * .45f, highlight, .94f, true, false);
    imprint(p, "E-6 SLIDE", p.width - inset, y_bot, em, p.width * .45f, deboss, .67f, true, false);
}

void decorate_medium(const BorderPainter &p, const FrameLayout &f, const std::string &label,
                     const std::string &number) {
    const float inset = f.left + f.photo_width * .025f;
    const float y = .51f * f.top, em = f.top * .29f;
    imprint(p, number, inset, y, em, f.photo_width * .18f, olive, .9f);
    imprint(p, number + "A", p.width - inset, y, em, f.photo_width * .18f, olive, .86f, true);
    for (int i = 0; i < 8; ++i) {
        const float x = f.left + f.photo_width * (.24f + .067f * i);
        p.bar(x, y, em * (i % 3 == 0 ? .65f : .21f), em * .14f, olive, .52f);
    }
    imprint(p, label, inset, p.height - .48f * f.bottom, em, f.photo_width * .55f, olive, .86f);
    imprint(p, "120", p.width - inset, p.height - .48f * f.bottom, em, f.photo_width * .19f,
            olive, .77f, true);
}

void decorate_sheet(const BorderPainter &p, const FrameLayout &f, const std::string &label,
                    const std::string &number) {
    const float pitch = std::min(f.top * .58f, p.width * .067f);
    const float right = p.width - std::max(pitch, f.right * .65f);
    const float radius = pitch * .26f;
    const float depth = pitch * .90f;
    const float rim = std::max(.55f, pitch * .10f);
    p.opening(right - 2.f * pitch, .06f * depth, 2 * radius, 1.6f * depth, radius, rim);
    p.opening(right, .06f * depth, 2 * radius, 1.6f * depth, radius, rim);
    const float len2 = std::max(1e-4f, radius * radius + depth * depth);
    p.cut(right - pitch, 0.f, pitch * .5f, depth, rim, [&](float x, float y) {
        const float ax = std::abs(x), dy = y - depth;
        const float t = std::max(0.f, (ax * radius - dy * depth) / len2);
        const float dist = std::hypot(ax - t * radius, dy + t * depth);
        return (ax * depth + dy * radius) < 0.f ? -dist : dist;
    });
    const float pin = pitch * .35f;
    p.opening(f.left * .9f, f.top * .41f, pin, pin, pin * .5f, rim);

    const float y = p.height - .5f * f.bottom;
    const float em = f.bottom * .25f;
    const float inset = f.left + f.photo_width * .022f;
    imprint(p, "4X5 / " + label, inset, y, em, f.photo_width * .68f, silver, .72f);
    imprint(p, number, p.width - inset, y, em, f.photo_width * .14f, silver, .61f, true);
}

template <typename Paint>
void each_rebate_pixel(Image16 &image, const FrameLayout &f, int inner, const Paint &paint) {
    const int fh = f.film_height();
    const int right = f.left + f.photo_width, bottom = f.top + f.photo_height;
    for (int y = 0; y < fh; ++y) {
        if (y < f.top + inner || y >= bottom - inner || f.photo_width <= 2 * inner) {
            for (int x = 0; x < int(image.width); ++x) paint(pixel(image, x, y), x, y);
        } else {
            for (int x = 0; x < f.left + inner; ++x) paint(pixel(image, x, y), x, y);
            for (int x = right - inner; x < int(image.width); ++x) paint(pixel(image, x, y), x, y);
        }
    }
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char &ch : out)
        ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

std::string to_upper_ascii(std::string_view s) {
    std::string out(s);
    for (char &ch : out)
        ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return out;
}

std::string trim_ascii(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool contains_ci(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    const std::string h = to_lower_ascii(hay);
    const std::string n = to_lower_ascii(needle);
    return h.find(n) != std::string::npos;
}

std::string detect_brand_id(std::string_view make, std::string_view model) {
    const std::string m = to_lower_ascii(std::string(make) + " " + std::string(model));
    if (m.find("nikon") != std::string::npos) return "nikon";
    if (m.find("canon") != std::string::npos) return "canon";
    if (m.find("sony") != std::string::npos || m.find("ilce") != std::string::npos || m.find("ilme") != std::string::npos) return "sony";
    if (m.find("fuji") != std::string::npos || m.find("x100") != std::string::npos || m.find("gfx") != std::string::npos) return "fujifilm";
    if (m.find("leica") != std::string::npos) return "leica";
    if (m.find("hasselblad") != std::string::npos) return "hasselblad";
    if (m.find("ricoh") != std::string::npos || m.find("gr iii") != std::string::npos || m.find("gr ii") != std::string::npos) return "ricoh";
    if (m.find("olympus") != std::string::npos || m.find("om digital") != std::string::npos || m.find("om-1") != std::string::npos) return "olympus";
    if (m.find("panasonic") != std::string::npos || m.find("lumix") != std::string::npos || m.find("dc-s") != std::string::npos) return "panasonic";
    if (m.find("pentax") != std::string::npos) return "pentax";
    if (m.find("sigma") != std::string::npos) return "sigma";
    if (m.find("samsung") != std::string::npos || m.find("sm-s") != std::string::npos || m.find("sm-g") != std::string::npos || m.find("sm-f") != std::string::npos) return "samsung";
    if (m.find("apple") != std::string::npos || m.find("iphone") != std::string::npos || m.find("ipad") != std::string::npos) return "apple";
    if (m.find("xiaomi") != std::string::npos || m.find("redmi") != std::string::npos || m.find("2403") != std::string::npos || m.find("2501") != std::string::npos) return "xiaomi";
    if (m.find("huawei") != std::string::npos) return "huawei";
    if (m.find("oppo") != std::string::npos || m.find("oneplus") != std::string::npos || m.find("hasselblad") != std::string::npos) return "oppo";
    if (m.find("vivo") != std::string::npos || m.find("iqoo") != std::string::npos) return "vivo";
    if (m.find("google") != std::string::npos || m.find("pixel") != std::string::npos) return "google";
    return "spektra";
}

std::string format_brand_display(std::string_view brand_id, std::string_view raw_make) {
    if (brand_id == "nikon") return "NIKON";
    if (brand_id == "canon") return "Canon";
    if (brand_id == "sony") return "SONY";
    if (brand_id == "fujifilm") return "FUJIFILM";
    if (brand_id == "leica") return "Leica";
    if (brand_id == "hasselblad") return "HASSELBLAD";
    if (brand_id == "ricoh") return "RICOH";
    if (brand_id == "olympus") return "OM SYSTEM";
    if (brand_id == "panasonic") return "LUMIX";
    if (brand_id == "pentax") return "PENTAX";
    if (brand_id == "sigma") return "SIGMA";
    if (brand_id == "samsung") return "SAMSUNG";
    if (brand_id == "apple") return "Apple";
    if (brand_id == "xiaomi") return "Xiaomi";
    if (brand_id == "huawei") return "HUAWEI";
    if (brand_id == "oppo") return "OPPO";
    if (brand_id == "vivo") return "vivo";
    if (brand_id == "google") return "Google";
    std::string cleaned = trim_ascii(raw_make);
    return cleaned.empty() ? "SPEKTRALENS" : to_upper_ascii(cleaned);
}

std::string clean_model_name(std::string_view make, std::string_view model, bool include_brand = true) {
    std::string mk = trim_ascii(make);
    std::string md = trim_ascii(model);
    if (md.empty() && mk.empty()) return "";
    const std::string up = to_upper_ascii(md);

    // Friendly market names for popular Samsung Galaxy / Sony Alpha / Nikon models
    if (up.rfind("SM-S938", 0) == 0) md = "Galaxy S25 Ultra";
    else if (up.rfind("SM-S936", 0) == 0) md = "Galaxy S25+";
    else if (up.rfind("SM-S931", 0) == 0) md = "Galaxy S25";
    else if (up.rfind("SM-S928", 0) == 0) md = "Galaxy S24 Ultra";
    else if (up.rfind("SM-S926", 0) == 0) md = "Galaxy S24+";
    else if (up.rfind("SM-S921", 0) == 0) md = "Galaxy S24";
    else if (up.rfind("SM-S918", 0) == 0) md = "Galaxy S23 Ultra";
    else if (up.rfind("SM-S916", 0) == 0) md = "Galaxy S23+";
    else if (up.rfind("SM-S911", 0) == 0) md = "Galaxy S23";
    else if (up.rfind("SM-S908", 0) == 0) md = "Galaxy S22 Ultra";
    else if (up.rfind("SM-F956", 0) == 0) md = "Galaxy Z Fold6";
    else if (up.rfind("SM-F946", 0) == 0) md = "Galaxy Z Fold5";
    else if (up == "ILCE-7M4") md = "α7 IV";
    else if (up == "ILCE-7M3") md = "α7 III";
    else if (up == "ILCE-7RM5") md = "α7R V";
    else if (up == "ILCE-7CM2") md = "α7C II";
    else if (up == "ILCE-7C") md = "α7C";
    else if (up == "ILCE-6700") md = "α6700";
    else if (up == "NIKON Z F") md = "Z f";
    else if (up == "NIKON Z FC") md = "Z fc";

    const std::string bid = detect_brand_id(mk, md);
    const std::string brand = format_brand_display(bid, mk);
    if (md.empty()) return brand;

    // Strip redundant leading brand from model (e.g. "NIKON Z 8" -> "Z 8", "Apple iPhone" -> "iPhone")
    std::string md_clean = md;
    const std::string md_lo = to_lower_ascii(md);
    for (std::string_view prefix : {"nikon corporation ", "nikon ", "canon ", "sony ", "fujifilm ",
                                    "leica camera ag ", "leica ", "hasselblad ", "ricoh imaging company, ltd. ",
                                    "ricoh ", "om digital solutions ", "om system ", "olympus corporation ", "olympus ",
                                    "panasonic ", "lumix ", "pentax ", "sigma ", "samsung ", "apple ", "xiaomi ",
                                    "huawei ", "oppo ", "vivo ", "google "}) {
        if (md_lo.rfind(prefix, 0) == 0) {
            md_clean = trim_ascii(md.substr(prefix.size()));
            break;
        }
    }
    if (md_clean.empty()) return brand;
    if (!include_brand) return md_clean;
    if (bid == "spektra" && mk.empty()) return md_clean;
    if (contains_ci(md_clean, brand)) return md_clean;
    return brand + " " + md_clean;
}

std::string format_focal(double focal_mm, int focal_35mm) {
    char buf[32];
    // For compact/phone sensors (< 12mm physical focal length), prefer 35mm equivalent when valid.
    if (focal_35mm > 0 && (focal_mm <= 0.0 || focal_mm < 12.0)) {
        std::snprintf(buf, sizeof(buf), "%dmm", focal_35mm);
        return buf;
    }
    double val = focal_mm > 0.0 ? focal_mm : double(focal_35mm);
    if (val <= 0.0) return "";
    if (std::abs(val - std::round(val)) < 0.05) {
        std::snprintf(buf, sizeof(buf), "%dmm", int(std::lround(val)));
    } else {
        std::snprintf(buf, sizeof(buf), "%.1fmm", val);
    }
    return buf;
}

std::string format_aperture(double aperture) {
    if (aperture <= 0.0) return "";
    char buf[32];
    if (std::abs(aperture - std::round(aperture)) < 0.05) {
        std::snprintf(buf, sizeof(buf), "f/%d", int(std::lround(aperture)));
    } else {
        std::snprintf(buf, sizeof(buf), "f/%.1f", aperture);
    }
    return buf;
}

std::string format_shutter(double shutter) {
    if (shutter <= 0.0) return "";
    char buf[32];
    if (shutter >= 0.995) {
        if (std::abs(shutter - std::round(shutter)) < 0.05)
            std::snprintf(buf, sizeof(buf), "%ds", int(std::lround(shutter)));
        else
            std::snprintf(buf, sizeof(buf), "%.1fs", shutter);
    } else {
        int denom = std::max(1, int(std::lround(1.0 / shutter)));
        std::snprintf(buf, sizeof(buf), "1/%ds", denom);
    }
    return buf;
}

std::string format_iso(double iso) {
    if (iso <= 0.0) return "";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "ISO %d", int(std::lround(iso)));
    return buf;
}

std::string format_exif_params(const spk::Json &edits) {
    const std::string f = format_focal(edits.at("source_focal_mm").as_double(),
                                       edits.at("source_focal_35mm").as_int());
    const std::string a = format_aperture(edits.at("source_aperture").as_double());
    const std::string s = format_shutter(edits.at("source_shutter").as_double());
    const std::string i = format_iso(edits.at("source_iso").as_double());
    std::string out;
    auto push = [&](const std::string &part) {
        if (part.empty()) return;
        if (!out.empty()) out += "  ";
        out += part;
    };
    push(f); push(a); push(s); push(i);
    return out;
}

PlateMode resolve_plate_mode(const std::string &style, const spk::Json &j) {
    if (style == "none" || style.empty()) return PlateMode::Off;
    const std::string raw = j.at("card_mode").as_string();
    const bool is_card = (style == "film_card_white" || style == "film_card_black");
    if (raw == "exif") return PlateMode::Exif;
    if (raw == "film") return PlateMode::Film;
    if (raw == "mix") return PlateMode::Mix;
    if (raw == "off") return is_card ? PlateMode::Film : PlateMode::Off;
    if (!is_card) return PlateMode::Off;

    const std::string logo = j.at("card_logo").as_string();
    const bool has_device = !j.at("card_device").as_string().empty()
        || !j.at("source_model").as_string().empty()
        || !j.at("source_make").as_string().empty()
        || (!logo.empty() && logo != "auto" && logo != "canister");
    return has_device ? PlateMode::Exif : PlateMode::Film;
}

bool resolve_plate_dark(const std::string &style, FilmBorder film, const spk::Json &j) {
    const std::string theme = j.at("card_theme").as_string();
    if (theme == "dark") return true;
    if (theme == "light") return false;
    if (style == "film_card_black") return true;
    if (film != FilmBorder::None && film != FilmBorder::Slide) return true;
    return false;
}
} // namespace

FrameLayout::FrameLayout(uint32_t w, uint32_t h, const spk::Json &j)
    : photo_width(w), photo_height(h), style(j.at("edge_style").as_string()), film(film_style(style)) {
    if (style.empty()) style = "none";
    plate_mode = resolve_plate_mode(style, j);
    plate_dark = resolve_plate_dark(style, film, j);

    if (!identity()) {
        const int short_edge = std::min(w, h), long_edge = std::max(w, h);
        const float amount = std::clamp(float(j.at("edge_amount").as_double(6)), 2.f, 15.f);
        const int margin = std::max(2, int(std::lround(short_edge * amount / 100.f)));
        const bool landscape = w >= h;
        const int card_bar_h = std::max(16, int(std::lround(short_edge * (landscape ? .146f : .152f))));
        left = right = top = bottom = margin;
        if (strip(film)) {
            const int end = std::max(1, int(std::lround(margin * .56)));
            const int rail = int(std::lround(margin * 1.82));
            left = right = w >= h ? end : rail;
            top = bottom = w >= h ? rail : end;
        } else if (film == FilmBorder::Slide) {
            const int pad = std::max(2, int(std::lround(short_edge * (.17f + .019f * amount))));
            // A square mount for ordinary photos. Cap the extra matte for tall/panoramic sources.
            const int balance = std::min(long_edge - short_edge, short_edge * 9 / 10);
            left = right = top = bottom = pad;
            if (w < h) {
                left += balance / 2;
                right += (balance + 1) / 2;
            } else {
                top += balance / 2;
                bottom += (balance + 1) / 2;
            }
        } else if (film == FilmBorder::Medium120) {
            left = right = std::max(1, int(std::lround(margin * .82f)));
            top = bottom = int(std::lround(margin * 1.6f));
        } else if (film == FilmBorder::Sheet) {
            top = int(std::lround(margin * 1.45f));
            bottom = int(std::lround(margin * 1.12f));
        } else if (style == "clean_white") {
            if (has_plate()) bottom = std::max(margin, card_bar_h);
        } else if (style == "instant") {
            bottom = top * 3;
            if (has_plate()) bottom = std::max(bottom, card_bar_h);
        } else if (style == "film_card_white") {
            const int pad = std::max(4, int(std::lround(short_edge * (landscape ? .048f : .050f))));
            left = right = top = pad;
            bottom = std::max(16, int(std::lround(short_edge * (landscape ? .146f : .152f))));
        } else if (style == "film_card_black") {
            if (landscape) {
                const int pad = std::max(4, int(std::lround(short_edge * .038f)));
                const int gap_mid = std::max(4, int(std::lround(short_edge * .036f)));
                const int side_w = std::max(28, int(std::lround(w * .175f)));
                left = top = bottom = pad;
                right = gap_mid + side_w + pad;
            } else {
                const int pad = std::max(4, int(std::lround(short_edge * .046f)));
                left = right = top = pad;
                bottom = std::max(18, int(std::lround(short_edge * .160f)));
            }
        }
        if (film != FilmBorder::None && has_plate()) {
            plate_height = std::max(18, int(std::lround(short_edge * (landscape ? .146f : .152f))));
        }
    }
    width = w + left + right;
    height = h + top + bottom + plate_height;
}

void paint_film_base(Image16 &image, const FrameLayout &f) {
    const int fh = f.film_height();
    const bool slide = f.film == FilmBorder::Slide;
    const bool medium = f.film == FilmBorder::Medium120;
    const bool translucent = f.film == FilmBorder::Silver135;
    const float short_edge = std::min(f.photo_width, f.photo_height);
    const float pad = std::min({f.left, f.right, f.top, f.bottom});
    const float bevel = std::max(1.f, .19f * pad);
    const float gate_radius = short_edge * (slide ? .016f : .009f);
    const float corner_radius = std::max(.5f, pad * (slide ? .23f : .13f));
    const float rim = slide ? bevel : std::max(1.f, short_edge * .002f);
    const float half_w = .5f * f.photo_width, half_h = .5f * f.photo_height;
    const float outer_w = image.width * .5f, outer_h = fh * .5f;
    const Color color = slide ? Color{.896f, .879f, .839f}
        : translucent ? Color{.125f, .142f, .167f}
        : f.film == FilmBorder::Warm135 ? Color{.143f, .088f, .064f}
        : f.film == FilmBorder::Black135 ? Color{.077f, .068f, .061f}
        : Color{.061f, .059f, .065f};

    each_rebate_pixel(image, f, int(std::ceil(gate_radius + rim + 2)),
                      [&](uint16_t *p, int x, int y) {
        const float u = x + .5f - f.left - half_w, v = y + .5f - f.top - half_h;
        const bool inside = x >= f.left && x < f.left + f.photo_width
                         && y >= f.top && y < f.top + f.photo_height;
        const float gate = rounded_box(u, v, half_w, half_h, gate_radius);
        if (inside && gate < -rim) return;

        const float ax = x + .5f - outer_w, ay = y + .5f - outer_h;
        const float edge = rounded_box(ax, ay, outer_w, outer_h, corner_radius);
        const float mottling = grain(x, y) * (slide ? .027f : .022f);
        const float face = -.012f * ax / outer_w - .015f * ay / outer_h;
        float sheen = 0.f;
        if (slide) {
            const float rim_w = std::max(1.f, pad * .048f);
            const float lip = std::max(1.f, pad * .27f);
            const float groove = unit(1.f - std::abs(-edge - lip) / rim_w);
            const float highlight = unit(1.f - std::abs(-edge - lip - 1.4f * rim_w) / rim_w);
            sheen = -.056f * groove + .028f * highlight;
        } else {
            sheen = .059f * unit(1.f + edge / std::max(1.f, .11f * pad));
        }
        Color base = color;
        for (float &c : base) c += face + mottling + sheen;

        const float shade = unit(1.f - std::abs(gate) / rim);
        if (slide && !inside && gate < bevel) {
            // Recessed window bevel. The lower and right faces catch the light.
            const float facing = std::abs(u) / half_w > std::abs(v) / half_h ? u / half_w : v / half_h;
            for (float &c : base) c += shade * (.08f * facing - .25f * shade);
        }
        if (inside) {
            const float cover = unit(.5f + gate);
            if (cover > 0.f) tint(p, base, cover);
            if (shade > 0.f)
                tint(p, Color{.018f, .016f, .016f}, shade * (slide ? .36f : .24f));
        } else {
            tint(p, base, 1.f);
            const float opacity = translucent ? .76f + .06f * (x / float(image.width)) : 1.f;
            p[3] = channel(opacity * unit(.5f - edge));
        }
    });

    if (medium) {
        // A camera gate exposes two small wedges of the emulsion beside the rectangular image.
        // Continue the leftmost photo pixels into the wedges; the strip itself has no holes.
        const float depth = .34f * f.left;
        const float half = std::max(1.f, short_edge * .010f);
        const BorderPainter p(image, int(image.width), fh);
        for (float row : {.145f, .205f}) {
            const float cy = f.top + f.photo_height * row;
            p.sample(f.left - depth - 1.f, cy - half - 1.f, f.left, cy + half + 1.f,
                     [&](uint16_t *target, float x, float y) {
                const float d = depth * unit(1.f - std::abs(y - cy) / half);
                const float coverage = unit(x - f.left + d + .5f);
                const auto *from = pixel(image, f.left, int(y));
                for (int k = 0; k < 3; ++k)
                    target[k] = uint16_t(std::lround(std::lerp(float(target[k]), float(from[k]), coverage)));
            });
        }
    }
}

void finish_film_border(Image16 &image, const FrameLayout &f, const spk::Json &edits,
                        bool transparent) {
    std::string label = edits.at("film_label").as_string().substr(0, 40);
    if (label.empty()) label = "SPEKTRA";
    const std::string number = std::to_string(std::clamp(edits.at("edge_frame_number").as_int(36), 0, 99));
    const BorderPainter p(image, int(image.width), f.film_height());
    if (strip(f.film)) decorate_strip(image, f, label, number);
    else if (f.film == FilmBorder::Slide) decorate_slide(p, f, number);
    else if (f.film == FilmBorder::Medium120) decorate_medium(p, f, label, number);
    else if (f.film == FilmBorder::Sheet) decorate_sheet(p, f, label, number);

    image.has_alpha = transparent;
    if (!transparent) {
        each_rebate_pixel(image, f, 0, [](uint16_t *p, int, int) {
            if (p[3] == 65535) return;
            tint(p, backing, 1.f - p[3] / 65535.f);
            p[3] = 65535;
        });
    }
}

namespace {
struct FilmCardSpec {
    const char *stock_id;
    const char *brand;
    const char *model;
    const char *full;
    const char *sub;
    const char *iso;
    const char *type;
    const char *proc;
};

constexpr FilmCardSpec kFilmCardSpecs[] = {
    {"fujifilm_c200",                "FUJIFILM",  "C200",          "FUJIFILM C200",          "COLOR NEGATIVE / 35MM",  "200",  "NEGATIVE", "C-41"},
    {"fujifilm_pro_400h",            "FUJIFILM",  "PRO 400H",      "FUJIFILM PRO 400H",      "COLOR NEGATIVE / 35MM",  "400",  "NEGATIVE", "C-41"},
    {"fujifilm_xtra_400",            "FUJIFILM",  "X-TRA 400",     "FUJIFILM X-TRA 400",     "COLOR NEGATIVE / 35MM",  "400",  "NEGATIVE", "C-41"},
    {"kodak_ektar_100",              "KODAK",     "EKTAR 100",     "KODAK EKTAR 100",        "COLOR NEGATIVE / 35MM",  "100",  "NEGATIVE", "C-41"},
    {"kodak_gold_200",               "KODAK",     "GOLD 200",      "KODAK GOLD 200",         "COLOR NEGATIVE / 35MM",  "200",  "NEGATIVE", "C-41"},
    {"kodak_portra_160",             "KODAK",     "PORTRA 160",    "KODAK PORTRA 160",       "COLOR NEGATIVE / 35MM",  "160",  "NEGATIVE", "C-41"},
    {"kodak_portra_400",             "KODAK",     "PORTRA 400",    "KODAK PORTRA 400",       "COLOR NEGATIVE / 35MM",  "400",  "NEGATIVE", "C-41"},
    {"kodak_portra_800",             "KODAK",     "PORTRA 800",    "KODAK PORTRA 800",       "COLOR NEGATIVE / 35MM",  "800",  "NEGATIVE", "C-41"},
    {"kodak_portra_800_push1",       "KODAK",     "PORTRA 800 +1", "KODAK PORTRA 800 +1",    "PUSH +1 / COLOR NEGATIVE","1600","PUSH +1",  "C-41"},
    {"kodak_portra_800_push2",       "KODAK",     "PORTRA 800 +2", "KODAK PORTRA 800 +2",    "PUSH +2 / COLOR NEGATIVE","3200","PUSH +2",  "C-41"},
    {"kodak_ultramax_400",           "KODAK",     "ULTRAMAX 400",  "KODAK ULTRAMAX 400",     "COLOR NEGATIVE / 35MM",  "400",  "NEGATIVE", "C-41"},
    {"fujifilm_provia_100f",         "FUJIFILM",  "PROVIA 100F",   "FUJIFILM PROVIA 100F",   "COLOR REVERSAL / E-6",   "100",  "SLIDE",    "E-6"},
    {"fujifilm_velvia_100",          "FUJIFILM",  "VELVIA 100",    "FUJIFILM VELVIA 100",    "COLOR REVERSAL / E-6",   "100",  "SLIDE",    "E-6"},
    {"kodak_ektachrome_100",         "KODAK",     "EKTACHROME 100","KODAK EKTACHROME 100",   "COLOR REVERSAL / E-6",   "100",  "SLIDE",    "E-6"},
    {"kodak_kodachrome_64",          "KODAK",     "KODACHROME 64", "KODAK KODACHROME 64",    "COLOR REVERSAL / K-14",  "64",   "SLIDE",    "K-14"},
    {"cinestill_800t",               "CINESTILL", "800T",          "CINESTILL 800T",         "MOTION PICTURE / ECN-2", "800",  "TUNGSTEN", "ECN-2"},
    {"kodak_verita_200d",            "KODAK",     "VERITA 200D",   "KODAK VERITA 200D",      "MOTION PICTURE / ECN-2", "200",  "DAYLIGHT", "ECN-2"},
    {"kodak_vision3_50d",            "KODAK",     "VISION3 50D",   "KODAK VISION3 50D",      "MOTION PICTURE / ECN-2", "50",   "DAYLIGHT", "ECN-2"},
    {"kodak_vision3_200t",           "KODAK",     "VISION3 200T",  "KODAK VISION3 200T",     "MOTION PICTURE / ECN-2", "200",  "TUNGSTEN", "ECN-2"},
    {"kodak_vision3_250d",           "KODAK",     "VISION3 250D",  "KODAK VISION3 250D",     "MOTION PICTURE / ECN-2", "250",  "DAYLIGHT", "ECN-2"},
    {"kodak_vision3_500t",           "KODAK",     "VISION3 500T",  "KODAK VISION3 500T",     "MOTION PICTURE / ECN-2", "500",  "TUNGSTEN", "ECN-2"},
    {"fujifilm_neopan_acros_100_ii", "FUJIFILM",  "ACROS II",      "FUJIFILM ACROS II",      "BLACK & WHITE / SILVER", "100",  "B&W",      "SILVER"},
    {"ilford_hp5_plus_400",          "ILFORD",    "HP5 PLUS 400",  "ILFORD HP5 PLUS 400",    "BLACK & WHITE / SILVER", "400",  "B&W",      "SILVER"},
    {"kodak_tmax_100",               "KODAK",     "T-MAX 100",     "KODAK T-MAX 100",        "BLACK & WHITE / SILVER", "100",  "B&W",      "SILVER"},
    {"kodak_tri_x_400",              "KODAK",     "TRI-X 400",     "KODAK TRI-X 400",        "BLACK & WHITE / SILVER", "400",  "B&W",      "SILVER"},
};

const FilmCardSpec &film_card_spec(std::string_view stock_id) {
    for (const auto &spec : kFilmCardSpecs)
        if (stock_id == spec.stock_id) return spec;
    return kFilmCardSpecs[0];
}

struct RgbaAsset {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

struct CardAssetCache {
    std::mutex mutex;
    std::string loaded_dir;
    std::vector<uint8_t> font_bytes;
    stbtt_fontinfo font{};
    bool font_ready = false;
    std::vector<uint8_t> cjk_bytes;
    stbtt_fontinfo cjk_font{};
    bool cjk_ready = false;
    std::unordered_map<std::string, RgbaAsset> canisters;
    std::unordered_map<std::string, RgbaAsset> brands;

    static bool load_font_file(const std::filesystem::path &path,
                               std::vector<uint8_t> &bytes,
                               stbtt_fontinfo &info) {
        std::ifstream input(path, std::ios::binary);
        if (!input) return false;
        bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        return !bytes.empty() && stbtt_InitFont(&info, bytes.data(), 0) != 0;
    }

    void ensure_fonts(const std::string &resources) {
        if (resources.empty()) return;
        if (loaded_dir != resources) {
            canisters.clear();
            brands.clear();
            font_bytes.clear();
            font_ready = false;
            cjk_bytes.clear();
            cjk_ready = false;
            loaded_dir = resources;
        }
        const auto res_path = std::filesystem::path(resources);
        if (!font_ready) {
            font_ready = load_font_file(res_path / "canisters" / "inter_card.ttf", font_bytes, font);
        }
        if (!cjk_ready) {
            // Noto Sans SC is staged outside EngineResources' verified directory so its .ready
            // fingerprint remains untouched. Also allow canisters/noto_card.ttf for standalone tests.
            const auto sibling = res_path.parent_path() / "card_fonts" / "noto_card.ttf";
            const auto local = res_path / "canisters" / "noto_card.ttf";
            if (std::filesystem::is_regular_file(sibling))
                cjk_ready = load_font_file(sibling, cjk_bytes, cjk_font);
            else if (std::filesystem::is_regular_file(local))
                cjk_ready = load_font_file(local, cjk_bytes, cjk_font);
        }
    }

    const RgbaAsset *load_png_cached(std::unordered_map<std::string, RgbaAsset> &pool,
                                     size_t max_entries,
                                     const std::string &key,
                                     const std::filesystem::path &path) {
        auto it = pool.find(key);
        if (it != pool.end())
            return it->second.rgba.empty() ? nullptr : &it->second;
        if (pool.size() >= max_entries) pool.clear();
        RgbaAsset entry;
        int w = 0, h = 0, ch = 0;
        if (unsigned char *raw = stbi_load(path.string().c_str(), &w, &h, &ch, 4)) {
            if (w > 0 && h > 0) {
                entry.width = w;
                entry.height = h;
                entry.rgba.assign(raw, raw + size_t(w) * h * 4);
            }
            stbi_image_free(raw);
        }
        auto [inserted, _] = pool.emplace(key, std::move(entry));
        return inserted->second.rgba.empty() ? nullptr : &inserted->second;
    }

    const RgbaAsset *canister(const std::string &resources, const std::string &stock_id) {
        if (resources.empty()) return nullptr;
        ensure_fonts(resources);
        return load_png_cached(
            canisters, 12, stock_id,
            std::filesystem::path(resources) / "canisters" / (stock_id + ".png"));
    }

    const RgbaAsset *brand_logo(const std::string &resources, const std::string &brand_id, bool dark_bg) {
        if (resources.empty() || brand_id.empty()) return nullptr;
        ensure_fonts(resources);
        const std::string key = brand_id + (dark_bg ? "_dark" : "_light");
        return load_png_cached(
            brands, 32, key,
            std::filesystem::path(resources) / "canisters" / "brands" / (key + ".png"));
    }
};

CardAssetCache &card_cache() {
    static CardAssetCache cache;
    return cache;
}

std::string resolve_card_date(const spk::Json &edits) {
    if (edits.has("card_date")) {
        return edits.at("card_date").as_string().substr(0, 24);
    }
    const std::string dt = edits.at("source_datetime").as_string();
    // EXIF format "YYYY:MM:DD HH:MM:SS" -> "YYYY.MM.DD"
    if (dt.size() >= 10 && dt[4] == ':' && dt[7] == ':') {
        std::string date = dt.substr(0, 10);
        date[4] = '.';
        date[7] = '.';
        return date;
    }
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
#if defined(_WIN32)
    localtime_s(&tm_now, &now);
#else
    localtime_r(&now, &tm_now);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d.%02d.%02d",
                  tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
    return buf;
}

void draw_hairline_rect(Image16 &im, int x0, int y0, int x1, int y1, const Color &col, float alpha) {
    auto put = [&](int x, int y) {
        if (x >= 0 && x < int(im.width) && y >= 0 && y < int(im.height))
            tint(pixel(im, x, y), col, alpha);
    };
    for (int x = x0; x <= x1; ++x) { put(x, y0); put(x, y1); }
    for (int y = y0 + 1; y < y1; ++y) { put(x0, y); put(x1, y); }
}

void draw_filled_circle(Image16 &im, float cx, float cy, float r, const Color &col, float alpha) {
    const int x0 = std::max(0, int(std::floor(cx - r - 1)));
    const int x1 = std::min(int(im.width) - 1, int(std::ceil(cx + r + 1)));
    const int y0 = std::max(0, int(std::floor(cy - r - 1)));
    const int y1 = std::min(int(im.height) - 1, int(std::ceil(cy + r + 1)));
    for (int y = y0; y <= y1; ++y) {
        const float dy = y + .5f - cy;
        for (int x = x0; x <= x1; ++x) {
            const float dx = x + .5f - cx;
            const float d = std::sqrt(dx * dx + dy * dy) - r;
            const float cov = unit(.5f - d);
            if (cov > 0.f) tint(pixel(im, x, y), col, alpha * cov);
        }
    }
}

void draw_line_seg(Image16 &im, int x0, int y0, int x1, int y1, const Color &col, float alpha) {
    if (x0 == x1) {
        if (x0 < 0 || x0 >= int(im.width)) return;
        for (int y = std::max(0, std::min(y0, y1)); y <= std::min(int(im.height) - 1, std::max(y0, y1)); ++y)
            tint(pixel(im, x0, y), col, alpha);
    } else if (y0 == y1) {
        if (y0 < 0 || y0 >= int(im.height)) return;
        for (int x = std::max(0, std::min(x0, x1)); x <= std::min(int(im.width) - 1, std::max(x0, x1)); ++x)
            tint(pixel(im, x, y0), col, alpha);
    }
}

void fill_solid_rect(Image16 &im, int x0, int y0, int x1, int y1, const Color &col) {
    const int lx0 = std::max(0, x0), ly0 = std::max(0, y0);
    const int lx1 = std::min(int(im.width), x1), ly1 = std::min(int(im.height), y1);
    const uint16_t q[4] = {channel(col[0]), channel(col[1]), channel(col[2]), 65535};
    for (int y = ly0; y < ly1; ++y) {
        for (int x = lx0; x < lx1; ++x) {
            auto *p = pixel(im, x, y);
            p[0] = q[0]; p[1] = q[1]; p[2] = q[2]; p[3] = 65535;
        }
    }
}

int blit_rgba_asset(Image16 &im, const RgbaAsset *asset, int x, int y, int target_w, int target_h,
                    bool contact_shadow, bool dark_bg) {
    if (!asset || asset->width <= 0 || asset->height <= 0 || target_w <= 0 || target_h <= 0)
        return 0;

    if (contact_shadow) {
        const float scx = x + target_w * .5f;
        const float scy = y + target_h * .97f;
        const float srx = std::max(2.f, target_w * .56f);
        const float sry = std::max(1.5f, target_h * .085f);
        const float max_sh = dark_bg ? .48f : .22f;
        const int sx0 = std::max(0, int(std::floor(scx - srx * 1.6f)));
        const int sx1 = std::min(int(im.width) - 1, int(std::ceil(scx + srx * 1.6f)));
        const int sy0 = std::max(0, int(std::floor(scy - sry * 1.8f)));
        const int sy1 = std::min(int(im.height) - 1, int(std::ceil(scy + sry * 1.8f)));
        for (int yy = sy0; yy <= sy1; ++yy) {
            const float ny = (yy + .5f - scy) / sry;
            for (int xx = sx0; xx <= sx1; ++xx) {
                const float nx = (xx + .5f - scx) / srx;
                const float r2 = nx * nx + ny * ny;
                if (r2 > 3.2f) continue;
                const float sh = max_sh * std::exp(-1.55f * r2);
                if (sh > .003f) tint(pixel(im, xx, yy), Color{0.f, 0.f, 0.f}, sh);
            }
        }
    }

    const float scale_x = float(asset->width) / float(target_w);
    const float scale_y = float(asset->height) / float(target_h);
    const bool box = scale_x >= 1.5f && scale_y >= 1.5f;
    const int dst_x0 = std::max(0, x), dst_x1 = std::min(int(im.width), x + target_w);
    const int dst_y0 = std::max(0, y), dst_y1 = std::min(int(im.height), y + target_h);
    for (int yy = dst_y0; yy < dst_y1; ++yy) {
        const float fy = (yy - y + .5f) * scale_y;
        for (int xx = dst_x0; xx < dst_x1; ++xx) {
            const float fx = (xx - x + .5f) * scale_x;
            float r = 0, g = 0, b = 0, a = 0;
            if (box) {
                const int ix0 = std::clamp(int(std::floor(fx - scale_x * .5f)), 0, asset->width - 1);
                const int ix1 = std::clamp(int(std::ceil(fx + scale_x * .5f)), ix0 + 1, asset->width);
                const int iy0 = std::clamp(int(std::floor(fy - scale_y * .5f)), 0, asset->height - 1);
                const int iy1 = std::clamp(int(std::ceil(fy + scale_y * .5f)), iy0 + 1, asset->height);
                float weight_sum = 0, rgb_w = 0;
                for (int sy = iy0; sy < iy1; ++sy) {
                    const uint8_t *row = &asset->rgba[size_t(sy) * asset->width * 4];
                    for (int sx = ix0; sx < ix1; ++sx) {
                        const uint8_t *s = row + size_t(sx) * 4;
                        const float sa = s[3] * (1.f / 255.f);
                        r += s[0] * (1.f / 255.f) * sa;
                        g += s[1] * (1.f / 255.f) * sa;
                        b += s[2] * (1.f / 255.f) * sa;
                        a += sa;
                        rgb_w += sa;
                        weight_sum += 1.f;
                    }
                }
                if (weight_sum > 0.f) a /= weight_sum;
                if (rgb_w > 1e-6f) { r /= rgb_w; g /= rgb_w; b /= rgb_w; }
            } else {
                const float sx = std::clamp(fx - .5f, 0.f, float(asset->width - 1));
                const float sy = std::clamp(fy - .5f, 0.f, float(asset->height - 1));
                const int x0 = int(sx), y0 = int(sy);
                const int x1 = std::min(x0 + 1, asset->width - 1);
                const int y1 = std::min(y0 + 1, asset->height - 1);
                const float tx = sx - x0, ty = sy - y0;
                const uint8_t *p00 = &asset->rgba[(size_t(y0) * asset->width + x0) * 4];
                const uint8_t *p10 = &asset->rgba[(size_t(y0) * asset->width + x1) * 4];
                const uint8_t *p01 = &asset->rgba[(size_t(y1) * asset->width + x0) * 4];
                const uint8_t *p11 = &asset->rgba[(size_t(y1) * asset->width + x1) * 4];
                const float w00 = (1 - tx) * (1 - ty), w10 = tx * (1 - ty),
                            w01 = (1 - tx) * ty, w11 = tx * ty;
                const float a00 = p00[3] / 255.f, a10 = p10[3] / 255.f,
                            a01 = p01[3] / 255.f, a11 = p11[3] / 255.f;
                a = w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11;
                if (a > 1e-5f) {
                    auto ch_b = [&](int k) {
                        return (w00 * a00 * p00[k] + w10 * a10 * p10[k]
                                + w01 * a01 * p01[k] + w11 * a11 * p11[k]) / (255.f * a);
                    };
                    r = ch_b(0); g = ch_b(1); b = ch_b(2);
                }
            }
            if (a > .003f) tint(pixel(im, xx, yy), Color{r, g, b}, a);
        }
    }
    return target_w;
}

int blit_canister(Image16 &im, const RgbaAsset *can, int x, int y, int target_h, bool dark_bg) {
    if (!can || can->width <= 0 || can->height <= 0 || target_h <= 0) {
        return std::max(1, int(std::lround(target_h * .68f)));
    }
    const int target_w = std::max(1, int(std::lround(double(can->width) * target_h / double(can->height))));
    return blit_rgba_asset(im, can, x, y, target_w, target_h, true, dark_bg);
}

std::pair<int, int> fit_brand_logo_box(const RgbaAsset *logo, float s, float max_w, float max_h) {
    if (!logo || logo->width <= 0 || logo->height <= 0) return {0, 0};
    const double aspect = double(logo->width) / double(logo->height);
    double target_h = aspect < 1.35 ? double(s) * .062 : double(s) * .048;
    if (max_h > 1.f) target_h = std::min(target_h, double(max_h));
    double target_w = target_h * aspect;
    if (max_w > 1.f && target_w > double(max_w)) {
        target_w = double(max_w);
        target_h = target_w / aspect;
    }
    return {std::max(1, int(std::lround(target_w))), std::max(1, int(std::lround(target_h)))};
}

enum class TextAlign { Left, Center, Right };

std::vector<int> decode_utf8(std::string_view s) {
    std::vector<int> cps;
    cps.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c0 = static_cast<unsigned char>(s[i]);
        if (c0 < 0x80) {
            cps.push_back(int(c0));
            ++i;
        } else if ((c0 >> 5) == 0x6 && i + 1 < s.size()) {
            const int cp = ((c0 & 0x1f) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3f);
            cps.push_back(cp);
            i += 2;
        } else if ((c0 >> 4) == 0xe && i + 2 < s.size()) {
            const int cp = ((c0 & 0x0f) << 12)
                | ((static_cast<unsigned char>(s[i + 1]) & 0x3f) << 6)
                | (static_cast<unsigned char>(s[i + 2]) & 0x3f);
            cps.push_back(cp);
            i += 3;
        } else if ((c0 >> 3) == 0x1e && i + 3 < s.size()) {
            const int cp = ((c0 & 0x07) << 18)
                | ((static_cast<unsigned char>(s[i + 1]) & 0x3f) << 12)
                | ((static_cast<unsigned char>(s[i + 2]) & 0x3f) << 6)
                | (static_cast<unsigned char>(s[i + 3]) & 0x3f);
            cps.push_back(cp);
            i += 4;
        } else {
            ++i;
        }
    }
    return cps;
}

struct ResolvedGlyph {
    const stbtt_fontinfo *font = nullptr;
    int glyph = 0;
    float scale = 0.f;
};

ResolvedGlyph resolve_glyph(const stbtt_fontinfo *latin, const stbtt_fontinfo *cjk,
                            float scale_latin, float scale_cjk, int cp) {
    if (latin) {
        const int g = stbtt_FindGlyphIndex(latin, cp);
        if (g > 0) return {latin, g, scale_latin};
    }
    if (cjk) {
        const int g = stbtt_FindGlyphIndex(cjk, cp);
        if (g > 0) return {cjk, g, scale_cjk};
    }
    if (latin) return {latin, 0, scale_latin};
    if (cjk) return {cjk, 0, scale_cjk};
    return {};
}

float measure_utf8_width(const stbtt_fontinfo *latin, const stbtt_fontinfo *cjk,
                         const std::vector<int> &cps, float px_height, float tracking) {
    const float scale_latin = latin ? stbtt_ScaleForPixelHeight(latin, px_height) : 0.f;
    const float scale_cjk = cjk ? stbtt_ScaleForPixelHeight(cjk, px_height * 1.04f) : 0.f;
    float total = 0.f;
    ResolvedGlyph prev{};
    for (size_t i = 0; i < cps.size(); ++i) {
        const int cp = cps[i];
        ResolvedGlyph rg = resolve_glyph(latin, cjk, scale_latin, scale_cjk, cp);
        if (rg.font) {
            int adv = 0, lsb = 0;
            stbtt_GetGlyphHMetrics(rg.font, rg.glyph, &adv, &lsb);
            if (i > 0 && prev.font == rg.font) {
                total += stbtt_GetGlyphKernAdvance(rg.font, prev.glyph, rg.glyph) * rg.scale;
            }
            total += adv * rg.scale;
            if (i + 1 < cps.size()) total += tracking;
        }
        prev = rg;
    }
    return total;
}

float measure_card_text(const stbtt_fontinfo *latin, const stbtt_fontinfo *cjk,
                        std::string_view text, float px_height, float tracking) {
    if (text.empty() || px_height < 2.f) return 0.f;
    if (!latin && !cjk) return .9f * (px_height * .72f) * float(text.size());
    return measure_utf8_width(latin, cjk, decode_utf8(text), px_height, tracking);
}

void draw_card_text(Image16 &im, const stbtt_fontinfo *latin, const stbtt_fontinfo *cjk,
                    std::string_view text, float x, float y, float px_height, float tracking,
                    const Color &col, bool bold, TextAlign align, bool bottom_anchor = false,
                    float max_width = 0.f) {
    if (text.empty() || px_height < 2.f) return;
    if (!latin && !cjk) {
        const BorderPainter p(im, int(im.width), int(im.height));
        const float h = px_height * .72f;
        const float max_w = max_width > 4.f ? max_width : float(im.width);
        const float cy_f = bottom_anchor ? y - h * .5f : y;
        if (align == TextAlign::Center) {
            const float w_est = std::min(max_w, .9f * h * float(text.size()));
            imprint(p, text, x - w_est * .5f, cy_f, h, max_w, col, .95f, false, false);
        } else {
            imprint(p, text, x, cy_f, h, max_w, col, .95f, align == TextAlign::Right, false);
        }
        return;
    }

    const std::vector<int> cps = decode_utf8(text);
    if (cps.empty()) return;

    float h_eff = px_height;
    float total_w = measure_utf8_width(latin, cjk, cps, h_eff, tracking);
    if (max_width > 4.f && total_w > max_width) {
        const float shrink = max_width / total_w;
        h_eff = std::max(6.f, h_eff * shrink);
        tracking *= shrink;
        total_w = measure_utf8_width(latin, cjk, cps, h_eff, tracking);
    }

    const float scale_latin = latin ? stbtt_ScaleForPixelHeight(latin, h_eff) : 0.f;
    const float scale_cjk = cjk ? stbtt_ScaleForPixelHeight(cjk, h_eff * 1.04f) : 0.f;
    const stbtt_fontinfo *metrics_font = latin ? latin : cjk;
    const float metrics_scale = latin ? scale_latin : scale_cjk;
    int hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0;
    stbtt_GetCodepointBitmapBox(metrics_font, 'H', metrics_scale, metrics_scale, &hx0, &hy0, &hx1, &hy1);
    const float cap_h = std::max(h_eff * .68f, float(-hy0));
    const float baseline = bottom_anchor ? y : y + cap_h * .5f;

    float pen_x = x;
    if (align == TextAlign::Center) pen_x -= total_w * .5f;
    else if (align == TextAlign::Right) pen_x -= total_w;

    const float bold_px = bold ? std::clamp(h_eff * .022f, .35f, 3.2f) : 0.f;
    const int pad = std::max(4, int(std::ceil(bold_px)) + 2);
    const float dist_scale = 120.f / float(pad);
    const float threshold = 128.f - bold_px * dist_scale;
    const float aa_span = std::max(2.f, 1.15f * dist_scale);

    ResolvedGlyph prev{};
    for (size_t i = 0; i < cps.size(); ++i) {
        const int cp = cps[i];
        ResolvedGlyph rg = resolve_glyph(latin, cjk, scale_latin, scale_cjk, cp);
        if (!rg.font) continue;
        if (i > 0 && prev.font == rg.font) {
            pen_x += stbtt_GetGlyphKernAdvance(rg.font, prev.glyph, rg.glyph) * rg.scale;
        }
        int adv = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(rg.font, rg.glyph, &adv, &lsb);
        if (cp > 32 && rg.glyph > 0) {
            int gw = 0, gh = 0, gxoff = 0, gyoff = 0;
            if (unsigned char *sdf = stbtt_GetGlyphSDF(
                    rg.font, rg.scale, rg.glyph, pad, 128, dist_scale, &gw, &gh, &gxoff, &gyoff)) {
                const int ox = int(std::lround(pen_x)) + gxoff;
                const int oy = int(std::lround(baseline)) + gyoff;
                for (int gy = 0; gy < gh; ++gy) {
                    const int dy = oy + gy;
                    if (dy < 0 || dy >= int(im.height)) continue;
                    const unsigned char *row = sdf + size_t(gy) * gw;
                    for (int gx = 0; gx < gw; ++gx) {
                        const int dx = ox + gx;
                        if (dx < 0 || dx >= int(im.width)) continue;
                        const float cov = unit((float(row[gx]) - threshold) / aa_span + .5f);
                        if (cov > .004f) tint(pixel(im, dx, dy), col, cov);
                    }
                }
                stbtt_FreeSDF(sdf, nullptr);
            }
        }
        pen_x += adv * rg.scale + (i + 1 < cps.size() ? tracking : 0.f);
        prev = rg;
    }
}
} // namespace

void finish_film_card(Image16 &image, const FrameLayout &f, const spk::Json &edits,
                      const std::string &resources) {
    if (!f.has_plate()) return;

    const std::string stock_id = edits.at("film_stock").as_string();
    const FilmCardSpec &spec = film_card_spec(stock_id);
    const std::string date_str = resolve_card_date(edits);
    const bool landscape = f.photo_width >= f.photo_height;
    const float s = float(std::min(f.photo_width, f.photo_height));

    const std::string source_make = edits.at("source_make").as_string();
    const std::string source_model = edits.at("source_model").as_string();
    const std::string auto_brand = detect_brand_id(source_make, source_model);
    std::string logo_pref = edits.at("card_logo").as_string();
    if (logo_pref.empty() || logo_pref == "auto") {
        logo_pref = (f.plate_mode == PlateMode::Film) ? "canister" : auto_brand;
    }

    const std::string custom_device = trim_ascii(edits.at("card_device").as_string());
    const std::string custom_params = trim_ascii(edits.at("card_params").as_string());
    const bool include_brand_in_title =
        (logo_pref == "canister" || logo_pref == "none" || logo_pref == "spektra");
    const std::string exif_device =
        clean_model_name(source_make, source_model, include_brand_in_title);
    const std::string exif_params = format_exif_params(edits);

    const bool lut_mode = (edits.at("color_mode").as_string() == "lut");
    const bool film_on = !lut_mode && edits.at("film_enabled").as_bool(true);
    const std::string lut_id = edits.at("lut_id").as_string();
    const std::string lut_label = trim_ascii(edits.at("lut_label").as_string());
    const bool lut_active = lut_mode && !lut_id.empty() && lut_id != "none";
    const std::string style_title = lut_active
        ? (!lut_label.empty() ? lut_label : lut_id)
        : (film_on ? std::string(spec.full) : std::string("DIGITAL ORIGINAL"));
    const std::string style_sub = lut_active
        ? std::string("3D LUT  /  COLOR GRADE")
        : (film_on ? std::string(spec.sub) : std::string("ORIGINAL  /  DIRECT EDIT"));
    const std::string style_brand = lut_active
        ? std::string("3D LUT")
        : (film_on ? std::string(spec.brand) : std::string("DIGITAL"));
    const std::string style_model = lut_active
        ? style_title
        : (film_on ? std::string(spec.model) : std::string("ORIGINAL"));

    std::string left_title;
    std::string left_subtitle;
    if (f.plate_mode == PlateMode::Film) {
        left_title = style_title;
        left_subtitle = style_sub;
    } else if (f.plate_mode == PlateMode::Mix) {
        left_title = !custom_device.empty() ? custom_device
            : (!exif_device.empty() ? exif_device
               : (logo_pref != "canister" && logo_pref != "none"
                  ? format_brand_display(logo_pref, source_make)
                  : style_title));
        const std::string base_p = !custom_params.empty() ? custom_params : exif_params;
        left_subtitle = !base_p.empty() ? (base_p + "  ·  " + style_title) : style_title;
    } else {
        // PlateMode::Exif
        left_title = !custom_device.empty() ? custom_device
            : (!exif_device.empty() ? exif_device
               : (logo_pref != "canister" && logo_pref != "none"
                  ? format_brand_display(logo_pref, source_make)
                  : style_title));
        left_subtitle = !custom_params.empty() ? custom_params
            : (!exif_params.empty() ? exif_params : style_title);
    }

    const bool has_custom_brand_text = edits.has("card_brand_text");
    const std::string right_bottom = has_custom_brand_text
        ? edits.at("card_brand_text").as_string()
        : "SPEKTRALENS";

    auto &cache = card_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.ensure_fonts(resources);
    const stbtt_fontinfo *latin = cache.font_ready ? &cache.font : nullptr;
    const stbtt_fontinfo *cjk = cache.cjk_ready ? &cache.cjk_font : nullptr;

    const RgbaAsset *can = nullptr;
    const RgbaAsset *brand = nullptr;
    if (logo_pref == "canister") {
        can = cache.canister(resources, spec.stock_id);
    } else if (logo_pref != "none") {
        brand = cache.brand_logo(resources, logo_pref, f.plate_dark);
    }

    const Color plate_bg = f.plate_dark
        ? Color{15.f / 255.f, 15.f / 255.f, 18.f / 255.f}
        : Color{248.f / 255.f, 247.f / 255.f, 244.f / 255.f};
    const Color line = f.plate_dark
        ? Color{44.f / 255.f, 44.f / 255.f, 52.f / 255.f}
        : Color{228.f / 255.f, 226.f / 255.f, 220.f / 255.f};
    const Color ink = f.plate_dark
        ? Color{244.f / 255.f, 244.f / 255.f, 248.f / 255.f}
        : Color{22.f / 255.f, 22.f / 255.f, 26.f / 255.f};
    const Color muted = f.plate_dark
        ? Color{162.f / 255.f, 166.f / 255.f, 178.f / 255.f}
        : Color{98.f / 255.f, 98.f / 255.f, 106.f / 255.f};
    const Color dim = f.plate_dark
        ? Color{122.f / 255.f, 126.f / 255.f, 138.f / 255.f}
        : Color{146.f / 255.f, 144.f / 255.f, 138.f / 255.f};
    const Color acc = {240.f / 255.f, 82.f / 255.f, 61.f / 255.f};

    const bool sidebar = (f.style == "film_card_black" && landscape);
    if (sidebar) {
        draw_hairline_rect(image, f.left - 1, f.top - 1,
                           f.left + f.photo_width, f.top + f.photo_height, line, 1.f);

        const int pad = f.left;
        const int gap_mid = std::max(4, int(std::lround(s * .036f)));
        const int sx = f.left + f.photo_width + gap_mid;
        const int side_w = std::max(20, int(image.width) - pad - sx);
        const int div_x = f.left + f.photo_width + gap_mid / 2;
        draw_line_seg(image, div_x, f.top, div_x, f.top + f.photo_height, line, 1.f);

        // Top archive/EXIF badge
        const float dot_r = std::max(1.5f, s * .0045f);
        draw_filled_circle(image, sx + dot_r, f.top + s * .010f, dot_r, acc, 1.f);
        const char *badge_label = f.plate_mode == PlateMode::Film ? "ARCHIVE" : "EXIF";
        draw_card_text(image, latin, cjk, badge_label, sx + dot_r * 2.f + s * .010f,
                       f.top + s * .010f, s * .0165f, s * .0020f, muted, false,
                       TextAlign::Left);

        int logo_bottom = f.top + int(std::lround(f.photo_height * .115f));
        const float cx = sx + side_w * .5f;
        if (logo_pref == "canister") {
            const int can_h = std::max(14, int(std::lround(f.photo_height * .195f)));
            const int est_w = can && can->height > 0
                ? std::max(1, int(std::lround(double(can->width) * can_h / double(can->height))))
                : int(std::lround(can_h * .68f));
            const int can_x = sx + (side_w - est_w) / 2;
            const int can_y = logo_bottom;
            blit_canister(image, can, can_x, can_y, can_h, f.plate_dark);
            logo_bottom = can_y + can_h;
        } else if (brand) {
            auto [bw, bh] = fit_brand_logo_box(brand, s, float(side_w) * .72f, float(f.photo_height) * .14f);
            const int bx = sx + (side_w - bw) / 2;
            const int by = logo_bottom + int(std::lround(f.photo_height * .025f));
            blit_rgba_asset(image, brand, bx, by, bw, bh, false, f.plate_dark);
            logo_bottom = by + bh;
        }

        const float ny = float(logo_bottom) + f.photo_height * .050f;
        float ny_after = ny;
        if (f.plate_mode == PlateMode::Film) {
            draw_card_text(image, latin, cjk, style_brand, cx, ny,
                           s * .0165f, s * .0022f, muted, false, TextAlign::Center, false,
                           float(side_w));
            draw_card_text(image, latin, cjk, style_model, cx, ny + s * .032f,
                           s * .030f, s * .0010f, ink, true, TextAlign::Center, false,
                           float(side_w - 4));
            ny_after = ny + s * .072f;
        } else {
            const std::string sub_top = format_brand_display(
                logo_pref == "canister" || logo_pref == "none" ? auto_brand : logo_pref, source_make);
            draw_card_text(image, latin, cjk, sub_top, cx, ny,
                           s * .0165f, s * .0022f, muted, false, TextAlign::Center, false,
                           float(side_w));
            draw_card_text(image, latin, cjk, left_title, cx, ny + s * .032f,
                           s * .027f, s * .0010f, ink, true, TextAlign::Center, false,
                           float(side_w - 4));
            ny_after = ny + s * .072f;
        }

        const int div_y = int(std::lround(ny_after));
        draw_line_seg(image, sx, div_y, sx + side_w, div_y, line, 1.f);

        std::vector<std::pair<std::string, std::string>> rows;
        if (f.plate_mode == PlateMode::Film) {
            if (lut_active) {
                rows = {{"MODE", "3D LUT"}, {"STRENGTH", std::to_string(int(std::lround(edits.at("lut_strength").as_double(100)))) + "%"}};
            } else if (!film_on) {
                rows = {{"MODE", "DIGITAL"}, {"SOURCE", "ORIGINAL"}};
            } else {
                rows = {{"ISO", spec.iso}, {"TYPE", spec.type}, {"PROC", spec.proc}};
            }
        } else if (!custom_params.empty()) {
            rows = {{"EXIF", custom_params}};
            if (f.plate_mode == PlateMode::Mix) rows.push_back({lut_active ? "LUT" : "FILM", style_model});
        } else {
            const std::string fl = format_focal(edits.at("source_focal_mm").as_double(),
                                                edits.at("source_focal_35mm").as_int());
            const std::string ap = format_aperture(edits.at("source_aperture").as_double());
            const std::string sh = format_shutter(edits.at("source_shutter").as_double());
            const std::string is = format_iso(edits.at("source_iso").as_double());
            if (!fl.empty()) rows.push_back({"FOCAL", fl});
            if (!ap.empty()) rows.push_back({"APERTURE", ap});
            if (!sh.empty()) rows.push_back({"SHUTTER", sh});
            if (!is.empty()) rows.push_back({"ISO", is});
            if (rows.empty()) rows = {{lut_active ? "LUT" : "FILM", style_model}, {"ISO", spec.iso}, {"PROC", spec.proc}};
            else if (f.plate_mode == PlateMode::Mix && rows.size() < 4)
                rows.push_back({lut_active ? "LUT" : "FILM", style_model});
        }

        float ry = float(div_y) + s * .040f;
        const float row_step = s * (rows.size() >= 4 ? .042f : .048f);
        for (const auto &[k, v] : rows) {
            draw_card_text(image, latin, cjk, k, float(sx), ry,
                           s * .0150f, s * .0010f, dim, false, TextAlign::Left);
            draw_card_text(image, latin, cjk, v, float(sx + side_w), ry,
                           s * .0195f, s * .0005f, ink, false, TextAlign::Right, false,
                           float(side_w) * .64f);
            ry += row_step;
        }

        const int by = f.top + f.photo_height - 2;
        draw_line_seg(image, sx, by - int(std::lround(s * .068f)),
                      sx + side_w, by - int(std::lround(s * .068f)), line, 1.f);
        draw_card_text(image, latin, cjk, f.plate_mode == PlateMode::Film ? "GENERATED" : "CAPTURED",
                       float(sx), by - s * .038f,
                       s * .015f, s * .0012f, dim, false, TextAlign::Left);
        draw_card_text(image, latin, cjk, date_str, float(sx), float(by - 2),
                       s * .0210f, s * .0008f, ink, false, TextAlign::Left, true,
                       float(side_w) * .76f);
        if (!right_bottom.empty()) {
            const std::string side_sig = has_custom_brand_text ? right_bottom : "SL";
            draw_card_text(image, latin, cjk, side_sig, float(sx + side_w), float(by - 2),
                           s * .0155f, s * .0008f, acc, true, TextAlign::Right, true,
                           float(side_w) * .42f);
        }
        image.has_alpha = false;
        return;
    }

    // Horizontal Bottom Plate (film_card_white, film_card_black portrait, clean_white, instant, and film strips)
    const int plate_y0 = f.film != FilmBorder::None
        ? f.film_height()
        : (f.top + f.photo_height);
    const int plate_h = int(image.height) - plate_y0;
    if (plate_h <= 4) return;

    if (f.film != FilmBorder::None) {
        fill_solid_rect(image, 0, plate_y0, int(image.width), int(image.height), plate_bg);
        draw_line_seg(image, 0, plate_y0, int(image.width) - 1, plate_y0, line, 1.f);
    } else if (!f.film_card() && f.plate_dark) {
        fill_solid_rect(image, 0, plate_y0, int(image.width), int(image.height), plate_bg);
        draw_line_seg(image, f.left, plate_y0, f.left + f.photo_width - 1, plate_y0, line, 1.f);
    } else if (f.style == "film_card_white" || (f.style == "clean_white" && !f.plate_dark)) {
        draw_hairline_rect(image, f.left - 1, f.top - 1,
                           f.left + f.photo_width, f.top + f.photo_height, line, 1.f);
    } else if (f.style == "film_card_black") {
        draw_hairline_rect(image, f.left - 1, f.top - 1,
                           f.left + f.photo_width, f.top + f.photo_height, line, 1.f);
    }

    if (f.plate_dark) {
        const int tick_y = int(image.height) - std::max(3, int(std::lround(s * .014f)));
        const Color tick_col = {54 / 255.f, 54 / 255.f, 64 / 255.f};
        for (int i = 0; i <= 20; ++i) {
            const int tx_i = f.left + int(std::lround(double(f.photo_width) * i / 20.0));
            const int th_i = std::max(2, int(std::lround(s * (i % 5 == 0 ? .007f : .0035f))));
            draw_line_seg(image, tx_i, tick_y, tx_i, tick_y - th_i, tick_col, 1.f);
        }
    }

    const int pad_x = std::max(f.left, int(std::lround(s * .046f)));
    const int cy = plate_y0 + plate_h / 2 - (f.plate_dark ? std::max(2, int(std::lround(s * .004f))) : 0);
    const int max_plate_w = std::max(40, int(image.width) - 2 * pad_x);

    int logo_w = 0;
    if (logo_pref == "canister") {
        const int can_h = std::max(10, std::min(plate_h - 6, int(std::lround(s * .078f))));
        logo_w = blit_canister(image, can, pad_x, cy - can_h / 2, can_h, f.plate_dark);
    } else if (brand) {
        auto [bw, bh] = fit_brand_logo_box(brand, s, float(max_plate_w) * .18f, float(plate_h) * .56f);
        logo_w = blit_rgba_asset(image, brand, pad_x, cy - bh / 2, bw, bh, false, f.plate_dark);
    }

    const float tx = float(pad_x + logo_w) + (logo_w > 0 ? s * .024f : 0.f);
    const float rx = float(int(image.width) - pad_x);
    const float gap = s * .0155f;

    const float date_sz = s * (landscape ? .023f : .022f);
    const float sig_sz = s * (landscape ? .016f : .0155f);
    const float max_right_w = float(max_plate_w) * .34f;
    const float w_r1 = std::min(max_right_w, measure_card_text(latin, cjk, date_str, date_sz, s * .0010f));
    const float w_r2 = std::min(max_right_w, measure_card_text(latin, cjk, right_bottom, sig_sz, s * .0020f));
    const float used_right_w = std::max(w_r1, w_r2);
    const float max_left_w = std::max(24.f, rx - used_right_w - tx - s * .026f);

    const bool show_dot = f.plate_dark && (logo_pref == "canister" || logo_pref == "none");
    const float dot_r = show_dot ? std::max(1.5f, s * .0042f) : 0.f;
    const float title_x = show_dot ? (tx + dot_r * 2.f + s * .009f) : tx;
    const float title_y = left_subtitle.empty() ? float(cy) : (cy - gap);
    if (show_dot) {
        draw_filled_circle(image, tx + dot_r, title_y, dot_r, acc, 1.f);
    }
    draw_card_text(image, latin, cjk, left_title, title_x, title_y,
                   s * (landscape ? .033f : .032f), s * .0014f, ink, true,
                   TextAlign::Left, false, max_left_w - (title_x - tx));
    if (!left_subtitle.empty()) {
        draw_card_text(image, latin, cjk, left_subtitle, tx, cy + gap + s * .002f,
                       s * (landscape ? .0195f : .0185f), s * .0009f, muted, false,
                       TextAlign::Left, false, max_left_w);
    }

    const float right_y1 = right_bottom.empty() ? float(cy) : (cy - gap);
    draw_card_text(image, latin, cjk, date_str, rx, right_y1,
                   date_sz, s * .0010f, ink, false, TextAlign::Right, false, max_right_w);
    if (!right_bottom.empty()) {
        draw_card_text(image, latin, cjk, right_bottom, rx, cy + gap + s * .002f,
                       sig_sz, s * .0020f, dim, false, TextAlign::Right, false, max_right_w);
    }

    if (f.film == FilmBorder::None) {
        image.has_alpha = false;
    }
}
} // namespace mobile
