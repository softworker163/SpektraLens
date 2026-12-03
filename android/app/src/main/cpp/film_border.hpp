// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
#pragma once

#include "edit_pipeline.hpp"

namespace mobile {

enum class FilmBorder { None, Black135, Warm135, Silver135, Slide, Medium120, Sheet };
enum class PlateMode { Off, Film, Exif, Mix };

struct FrameLayout {
    int left = 0, top = 0, right = 0, bottom = 0;
    int plate_height = 0;
    uint32_t width = 0, height = 0;
    int photo_width, photo_height;
    std::string style;
    FilmBorder film;
    PlateMode plate_mode = PlateMode::Off;
    bool plate_dark = false;

    FrameLayout(uint32_t w, uint32_t h, const spk::Json &edits);
    int film_height() const { return top + photo_height + bottom; }
    bool identity() const { return style == "none"; }
    bool acetate() const { return film != FilmBorder::None && film != FilmBorder::Slide; }
    bool film_card() const { return style == "film_card_white" || style == "film_card_black"; }
    bool has_plate() const { return plate_mode != PlateMode::Off; }
};

void paint_film_base(Image16 &image, const FrameLayout &layout);
void finish_film_border(Image16 &image, const FrameLayout &layout, const spk::Json &edits,
                        bool transparent);
void finish_film_card(Image16 &image, const FrameLayout &layout, const spk::Json &edits,
                      const std::string &resources);
} // namespace mobile
