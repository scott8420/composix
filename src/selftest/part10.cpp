// composix_selftest, part 10 (s371): PDFs placed like pictures -- Klimt's go-to
// format. poppler draws them (screen; the plain PDF replays them as vectors),
// qpdf carries the page into the print PDF as a form (type and vectors kept),
// and the PSD reader's s371 fixes are in part 8. Rules, not layouts: the word
// in the placed PDF comes back out of every PDF that should keep it as type.
#include "Selftest.hpp"
#include "layout/PdfPlace.hpp"

#include <cairo-pdf.h>
#ifdef COMPOSIX_HAVE_QPDF
#include <plate/qpdf.hpp>
#endif

namespace cxtest {

void part10() {
    std::cout << "\n-- s371: placed PDFs --\n";
    namespace L = composix::layout;
    namespace fs = std::filesystem;
    const auto base = fs::temp_directory_path() / ("composix_selftest_pdfplace_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::create_directories(base, ec);
    const auto slurp = [](const std::string& f) { std::ifstream in(f, std::ios::binary); std::stringstream ss; ss << in.rdbuf(); return ss.str(); };

    // A PDF as Klimt makes one: a picture (an image) and type over it -- 200 x 100 pt.
    const std::string src = (base / "klimt.pdf").string();
    {
        cairo_surface_t* pdf = cairo_pdf_surface_create(src.c_str(), 200, 100);
        cairo_t* cr = cairo_create(pdf);
        cairo_surface_t* img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 40, 20);
        cairo_t* ic = cairo_create(img);
        cairo_set_source_rgba(ic, 0.9, 0.3, 0.1, 0.8);
        cairo_paint(ic);
        cairo_destroy(ic);
        cairo_save(cr);
        cairo_scale(cr, 5, 5);
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(img);
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 24);
        cairo_set_source_rgb(cr, 0, 0, 0.5);
        cairo_move_to(cr, 20, 60);
        cairo_show_text(cr, "Klimtword");
        cairo_destroy(cr);
        cairo_surface_finish(pdf);
        cairo_surface_destroy(pdf);
    }
    check("pdf place: the test PDF is one", L::is_pdf_file(src) && !L::is_pdf_file((base / "nothing").string()));
    if (!L::pdf_available()) {
        check("pdf place: built without poppler -- a PDF can't be placed (said at configure)", L::pdf_info(src).ok == false);
        return;
    }
    const auto info = L::pdf_info(src);
    check("pdf place: its first page's size in points, its page count", info.ok && std::abs(info.w - 200) < 0.01 &&
          std::abs(info.h - 100) < 0.01 && info.pages == 1, std::to_string(info.w) + " x " + std::to_string(info.h));
    check("pdf place: poppler reads its words", L::pdf_text(src).find("Klimtword") != std::string::npos);
    {
        cairo_surface_t* pv = L::pdf_preview(src, 400);
        check("pdf place: the screen's preview -- the long side at the size asked",
              pv && cairo_image_surface_get_width(pv) == 400 && cairo_image_surface_get_height(pv) == 200);
        if (pv) cairo_surface_destroy(pv);
        cairo_surface_t* rec = L::pdf_recording(src);
        double w = 0, h = 0;
        check("pdf place: for print, a recording (vectors kept) the page's size, tagged with its file",
              rec && cairo_surface_get_type(rec) == CAIRO_SURFACE_TYPE_RECORDING && L::picture_size(rec, w, h) &&
                  std::abs(w - 200) < 0.01 && L::pdf_source(rec) == src);
        cairo_surface_t* im = rec ? L::as_image(rec, 200, 100, 144) : nullptr;
        check("pdf place: as pixels where pixels are needed (EPUB, X-1a) -- at the ppi asked",
              im && cairo_image_surface_get_width(im) == 400 && cairo_image_surface_get_height(im) == 200);
        if (im) cairo_surface_destroy(im);
        if (rec) cairo_surface_destroy(rec);
    }
#ifdef COMPOSIX_HAVE_QPDF
    {   // plate on its own: the page as a form
        std::string why;
        auto rf = plate::pdf_page_form(src, 0, &why);
        check("plate qpdf: the page as a form -- its objects, its box", rf && rf->objects.size() > 2 && std::abs(rf->bbox.w - 200) < 0.01 &&
              std::abs(rf->bbox.h - 100) < 0.01, why);
        check("plate qpdf: no such page / not a PDF -- refused", !plate::pdf_page_form(src, 3) && !plate::pdf_page_form((base / "nothing").string()));
        check("plate qpdf: its page count", plate::pdf_page_count(src) == 1);
        if (rf) {
            plate::Document doc;
            const auto id = doc.add_form(*rf);
            auto& pg = doc.add_page(400, 300);
            pg.form(id, {100, 100, 200, 100});
            const std::string out = (base / "plate_form.pdf").string();
            std::string err;
            const bool ok = doc.save(out, &err);
            const auto b = slurp(out);
            check("plate qpdf: a document with the form saves; its words are text in it (poppler reads them)",
                  ok && b.find("/Fm0") != std::string::npos && L::pdf_text(out).find("Klimtword") != std::string::npos, err);
            plate::RawForm bad = *rf;
            bad.objects[0].refs.push_back(99999);
            bad.objects[0].pieces.push_back("");
            check("plate qpdf: a form whose refs point nowhere is refused", doc.add_form(bad) < 0);
        }
    }
#endif
    // The document: every picture of the sample is the placed PDF.
    {
        core::Doc d;
        core::load_sample(d);
        const L::ImageSource srcf = [&](const core::Asset&, double, double) -> cairo_surface_t* { return L::pdf_recording(src); };
        L::PdfOptions opt;
        L::PdfReport rep;
        std::string err;
        const std::string plain = (base / "plain.pdf").string();
        check("pdf place: the plain PDF -- the placed page replayed as vectors, its words text",
              L::export_pdf(d, plain, opt, srcf, &rep, &err) && L::pdf_text(plain).find("Klimtword") != std::string::npos, err);
#ifdef COMPOSIX_HAVE_QPDF
        const std::string print = (base / "print.pdf").string();
        L::PdfReport prep;
        const bool ok = L::export_print_pdf(d, print, opt, srcf, &prep, &err);
        const auto b = slurp(print);
        bool said = false;
        for (const auto& w : prep.warnings) said = said || w.find("Placed PDFs carried as they are") != std::string::npos;
        check("pdf place: the print PDF -- the page carried as itself (a form), its words text, the report says so",
              ok && b.find("/Subtype /Form") != std::string::npos && L::pdf_text(print).find("Klimtword") != std::string::npos && said, err);
#endif
    }
    fs::remove_all(base, ec);
}

}  // namespace cxtest
