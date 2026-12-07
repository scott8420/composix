// Shell_imgexport.cpp -- s377 (Scott: "export as jpeg or png with
// compression"): File > Export Image... -- PNG or JPEG, the resolution, JPEG
// quality / PNG compression, which pages, bleed, a PNG's paper clear. Then
// where; each page one file (layout::export_images). Kept between runs.
#include "views/Math.hpp"
#include "views/Images.hpp"
#include "Shell.hpp"
#include "Log.hpp"
#include "layout/Export.hpp"

#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/checkbutton.h>
#include <gtkmm/dropdown.h>
#include <gtkmm/filedialog.h>
#include <gtkmm/label.h>
#include <gtkmm/spinbutton.h>
#include <gtkmm/stringlist.h>
#include <gtkmm/window.h>

#include <filesystem>
#include <memory>

namespace composix {

void Shell::on_export_image() {  // handler
    const auto num = [this](const char* k, double dflt) {
        const auto it = m_settings.find(k);
        if (it == m_settings.end()) return dflt;
        try { return std::stod(it->second); } catch (...) { return dflt; }
    };
    if (!m_img_win) {
        m_img_win = std::make_unique<Gtk::Window>();
        m_img_win->set_name("imgexport");
        m_img_win->set_title("Export Image");
        m_img_win->set_modal(true);
        m_img_win->set_resizable(false);
        m_img_win->set_hide_on_close(true);
    }
    auto box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 10);
    box->set_margin(18);
    auto row = [](const std::string& label, Gtk::Widget& wd) {
        auto r = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 10);
        auto l = Gtk::make_managed<Gtk::Label>(label);
        l->add_css_class("cx-field-label");
        l->set_xalign(0);
        l->set_size_request(120, -1);
        r->append(*l);
        wd.set_hexpand(true);
        r->append(wd);
        return r;
    };
    auto fmt = Gtk::make_managed<Gtk::DropDown>(Gtk::StringList::create({"PNG", "JPEG"}));
    fmt->set_name("imgexport.format");
    fmt->set_selected(num("img.jpeg", 0) != 0 ? 1 : 0);
    auto ppi = Gtk::make_managed<Gtk::SpinButton>(Gtk::Adjustment::create(num("img.ppi", 300), 36, 2400, 1, 50), 1, 0);
    views::allow_math(*ppi);
    ppi->set_name("imgexport.ppi");
    auto quality = Gtk::make_managed<Gtk::SpinButton>(Gtk::Adjustment::create(num("img.quality", 90), 1, 100, 1, 10), 1, 0);
    quality->set_name("imgexport.quality");
    quality->set_tooltip_text("100: the best picture, the biggest file");
    auto level = Gtk::make_managed<Gtk::SpinButton>(Gtk::Adjustment::create(num("img.level", 6), 0, 9, 1, 3), 1, 0);
    level->set_name("imgexport.level");
    level->set_tooltip_text("0: no compression (fastest, biggest); 9: the smallest file (slowest). The picture is the same.");
    auto which = Gtk::make_managed<Gtk::DropDown>(Gtk::StringList::create({"The pages on show", "Every page"}));
    which->set_name("imgexport.pages");
    which->set_selected(num("img.all", 0) != 0 ? 1 : 0);
    auto bleed = Gtk::make_managed<Gtk::CheckButton>("With the bleed");
    bleed->set_name("imgexport.bleed");
    bleed->set_active(num("img.bleed", 0) != 0);
    auto clear = Gtk::make_managed<Gtk::CheckButton>("Clear paper (PNG: see-through where nothing's drawn)");
    clear->set_name("imgexport.clear");
    clear->set_active(num("img.clear", 0) != 0);
    auto qrow = row("JPEG quality", *quality);
    auto lrow = row("PNG compression", *level);
    const auto sync = [fmt, qrow, lrow, clear] {
        const bool jpeg = fmt->get_selected() == 1;
        qrow->set_visible(jpeg);
        lrow->set_visible(!jpeg);
        clear->set_visible(!jpeg);
    };
    fmt->property_selected().signal_changed().connect(sync);
    sync();
    box->append(*row("Format", *fmt));
    box->append(*row("Resolution (ppi)", *ppi));
    box->append(*qrow);
    box->append(*lrow);
    box->append(*row("Pages", *which));
    box->append(*bleed);
    box->append(*clear);
    auto note = Gtk::make_managed<Gtk::Label>("Each page its own file; the resolution is written in it, so it prints at its size.");
    note->set_xalign(0);
    note->set_wrap(true);
    note->set_max_width_chars(46);
    note->add_css_class("dim-label");
    box->append(*note);
    auto buttons = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    buttons->set_halign(Gtk::Align::END);
    buttons->set_margin_top(6);
    auto cancel = Gtk::make_managed<Gtk::Button>("Cancel");
    auto ok = Gtk::make_managed<Gtk::Button>("Export…");
    ok->set_name("imgexport.ok");
    ok->add_css_class("suggested-action");
    buttons->append(*cancel);
    buttons->append(*ok);
    box->append(*buttons);
    m_img_win->set_child(*box);
    m_img_win->set_default_widget(*ok);
    cancel->signal_clicked().connect([this] { m_img_win->set_visible(false); });
    ok->signal_clicked().connect([this, fmt, ppi, quality, level, which, bleed, clear] {
        ppi->update();
        quality->update();
        level->update();
        layout::ImageOptions o;
        o.jpeg = fmt->get_selected() == 1;
        o.ppi = ppi->get_value();
        o.quality = static_cast<int>(quality->get_value());
        o.level = static_cast<int>(level->get_value());
        o.bleed = bleed->get_active();
        o.transparent = clear->get_active();
        if (which->get_selected() == 0)
            for (const auto& p : m_canvas_view.canvas().shown())
                if (m_doc.as<core::Page>(p)) o.pages.push_back(p);
        if (which->get_selected() == 0 && o.pages.empty()) {   // nothing on the canvas: the first page
            if (!m_doc.pages().empty()) o.pages.push_back(m_doc.pages().front());
        }
        m_settings["img.jpeg"] = o.jpeg ? "1" : "0";
        m_settings["img.ppi"] = std::to_string(static_cast<int>(o.ppi));
        m_settings["img.quality"] = std::to_string(o.quality);
        m_settings["img.level"] = std::to_string(o.level);
        m_settings["img.all"] = which->get_selected() == 1 ? "1" : "0";
        m_settings["img.bleed"] = o.bleed ? "1" : "0";
        m_settings["img.clear"] = o.transparent ? "1" : "0";
        core::save_settings(m_settings_file, m_settings);
        m_img_win->set_visible(false);
        auto dialog = Gtk::FileDialog::create();
        dialog->set_title("Export Image");
        const std::string ext = o.jpeg ? ".jpg" : ".png";
        std::string name = m_doc.settings().title.empty() ? std::string("Untitled") : m_doc.settings().title;
        if (o.pages.size() == 1) name += " p" + m_doc.folio(o.pages.front());
        dialog->set_initial_name(name + ext);
        dialog->save(*this, [this, dialog, o, ext](const Glib::RefPtr<Gio::AsyncResult>& result) {
            std::string path;
            try {
                auto f = dialog->save_finish(result);
                if (f) path = f->get_path();
            } catch (const Glib::Error& e) {
                if (auto lg = log::get(log::Area::Io)) lg->info("export image: dismissed ({})", e.what());
                return;
            }
            if (path.empty()) return;
            {   // the extension follows the format
                std::filesystem::path p(path);
                auto e = p.extension().string();
                for (auto& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                const bool fits = o.jpeg ? (e == ".jpg" || e == ".jpeg") : e == ".png";
                if (!fits) path = (p.parent_path() / (p.stem().string() + ext)).string();
            }
            export_image_now(path, o);
        });
    });
    if (auto* top = dynamic_cast<Gtk::Window*>(get_root())) m_img_win->set_transient_for(*top);
    m_img_win->present();
}

void Shell::export_image_now(const std::string& path, const layout::ImageOptions& opt) {  // helper
    const std::string dir = m_project_dir;
    const layout::ImageSource images = [dir](const core::Asset& a, double w, double h) {
        return views::images::print_surface(core::resolve_asset(a, dir), w, h);
    };
    struct Job {
        core::Doc           doc;
        layout::ImageReport rep;
        std::string         err;
        bool                ok = false;
    };
    auto job = std::make_shared<Job>();
    {   // the copy the writer reads (as the PDF's, s102)
        core::Doc::Loading load(job->doc);
        for (const auto& [id, r] : m_doc.records()) job->doc.put(id, r);
    }
    layout::ImageOptions run = opt;   // (a copy the worker may give its bar)
    auto write = [job, path, run, images](const Report* report) mutable {
        if (report) run.progress = *report;
        job->ok = layout::export_images(job->doc, path, run, images, &job->rep, &job->err);
    };
    auto after = [this, job, path, opt] {
        if (!job->ok) {
            alert("Can’t export the image", job->err);
            if (auto lg = log::get(log::Area::Io)) lg->warn("export image '{}': {}", path, job->err);
            return;
        }
        const auto& files = job->rep.files;
        if (auto lg = log::get(log::Area::Io))
            lg->info("exported {} image(s) as {} at {} ppi ({}): first '{}'", files.size(), opt.jpeg ? "JPEG" : "PNG", opt.ppi,
                     opt.jpeg ? "quality " + std::to_string(opt.quality) : "level " + std::to_string(opt.level), files.empty() ? "" : files.front());
        std::string detail;
        for (std::size_t i = 0; i < files.size() && i < 8; ++i) detail += (i ? "\n" : "") + std::filesystem::path(files[i]).filename().string();
        if (files.size() > 8) detail += "\n… and " + std::to_string(files.size() - 8) + " more";
        if (!job->rep.notes.empty()) {
            detail += "\n\nWorth a look:";
            for (const auto& n : job->rep.notes) detail += "\n• " + n;
        }
        alert("Exported " + std::to_string(files.size()) + (files.size() == 1 ? " picture" : " pictures"), detail);
    };
    const std::size_t n = opt.pages.empty() ? m_doc.pages().size() : opt.pages.size();
    if (n <= 2) {
        write(nullptr);
        after();
        return;
    }
    busy_thread("Exporting Images", "Writing " + std::to_string(n) + " pictures…",
                [write](const Report& report) mutable { write(&report); }, "", after);
}

}  // namespace composix
