// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
#include "edit_pipeline.hpp"
#include "engine_boot.hpp"
#include "output.hpp"
#include "raw_adapter.hpp"
#include "spektrafilm/spk_engine.h"
#include <algorithm>
#include <chrono>
#include <android/bitmap.h>
#include <cmath>
#include <cstdint>
#include <jni.h>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::mutex g_resources_mutex;
std::string g_resources;
void remember_resources(const std::string &path) {
    std::lock_guard<std::mutex> lock(g_resources_mutex);
    g_resources = path;
}
std::string last_resources() {
    std::lock_guard<std::mutex> lock(g_resources_mutex);
    return g_resources;
}
struct Context {
    spk_engine *engine = nullptr;
    spk_session *session = nullptr;
    std::string resources, raw_path;
    mobile::RawImage raw_preview;
    int raw_preview_edge = 0;
    mobile::FoliageGateMap foliage_gate;
    mobile::Image16 direct_srgb;
    spk_result preview_source{};
    std::string preview_params;
    // The last params handed to the engine, so a render can send only what changed. The engine
    // keeps its cached negative for print-layer edits; re-sending every field made every render
    // look like a film change and dropped that cache. Track the app's own keys separately from
    // the engine's full schema so engine-only defaults do not look like removed app keys.
    std::string applied_params;
    std::vector<std::string> app_param_keys;
    void clear_preview() {
        spk_result_free(&preview_source);
        preview_source = {};
        preview_params.clear();
    }
    void clear_source() {
        clear_preview();
        direct_srgb = {};
    }
    ~Context() {
        clear_source();
        if (session)
            spk_session_release(session);
        if (engine)
            spk_engine_destroy(engine);
    }
};
std::string utf(JNIEnv *e, jstring s) {
    if (!s)
        throw std::runtime_error("Missing string");
    const char *p = e->GetStringUTFChars(s, nullptr);
    if (!p)
        throw std::bad_alloc();
    std::string out(p);
    e->ReleaseStringUTFChars(s, p);
    return out;
}
Context *ctx(jlong p) {
    if (!p)
        throw std::runtime_error("Engine is closed");
    return reinterpret_cast<Context *>(p);
}
void fail(JNIEnv *e, const std::string &message) {
    if (!e->ExceptionCheck())
        e->ThrowNew(e->FindClass("java/lang/IllegalStateException"), message.c_str());
}
void check(Context *c, spk_status status) {
    if (status != SPK_OK)
        throw std::runtime_error(spk_last_error(c->engine));
}
spk::Json json(const std::string &s) {
    spk::Json j;
    std::string error;
    if (!spk::Json::parse(s, j, error) || !j.is_object())
        throw std::runtime_error("Invalid edits: " + error);
    return j;
}
bool same_json(const spk::Json &a, const spk::Json &b) {
    if (a.type() != b.type()) return false;
    switch (a.type()) {
        case spk::Json::Type::Null: return true;
        case spk::Json::Type::Bool: return a.as_bool() == b.as_bool();
        case spk::Json::Type::Number: return a.as_double() == b.as_double();
        case spk::Json::Type::String: return a.as_string() == b.as_string();
        case spk::Json::Type::Array:
            if (a.items().size() != b.items().size()) return false;
            for (size_t i = 0; i < a.items().size(); ++i)
                if (!same_json(a.items()[i], b.items()[i])) return false;
            return true;
        case spk::Json::Type::Object:
            if (a.fields().size() != b.fields().size()) return false;
            for (const auto &kv : a.fields()) {
                auto it = b.fields().find(kv.first);
                if (it == b.fields().end() || !same_json(kv.second, it->second)) return false;
            }
            return true;
    }
    return false;
}
void remember_app_keys(Context *c, const spk::Json &obj) {
    c->app_param_keys.clear();
    if (!obj.is_object()) return;
    c->app_param_keys.reserve(obj.fields().size());
    for (const auto &kv : obj.fields()) c->app_param_keys.push_back(kv.first);
}
void remember_app_keys(Context *c, const std::string &p) {
    spk::Json parsed;
    std::string error;
    if (spk::Json::parse(p, parsed, error) && parsed.is_object()) remember_app_keys(c, parsed);
    else c->app_param_keys.clear();
}
void remember_engine_params(Context *c) {
    if (!c->session) {
        c->applied_params.clear();
        return;
    }
    char *reply = nullptr;
    auto status = spk_get_params(c->session, &reply);
    if (status == SPK_OK && reply) c->applied_params = reply;
    else c->applied_params.clear();
    if (reply) spk_string_free(reply);
}
std::string strip_bridge_params(const std::string &p, bool *bypass_out = nullptr) {
    spk::Json parsed;
    std::string error;
    if (!spk::Json::parse(p, parsed, error) || !parsed.is_object()) {
        if (bypass_out) *bypass_out = false;
        return p;
    }
    if (bypass_out) *bypass_out = parsed.at("bypass_spectral").as_bool();
    if (!parsed.has("bypass_spectral")) return p;
    spk::Json clean = spk::Json::object();
    for (const auto &kv : parsed.fields()) {
        if (kv.first != "bypass_spectral") clean.set(kv.first, kv.second);
    }
    return clean.dump();
}
void set_params(Context *c, const std::string &raw_p) {
    const std::string p = strip_bridge_params(raw_p);
    if (!c->session)
        throw std::runtime_error("No photograph loaded");
    if (c->applied_params == p) return;
    std::string delta = p;
    spk::Json next, previous;
    std::string error;
    bool parsed_next = spk::Json::parse(p, next, error) && next.is_object();
    if (parsed_next &&
        spk::Json::parse(c->applied_params, previous, error) && previous.is_object()) {
        spk::Json change = spk::Json::object();
        for (const auto &kv : next.fields()) {
            auto it = previous.fields().find(kv.first);
            if (it == previous.fields().end() || !same_json(it->second, kv.second))
                change.set(kv.first, kv.second);
        }
        // Only treat a key as removed when it was explicitly sent by the app previously;
        // engine-only schema fields absent from the app payload must not force a full resend.
        bool removed = false;
        for (const auto &key : c->app_param_keys)
            if (!next.has(key)) {
                change = next;
                removed = true;
                break;
            }
        if (!removed && change.fields().empty()) {
            remember_app_keys(c, next);
            return;
        }
        delta = change.dump();
    }
    char *reply = nullptr;
    auto status = spk_set_params(c->session, delta.c_str(), &reply);
    if (status == SPK_OK) {
        if (reply) {
            spk::Json applied;
            if (spk::Json::parse(reply, applied, error) && applied.at("params").is_object())
                c->applied_params = applied.at("params").dump();
            else
                c->applied_params = p;
        } else {
            c->applied_params = p;
        }
        if (parsed_next) remember_app_keys(c, next);
        else remember_app_keys(c, p);
    }
    if (reply)
        spk_string_free(reply);
    check(c, status);
}
void prophoto_to_srgb_matrix(Context *c, float mat[9]) {
    char *reply = nullptr;
    const float *cmax = nullptr;
    uint32_t count = 0;
    const int rc = spk_output_transform(c->engine, "ProPhoto RGB", "sRGB",
                                        "{\"algorithm\":\"off\"}", &reply, &cmax, &count);
    std::string encoded = reply ? reply : "";
    spk_string_free(reply);
    check(c, rc);
    auto transform = json(encoded);
    const auto &m = transform.at("matrix").items();
    if (m.size() < 9)
        throw std::runtime_error("output transform matrix is incomplete");
    for (int idx = 0; idx < 9; idx++)
        mat[idx] = float(m[idx].as_double());
}
inline float digital_highlight_rolloff(float v) {
    if (v <= 0.f) return 0.f;
    if (v <= .78f) return v;
    const float over = v - .78f;
    return .78f + over / (1.f + over * 1.15f);
}
mobile::Image16 build_direct_srgb(Context *c, const float *rgb, uint32_t w, uint32_t h,
                                  bool linear_prophoto) {
    mobile::Image16 im;
    im.width = w;
    im.height = h;
    im.rgba.resize(size_t(w) * h * 4);
    const size_t total = size_t(w) * h;
    if (!linear_prophoto) {
        for (size_t i = 0; i < total; ++i) {
            for (int k = 0; k < 3; ++k) {
                im.rgba[i * 4 + k] = uint16_t(
                    std::lround(std::clamp(rgb[i * 3 + k], 0.f, 1.f) * 65535.f));
            }
            im.rgba[i * 4 + 3] = 65535;
        }
        return im;
    }
    float mat[9];
    prophoto_to_srgb_matrix(c, mat);
    for (size_t i = 0; i < total; ++i) {
        const float r0 = rgb[i * 3 + 0], g0 = rgb[i * 3 + 1], b0 = rgb[i * 3 + 2];
        for (int k = 0; k < 3; ++k) {
            float v = mat[k * 3 + 0] * r0 + mat[k * 3 + 1] * g0 + mat[k * 3 + 2] * b0;
            v = std::clamp(digital_highlight_rolloff(v), 0.f, 1.f);
            im.rgba[i * 4 + k] = uint16_t(
                std::lround(std::clamp(spkhost::cctf_encode_mode(v, 0), 0.f, 1.f) * 65535.f));
        }
        im.rgba[i * 4 + 3] = 65535;
    }
    return im;
}
void open_rgb(Context *c, const float *rgb, uint32_t w, uint32_t h, const std::string &raw_p,
              bool linear_prophoto) {
    // Release any retained mapped preview buffer BEFORE spk_open triggers trim_pool(0) /
    // pipeline allocation, avoiding live buffer reuse or peak memory doubling.
    c->clear_source();
    bool bypass_spectral = false;
    const std::string p = strip_bridge_params(raw_p, &bypass_spectral);
    if (bypass_spectral || (w <= 1024 && h <= 1024)) {
        c->direct_srgb = build_direct_srgb(c, rgb, w, h, linear_prophoto);
    }
    if (bypass_spectral) {
        if (c->session) {
            spk_session_release(c->session);
            c->session = nullptr;
        }
        c->applied_params.clear();
        c->app_param_keys.clear();
        c->foliage_gate.clear();
        return;
    }
    spk_image image{rgb, w, h, 3};
    char *reply = nullptr;
    auto next = spk_open(c->engine, &image, p.c_str(), &reply);
    if (reply)
        spk_string_free(reply);
    if (!next)
        throw std::runtime_error(spk_last_error(c->engine));
    if (c->session)
        spk_session_release(c->session);
    c->session = next;
    remember_engine_params(c);
    remember_app_keys(c, p);
    c->foliage_gate = mobile::build_foliage_gate(rgb, w, h, linear_prophoto);
}
mobile::Image16 bitmap_pixels(JNIEnv *e, jobject bitmap) {
    AndroidBitmapInfo info{};
    if (AndroidBitmap_getInfo(e, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
        info.format != ANDROID_BITMAP_FORMAT_RGBA_8888)
        throw std::runtime_error("Input must be RGBA8888 sRGB");
    mobile::Image16 image;
    image.width = info.width;
    image.height = info.height;
    image.rgba.resize(size_t(info.width) * info.height * 4);
    void *pixels = nullptr;
    if (AndroidBitmap_lockPixels(e, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS)
        throw std::runtime_error("Cannot read input");
    for (uint32_t y = 0; y < info.height; y++) {
        auto row = static_cast<uint8_t *>(pixels) + y * info.stride;
        for (uint32_t x = 0; x < info.width; x++)
            for (int k = 0; k < 4; k++)
                image.rgba[(size_t(y) * info.width + x) * 4 + k] = uint16_t(row[x * 4 + k]) * 257;
    }
    AndroidBitmap_unlockPixels(e, bitmap);
    return image;
}
jobject bitmap(JNIEnv *e, const uint16_t *src, uint32_t w, uint32_t h, uint32_t stride,
               bool has_alpha = false) {
    auto bc = e->FindClass("android/graphics/Bitmap"),
         cc = e->FindClass("android/graphics/Bitmap$Config");
    auto config = e->GetStaticObjectField(
        cc, e->GetStaticFieldID(cc, "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
    auto out = e->CallStaticObjectMethod(
        bc,
        e->GetStaticMethodID(bc, "createBitmap",
                             "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"),
        jint(w), jint(h), config);
    if (e->ExceptionCheck() || !out)
        return nullptr;
    if (!has_alpha)
        e->CallVoidMethod(out, e->GetMethodID(bc, "setHasAlpha", "(Z)V"), JNI_FALSE);
    AndroidBitmapInfo info{};
    AndroidBitmap_getInfo(e, out, &info);
    void *pixels = nullptr;
    if (AndroidBitmap_lockPixels(e, out, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS)
        throw std::runtime_error("Cannot write preview");
    for (uint32_t y = 0; y < h; y++) {
        auto row = static_cast<uint8_t *>(pixels) + y * info.stride;
        for (uint32_t x = 0; x < w; x++) {
            const auto *rgba = src + (size_t(y) * stride + x) * 4;
            const uint32_t alpha = has_alpha ? rgba[3] : 65535;
            // Android's ARGB_8888 Canvas bitmaps store premultiplied colour.
            for (int k = 0; k < 3; k++) {
                const uint32_t premul = alpha == 65535 ? rgba[k] : (rgba[k] * alpha + 32767) / 65535;
                row[x * 4 + k] = uint8_t((premul + 128) / 257);
            }
            row[x * 4 + 3] = uint8_t((alpha + 128) / 257);
        }
    }
    AndroidBitmap_unlockPixels(e, out);
    return out;
}
using Clock = std::chrono::steady_clock;
double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
bool is_monochrome_params(const std::string &p, const spk::Json &edits) {
    if (edits.at("silver_highlight_edr").as_bool()) return true;
    spk::Json pj;
    std::string error;
    if (spk::Json::parse(p, pj, error) && pj.is_object()) {
        if (pj.at("print_stock").as_string() == "ilford_multigrade_iv_rc") return true;
    }
    return false;
}
mobile::Image16 render_edit(Context *c, const std::string &p, const spk::Json &edits, bool full,
                          spk::Json *timings = nullptr, bool transparent_frame = false,
                          mobile::PreviewAnalysis *analysis = nullptr,
                          bool cache_preview = false,
                          bool analysis_only = false) {
    if (full) c->clear_preview();
    const mobile::FoliageGateMap *foliage_gate =
        is_monochrome_params(p, edits) ? nullptr : &c->foliage_gate;
    auto edit = [&](const spk_result &source) {
        auto start = Clock::now();
        auto out = mobile::apply_edits(source.rgba16, source.width, source.height,
                                       source.row_stride_px, edits, transparent_frame,
                                       foliage_gate, c->resources, analysis, analysis_only);
        if (timings) timings->set("edits_ms", spk::Json(elapsed_ms(start)));
        return out;
    };
    const bool bypass_spectral =
        edits.at("color_mode").as_string() == "lut" || !edits.at("film_enabled").as_bool(true);
    if (bypass_spectral) {
        if (c->direct_srgb.rgba.empty() || c->direct_srgb.width == 0 || c->direct_srgb.height == 0)
            throw std::runtime_error("No direct source loaded");
        auto start = Clock::now();
        auto out = mobile::apply_edits(c->direct_srgb.rgba.data(), c->direct_srgb.width,
                                       c->direct_srgb.height, c->direct_srgb.width, edits,
                                       transparent_frame, nullptr, c->resources, analysis,
                                       analysis_only);
        if (timings) {
            timings->set("spectral_ms", spk::Json(0.0));
            timings->set("reprint", spk::Json(false));
            timings->set("edits_ms", spk::Json(elapsed_ms(start)));
        }
        return out;
    }
    if (!full && cache_preview && c->preview_source.rgba16 && c->preview_params == p)
        return edit(c->preview_source);

    if (cache_preview && !full) c->clear_preview();
    auto start = Clock::now();
    set_params(c, p);
    if (timings) timings->set("set_params_ms", spk::Json(elapsed_ms(start)));
    spk_result result{};
    try {
        start = Clock::now();
        // Reprint, not render: the engine drops a tier's negative when set_params sees a
        // shoot-layer change, and keeps it for print-layer ones. spk_reprint falls back to a
        // full film pass when no negative is cached, so a fresh session behaves exactly as
        // before while a print slider now only reruns the print stage.
        check(c, spk_reprint(c->session, full ? "full" : "live", &result));
        if (timings) {
            timings->set("spectral_ms", spk::Json(elapsed_ms(start)));
            timings->set("reprint", spk::Json(result.reprint != 0));
            timings->set("negative_cached", spk::Json(result.negative_was_cached != 0));
        }
        auto out = edit(result);
        // Retain only the bounded editor preview. Thumbnails do not evict it.
        if (cache_preview && !full && result.width <= 1024 && result.height <= 1024) {
            c->clear_preview();
            c->preview_params = p;
            c->preview_source = result;
            result = {};
        }
        spk_result_free(&result);
        return out;
    } catch (...) {
        spk_result_free(&result);
        throw;
    }
}
} // namespace
extern "C" JNIEXPORT jlong JNICALL Java_app_spektrafilm_NativeEngine_create(JNIEnv *e, jclass,
                                                                            jstring path) {
    try {
        auto c = std::make_unique<Context>();
        c->resources = utf(e, path);
        remember_resources(c->resources);
        mobile::boot_begin();
        c->engine = spk_engine_create(c->resources.c_str(), nullptr);
        if (!c->engine)
            throw std::runtime_error(spk_last_error(nullptr));
        mobile::boot_ready(spk_capabilities(c->engine));
        return reinterpret_cast<jlong>(c.release());
    } catch (const std::exception &ex) {
        mobile::boot_failed(ex.what());
        fail(e, ex.what());
        return 0;
    }
}
extern "C" JNIEXPORT jstring JNICALL
Java_app_spektrafilm_NativeEngine_capabilities(JNIEnv *e, jclass, jlong p) {
    try {
        return e->NewStringUTF(spk_capabilities(ctx(p)->engine));
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT jstring JNICALL Java_app_spektrafilm_NativeEngine_inspectRaw(JNIEnv *e, jclass,
                                                                                  jstring path) {
    try {
        return e->NewStringUTF(mobile::inspect_raw(utf(e, path)).dump().c_str());
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT jobject JNICALL
Java_app_spektrafilm_NativeEngine_rawPreview(JNIEnv *e, jclass, jlong p, jstring path, jint edge) {
    try {
        auto c = ctx(p);
        auto name = utf(e, path);
        auto raw = mobile::decode_raw(name, std::max(1, edge));
        float mat[9];
        prophoto_to_srgb_matrix(c, mat);
        mobile::Image16 im;
        im.width = raw.width;
        im.height = raw.height;
        im.rgba.resize(size_t(im.width) * im.height * 4);
        const size_t total = size_t(im.width) * im.height;
        for (size_t i = 0; i < total; i++) {
            const float r0 = raw.rgb[i * 3 + 0];
            const float g0 = raw.rgb[i * 3 + 1];
            const float b0 = raw.rgb[i * 3 + 2];
            for (int k = 0; k < 3; k++) {
                float v = mat[k * 3 + 0] * r0 + mat[k * 3 + 1] * g0 + mat[k * 3 + 2] * b0;
                im.rgba[i * 4 + k] = uint16_t(
                    std::lround(std::clamp(spkhost::cctf_encode_mode(v, 0), 0.f, 1.f) * 65535));
            }
            im.rgba[i * 4 + 3] = 65535;
        }
        c->raw_preview = std::move(raw);
        c->raw_path = name;
        c->raw_preview_edge = std::max(1, edge);
        return bitmap(e, im.rgba.data(), im.width, im.height, im.width);
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT void JNICALL Java_app_spektrafilm_NativeEngine_openRaw(JNIEnv *e, jclass,
                                                                            jlong p, jstring path,
                                                                            jstring params,
                                                                            jint edge) {
    try {
        auto c = ctx(p);
        auto name = utf(e, path);
        auto j = json(utf(e, params));
        j.set("input_color_space", spk::Json(std::string("ProPhoto RGB")));
        j.set("input_cctf_decoding", spk::Json(false));
        if (edge > 0 && c->raw_path == name && c->raw_preview_edge == edge &&
            !c->raw_preview.rgb.empty()) {
            auto &r = c->raw_preview;
            open_rgb(c, r.rgb.data(), r.width, r.height, j.dump(), true);
        } else {
            auto r = mobile::decode_raw(name, std::max(0, edge));
            open_rgb(c, r.rgb.data(), r.width, r.height, j.dump(), true);
        }
    } catch (const std::exception &ex) {
        fail(e, ex.what());
    }
}
extern "C" JNIEXPORT void JNICALL
Java_app_spektrafilm_NativeEngine_open(JNIEnv *e, jclass, jlong p, jobject source, jstring params) {
    try {
        auto c = ctx(p);
        AndroidBitmapInfo info{};
        if (AndroidBitmap_getInfo(e, source, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
            info.format != ANDROID_BITMAP_FORMAT_RGBA_8888)
            throw std::runtime_error("Input must be RGBA8888 sRGB");
        std::vector<float> rgb(size_t(info.width) * info.height * 3);
        void *pixels = nullptr;
        if (AndroidBitmap_lockPixels(e, source, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS)
            throw std::runtime_error("Cannot read input");
        for (uint32_t y = 0; y < info.height; y++) {
            auto row = static_cast<uint8_t *>(pixels) + y * info.stride;
            for (uint32_t x = 0; x < info.width; x++)
                for (int k = 0; k < 3; k++)
                    rgb[(size_t(y) * info.width + x) * 3 + k] = row[x * 4 + k] / 255.f;
        }
        AndroidBitmap_unlockPixels(e, source);
        open_rgb(c, rgb.data(), info.width, info.height, utf(e, params), false);
    } catch (const std::exception &ex) {
        fail(e, ex.what());
    }
}
extern "C" JNIEXPORT jobject JNICALL Java_app_spektrafilm_NativeEngine_render(JNIEnv *e, jclass,
                                                                              jlong p,
                                                                              jstring params,
                                                                              jboolean full) {
    spk_result result{};
    try {
        auto c = ctx(p);
        set_params(c, utf(e, params));
        check(c, spk_render(c->session, full ? "full" : "live", &result));
        auto out = bitmap(e, result.rgba16, result.width, result.height, result.row_stride_px);
        spk_result_free(&result);
        return out;
    } catch (const std::exception &ex) {
        spk_result_free(&result);
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT jobject JNICALL
Java_app_spektrafilm_NativeEngine_renderEdited(JNIEnv *e, jclass, jlong p, jstring params,
                                               jstring edits, jboolean full,
                                               jboolean cache_preview) {
    try {
        const auto options = json(utf(e, edits));
        auto im = render_edit(ctx(p), utf(e, params), options, full, nullptr,
                              options.at("edge_preserve_alpha").as_bool(), nullptr,
                              cache_preview);
        return bitmap(e, im.rgba.data(), im.width, im.height, im.width, im.has_alpha);
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT jobject JNICALL
Java_app_spektrafilm_NativeEngine_renderAnalyzed(JNIEnv *e, jclass, jlong p, jstring params,
                                              jstring edits, jintArray data,
                                              jboolean return_bitmap) {
    try {
        if (!data || e->GetArrayLength(data) < jsize(mobile::PreviewAnalysis::data_size))
            throw std::runtime_error("Preview analysis buffer is too small");
        const auto options = json(utf(e, edits));
        mobile::PreviewAnalysis analysis;
        auto im = render_edit(ctx(p), utf(e, params), options, false, nullptr,
                              options.at("edge_preserve_alpha").as_bool(), &analysis, true,
                              !return_bitmap);
        e->SetIntArrayRegion(data, 0, jsize(analysis.data.size()), analysis.data.data());
        if (!return_bitmap || e->ExceptionCheck()) return nullptr;
        return bitmap(e, im.rgba.data(), im.width, im.height, im.width, im.has_alpha);
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT jobject JNICALL
Java_app_spektrafilm_NativeEngine_editBitmap(JNIEnv *e, jclass, jobject source, jstring edits) {
    try {
        auto im = bitmap_pixels(e, source);
        auto out =
            mobile::apply_edits(im.rgba.data(), im.width, im.height, im.width, json(utf(e, edits)),
                                false, nullptr, last_resources());
        return bitmap(e, out.rgba.data(), out.width, out.height, out.width);
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT jstring JNICALL
Java_app_spektrafilm_NativeEngine_dimensions(JNIEnv *e, jclass, jint w, jint h, jstring edits) {
    try {
        if (w < 1 || h < 1)
            throw std::runtime_error("Invalid image size");
        return e->NewStringUTF(mobile::output_dimensions(w, h, json(utf(e, edits))).dump().c_str());
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT jstring JNICALL
Java_app_spektrafilm_NativeEngine_exportImage(JNIEnv *e, jclass, jlong p, jstring params,
                                              jstring edits, jstring path, jstring format) {
    try {
        auto c = ctx(p);
        auto j = json(utf(e, edits));
        auto timings = spk::Json::object();
        auto im = render_edit(c, utf(e, params), j, true, &timings);
        auto start = Clock::now();
        mobile::write_image(im, utf(e, path), utf(e, format), c->resources, j);
        timings.set("encode_write_ms", spk::Json(elapsed_ms(start)));
        auto result = mobile::output_dimensions(im.width, im.height, spk::Json::object());
        result.set("timings", std::move(timings));
        return e->NewStringUTF(result.dump().c_str());
    } catch (const std::exception &ex) {
        fail(e, ex.what());
        return nullptr;
    }
}
extern "C" JNIEXPORT void JNICALL Java_app_spektrafilm_NativeEngine_closeImage(JNIEnv *, jclass,
                                                                               jlong p) {
    if (p) {
        auto c = ctx(p);
        c->clear_source();
        if (c->session) {
            spk_session_release(c->session);
            c->session = nullptr;
        }
        c->applied_params.clear();
        c->app_param_keys.clear();
        c->raw_preview = {};
        c->raw_path.clear();
        c->raw_preview_edge = 0;
        c->foliage_gate.clear();
    }
}
extern "C" JNIEXPORT void JNICALL Java_app_spektrafilm_NativeEngine_destroy(JNIEnv *, jclass,
                                                                            jlong p) {
    delete reinterpret_cast<Context *>(p);
}

extern "C" JNIEXPORT void JNICALL Java_app_spektrafilm_NativeEngine_configureBackend(JNIEnv* e,jclass,jstring mode,jstring libraries,jstring state){
    try{mobile::configure_backend(utf(e,mode),utf(e,libraries),utf(e,state));}catch(const std::exception& ex){fail(e,ex.what());}
}
extern "C" JNIEXPORT jstring JNICALL Java_app_spektrafilm_NativeEngine_bootStatus(JNIEnv* e,jclass){return e->NewStringUTF(mobile::boot_snapshot().c_str());}
