// ImageExport.cpp -- s377 (Scott: "export as jpeg or png with compression"):
// each page drawn (draw_page, as the PDF's pages are) into a picture at the
// asked resolution, written by gdk-pixbuf -- a PNG at its compression level or
// a JPEG at its quality, the ppi in the file so it prints at its size.
#include "layout/Export.hpp"

#include <gdk-pixbuf/gdk-pixbuf.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <set>

namespace composix::layout {

std::vector<std::string> image_paths(const core::Doc& d, const std::string& path, const std::vector<std::string>& pages) {
    if (pages.size() <= 1) return {path};
    namespace fs = std::filesystem;
    const fs::path p(path);
    std::vector<std::string> out;
    std::set<std::string> taken;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        std::string f;
        for (const char c : d.folio(pages[i])) if (std::isalnum(static_cast<unsigned char>(c))) f += c;   // "iv", "7"
        if (f.empty() || taken.count(f)) f = std::to_string(i + 1);
        taken.insert(f);
        out.push_back((p.parent_path() / (p.stem().string() + "-" + f + p.extension().string())).string());
    }
    return out;
}

bool export_images(const core::Doc& d, const std::string& path, const ImageOptions& opt, const ImageSource& images,
                   ImageReport* report, std::string* err) {
    std::vector<std::string> pages = opt.pages;
    if (pages.empty()) pages = d.pages();
    std::erase_if(pages, [&](const std::string& p) { return !d.as<core::Page>(p); });
    if (pages.empty()) { if (err) *err = "No pages to export."; return false; }
    const auto paths = image_paths(d, path, pages);
    FlowCache flows;
    const bool jpeg = opt.jpeg;
    const bool clear = opt.transparent && !jpeg;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const auto& pg = pages[i];
        if (opt.progress) opt.progress(static_cast<double>(i) / pages.size(), "Page " + d.folio(pg));
        const auto* page = d.as<core::Page>(pg);
        const double bl = opt.bleed ? core::bleed_of(d, pg) : 0;
        const double w = page->w + 2 * bl, h = page->h + 2 * bl;
        double ppi = std::clamp(opt.ppi, 10.0, 2400.0);
        if (std::max(w, h) * ppi / 72 > 32000) {   // cairo's limit
            const double was = ppi;
            ppi = std::floor(32000 * 72 / std::max(w, h));
            if (report) report->notes.push_back("Page " + d.folio(pg) + ": " + std::to_string(static_cast<int>(was)) + " ppi is too big a picture -- " +
                                                std::to_string(static_cast<int>(ppi)) + " ppi");
        }
        const double k = ppi / 72;
        const int W = std::max(1, static_cast<int>(std::lround(w * k))), H = std::max(1, static_cast<int>(std::lround(h * k)));
        cairo_surface_t* s = cairo_image_surface_create(clear ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, W, H);
        if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(s);
            if (err) *err = "Page " + d.folio(pg) + ": not enough memory for a " + std::to_string(W) + " × " + std::to_string(H) + " picture.";
            return false;
        }
        cairo_t* cr = cairo_create(s);
        if (!clear) {
            cairo_set_source_rgb(cr, 1, 1, 1);   // paper
            cairo_paint(cr);
        }
        cairo_scale(cr, k, k);
        cairo_translate(cr, bl, bl);
        std::set<std::string> missing;
        draw_page(cr, d, pg, flows, images, &missing, {});
        cairo_destroy(cr);
        cairo_surface_flush(s);
        for (const auto& m : missing)
            if (report) report->notes.push_back("Page " + d.folio(pg) + ": " + m + " is missing (left out of the picture)");
        // cairo's premultiplied BGRA (as words) -> gdk-pixbuf's straight RGB(A) bytes.
        GdkPixbuf* pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, clear, 8, W, H);
        if (!pb) {
            cairo_surface_destroy(s);
            if (err) *err = "Page " + d.folio(pg) + ": not enough memory for the picture.";
            return false;
        }
        const unsigned char* src = cairo_image_surface_get_data(s);
        const int ss = cairo_image_surface_get_stride(s);
        guchar* dst = gdk_pixbuf_get_pixels(pb);
        const int ds = gdk_pixbuf_get_rowstride(pb);
        const int nc = clear ? 4 : 3;
        for (int y = 0; y < H; ++y) {
            const auto* row = reinterpret_cast<const std::uint32_t*>(src + static_cast<std::ptrdiff_t>(y) * ss);
            guchar* out = dst + static_cast<std::ptrdiff_t>(y) * ds;
            for (int x = 0; x < W; ++x) {
                const std::uint32_t p = row[x];
                unsigned r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
                if (clear) {
                    const unsigned a = p >> 24;
                    if (a && a < 255) { r = std::min(255u, (r * 255 + a / 2) / a); g = std::min(255u, (g * 255 + a / 2) / a); b = std::min(255u, (b * 255 + a / 2) / a); }
                    out[x * nc + 3] = static_cast<guchar>(a);
                }
                out[x * nc] = static_cast<guchar>(r);
                out[x * nc + 1] = static_cast<guchar>(g);
                out[x * nc + 2] = static_cast<guchar>(b);
            }
        }
        cairo_surface_destroy(s);
        const std::string dpi = std::to_string(static_cast<int>(std::lround(ppi)));
        const std::string q = std::to_string(std::clamp(opt.quality, 1, 100));
        const std::string lv = std::to_string(std::clamp(opt.level, 0, 9));
        char* keys[4] = {nullptr, nullptr, nullptr, nullptr};
        char* vals[4] = {nullptr, nullptr, nullptr, nullptr};
        keys[0] = const_cast<char*>(jpeg ? "quality" : "compression");
        vals[0] = const_cast<char*>(jpeg ? q.c_str() : lv.c_str());
        keys[1] = const_cast<char*>("x-dpi");
        vals[1] = const_cast<char*>(dpi.c_str());
        keys[2] = const_cast<char*>("y-dpi");
        vals[2] = const_cast<char*>(dpi.c_str());
        GError* ge = nullptr;
        const gboolean ok = gdk_pixbuf_savev(pb, paths[i].c_str(), jpeg ? "jpeg" : "png", keys, vals, &ge);
        g_object_unref(pb);
        if (!ok) {
            if (err) *err = std::filesystem::path(paths[i]).filename().string() + ": " + (ge ? ge->message : "couldn't be written");
            if (ge) g_error_free(ge);
            return false;
        }
        if (report) report->files.push_back(paths[i]);
    }
    if (opt.progress) opt.progress(1.0, "Done");
    return true;
}

}  // namespace composix::layout
