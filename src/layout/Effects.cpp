// Effects.cpp -- s375: drop shadow, feather, blur (see layout/Effects.hpp).
#include "layout/Effects.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace composix::layout {

namespace {

// One box pass of half-width r along a line of n samples (`step` bytes
// apart), outside the line counted as 0 (clear).
void box_line(std::uint8_t* p, int n, int step, int r, std::vector<int>& tmp) {
    tmp.resize(static_cast<std::size_t>(n));
    const int span = 2 * r + 1;
    int sum = 0;
    for (int i = 0; i <= std::min(r, n - 1); ++i) sum += p[static_cast<std::ptrdiff_t>(i) * step];
    for (int i = 0; i < n; ++i) {
        tmp[static_cast<std::size_t>(i)] = sum;
        const int add = i + r + 1, sub = i - r;
        if (add < n) sum += p[static_cast<std::ptrdiff_t>(add) * step];
        if (sub >= 0) sum -= p[static_cast<std::ptrdiff_t>(sub) * step];
    }
    for (int i = 0; i < n; ++i) p[static_cast<std::ptrdiff_t>(i) * step] = static_cast<std::uint8_t>((tmp[static_cast<std::size_t>(i)] + span / 2) / span);
}

// Three passes each way of a box of half-width about sigma: a near-Gaussian.
void blur_plane(std::uint8_t* data, int w, int h, int stride, int bpp, double sigma) {
    const int r = static_cast<int>(std::lround(sigma));
    if (r < 1 || w < 1 || h < 1) return;
    std::vector<int> tmp;
    for (int pass = 0; pass < 3; ++pass)
        for (int y = 0; y < h; ++y)
            for (int c = 0; c < bpp; ++c) box_line(data + static_cast<std::ptrdiff_t>(y) * stride + c, w, bpp, r, tmp);
    for (int pass = 0; pass < 3; ++pass)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < bpp; ++c) box_line(data + static_cast<std::ptrdiff_t>(x) * bpp + c, h, stride, r, tmp);
}

bool vector_target(cairo_t* cr) {
    switch (cairo_surface_get_type(cairo_get_target(cr))) {
    case CAIRO_SURFACE_TYPE_PDF:
    case CAIRO_SURFACE_TYPE_PS:
    case CAIRO_SURFACE_TYPE_SVG:
    case CAIRO_SURFACE_TYPE_RECORDING:
    case CAIRO_SURFACE_TYPE_SCRIPT:
        return true;
    default:
        return false;
    }
}

// Paint `img` (pixel (0,0) at user (x, y), k pixels a user unit) into cr.
void paint_at(cairo_t* cr, cairo_surface_t* img, double x, double y, double k) {
    cairo_save(cr);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_matrix_t m;
    cairo_matrix_init_scale(&m, k, k);
    cairo_matrix_translate(&m, -x, -y);
    cairo_pattern_set_matrix(cairo_get_source(cr), &m);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_restore(cr);
}

}  // namespace

void blur_argb(cairo_surface_t* img, double r) {
    cairo_surface_flush(img);
    blur_plane(cairo_image_surface_get_data(img), cairo_image_surface_get_width(img), cairo_image_surface_get_height(img),
               cairo_image_surface_get_stride(img), 4, r);
    cairo_surface_mark_dirty(img);
}

void blur_a8(cairo_surface_t* img, double r) {
    cairo_surface_flush(img);
    blur_plane(cairo_image_surface_get_data(img), cairo_image_surface_get_width(img), cairo_image_surface_get_height(img),
               cairo_image_surface_get_stride(img), 1, r);
    cairo_surface_mark_dirty(img);
}

double effects_reach(const core::Effects& e) {
    double r = 0;
    if (e.blur > 0) r = std::max(r, e.blur * 1.5);   // a sigma of blur / 2: 3 sigma out
    if (e.shadow) r = std::max(r, std::max(std::abs(e.shadow_dx), std::abs(e.shadow_dy)) + e.shadow_size * 1.5 + (e.blur > 0 ? e.blur * 1.5 : 0));
    return r;
}

void with_effects(cairo_t* cr, const core::Doc& d, const core::Effects& e, double unit, const core::Rect& bounds,
                  const std::function<void(cairo_t*)>& draw, const std::function<void(cairo_t*)>& shape) {
    if (!e.any() || unit <= 0) { draw(cr); return; }
    // The picture's reach, in user units, cut to what can show (the clip).
    const double reach = effects_reach(e) * unit + 2;
    double x0 = bounds.x - reach, y0 = bounds.y - reach, x1 = bounds.r() + reach, y1 = bounds.b() + reach;
    {
        double cx0, cy0, cx1, cy1;
        cairo_clip_extents(cr, &cx0, &cy0, &cx1, &cy1);
        if (cx1 > cx0 && cy1 > cy0) {   // the shadow drawn from beyond the clip still shows inside it
            const double m = reach;
            x0 = std::max(x0, cx0 - m); y0 = std::max(y0, cy0 - m);
            x1 = std::min(x1, cx1 + m); y1 = std::min(y1, cy1 + m);
        }
    }
    if (x1 <= x0 || y1 <= y0) return;
    // Pixels a user unit: the target's own (the canvas, a PNG), or 300 ppi on paper (a PDF).
    double xx = 1, yx = 0, xy = 0, yy = 1;
    {
        cairo_matrix_t m;
        cairo_get_matrix(cr, &m);
        xx = m.xx; yx = m.yx; xy = m.xy; yy = m.yy;
    }
    double k = std::sqrt(std::abs(xx * yy - xy * yx));
    if (vector_target(cr)) k = 300.0 / 72.0 / unit;   // user units a point: unit
    k = std::clamp(k, 1e-3, 64.0);
    k = std::min(k, 6000.0 / std::max(x1 - x0, y1 - y0));   // at most 6000 px a side
    const int W = std::max(1, static_cast<int>(std::ceil((x1 - x0) * k)));
    const int H = std::max(1, static_cast<int>(std::ceil((y1 - y0) * k)));
    const double px = k * unit;   // pixels a point

    cairo_surface_t* img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    if (cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(img); draw(cr); return; }
    {
        cairo_t* c = cairo_create(img);
        cairo_scale(c, k, k);
        cairo_translate(c, -x0, -y0);
        draw(c);
        cairo_destroy(c);
    }
    if (e.blur > 0) blur_argb(img, e.blur * px / 2);
    if (e.feather > 0 && shape) {   // faded in from the outline: its shape, softened, the outer half dropped
        cairo_surface_t* mask = cairo_image_surface_create(CAIRO_FORMAT_A8, W, H);
        cairo_t* c = cairo_create(mask);
        cairo_scale(c, k, k);
        cairo_translate(c, -x0, -y0);
        shape(c);
        cairo_set_source_rgba(c, 0, 0, 0, 1);
        cairo_fill(c);
        cairo_destroy(c);
        blur_a8(mask, e.feather * px / 2);
        cairo_surface_flush(mask);
        unsigned char* md = cairo_image_surface_get_data(mask);
        const int ms = cairo_image_surface_get_stride(mask);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                auto& a = md[static_cast<std::ptrdiff_t>(y) * ms + x];
                a = static_cast<unsigned char>(std::clamp(2 * static_cast<int>(a) - 255, 0, 255));
            }
        cairo_surface_mark_dirty(mask);
        cairo_t* ci = cairo_create(img);
        cairo_set_operator(ci, CAIRO_OPERATOR_DEST_IN);
        cairo_set_source_surface(ci, mask, 0, 0);
        cairo_paint(ci);
        cairo_destroy(ci);
        cairo_surface_destroy(mask);
    }
    if (e.shadow && e.shadow_opacity > 0) {   // the frame's own shape (its alpha), softened, in the shadow's colour
        std::uint32_t rgb = 0;
        if (const auto* s = d.as<core::Swatch>(e.shadow_swatch)) rgb = core::doc::screen_rgb(*s);
        cairo_surface_t* sh = cairo_image_surface_create(CAIRO_FORMAT_A8, W, H);
        cairo_t* c = cairo_create(sh);
        cairo_set_source_surface(c, img, 0, 0);
        cairo_paint(c);
        cairo_destroy(c);
        if (e.shadow_size > 0) blur_a8(sh, e.shadow_size * px / 2);
        cairo_save(cr);
        cairo_set_source_rgba(cr, ((rgb >> 16) & 0xff) / 255.0, ((rgb >> 8) & 0xff) / 255.0, (rgb & 0xff) / 255.0,
                              std::clamp(e.shadow_opacity, 0.0, 1.0));
        cairo_matrix_t m;
        cairo_matrix_init_scale(&m, k, k);
        cairo_matrix_translate(&m, -(x0 + e.shadow_dx * unit), -(y0 + e.shadow_dy * unit));
        cairo_pattern_t* mp = cairo_pattern_create_for_surface(sh);
        cairo_pattern_set_matrix(mp, &m);
        cairo_pattern_set_filter(mp, CAIRO_FILTER_GOOD);
        cairo_mask(cr, mp);
        cairo_pattern_destroy(mp);
        cairo_restore(cr);
        cairo_surface_destroy(sh);
    }
    paint_at(cr, img, x0, y0, k);
    cairo_surface_destroy(img);
}

}  // namespace composix::layout
