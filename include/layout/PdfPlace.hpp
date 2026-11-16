#pragma once
// layout::pdf_place -- a PDF placed like a picture (s371; Scott, s371: PDF is
// Klimt's go-to format -- its pictures with their type kept as type). Read
// with poppler (when built with it: COMPOSIX_HAVE_POPPLER), its FIRST page:
//   * pdf_info: the page's size in points and the page count -- what probe
//     needs (a vector's own size);
//   * pdf_preview: the page drawn as pixels for the screen;
//   * pdf_recording: the page drawn into a cairo RECORDING surface (vectors and
//     glyphs kept), tagged with kPdfMime = the path -- the ImageSource for
//     print: the plain PDF replays it as vectors; the print PDF carries the
//     page itself through plate's qpdf form (vectors untouched).
// GTK-free, any thread (each call opens its own poppler document).
#include <cairo.h>

#include <string>

namespace composix::layout {

struct PdfInfo {
    bool   ok = false;
    double w = 0, h = 0;   // the first page, points (its rotation applied)
    int    pages = 0;
};
bool     pdf_available();   // built with poppler
bool     is_pdf_file(const std::string& path);   // "%PDF-" in its first bytes
PdfInfo  pdf_info(const std::string& path);
cairo_surface_t* pdf_preview(const std::string& path, int max_side);   // ARGB32, a new reference; nullptr: can't
cairo_surface_t* pdf_recording(const std::string& path);              // a new reference; nullptr: can't
// Every page's words, as poppler reads them ("" without poppler) -- for the selftest.
std::string pdf_text(const std::string& path);

}  // namespace composix::layout
