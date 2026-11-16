#include <filesystem>
#include "views/Math.hpp"
#include "Shell.hpp"
#include "Log.hpp"
#include "layout/BigBook.hpp"
#include "layout/OdtImport.hpp"
#include "core/Odt.hpp"
#include <gtkmm/filedialog.h>
#include <gtkmm/filefilter.h>
#include <fstream>
#include <sstream>
#include <glibmm/miscutils.h>
#include <chrono>
#include <gtkmm/adjustment.h>
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/checkbutton.h>
#include <gtkmm/dropdown.h>
#include <gtkmm/entry.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/grid.h>
#include <gtkmm/label.h>
#include <gtkmm/spinbutton.h>
#include <gtkmm/stringlist.h>
#include <gtkmm/window.h>
#include <cmath>
#include <memory>

// Shell_new.cpp -- HANDLERS + HELPERS for s019: File > New (the sheet that
// sets up a blank document) and Help > Open Sample Book.

namespace composix {

void Shell::on_new() {  // handler
    confirm_discard([this] { show_new_sheet(); });
}

// s145 (Scott): Close Project -- unsaved changes asked about first; then an
// empty Untitled document, not saved, clean until it's changed (then dirty:
// Save, closing and quitting ask as usual). s146 (Scott: "nothing but the
// bare minimum"): one page (a document's section starts on one), its master
// with the margins only -- no text frames, no folio, no story -- the
// colours and the base styles; the New sheet's trim, margins and units.
void Shell::on_close_project() {  // handler
    confirm_discard([this] {
        core::Doc fresh;
        core::NewDoc n = core::new_from_settings(m_settings);
        n.title = "Untitled";
        n.pages = 1;
        n.text_frames = false;
        n.folios = false;
        n.head = 0;   // s276: bare -- no running head either
        if (!core::new_document(fresh, n)) {   // the remembered choices refused: the defaults
            n = core::NewDoc{};
            n.pages = 1;
            n.text_frames = false;
            n.folios = false;
            core::new_document(fresh, n);
        }
        const std::string was = m_project_dir;
        adopt(fresh, "");
        if (auto lg = log::get(log::Area::Io)) lg->info("closed '{}' -> Untitled", was.empty() ? std::string("(not saved)") : was);
    });
}

void Shell::on_sample() {  // handler
    confirm_discard([this] {
        core::Doc fresh;
        core::load_sample(fresh);
        adopt(fresh, "");
        if (auto lg = log::get(log::Area::Shell)) lg->info("opened the sample book");
    });
}

// s100: the generated long book -- ~400 pages fitted by flowing them, so
// making it takes a while (the window waits; the first time only). Its
// pictures are drawn into the cache folder and linked from there, and the
// book is kept there as a project to read back next time. It opens unsaved
// (Save As puts it somewhere of your own); delete the folder to make it anew.
void Shell::on_big_book() {  // handler
    confirm_discard([this] {
        // s102: made (or read back) on a worker with a progress bar; the
        // window's own layout of it after, under the same dialog.
        struct Out {
            core::Doc               doc;
            layout::FlowCache       flows;   // laid out on the worker too
            layout::BigBookInfo     info;
            bool                    read = false;
            std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        };
        auto out = std::make_shared<Out>();
        const std::string dir = Glib::build_filename(Glib::get_user_cache_dir(), "composix", "big-book");
        busy_thread("Opening the Big Test Book", "Reading it back\u2026",
            [out, dir](const Report& report) {
                const std::string kept = Glib::build_filename(dir, "book-s100");   // the generator's version
                std::string err;
                out->read = core::load_project(out->doc, kept, &err);
                double base = 0;   // where the layout's share of the bar starts
                if (!out->read) {
                    layout::BigBookOpts o;
                    o.picture_dir = dir;
                    o.progress = [&](double f, const std::string& line) { report(0.7 * f, line); };
                    out->info = layout::load_big_book(out->doc, o);
                    report(0.7, "Keeping it for next time\u2026");
                    if (!core::save_project(out->doc, kept, &err))
                        if (auto lg = log::get(log::Area::Io)) lg->warn("big test book: not kept ({})", err);
                    base = 0.7;
                }
                const auto pages = out->doc.pages().size();
                layout::flow_all(out->doc, out->flows, [&](int done, int total) {
                    report(base + (1 - base) * done / total, "Laying out page " +
                           std::to_string(std::max<std::size_t>(1, pages * done / total)) + " of " + std::to_string(pages) + "\u2026");
                });
            },
            "Showing it\u2026",
            [this, out] {
                const auto pages = out->doc.pages().size();
                adopt(out->doc, "", &out->flows);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - out->t0).count();
                if (auto lg = log::get(log::Area::Shell))
                    lg->info("opened the big test book: {} pages -- {} -- ready in {:.0f} ms", pages,
                             out->read ? "read back" : "made (" + std::to_string(out->info.rounds) + " chapter flows, " +
                                                           std::to_string(out->info.whole) + " whole)", ms);
            });
    });
}

// s238 (T2): an OpenDocument text brought in as a new document -- read and
// set on a worker under a progress bar (Scott: long work keeps the user
// told), then what came in and what didn't, said.
void Shell::on_import_odt() {  // handler
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Import an OpenDocument text");
    auto filter = Gtk::FileFilter::create();
    filter->set_name("OpenDocument text (.odt, .fodt)");
    filter->add_pattern("*.odt");
    filter->add_pattern("*.ODT");
    filter->add_pattern("*.fodt");
    filter->add_mime_type("application/vnd.oasis.opendocument.text");
    dialog->set_default_filter(filter);
    dialog->open(*this, [this, dialog](const Glib::RefPtr<Gio::AsyncResult>& result) {
        std::string path;
        try {
            auto f = dialog->open_finish(result);
            if (f) path = f->get_path();
        } catch (const Glib::Error& e) {
            if (auto lg = log::get(log::Area::Io)) lg->info("import odt: dismissed ({})", e.what());
            return;
        }
        if (path.empty()) return;
        confirm_discard([this, path] { show_import_odt_sheet(path); });
    });
}

// s370: a Folio project -- its folder picked, read on a worker (as an ODT is,
// through the same book), shown, and said what it held.
void Shell::on_import_folio() {  // handler
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Import a Folio project (its .folio folder)");
    dialog->select_folder(*this, [this, dialog](const Glib::RefPtr<Gio::AsyncResult>& result) {
        std::string dir;
        try {
            auto f = dialog->select_folder_finish(result);
            if (f) dir = f->get_path();
        } catch (const Glib::Error& e) {
            if (auto lg = log::get(log::Area::Io)) lg->info("import folio: dismissed ({})", e.what());
            return;
        }
        if (dir.empty()) return;
        confirm_discard([this, dir] { import_folio_dir(dir); });
    });
}

void Shell::import_folio_dir(const std::string& dir) {  // helper
    struct Out {
        core::Doc          doc;
        layout::FlowCache  flows;
        layout::OdtInfo    info;
        core::folio::Info  folio;
        std::string        err;
        bool               ok = false;
    };
    auto out = std::make_shared<Out>();
    const std::string name = Glib::path_get_basename(dir);
    busy_thread("Importing \u201c" + name + "\u201d", "Reading its manuscript\u2026",
        [out, dir](const Report& report) {
            layout::OdtOptions o;
            o.progress = [&](double f, const std::string& line) { report(0.05 + 0.7 * f, line); };
            out->ok = layout::import_folio(out->doc, dir, &out->info, &out->folio, o, &out->err);
            if (!out->ok) return;
            const auto pages = out->doc.pages().size();
            layout::flow_all(out->doc, out->flows, [&](int done, int total) {
                report(0.75 + 0.25 * done / std::max(1, total), "Laying out page " +
                       std::to_string(std::max<std::size_t>(1, pages * static_cast<std::size_t>(done) / static_cast<std::size_t>(std::max(1, total)))) +
                       " of " + std::to_string(pages) + "\u2026");
            });
        },
        "Showing it\u2026",
        [this, out, name] {
            if (!out->ok) {
                alert("Couldn\u2019t import \u201c" + name + "\u201d", out->err.empty() ? "It isn't a Folio project." : "It has " + out->err + ".");
                return;
            }
            adopt(out->doc, "", &out->flows);
            set_dirty(true);   // not saved anywhere yet: Save As asks where
            const auto& f = out->folio;
            std::string detail = "\u201c" + f.title + "\u201d" + (f.author.empty() ? std::string() : " by " + f.author) + ": " +
                                 std::to_string(out->doc.pages().size()) + " pages, " + std::to_string(f.chapters) +
                                 (f.chapters == 1 ? " chapter, " : " chapters, ") + std::to_string(f.scenes) + (f.scenes == 1 ? " scene, " : " scenes, ") +
                                 std::to_string(f.words) + " words.";
            if (f.empty_chapters) detail += "\n\u2022 " + std::to_string(f.empty_chapters) + (f.empty_chapters == 1 ? " chapter has" : " chapters have") +
                                            " no words yet -- its heading is set, on a page of its own.";
            if (f.left_out) detail += "\n\u2022 " + std::to_string(f.left_out) + (f.left_out == 1 ? " part" : " parts") + " marked not for export left out.";
            detail += "\nA 6 \u00d7 9 in book: the Document item\u2019s Book size changes it. Its styles are Folio's (Body Text, Centered) and a book's "
                      "(Heading 1, Subtitle, Scene Break, Title...).";
            alert("Imported \u201c" + name + "\u201d", detail);
            if (auto lg = log::get(log::Area::Io))
                lg->info("import folio '{}': {} chapters, {} scenes, {} words", name, f.chapters, f.scenes, f.words);
        });
}

namespace { Gtk::Label* label(const std::string& text); }   // (below)

// s247: how an ODT comes in -- its pictures (a folder of their own, a folder
// beside the file, or left out) and its front matter as a section; kept
// between runs.
void Shell::show_import_odt_sheet(const std::string& path) {  // helper
    m_import_sheet = std::make_unique<Gtk::Window>();
    auto& win = *m_import_sheet;
    win.set_name("import_odt");
    win.set_title("Import ODT");
    win.set_modal(true);
    win.set_transient_for(*this);
    win.set_resizable(false);
    win.set_hide_on_close(true);
    auto box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 10);
    box->set_name("import_odt.box");
    box->add_css_class("cx-export");
    box->set_margin(18);
    auto head = Gtk::make_managed<Gtk::Label>("Import \u201c" + Glib::path_get_basename(path) + "\u201d");
    head->set_name("import_odt.title_label");
    head->add_css_class("cx-export-title");
    head->set_xalign(0);
    box->append(*head);
    auto grid = Gtk::make_managed<Gtk::Grid>();
    grid->set_name("import_odt.grid");
    grid->set_row_spacing(8);
    grid->set_column_spacing(8);
    auto pics = Gtk::make_managed<Gtk::DropDown>(Gtk::StringList::create(
        {"Linked, in a folder of their own", "Linked, in a folder beside the file", "Left out"}));
    pics->set_name("import_odt.pictures");
    pics->set_selected(static_cast<guint>(core::setting_int(m_settings, "import.odt.pictures", 0, 0, 2)));
    grid->attach(*label("Pictures"), 0, 0);
    grid->attach(*pics, 1, 0);
    auto secs = Gtk::make_managed<Gtk::CheckButton>("Front matter its own section (i, ii, iii), the body from 1");
    secs->set_name("import_odt.sections");
    secs->set_active(core::setting_int(m_settings, "import.odt.sections", 1, 0, 1) == 1);
    grid->attach(*secs, 1, 1);
    box->append(*grid);
    auto note = Gtk::make_managed<Gtk::Label>();
    note->set_name("import_odt.note");
    note->add_css_class("cx-export-note");
    note->set_xalign(0);
    note->set_wrap(true);
    note->set_max_width_chars(48);
    const auto beside = (std::filesystem::path(path).parent_path() / (std::filesystem::path(path).stem().string() + " pictures")).string();
    const auto say = [note, pics, beside] {
        const auto i = pics->get_selected();
        note->set_text(i == 0 ? "Written to ~/.local/share/composix/imported/ and linked; Embed them (Links & Assets) once it's saved."
                       : i == 1 ? "Written to \u201c" + beside + "\u201d and linked."
                                : "Not brought in; the summary counts them.");
    };
    say();
    pics->property_selected().signal_changed().connect(say);
    box->append(*note);
    auto buttons = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    buttons->set_halign(Gtk::Align::END);
    auto cancel = Gtk::make_managed<Gtk::Button>("Cancel");
    cancel->set_name("import_odt.cancel");
    auto go = Gtk::make_managed<Gtk::Button>("Import");
    go->set_name("import_odt.import");
    go->add_css_class("suggested-action");
    buttons->append(*cancel);
    buttons->append(*go);
    box->append(*buttons);
    win.set_child(*box);
    win.set_default_widget(*go);
    cancel->signal_clicked().connect([this] { m_import_sheet->set_visible(false); });
    go->signal_clicked().connect([this, path, pics, secs] {
        const int p = static_cast<int>(pics->get_selected());
        const bool s = secs->get_active();
        m_settings["import.odt.pictures"] = std::to_string(p);
        m_settings["import.odt.sections"] = s ? "1" : "0";
        core::save_settings(m_settings_file, m_settings);
        m_import_sheet->set_visible(false);
        Glib::signal_idle().connect_once([this, path, p, s] { import_odt_file(path, p, s); });
    });
    win.present();
}

void Shell::import_odt_file(const std::string& path, int pictures, bool sections) {  // helper
    struct Out {
        core::Doc         doc;
        layout::FlowCache flows;
        layout::OdtInfo   info;
        std::string       err;
        bool              ok = false;
    };
    auto out = std::make_shared<Out>();
    const std::string name = Glib::path_get_basename(path);
    // s246: its pictures written to a folder of their own (linked from there; Embed in Links & Assets keeps them in the file)
    std::string pics;
    {
        std::string stem = std::filesystem::path(path).stem().string();
        if (stem.empty()) stem = "imported";
        const auto root = pictures == 1 ? std::filesystem::path(path).parent_path() : std::filesystem::path(Glib::get_user_data_dir()) / "composix" / "imported";
        const std::string name0 = pictures == 1 ? stem + " pictures" : stem;
        auto dir = root / name0;
        for (int n = 2; std::filesystem::exists(dir) && n < 1000; ++n) dir = root / (name0 + "-" + std::to_string(n));
        if (pictures != 2) pics = dir.string();
    }
    busy_thread("Importing \u201c" + name + "\u201d", "Reading it\u2026",
        [out, path, pics, sections](const Report& report) {
            std::string bytes;
            {
                std::ifstream in(path, std::ios::binary);
                if (!in) { out->err = "it couldn't be opened"; return; }
                std::ostringstream ss;
                ss << in.rdbuf();
                bytes = ss.str();
            }
            report(0.04, "Reading its styles and text\u2026");
            const auto book = core::odt::read(bytes, &out->err);
            if (!book) return;
            layout::OdtOptions o;
            o.picture_dir = pics;
            o.sections = sections;
            o.progress = [&](double f, const std::string& line) { report(0.05 + 0.7 * f, line); };
            out->ok = layout::import_odt(out->doc, *book, &out->info, o, &out->err);
            if (!out->ok) return;
            const auto pages = out->doc.pages().size();
            layout::flow_all(out->doc, out->flows, [&](int done, int total) {
                report(0.75 + 0.25 * done / std::max(1, total), "Laying out page " +
                       std::to_string(std::max<std::size_t>(1, pages * static_cast<std::size_t>(done) / static_cast<std::size_t>(std::max(1, total)))) +
                       " of " + std::to_string(pages) + "\u2026");
            });
        },
        "Showing it\u2026",
        [this, out, name, pics] {
            if (!out->ok) {
                alert("Couldn\u2019t import \u201c" + name + "\u201d", out->err.empty() ? "It isn't an OpenDocument text." : "It " + out->err + ".");
                return;
            }
            adopt(out->doc, "", &out->flows);
            set_dirty(true);   // not saved anywhere yet: Save As asks where
            const auto& i = out->info;
            std::string detail = std::to_string(i.pages) + (i.pages == 1 ? " page, " : " pages, ") + std::to_string(i.paragraphs) + " paragraphs, " +
                                 std::to_string(i.styles) + " styles";
            if (i.chapters) detail += ", " + std::to_string(i.chapters) + (i.chapters == 1 ? " chapter" : " chapters");
            if (i.notes) detail += ", " + std::to_string(i.notes) + (i.notes == 1 ? " note" : " notes");
            if (i.placed) detail += ", " + std::to_string(i.placed) + (i.placed == 1 ? " picture" : " pictures");   // s246
            if (i.lists) detail += ", " + std::to_string(i.lists) + (i.lists == 1 ? " list style" : " list styles");   // s243
            if (i.headers) detail += i.masters > 1 ? "; its headers / footers on " + std::to_string(i.masters) + " masters (one a page style)"
                                                   : std::string("; its header / footer on the master");   // s270
            if (i.contents_lists) detail += i.contents_lists == 1 ? "; its table of contents a contents list, built"
                                                                  : "; its " + std::to_string(i.contents_lists) + " tables of contents as contents lists, built";   // s272
            if (i.indexes) detail += "; its index built from " + std::to_string(i.index_marks) + (i.index_marks == 1 ? " mark" : " marks");   // s286
            else if (i.index_marks) detail += "; " + std::to_string(i.index_marks) + (i.index_marks == 1 ? " index mark" : " index marks") + " kept";
            if (i.sources) detail += "; " + std::to_string(i.sources) + (i.sources == 1 ? " source" : " sources") + " cited " +
                                     std::to_string(i.citations) + (i.citations == 1 ? " time" : " times") + (i.bibliographies ? ", a bibliography" : "");   // s291
            if (i.front_matter) detail += "; front matter and body as sections";
            detail += ".";
            if (i.placed) {
                std::string shown = pics;   // the home folder as ~ (a long path doesn't wrap)
                const std::string home = Glib::get_home_dir();
                if (!home.empty() && shown.rfind(home + "/", 0) == 0) shown = "~" + shown.substr(home.size());
                detail += "\nIts pictures are linked from " + shown + " \u2014 Embed them (Links & Assets) to keep them in the file.";
            }
            for (const auto& s : i.notes_said) detail += "\n\u2022 " + s;
            alert("Imported \u201c" + name + "\u201d", detail);
            if (auto lg = log::get(log::Area::Io)) lg->info("import odt '{}': {} pages, {} paragraphs, {} styles", name, i.pages, i.paragraphs, i.styles);
        });
}

namespace {
// The sheet's widgets, held while it lives (the window owns them).
struct NewForm {
    Gtk::Entry*       title = nullptr;
    Gtk::DropDown*    size = nullptr;
    Gtk::SpinButton*  w = nullptr;
    Gtk::SpinButton*  h = nullptr;
    Gtk::SpinButton*  pages = nullptr;
    Gtk::CheckButton* facing = nullptr;
    Gtk::SpinButton*  top = nullptr;
    Gtk::SpinButton*  bottom = nullptr;
    Gtk::SpinButton*  inside = nullptr;
    Gtk::SpinButton*  outside = nullptr;
    Gtk::Label*       inside_lab = nullptr;
    Gtk::Label*       outside_lab = nullptr;
    Gtk::SpinButton*  columns = nullptr;
    Gtk::SpinButton*  gutter = nullptr;
    Gtk::SpinButton*  bleed = nullptr;
    Gtk::CheckButton* frames = nullptr;
    Gtk::DropDown*    folios = nullptr;   // s276: page numbers -- none / centred / outside corners
    Gtk::DropDown*    head = nullptr;     // s276: a running head
    Gtk::DropDown*    units = nullptr;   // s079: the sheet's (and the document's) unit
    core::Units       u = core::Units::Inches;
    Gtk::Label*       wh_unit = nullptr;
    Gtk::Label*       bleed_lab = nullptr;
    Gtk::Label*       note = nullptr;
    Gtk::Button*      go = nullptr;
    bool              syncing = false;

    core::NewDoc read() const {
        const double in = core::unit_pt(u);   // s079: the boxes are in the sheet's unit
        core::NewDoc n;
        n.title = title->get_text();
        n.trim_w = w->get_value() * in;
        n.trim_h = h->get_value() * in;
        n.pages = pages->get_value_as_int();
        n.facing = facing->get_active();
        n.margins = {top->get_value() * in, bottom->get_value() * in, inside->get_value() * in, outside->get_value() * in};
        n.columns = columns->get_value_as_int();
        n.gutter = gutter->get_value();
        n.bleed = bleed->get_value() * in;
        n.text_frames = frames->get_active();
        n.folios = folios->get_selected() > 0;   // s276
        n.folio_outside = folios->get_selected() == 2;
        n.head = static_cast<int>(std::min(3u, head->get_selected()));
        n.units = u;
        return n;
    }
    // s079: the length boxes in unit `to` -- values kept as lengths, ranges,
    // steps and decimals to suit it.
    void set_unit(core::Units to) {
        const double from_pt = core::unit_pt(u), to_pt = core::unit_pt(to);
        struct B { Gtk::SpinButton* s; double lo_in, hi_in; };
        const B boxes[] = {{w, 1, 50}, {h, 1, 50}, {top, 0, 10}, {bottom, 0, 10}, {inside, 0, 10}, {outside, 0, 10}, {bleed, 0, 1}};
        double step = 0.125;
        int digits = 3;
        switch (to) {
        case core::Units::Millimetres: step = 1; digits = 2; break;
        case core::Units::Picas:       step = 1; digits = 2; break;
        case core::Units::Points:      step = 1; digits = 1; break;
        default: break;
        }
        for (const auto& b : boxes) {
            const double pts = b.s->get_value() * from_pt;
            const double st = (b.s == bleed && to == core::Units::Inches) ? 0.0625 : step;
            b.s->set_digits(static_cast<guint>(b.s == bleed && to == core::Units::Inches ? 4 : digits));
            b.s->set_adjustment(Gtk::Adjustment::create(pts / to_pt, b.lo_in * core::kPt / to_pt, b.hi_in * core::kPt / to_pt, st, st * 4));
        }
        u = to;
        if (wh_unit) wh_unit->set_text(core::unit_name(to));
        if (bleed_lab) bleed_lab->set_text("Bleed (" + core::unit_name(to) + ")");
    }
};

Gtk::SpinButton* spin(const std::string& name, double lo, double hi, double step, int digits, double v) {
    auto s = Gtk::make_managed<Gtk::SpinButton>(Gtk::Adjustment::create(v, lo, hi, step, step * 4), step, digits);
    views::allow_math(*s);   // s349: math in the field
    s->set_name(name);
    s->set_numeric(true);
    s->set_width_chars(6);
    return s;
}

Gtk::Label* label(const std::string& text) {
    auto l = Gtk::make_managed<Gtk::Label>(text);
    l->add_css_class("cx-field-label");
    l->set_xalign(1);
    return l;
}
}  // namespace

// The sheet: name, size (book trims or custom), pages, facing, margins,
// columns, bleed, a text frame on every page. Create makes it; the choices
// stay for the session.
void Shell::show_new_sheet() {  // helper
    const double in = core::kPt;
    const auto& presets = core::trim_presets();
    m_new = std::make_unique<Gtk::Window>();
    auto& win = *m_new;
    win.set_name("new");
    win.set_title("New Document");
    win.set_modal(true);
    win.set_resizable(false);
    win.set_hide_on_close(true);
    auto f = std::make_shared<NewForm>();

    auto box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 10);
    box->set_name("new.box");
    box->add_css_class("cx-export");
    box->set_margin(18);
    auto head = Gtk::make_managed<Gtk::Label>("New Document");
    head->set_name("new.title_label");
    head->add_css_class("cx-export-title");
    head->set_xalign(0);
    box->append(*head);

    auto grid = Gtk::make_managed<Gtk::Grid>();
    grid->set_name("new.grid");
    grid->set_row_spacing(8);
    grid->set_column_spacing(8);
    int row = 0;
    const auto put = [&](const std::string& text, Gtk::Widget& w, int span = 3) {
        grid->attach(*label(text), 0, row);
        grid->attach(w, 1, row, span);
        ++row;
    };

    f->title = Gtk::make_managed<Gtk::Entry>();
    f->title->set_name("new.name");
    f->title->set_text(m_newdoc.title);
    f->title->set_hexpand(true);
    put("Name", *f->title);

    std::vector<Glib::ustring> names;
    for (const auto& p : presets) names.push_back(p.label);
    names.push_back("Custom");
    f->size = Gtk::make_managed<Gtk::DropDown>(Gtk::StringList::create(names));
    f->size->set_name("new.size");
    put("Size", *f->size);

    f->w = spin("new.width", 1, 50, 0.125, 3, m_newdoc.trim_w / in);
    f->h = spin("new.height", 1, 50, 0.125, 3, m_newdoc.trim_h / in);
    {
        auto wh = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 6);
        wh->set_name("new.wh");
        auto x = Gtk::make_managed<Gtk::Label>("×");
        auto unit = Gtk::make_managed<Gtk::Label>("in");
        unit->add_css_class("cx-field-label");
        f->wh_unit = unit;
        wh->append(*f->w);
        wh->append(*x);
        wh->append(*f->h);
        wh->append(*unit);
        put("W × H", *wh);
    }

    f->pages = spin("new.pages", 1, 2000, 1, 0, m_newdoc.pages);
    f->facing = Gtk::make_managed<Gtk::CheckButton>("Facing pages");
    f->facing->set_name("new.facing");
    f->facing->set_active(m_newdoc.facing);
    {
        auto pr = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 12);
        pr->append(*f->pages);
        pr->append(*f->facing);
        put("Pages", *pr);
    }

    // Margins: two rows of two; inside / outside read left / right unfaced.
    const auto& mg = m_newdoc.margins;
    f->top = spin("new.top", 0, 10, 0.125, 3, mg.top / in);
    f->bottom = spin("new.bottom", 0, 10, 0.125, 3, mg.bottom / in);
    f->inside = spin("new.inside", 0, 10, 0.125, 3, mg.inside / in);
    f->outside = spin("new.outside", 0, 10, 0.125, 3, mg.outside / in);
    f->inside_lab = label("Inside");
    f->outside_lab = label("Outside");
    grid->attach(*label("Top"), 0, row);
    grid->attach(*f->top, 1, row);
    grid->attach(*label("Bottom"), 2, row);
    grid->attach(*f->bottom, 3, row);
    ++row;
    grid->attach(*f->inside_lab, 0, row);
    grid->attach(*f->inside, 1, row);
    grid->attach(*f->outside_lab, 2, row);
    grid->attach(*f->outside, 3, row);
    ++row;

    f->columns = spin("new.columns", 1, 12, 1, 0, m_newdoc.columns);
    f->gutter = spin("new.gutter", 0, 72, 1, 1, m_newdoc.gutter);
    grid->attach(*label("Columns"), 0, row);
    grid->attach(*f->columns, 1, row);
    grid->attach(*label("Gutter (pt)"), 2, row);
    grid->attach(*f->gutter, 3, row);
    ++row;

    f->bleed = spin("new.bleed", 0, 1, 0.0625, 4, m_newdoc.bleed / in);
    f->bleed_lab = label("Bleed (in)");
    grid->attach(*f->bleed_lab, 0, row);
    grid->attach(*f->bleed, 1, row);
    {   // s079: the unit -- the boxes above follow it, and so does the document.
        f->units = Gtk::make_managed<Gtk::DropDown>(Gtk::StringList::create({"Inches", "Millimetres", "Picas", "Points"}));
        f->units->set_name("new.units");
        grid->attach(*label("Units"), 2, row);
        grid->attach(*f->units, 3, row);
    }
    ++row;

    f->frames = Gtk::make_managed<Gtk::CheckButton>("A text frame on every page, threaded");
    f->frames->set_name("new.frames");
    f->frames->set_active(m_newdoc.text_frames);
    grid->attach(*f->frames, 1, row, 3);
    ++row;
    // s276 (Scott: fields are hard to remember): headers / footers made for you, on the master.
    f->folios = Gtk::make_managed<Gtk::DropDown>(Gtk::StringList::create({"None", "At the foot, centred", "At the foot, outside corners"}));
    f->folios->set_name("new.folios");
    f->folios->set_selected(!m_newdoc.folios ? 0 : m_newdoc.folio_outside ? 2 : 1);
    grid->attach(*label("Page numbers"), 0, row);
    grid->attach(*f->folios, 1, row, 3);
    ++row;
    f->head = Gtk::make_managed<Gtk::DropDown>(
        Gtk::StringList::create({"None", "Title left, chapter right", "Chapter name", "Document title"}));
    f->head->set_name("new.head");
    f->head->set_selected(static_cast<guint>(std::clamp(m_newdoc.head, 0, 3)));
    f->head->set_tooltip_text("At the top of each page, on the master: the document's title (Document > Title), the chapter's name "
                              "(Heading 1, or Document > Running head)");
    grid->attach(*label("Running head"), 0, row);
    grid->attach(*f->head, 1, row, 3);
    ++row;
    box->append(*grid);

    f->note = Gtk::make_managed<Gtk::Label>();
    f->note->set_name("new.note");
    f->note->add_css_class("cx-export-note");
    f->note->set_xalign(0);
    f->note->set_wrap(true);
    f->note->set_max_width_chars(44);
    box->append(*f->note);

    auto buttons = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    buttons->set_halign(Gtk::Align::END);
    auto cancel = Gtk::make_managed<Gtk::Button>("Cancel");
    cancel->set_name("new.cancel");
    f->go = Gtk::make_managed<Gtk::Button>("Create");
    f->go->set_name("new.create");
    f->go->add_css_class("suggested-action");
    buttons->append(*cancel);
    buttons->append(*f->go);
    box->append(*buttons);
    win.set_child(*box);
    win.set_default_widget(*f->go);

    // Live: the preset follows W x H (Custom when none matches); the note
    // says what the document will be, or why it can't be.
    const auto check = [f] {
        const auto n = f->read();
        const auto why = core::check_new(n);
        f->go->set_sensitive(why.empty());
        if (!why.empty()) { f->note->set_text(why); return; }
        const double lw = n.trim_w - n.margins.inside - n.margins.outside;
        const double lh = n.trim_h - n.margins.top - n.margins.bottom;
        f->note->set_text(std::to_string(n.pages) + (n.pages == 1 ? " page, " : " pages, ") +
                          core::size_text(n.trim_w, n.trim_h, 0, n.units) + "; text area " + core::size_text(lw, lh, 0, n.units) + ".");
        f->inside_lab->set_text(n.facing ? "Inside" : "Left");
        f->outside_lab->set_text(n.facing ? "Outside" : "Right");
    };
    const auto match_preset = [f, presets, check] {
        if (f->syncing) return;
        f->syncing = true;
        guint at = static_cast<guint>(presets.size());   // Custom
        for (std::size_t i = 0; i < presets.size(); ++i)
            if (std::abs(presets[i].w - f->w->get_value() * core::unit_pt(f->u)) < 0.15 &&
                std::abs(presets[i].h - f->h->get_value() * core::unit_pt(f->u)) < 0.15) at = static_cast<guint>(i);
        f->size->set_selected(at);
        f->syncing = false;
        check();
    };
    f->size->property_selected().signal_changed().connect([f, presets, check] {
        if (f->syncing) return;
        const auto i = f->size->get_selected();
        if (i < presets.size()) {
            f->syncing = true;
            f->w->set_value(presets[i].w / core::unit_pt(f->u));
            f->h->set_value(presets[i].h / core::unit_pt(f->u));
            f->syncing = false;
        }
        check();
    });
    // (Reconnected when the unit changes: set_adjustment keeps the button's
    // own value-changed signal, so these hold.)
    f->w->signal_value_changed().connect(match_preset);
    f->h->signal_value_changed().connect(match_preset);
    for (auto* s : {f->pages, f->top, f->bottom, f->inside, f->outside, f->columns, f->gutter, f->bleed})
        s->signal_value_changed().connect(check);
    // s079: the remembered unit, then any change of it converts the boxes.
    f->set_unit(m_newdoc.units);
    f->units->set_selected(static_cast<guint>(m_newdoc.units));
    f->units->property_selected().signal_changed().connect([f, match_preset] {
        f->syncing = true;
        f->set_unit(static_cast<core::Units>(std::min(3u, f->units->get_selected())));
        f->syncing = false;
        match_preset();
    });
    f->facing->signal_toggled().connect(check);
    f->title->signal_changed().connect(check);
    match_preset();

    cancel->signal_clicked().connect([this] { m_new->set_visible(false); });
    auto keys = Gtk::EventControllerKey::create();   // Esc closes the sheet
    keys->signal_key_pressed().connect([this](guint kv, guint, Gdk::ModifierType) {
        if (kv != GDK_KEY_Escape) return false;
        m_new->set_visible(false);
        return true;
    }, false);
    win.add_controller(keys);
    f->go->signal_clicked().connect([this, f] {
        const auto n = f->read();
        core::Doc fresh;
        if (!core::new_document(fresh, n)) return;   // the note already says why
        m_newdoc = n;
        // s079: the choices kept for next time (not the name).
        core::new_to_settings(n, m_settings);
        if (!m_settings_file.empty()) core::save_settings(m_settings_file, m_settings);
        m_new->set_visible(false);
        adopt(fresh, "");
        if (auto lg = log::get(log::Area::Shell))
            lg->info("new document '{}': {} page(s), {} x {} pt", n.title, n.pages, n.trim_w, n.trim_h);
    });
    win.set_transient_for(*this);
    win.present();
    f->title->grab_focus();
}

}  // namespace composix
