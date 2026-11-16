#include "Shell.hpp"
#include "Log.hpp"
#include "layout/Epub.hpp"
#include "views/Images.hpp"

#include <filesystem>
#include <gtkmm/checkbutton.h>
#include <gtkmm/dropdown.h>
#include <gtkmm/entry.h>
#include <gtkmm/filedialog.h>
#include <gtkmm/filefilter.h>
#include <gtkmm/label.h>
#include <giomm/liststore.h>
#include <gtkmm/grid.h>
#include <gtkmm/stringlist.h>

// Shell_epub.cpp -- s369: File > Export EPUB. A small sheet (the book's
// title and author for the reader's library, the cover), then where to
// save it; written from a copy of the document (on a worker behind the
// progress dialog for a long book), then what came across, in words.

namespace composix {

namespace {
Gtk::Widget* find_in(Gtk::Widget* w, const Glib::ustring& name) {   // (Shell_handlers.cpp's find_named, for this sheet)
    if (!w) return nullptr;
    if (w->get_name() == name) return w;
    for (auto* c = w->get_first_child(); c; c = c->get_next_sibling())
        if (auto* f = find_in(c, name)) return f;
    return nullptr;
}
template <class W> W* named(Gtk::Widget* root, const char* name) { return dynamic_cast<W*>(find_in(root, name)); }
}  // namespace

void Shell::on_export_epub() {  // handler
    if (!m_epub) {
        m_epub = std::make_unique<Gtk::Window>();
        auto& w = *m_epub;
        w.set_name("epub");
        w.set_title("Export EPUB");
        w.set_modal(true);
        w.set_resizable(false);
        w.set_hide_on_close(true);
        auto box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 12);
        box->set_name("epub.box");
        box->add_css_class("cx-export");
        box->set_margin(20);
        box->set_size_request(460, -1);
        auto head = Gtk::make_managed<Gtk::Label>("Export EPUB");
        head->set_name("epub.title_head");
        head->add_css_class("cx-export-title");
        head->set_xalign(0);
        box->append(*head);
        auto lead = Gtk::make_managed<Gtk::Label>(
            "A reflowable e-book: the text in reading order, a file a chapter, the styles as the reader's CSS. "
            "Pictures, footnotes, tables and links come along; the pages don't.");
        lead->set_name("epub.lead");
        lead->add_css_class("cx-export-note");
        lead->set_xalign(0);
        lead->set_wrap(true);
        lead->set_max_width_chars(60);
        box->append(*lead);
        auto grid = Gtk::make_managed<Gtk::Grid>();
        grid->set_name("epub.grid");
        grid->set_row_spacing(8);
        grid->set_column_spacing(12);
        const auto label = [](const char* t) {
            auto* l = Gtk::make_managed<Gtk::Label>(t);
            l->set_xalign(1);
            return l;
        };
        auto title = Gtk::make_managed<Gtk::Entry>();
        title->set_name("epub.title");
        title->set_hexpand(true);
        title->set_tooltip_text("The book's title in the reader's library (the document's unless you change it here)");
        auto author = Gtk::make_managed<Gtk::Entry>();
        author->set_name("epub.author");
        author->set_tooltip_text("The author in the reader's library");
        auto cover = Gtk::make_managed<Gtk::DropDown>();
        cover->set_name("epub.cover");
        cover->set_tooltip_text("The picture a reader shows for the book. Automatic: the first page's picture when it fills most of the page. "
                                "Picture file: any JPEG, PNG, GIF, SVG or WebP on disk.");
        auto cover_file = Gtk::make_managed<Gtk::Label>();   // s373: the file picked, by name
        cover_file->set_name("epub.cover_file");
        cover_file->add_css_class("cx-export-note");
        cover_file->set_xalign(0);
        cover_file->set_ellipsize(Pango::EllipsizeMode::MIDDLE);
        cover_file->set_visible(false);
        cover->property_selected().signal_changed().connect([this, cover, cover_file] {
            if (cover->get_selected() != 2) {
                m_epub_cover_file.clear();
                cover_file->set_visible(false);
                return;
            }
            auto dialog = Gtk::FileDialog::create();
            dialog->set_title("Cover Picture");
            auto filter = Gtk::FileFilter::create();
            filter->set_name("Pictures (JPEG, PNG, GIF, SVG, WebP)");
            for (const char* pat : {"*.jpg", "*.jpeg", "*.png", "*.gif", "*.svg", "*.webp", "*.JPG", "*.JPEG", "*.PNG", "*.GIF", "*.SVG", "*.WEBP"})
                filter->add_pattern(pat);
            auto filters = Gio::ListStore<Gtk::FileFilter>::create();
            filters->append(filter);
            dialog->set_filters(filters);
            dialog->set_default_filter(filter);
            dialog->open(*m_epub, [this, dialog, cover, cover_file](const Glib::RefPtr<Gio::AsyncResult>& result) {
                std::string path;
                try {
                    if (auto f = dialog->open_finish(result)) path = f->get_path();
                } catch (const Glib::Error& e) {
                    if (auto lg = log::get(log::Area::Io)) lg->info("epub cover: dismissed ({})", e.what());
                }
                if (path.empty()) {   // none picked: back to Automatic
                    if (m_epub_cover_file.empty()) cover->set_selected(0);
                    return;
                }
                m_epub_cover_file = path;
                cover_file->set_text(std::filesystem::path(path).filename().string());
                cover_file->set_tooltip_text(path);
                cover_file->set_visible(true);
            });
        });
        grid->attach(*label("Title"), 0, 0);
        grid->attach(*title, 1, 0);
        grid->attach(*label("Author"), 0, 1);
        grid->attach(*author, 1, 1);
        grid->attach(*label("Cover"), 0, 2);
        grid->attach(*cover, 1, 2);
        grid->attach(*cover_file, 1, 3);
        auto fonts = Gtk::make_managed<Gtk::CheckButton>("Include the fonts");   // s373
        fonts->set_name("epub.fonts");
        fonts->set_active(true);
        fonts->set_tooltip_text("The font files of the styles' families go in the book, so a reader sets it in them "
                                "(where the reader allows the publisher's fonts). Not a font whose licence forbids it.");
        grid->attach(*fonts, 1, 4);
        box->append(*grid);
        auto note = Gtk::make_managed<Gtk::Label>("Not carried (a reader can't): horizontal scale, columns, text wrap, the baseline grid.");
        note->set_name("epub.note");
        note->add_css_class("cx-export-note");
        note->set_xalign(0);
        note->set_wrap(true);
        note->set_max_width_chars(60);
        box->append(*note);
        auto row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
        row->set_halign(Gtk::Align::END);
        auto cancel = Gtk::make_managed<Gtk::Button>("Cancel");
        cancel->set_name("epub.cancel");
        auto go = Gtk::make_managed<Gtk::Button>("Export…");
        go->set_name("epub.go");
        go->add_css_class("suggested-action");
        row->append(*cancel);
        row->append(*go);
        box->append(*row);
        w.set_child(*box);
        cancel->signal_clicked().connect([this] { m_epub->set_visible(false); });
        go->signal_clicked().connect([this, title, author, cover, fonts] {
            std::string cov;   // "" automatic, "none", or an asset
            const auto at = cover->get_selected();
            if (at == 1) cov = "none";
            else if (at == 2 && !m_epub_cover_file.empty()) cov = "file:" + m_epub_cover_file;   // s373
            else if (at >= 3 && at - 3 < m_epub_covers.size()) cov = m_epub_covers[at - 3];
            const std::string t = title->get_text(), a = author->get_text();
            const bool fo = fonts->get_active();
            m_epub->set_visible(false);
            auto dialog = Gtk::FileDialog::create();
            dialog->set_title("Export EPUB");
            dialog->set_initial_name((t.empty() ? m_doc.settings().title : t) + ".epub");
            dialog->save(*this, [this, dialog, t, a, cov, fo](const Glib::RefPtr<Gio::AsyncResult>& result) {
                try {
                    auto f = dialog->save_finish(result);
                    if (f && !f->get_path().empty()) export_epub_to(f->get_path(), t, a, cov, fo);
                } catch (const Glib::Error& e) {
                    if (auto lg = log::get(log::Area::Io)) lg->info("export epub: dismissed ({})", e.what());
                }
            });
        });
    }
    // Filled from the document each time it opens.
    auto* root = m_epub->get_child();
    if (auto* e = named<Gtk::Entry>(root, "epub.title")) e->set_text(m_doc.settings().title);
    if (auto* e = named<Gtk::Entry>(root, "epub.author")) e->set_text(m_doc.settings().author);
    if (auto* dd = named<Gtk::DropDown>(root, "epub.cover")) {
        std::vector<Glib::ustring> names{"Automatic", "None", "Picture file…"};
        m_epub_covers.clear();
        m_epub_cover_file.clear();
        for (const auto& id : m_doc.ids_of<core::Asset>()) {
            m_epub_covers.push_back(id);
            names.push_back(m_doc.as<core::Asset>(id)->name);
        }
        dd->set_model(Gtk::StringList::create(names));
        dd->set_selected(0);
    }
    if (auto* l = named<Gtk::Label>(root, "epub.cover_file")) l->set_visible(false);
    m_epub->set_transient_for(*this);
    m_epub->present();
}

void Shell::export_epub_to(const std::string& path, const std::string& title, const std::string& author, const std::string& cover, bool fonts) {  // helper
    struct Job {
        core::Doc          doc;
        layout::EpubReport rep;
        std::string        err;
        bool               ok = false;
    };
    auto job = std::make_shared<Job>();
    {   // the copy the writer reads
        core::Doc::Loading load(job->doc);
        for (const auto& [id, r] : m_doc.records()) job->doc.put(id, r);
    }
    layout::EpubOptions o;
    o.title = title;
    o.author = author;
    if (cover.rfind("file:", 0) == 0) o.cover_file = cover.substr(5);   // s373: a picture file
    else o.cover = cover;
    o.embed_fonts = fonts;
    o.project_dir = m_project_dir;
    const std::string dir = m_project_dir;
    o.images = [dir](const core::Asset& a, double w, double h) { return views::images::print_surface(core::resolve_asset(a, dir), w, h); };
    auto write = [job, path, o](const Report* report) {
        if (report) (*report)(0.1, "Writing the chapters…");
        job->ok = layout::export_epub(job->doc, path, o, &job->rep, &job->err);
    };
    auto after = [this, job, path] {
        const auto& rep = job->rep;
        if (!job->ok) {
            alert("Can’t export the EPUB", job->err);
            if (auto lg = log::get(log::Area::Io)) lg->warn("export epub '{}': {}", path, job->err);
            return;
        }
        if (auto lg = log::get(log::Area::Io))
            lg->info("exported epub '{}': {} chapter(s), {} paragraph(s), {} picture(s), {} note(s), {} table(s)", path, rep.chapters.size(),
                     rep.paragraphs, rep.pictures, rep.notes_n, rep.tables);
        std::string detail = std::filesystem::path(path).filename().string() + "\n\n" + std::to_string(rep.paragraphs) + " paragraphs";
        if (rep.pictures) detail += ", " + std::to_string(rep.pictures) + (rep.pictures == 1 ? " picture" : " pictures");
        if (rep.notes_n) detail += ", " + std::to_string(rep.notes_n) + (rep.notes_n == 1 ? " footnote" : " footnotes");
        if (rep.tables) detail += ", " + std::to_string(rep.tables) + (rep.tables == 1 ? " table" : " tables");
        detail += rep.cover.empty() ? ". No cover." : ". A cover.";
        if (!rep.fonts.empty()) {   // s373
            detail += "\n\nFonts in the book: ";
            for (std::size_t k = 0; k < rep.fonts.size(); ++k) detail += (k ? ", " : "") + rep.fonts[k];
            char mb[32];
            std::snprintf(mb, sizeof mb, " (%.1f MB).", static_cast<double>(rep.font_bytes) / (1024.0 * 1024.0));
            detail += mb;
        }
        if (!rep.notes.empty()) {
            detail += "\n\nWorth a look:";
            for (const auto& n : rep.notes) detail += "\n• " + n;
        }
        const auto n = rep.chapters.size();
        alert("Exported " + std::to_string(n) + (n == 1 ? " chapter" : " chapters"), detail);
    };
    if (m_doc.pages().size() < kBusyPages) {
        write(nullptr);
        after();
        return;
    }
    busy_thread("Exporting EPUB", "Writing the chapters…", [write](const Report& report) { write(&report); }, "", after);
}

}  // namespace composix
