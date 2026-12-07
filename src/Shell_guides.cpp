// Shell_guides.cpp -- s375: the Guides manager (Scott: "right-click a guide and
// a guide manager comes up to set the placement accurately"). A page's (or a
// master's) own guides, one row each: which way, where (the document's unit,
// from the left / top edge; math allowed), removed; guides added. Set Guides
// writes them all in one step (core::doc::set_guides). Right-clicking a guide
// opens it with that guide's place in hand; the page menu's Guides... opens it
// for the page.
#include "views/Math.hpp"
#include "Shell.hpp"
#include "Log.hpp"

#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/dropdown.h>
#include <gtkmm/label.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/spinbutton.h>
#include <gtkmm/stringlist.h>
#include <gtkmm/window.h>

#include <cmath>
#include <memory>

namespace composix {

void Shell::bind_guide_actions() {  // bindings
    add_action("guides", [this] { on_guides(m_ctx.page, {}); });
}

void Shell::on_guides(const std::string& owner, const std::string& focus) {  // handler
    double pw = 0, ph = 0;
    std::string what;
    if (const auto* p = m_doc.as<core::Page>(owner)) { pw = p->w; ph = p->h; what = "Page " + m_doc.folio(owner); }
    else if (const auto* m = m_doc.as<core::Master>(owner)) { pw = m->w; ph = m->h; what = "Master " + m->prefix + "-" + m->name; }
    else return;
    const double U = core::unit_pt(m_doc.settings().units);
    const std::string un = core::unit_name(m_doc.settings().units);
    const int digits = U >= 72 ? 4 : U >= 12 ? 3 : 2;
    const auto fmt = [&](double v) {
        char b[32];
        std::snprintf(b, sizeof b, "%.*f", digits, v / U);
        std::string s = b;
        while (s.find('.') != std::string::npos && (s.back() == '0' || s.back() == '.')) {
            const bool dot = s.back() == '.';
            s.pop_back();
            if (dot) break;
        }
        return s;
    };

    if (!m_guides_win) {
        m_guides_win = std::make_unique<Gtk::Window>();
        auto& w = *m_guides_win;
        w.set_name("guides");
        w.set_modal(true);
        w.set_resizable(false);
        w.set_hide_on_close(true);
    }
    m_guides_win->set_title("Guides — " + what);

    struct RowUi {
        std::string      id;
        Gtk::Box*        box = nullptr;
        Gtk::DropDown*   way = nullptr;
        Gtk::SpinButton* at = nullptr;
        bool             gone = false;
    };
    auto rows = std::make_shared<std::vector<RowUi>>();

    auto box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 10);
    box->set_margin(18);
    auto head = Gtk::make_managed<Gtk::Label>(what + " is " + fmt(pw) + " × " + fmt(ph) + " " + un +
                                              ". Vertical guides from its left edge, horizontal from its top (" + un + ").");
    head->set_xalign(0);
    head->set_wrap(true);
    head->set_max_width_chars(44);
    head->add_css_class("dim-label");
    box->append(*head);

    auto list = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 6);
    list->set_name("guides.list");
    auto none = Gtk::make_managed<Gtk::Label>("No guides on this page yet.");
    none->set_xalign(0);
    none->add_css_class("dim-label");
    list->append(*none);
    auto scroll = Gtk::make_managed<Gtk::ScrolledWindow>();
    scroll->set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::AUTOMATIC);
    scroll->set_propagate_natural_height(true);
    scroll->set_max_content_height(360);
    scroll->set_child(*list);
    box->append(*scroll);

    const auto refresh_none = [rows, none] {
        bool any = false;
        for (const auto& r : *rows) any = any || !r.gone;
        none->set_visible(!any);
    };
    Gtk::SpinButton* focus_spin = nullptr;
    const auto add_row = [this, rows, list, refresh_none, U, digits, pw, ph](const std::string& id, bool vertical, double pos) {
        RowUi r;
        r.id = id;
        r.box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
        r.way = Gtk::make_managed<Gtk::DropDown>(Gtk::StringList::create({"Vertical", "Horizontal"}));
        r.way->set_name("guides.way");
        r.way->set_selected(vertical ? 0 : 1);
        r.way->set_size_request(120, -1);
        r.at = Gtk::make_managed<Gtk::SpinButton>(Gtk::Adjustment::create(pos / U, 0, std::max(pw, ph) / U, 1.0 / (U >= 72 ? 16 : 1), 1), 1, digits);
        views::allow_math(*r.at, U);   // s349: math in the field
        r.at->set_name("guides.at");
        r.at->set_hexpand(true);
#if GTK_CHECK_VERSION(4, 14, 0)
        gtk_spin_button_set_activates_default(r.at->gobj(), TRUE);   // Enter: Set Guides (gtkmm 4.10 lacks the wrapper)
#endif
        auto rm = Gtk::make_managed<Gtk::Button>();
        rm->set_icon_name("list-remove-symbolic");
        rm->set_tooltip_text("Remove this guide");
        rm->add_css_class("flat");
        rm->set_name("guides.remove");
        r.box->append(*r.way);
        r.box->append(*r.at);
        r.box->append(*rm);
        list->append(*r.box);
        const std::size_t k = rows->size();
        rows->push_back(r);
        rm->signal_clicked().connect([rows, k, refresh_none] {
            (*rows)[k].gone = true;
            (*rows)[k].box->set_visible(false);
            refresh_none();
        });
        refresh_none();
        return r.at;
    };
    for (const auto& id : core::guides_on(m_doc, owner)) {
        const auto& g = *m_doc.as<core::Guide>(id);
        auto* sp = add_row(id, g.vertical, g.pos);
        if (id == focus) focus_spin = sp;
    }

    auto adds = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    auto addv = Gtk::make_managed<Gtk::Button>("Add Vertical");
    addv->set_name("guides.add-v");
    auto addh = Gtk::make_managed<Gtk::Button>("Add Horizontal");
    addh->set_name("guides.add-h");
    adds->append(*addv);
    adds->append(*addh);
    box->append(*adds);
    addv->signal_clicked().connect([add_row, pw] { auto* sp = add_row({}, true, pw / 2); sp->grab_focus(); });
    addh->signal_clicked().connect([add_row, ph] { auto* sp = add_row({}, false, ph / 2); sp->grab_focus(); });

    auto buttons = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    buttons->set_halign(Gtk::Align::END);
    buttons->set_margin_top(6);
    auto cancel = Gtk::make_managed<Gtk::Button>("Cancel");
    auto ok = Gtk::make_managed<Gtk::Button>("Set Guides");
    ok->set_name("guides.ok");
    ok->add_css_class("suggested-action");
    buttons->append(*cancel);
    buttons->append(*ok);
    box->append(*buttons);
    m_guides_win->set_child(*box);
    m_guides_win->set_default_widget(*ok);

    cancel->signal_clicked().connect([this] { m_guides_win->set_visible(false); });
    ok->signal_clicked().connect([this, rows, owner, U] {
        std::vector<core::doc::GuideRow> out;
        for (auto& r : *rows) {
            if (r.gone) continue;
            r.at->update();   // a typed value (or sum) not yet taken
            out.push_back({r.id, r.way->get_selected() == 0, r.at->get_value() * U});
        }
        const auto steps = m_journal.size();
        const auto made = core::doc::set_guides(m_journal, m_doc, owner, out);
        if (auto lg = log::get(log::Area::Shell))
            lg->info("guides: {} on '{}' -> {} row(s), {} new, {}", out.size(), owner, out.size(), made.size(), m_journal.size() != steps ? "a step" : "no change");
        m_guides_win->set_visible(false);
        m_canvas_view.canvas().model_changed();
    });
    if (auto* top = dynamic_cast<Gtk::Window*>(get_root())) m_guides_win->set_transient_for(*top);
    m_guides_win->present();
    if (focus_spin) {
        focus_spin->grab_focus();
        focus_spin->select_region(0, -1);
    }
}

}  // namespace composix
