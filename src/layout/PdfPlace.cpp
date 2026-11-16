// layout/PdfPlace -- a placed PDF's first page (s371). See layout/PdfPlace.hpp.
#include "layout/PdfPlace.hpp"
#include "layout/Export.hpp"   // kPdfMime

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>

#ifdef COMPOSIX_HAVE_POPPLER
#include <poppler.h>
#endif

namespace composix::layout {

bool pdf_available() {
#ifdef COMPOSIX_HAVE_POPPLER
    return true;
#else
    return false;
#endif
}

bool is_pdf_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    char b[5] = {};
    in.read(b, 5);
    return in.gcount() == 5 && std::memcmp(b, "%PDF-", 5) == 0;
}

#ifdef COMPOSIX_HAVE_POPPLER
namespace {
struct Doc {
    PopplerDocument* d = nullptr;
    PopplerPage*     p = nullptr;
    explicit Doc(const std::string& path) {
        GError* e = nullptr;
        gchar* uri = g_filename_to_uri(path.c_str(), nullptr, &e);
        if (!uri) { if (e) g_error_free(e); return; }
        d = poppler_document_new_from_file(uri, nullptr, &e);
        g_free(uri);
        if (e) g_error_free(e);
        if (d && poppler_document_get_n_pages(d) > 0) p = poppler_document_get_page(d, 0);
    }
    ~Doc() {
        if (p) g_object_unref(p);
        if (d) g_object_unref(d);
    }
    Doc(const Doc&) = delete;
    Doc& operator=(const Doc&) = delete;
};
}  // namespace
#endif

PdfInfo pdf_info(const std::string& path) {
    PdfInfo i;
#ifdef COMPOSIX_HAVE_POPPLER
    if (!is_pdf_file(path)) return i;
    Doc doc(path);
    if (!doc.p) return i;
    poppler_page_get_size(doc.p, &i.w, &i.h);   // rotation applied
    i.pages = poppler_document_get_n_pages(doc.d);
    i.ok = i.w > 0 && i.h > 0;
#else
    (void)path;
#endif
    return i;
}

cairo_surface_t* pdf_preview(const std::string& path, int max_side) {
#ifdef COMPOSIX_HAVE_POPPLER
    Doc doc(path);
    if (!doc.p) return nullptr;
    double w = 0, h = 0;
    poppler_page_get_size(doc.p, &w, &h);
    if (w <= 0 || h <= 0) return nullptr;
    const double k = max_side > 0 ? max_side / std::max(w, h) : 1;
    const int W = std::max(1, static_cast<int>(std::lround(w * k))), H = std::max(1, static_cast<int>(std::lround(h * k)));
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    cairo_t* cr = cairo_create(s);
    cairo_scale(cr, W / w, H / h);
    poppler_page_render_for_printing(doc.p, cr);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
#else
    (void)path; (void)max_side;
    return nullptr;
#endif
}

cairo_surface_t* pdf_recording(const std::string& path) {
#ifdef COMPOSIX_HAVE_POPPLER
    Doc doc(path);
    if (!doc.p) return nullptr;
    double w = 0, h = 0;
    poppler_page_get_size(doc.p, &w, &h);
    if (w <= 0 || h <= 0) return nullptr;
    const cairo_rectangle_t ext{0, 0, w, h};
    cairo_surface_t* rec = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, &ext);
    cairo_t* cr = cairo_create(rec);
    poppler_page_render_for_printing(doc.p, cr);
    cairo_destroy(cr);
    auto* copy = static_cast<char*>(std::malloc(path.size()));
    std::memcpy(copy, path.data(), path.size());
    cairo_surface_set_mime_data(rec, kPdfMime, reinterpret_cast<unsigned char*>(copy), path.size(), std::free, copy);
    return rec;
#else
    (void)path;
    return nullptr;
#endif
}

std::string pdf_text(const std::string& path) {
    std::string out;
#ifdef COMPOSIX_HAVE_POPPLER
    GError* e = nullptr;
    gchar* uri = g_filename_to_uri(path.c_str(), nullptr, &e);
    if (!uri) { if (e) g_error_free(e); return out; }
    PopplerDocument* d = poppler_document_new_from_file(uri, nullptr, &e);
    g_free(uri);
    if (e) g_error_free(e);
    if (!d) return out;
    for (int i = 0; i < poppler_document_get_n_pages(d); ++i) {
        PopplerPage* p = poppler_document_get_page(d, i);
        if (!p) continue;
        if (gchar* t = poppler_page_get_text(p)) { out += t; out += "\n"; g_free(t); }
        g_object_unref(p);
    }
    g_object_unref(d);
#else
    (void)path;
#endif
    return out;
}

}  // namespace composix::layout
