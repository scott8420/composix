// composix_selftest, part 10 (s371): PDFs placed like pictures -- Klimt's go-to
// format. poppler draws them (screen; the plain PDF replays them as vectors),
// qpdf carries the page into the print PDF as a form (type and vectors kept),
// and the PSD reader's s371 fixes are in part 8. Rules, not layouts: the word
// in the placed PDF comes back out of every PDF that should keep it as type.
#include "Selftest.hpp"
#include "layout/PdfPlace.hpp"
#include "layout/Effects.hpp"
#include <gdk-pixbuf/gdk-pixbuf.h>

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
    // ── s375: effects -- drop shadow, feather, blur ─────────────────────────
    {
        std::cout << "\n-- s375: effects --\n";
        namespace D = core::doc;
        core::Doc d;
        core::load_sample(d);
        core::DocJournal j{d};
        const auto pg = D::add_pages(j, d, d.ids_of<core::Page>().back(), 1, "");
        core::Swatch sw;
        sw.name = "fx blue";
        sw.model = core::ColorModel::RGB;
        sw.v = {0, 0, 255, 0};
        sw.preview = 0x0000ff;
        const auto blue = D::add_swatch(j, d, sw);
        const auto fid = pg.empty() ? std::string{} : D::add_frame(j, d, pg[0], core::FrameKind::Shape, {100, 100, 100, 60});
        check("s375 setup: a blank page, a blue box on it", !fid.empty() && !blue.empty());
        if (!fid.empty()) {
            D::edit_frames(j, d, {fid}, "Fill", [&](core::Frame& f) { f.fill = blue; f.stroke.clear(); });
            check("s375 model: no effects by default, none saved", !d.as<core::Frame>(fid)->fx.any() &&
                  core::to_json(d).find("\"fx\"") == std::string::npos);
            // The page drawn at 1 px a point on white; the colour at a point.
            L::FlowCache flows;
            const auto at = [&](double x, double y) {
                cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 300, 260);
                cairo_t* cr = cairo_create(s);
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_paint(cr);
                L::draw_page(cr, d, pg[0], flows, {}, nullptr, {});
                cairo_destroy(cr);
                cairo_surface_flush(s);
                const auto p = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(s) +
                                                                      static_cast<std::ptrdiff_t>(y) * cairo_image_surface_get_stride(s))[static_cast<int>(x)];
                cairo_surface_destroy(s);
                return p & 0xffffff;
            };
            const auto set = [&](const std::function<void(core::Effects&)>& f) {
                D::edit_frames(j, d, {fid}, "Effects", [&](core::Frame& fr) { fr.fx = {}; f(fr.fx); });
            };
            check("s375 none: past the box's corner is paper", at(206, 166) == 0xffffff && at(150, 130) == 0x0000ff);
            set([](core::Effects& e) { e.shadow = true; e.shadow_dx = 8; e.shadow_dy = 8; e.shadow_size = 0; e.shadow_opacity = 1; });
            check("s375 shadow: under the box's corner, offset -- dark", (at(205, 165) & 0xff) < 0x40, std::to_string(at(205, 165)));
            check("s375 shadow: ... not before the box", at(96, 96) == 0xffffff);
            check("s375 shadow: the box itself still blue, on top", at(150, 130) == 0x0000ff);
            set([](core::Effects& e) { e.blur = 8; });
            check("s375 blur: the box spills past its edge", at(97, 130) != 0xffffff, std::to_string(at(97, 130)));
            check("s375 blur: its middle still blue", at(150, 130) == 0x0000ff);
            set([](core::Effects& e) { e.feather = 12; });
            check("s375 feather: nothing past the edge", at(97, 130) == 0xffffff);
            check("s375 feather: just inside the edge, faded", ((at(101, 130) >> 16) & 0xff) > 0x80, std::to_string(at(101, 130)));
            check("s375 feather: the middle full blue", at(150, 130) == 0x0000ff);
            set([&](core::Effects& e) { e.shadow = true; e.shadow_swatch = blue; e.blur = 2; e.feather = 3; });
            {
                core::Doc back;
                std::string err;
                check("s375 json: effects kept", core::from_json(back, core::to_json(d), &err) && back.as<core::Frame>(fid)->fx == d.as<core::Frame>(fid)->fx, err);
            }
            const auto before = d.as<core::Frame>(fid)->fx;
            j.undo();
            check("s375 undo: one step puts the effects back", d.as<core::Frame>(fid)->fx.feather == 12 && !d.as<core::Frame>(fid)->fx.shadow);
            j.redo();
            check("s375 redo", d.as<core::Frame>(fid)->fx == before);
            {   // the print PDF: the frame a picture with its see-through kept; the report says so
                L::PdfOptions opt;
                opt.only = {pg[0]};
                opt.compress = false;
                L::PdfReport rep;
                std::string err;
                const std::string out = (base / "fx.pdf").string();
                const bool ok = L::export_print_pdf(d, out, opt, {}, &rep, &err);
                bool said = false;
                for (const auto& w : rep.warnings) said = said || w.find("Frames with effects drawn as 300 ppi pictures") != std::string::npos;
                const auto b = slurp(out);
                check("s375 print PDF: the frame a picture, its see-through a soft mask, the report says so",
                      ok && said && b.find("/SMask") != std::string::npos, err);
            }
            {
                cairo_surface_t* a = cairo_image_surface_create(CAIRO_FORMAT_A8, 41, 41);
                cairo_surface_flush(a);
                unsigned char* px = cairo_image_surface_get_data(a);
                const int st = cairo_image_surface_get_stride(a);
                for (int y = 15; y < 26; ++y) for (int x = 15; x < 26; ++x) px[y * st + x] = 255;
                cairo_surface_mark_dirty(a);
                L::blur_a8(a, 2);
                long sum = 0;
                for (int y = 0; y < 41; ++y) for (int x = 0; x < 41; ++x) sum += px[y * st + x];
                check("s375 blur_a8: a square softened -- its middle near full, past its edge some, the ink kept",
                      px[20 * st + 20] > 240 && px[20 * st + 13] > 0 && px[20 * st + 13] < 128 && std::abs(sum - 121L * 255) < 121L * 255 / 20,
                      std::to_string(sum) + " mid " + std::to_string(px[20 * st + 20]) + " out " + std::to_string(px[20 * st + 13]));
                cairo_surface_destroy(a);
            }
            {   // the Inspector: an Effects group -- Shadow on shows its rows
                const auto items = core::frame_items(d, {fid}, "");
                bool shadow = false, colour = false, feather = false, grouped = true;
                for (const auto& f : items.front().fields) {
                    shadow = shadow || (f.edit == "fx_shadow" && f.value == "On");
                    colour = colour || (f.edit == "fx_swatch" && f.value == "fx blue");
                    feather = feather || (f.edit == "fx_feather" && f.value == "3 pt");
                    if (f.edit.rfind("fx_", 0) == 0) grouped = grouped && f.group == "Effects";
                }
                check("s375 inspector: Shadow, its colour, Feather -- under Effects", shadow && colour && feather && grouped);
            }
            check("s375 effects: through the door", d.strays() == 0);
        }
    }
    // ── s377: pages as PNG / JPEG ───────────────────────────────────────────
    {
        std::cout << "\n-- s377: image export --\n";
        core::Doc d;
        core::load_sample(d);
        const auto pg = d.pages().at(4);
        const auto* page = d.as<core::Page>(pg);
        const auto size = [&](const std::string& f) { std::error_code e2; return fs::exists(f, e2) ? static_cast<long>(fs::file_size(f, e2)) : -1L; };
        const auto dims = [](const std::string& f, int& w, int& h) {
            GdkPixbuf* pb = gdk_pixbuf_new_from_file(f.c_str(), nullptr);
            if (!pb) return false;
            w = gdk_pixbuf_get_width(pb);
            h = gdk_pixbuf_get_height(pb);
            g_object_unref(pb);
            return true;
        };
        L::ImageOptions o;
        o.pages = {pg};
        o.ppi = 144;
        std::string err;
        L::ImageReport rep;
        const std::string p9 = (base / "p9.png").string(), p0 = (base / "p0.png").string();
        o.level = 9;
        const bool a = L::export_images(d, p9, o, {}, &rep, &err);
        o.level = 0;
        const bool b = L::export_images(d, p0, o, {}, nullptr, &err);
        int w = 0, h = 0;
        check("s377 png: one page, one file, its size at 144 ppi", a && b && rep.files.size() == 1 && rep.files[0] == p9 && dims(p9, w, h) &&
              w == static_cast<int>(std::lround(page->w * 2)) && h == static_cast<int>(std::lround(page->h * 2)), err + " " + std::to_string(w) + "x" + std::to_string(h));
        check("s377 png: compression 9 smaller than 0", size(p9) > 0 && size(p9) < size(p0), std::to_string(size(p9)) + " / " + std::to_string(size(p0)));
        check("s377 png: the ppi written (pHYs)", slurp(p9).find("pHYs") != std::string::npos);
        const std::string j20 = (base / "q20.jpg").string(), j95 = (base / "q95.jpg").string();
        o.jpeg = true;
        o.quality = 20;
        const bool c = L::export_images(d, j20, o, {}, nullptr, &err);
        o.quality = 95;
        const bool e = L::export_images(d, j95, o, {}, nullptr, &err);
        check("s377 jpeg: written, quality 20 smaller than 95", c && e && slurp(j20).rfind("\xff\xd8", 0) == 0 && size(j20) < size(j95),
              err + " " + std::to_string(size(j20)) + " / " + std::to_string(size(j95)));
        o.jpeg = false;
        o.bleed = true;
        o.ppi = 72;
        const std::string pb = (base / "bleed.png").string();
        check("s377 bleed: the page and its bleed", L::export_images(d, pb, o, {}, nullptr, &err) && dims(pb, w, h) &&
              w == static_cast<int>(std::lround(page->w + 2 * core::bleed_of(d, pg))), std::to_string(w));
        const auto names = L::image_paths(d, (base / "book.png").string(), {d.pages()[0], d.pages()[5]});
        check("s377 several pages: each its own file, named by folio", names.size() == 2 &&
              names[0] == (base / ("book-" + d.folio(d.pages()[0]) + ".png")).string() && names[1] == (base / ("book-" + d.folio(d.pages()[5]) + ".png")).string(),
              names.empty() ? "" : names[0]);
    }
    // ── s378 (Scott): a paragraph's own leading -- under Size when typing ──
    {
        std::cout << "\n-- s378: a paragraph's own leading --\n";
        core::Doc d;
        core::DocJournal j{d};
        d.set_door([&j] { return j.open(); });
        core::load_sample(d);
        const auto row = [](const std::vector<core::Field>& fs, const std::string& k) -> const core::Field* {
            for (const auto& f : fs) if (f.edit == k) return &f;
            return nullptr;
        };
        auto fs = core::text_fields(d, "story.1", {3, 0}, {3, 0});
        const auto at = [&](const std::string& k) { for (std::size_t i = 0; i < fs.size(); ++i) if (fs[i].edit == k) return static_cast<long>(i); return -1L; };
        check("s378 row: Leading right under Size", row(fs, "pleading") && at("pleading") == at("lsize") + 1, std::to_string(at("pleading")));
        check("s378 row: Style's when the paragraph has none; typed", row(fs, "pleading") && row(fs, "pleading")->value == "Style's" && row(fs, "pleading")->unit == 1);
        const auto line_h = [&](int para) {
            const auto fl = L::flow_story(d, "story.1");
            for (const auto& ft : fl.frames) for (const auto& l : ft.lines) if (l.para == para && l.cap == 0) return l.h;
            return -1.0;
        };
        const double h0 = line_h(3), h4 = line_h(4);
        const auto n0 = j.size();
        check("s378 set: one step", core::doc::set_para_local(j, d, "story.1", {3, 0}, {3, 0}, "Leading", [](core::ParaLocal& o) { o.leading = 30; }) &&
                                    j.size() == n0 + 1);
        check("s378 layout: its lines 30 pt apart; the next paragraph's as they were", std::abs(line_h(3) - 30) < 0.01 && std::abs(line_h(4) - h4) < 0.01,
              std::to_string(line_h(3)) + " / " + std::to_string(line_h(4)) + " was " + std::to_string(h4));
        fs = core::text_fields(d, "story.1", {3, 0}, {3, 0});
        check("s378 row: shows its own", row(fs, "pleading") && row(fs, "pleading")->value == "30 pt", row(fs, "pleading") ? row(fs, "pleading")->value : "");
        check("s378 row: Mixed over paragraphs that differ", row(core::text_fields(d, "story.1", {3, 0}, {4, 0}), "pleading")->value == core::kMixed);
        check("s378 save / read back", [&] {
            core::Doc back;
            return core::from_json(back, core::to_json(d)) && back.as<core::Story>("story.1")->paras.at(3).over.leading == 30.0; }());
        check("s378 back to the style's", core::doc::clear_para_local(j, d, "story.1", {3, 0}, {3, 0}, {"leading"}) &&
                                          d.as<core::Story>("story.1")->paras.at(3).over.empty() && std::abs(line_h(3) - h0) < 0.01);
        j.undo();
        check("s378 undo: its own again", d.as<core::Story>("story.1")->paras.at(3).over.leading == 30.0);

        // s378b (Scott): the words' own font, above Size; and the canvas's page picture follows what's set in place
        const std::vector<std::string> fams{"Serif", "Sans", "Monospace"};
        fs = core::text_fields(d, "story.1", {3, 0}, {3, 5}, &fams);
        check("s378b row: Font right above Size, Style's, the families offered",
              row(fs, "lfont") && at("lfont") + 1 == at("lsize") && row(fs, "lfont")->value == "Style's" && row(fs, "lfont")->choices.size() == 4,
              std::to_string(at("lfont")) + " " + std::to_string(at("lsize")));
        L::FlowCache fc;
        std::string pg;
        for (const auto& ft : fc.get(d, "story.1").frames) for (const auto& l : ft.lines) if (l.para == 3 && pg.empty()) pg = d.as<core::Frame>(ft.frame)->owner;
        const auto k0 = L::page_key(d, fc, pg);
        check("s378b set: one step", core::doc::set_local(j, d, "story.1", {3, 0}, {3, 5}, "Font", [](core::Local& l) { l.family = "Monospace"; }));
        fs = core::text_fields(d, "story.1", {3, 0}, {3, 5}, &fams);
        check("s378b row: shows its own", row(fs, "lfont")->value == "Monospace");
        L::FlowCache fc2;
        check("s378b the page's key moves (the canvas draws it again)", !pg.empty() && !(L::page_key(d, fc2, pg) == k0), pg);
        check("s378b save / read back", [&] {
            core::Doc back;
            if (!core::from_json(back, core::to_json(d))) return false;
            const auto& r = back.as<core::Story>("story.1")->paras.at(3).runs;
            return std::any_of(r.begin(), r.end(), [](const core::Run& x) { return x.local.family == "Monospace"; }); }());
        j.undo();
        L::FlowCache fc3;
        const auto k1 = L::page_key(d, fc3, pg);
        check("s378b undo: the key as it was", k1 == k0);
        core::doc::set_local(j, d, "story.1", {3, 0}, {3, 5}, "Underline", [](core::Local& l) { l.underline = 1; });
        L::FlowCache fc4;
        check("s378b an underline set in place (no line moves): the key moves too", !(L::page_key(d, fc4, pg) == k0));
        j.undo();
        core::doc::set_para_local(j, d, "story.1", {3, 0}, {3, 0}, "Alignment", [](core::ParaLocal& o) { o.align = core::Align::Right; });
        L::FlowCache fc5;
        check("s378b a paragraph set right: the key moves", !(L::page_key(d, fc5, pg) == k0));
    }
    fs::remove_all(base, ec);
}

}  // namespace cxtest
