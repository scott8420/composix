#include "Shell.hpp"
#include "Log.hpp"
#include "core/Recents.hpp"
#include "layout/Flow.hpp"
#include <tuple>

#include <giomm/simpleactiongroup.h>
#include <gtkmm/gestureclick.h>
#include <gtkmm/eventcontrollerkey.h>
#include <glibmm/variant.h>

#include <filesystem>
#include <functional>

// Shell_bindings.cpp -- BINDINGS. What's wired to what: the win.* actions, the
// parameterised recents action group, and (where a keystroke must survive focus)
// accelerators. No slot bodies here -- those are handlers; this file only wires.

namespace composix {

void Shell::bind_actions() {  // bindings: actions + recents group
    // Plain win.* actions -> handler bodies (Shell_handlers.cpp).
    add_action("new",           sigc::mem_fun(*this, &Shell::on_new));      // s019
    add_action("find",          sigc::mem_fun(*this, &Shell::on_find));     // s022
    add_action("story-editor",  sigc::mem_fun(*this, &Shell::on_story_editor));   // s033
    // s030: bold / italic on the words being edited (the word at the caret).
    for (const bool bold : {true, false})
        add_action(bold ? "bold" : "italic", [this, bold] {
            // s049: typing in the story editor -- its words.
            if (m_story_ed.text_has_focus()) { m_story_ed.toggle_look(bold); return; }
            auto& cv = m_canvas_view.canvas();
            if (cv.cell_editing()) {   // s333: typing in a cell -- its words
                cell_local(bold ? "Bold" : "Italic",
                           [this, bold](const core::Story& w, core::TextPos a, core::TextPos b) {
                               return bold ? core::all_bold(m_doc, w, a, b) : core::all_italic(m_doc, w, a, b);
                           },
                           [bold](core::Local& l, bool on) { (bold ? l.bold : l.italic) = on ? 1 : 0; });
                return;
            }
            if (!cv.editing()) return;
            auto [a, b] = cv.edit_range();
            const auto story = cv.edit_story_id();
            const auto* st = m_doc.as<core::Story>(story);
            if (!st) return;
            if (a == b) std::tie(a, b) = core::word_at(*st, a);
            const bool on = !(bold ? core::all_bold(m_doc, *st, a, b) : core::all_italic(m_doc, *st, a, b));
            core::doc::set_local(m_journal, m_doc, story, a, b, bold ? "Bold" : "Italic",
                                 [&](core::Local& l) { (bold ? l.bold : l.italic) = on ? 1 : 0; });
            cv.grab_focus();
        });
    // s263: character attributes toggled on the words being edited (as bold).
    struct CharToggle {
        const char* action;
        const char* label;
        std::function<bool(const core::CharLook&)> has;
        std::function<void(core::Local&, bool)> set;
    };
    const std::vector<CharToggle> toggles{
        {"underline", "Underline", [](const core::CharLook& k) { return k.underline; }, [](core::Local& l, bool on) { l.underline = on ? 1 : 0; }},
        {"strikethrough", "Strikethrough", [](const core::CharLook& k) { return k.strike; }, [](core::Local& l, bool on) { l.strike = on ? 1 : 0; }},
        {"superscript", "Superscript", [](const core::CharLook& k) { return k.position == 1; }, [](core::Local& l, bool on) { l.position = on ? 1 : 0; }},
        {"subscript", "Subscript", [](const core::CharLook& k) { return k.position == 2; }, [](core::Local& l, bool on) { l.position = on ? 2 : 0; }},
        {"all-caps", "All caps", [](const core::CharLook& k) { return k.caps == 1; }, [](core::Local& l, bool on) { l.caps = on ? 1 : 0; }},
        {"small-caps", "Small caps", [](const core::CharLook& k) { return k.caps == 2; }, [](core::Local& l, bool on) { l.caps = on ? 2 : 0; }}};
    for (const auto& t : toggles)
        add_action(t.action, [this, t] {
            if (m_story_ed.text_has_focus()) { m_story_ed.toggle_char(t.label, t.has, t.set); return; }
            auto& cv = m_canvas_view.canvas();
            if (cv.cell_editing()) {   // s333
                cell_local(t.label, [this, t](const core::Story& w, core::TextPos a, core::TextPos b) { return core::all_look(m_doc, w, a, b, t.has); }, t.set);
                return;
            }
            if (!cv.editing()) return;
            auto [a, b] = cv.edit_range();
            const auto story = cv.edit_story_id();
            const auto* st = m_doc.as<core::Story>(story);
            if (!st) return;
            if (a == b) std::tie(a, b) = core::word_at(*st, a);
            const bool on = !core::all_look(m_doc, *st, a, b, t.has);
            core::doc::set_local(m_journal, m_doc, story, a, b, t.label, [&](core::Local& l) { t.set(l, on); });
            cv.grab_focus();
        });
    // s023: special characters, at the caret while editing text.
    for (const auto& [name, mark, label] : std::initializer_list<std::tuple<const char*, const char*, const char*>>{
             {"insert-page-number", core::kMarkPage, "Insert page number"},
             {"insert-section-name", core::kMarkSection, "Insert section name"},
             {"insert-doc-title", core::kMarkTitle, "Insert title"},     // s239
             {"insert-doc-author", core::kMarkAuthor, "Insert author"},
             {"insert-chapter-name", core::kMarkChapter, "Insert chapter name"},     // s240
             {"insert-chapter-sub", core::kMarkSubhead, "Insert chapter subtitle"},
             {"insert-next-page", core::kMarkNext, "Insert next page number"},
             {"insert-prev-page", core::kMarkPrev, "Insert previous page number"},
             {"insert-shy", "\u00AD", "Discretionary hyphen"}}) {   // s065
        const std::string m = mark, l = label;
        add_action(name, [this, m, l] {
            if (!m_canvas_view.canvas().insert_special(m, l))
                alert("Click into text first", "Special characters go in at the text cursor: double-click a text frame, then insert.");
        });
    }
    // s055: breaks (also keypad Enter while typing: column; Shift: frame; Ctrl: page).
    for (const auto& [name, kind] : std::initializer_list<std::pair<const char*, core::ParaStart>>{
             {"insert-column-break", core::ParaStart::NextColumn},
             {"insert-frame-break", core::ParaStart::NextFrame},
             {"insert-page-break", core::ParaStart::NextPage},
             {"insert-right-page-break", core::ParaStart::NextRightPage},   // s252
             {"insert-left-page-break", core::ParaStart::NextLeftPage}}) {
        const auto k = kind;
        add_action(name, [this, k] {
            if (!m_canvas_view.canvas().insert_break(k))
                alert("Click into text first", "A break goes in at the text cursor: double-click a text frame, then insert.");
        });
    }
    // s110: footnotes -- the mark at the caret, its words in a popover there.
    add_action("insert-footnote", [this] {
        int p = 0, k = 0;
        auto& c = m_canvas_view.canvas();
        if (!c.insert_note(p, k)) {
            alert("Click into text first", "A footnote goes in at the text cursor: double-click a text frame, then insert.");
            return;
        }
        edit_note(c.edit_story_id(), p, k);
    });
    add_action("notes-panel", [this] { open_notes_panel(); });   // s121
    add_action("insert-xref", [this] { on_insert_xref(); });   // s128
    add_action("hyperlink", [this] { on_hyperlink(); });       // s304
    add_action("check-spelling", [this] { on_check_spelling(); });   // s313
    add_action("insert-table", [this] { on_insert_table(); });   // s318
    add_action("edit-table", [this] { on_edit_table(); });
    add_action("text-to-table", [this] { on_text_to_table(); });   // s324
    add_action("table-to-text", [this] { on_table_to_text(); });
    add_action("edit-xref", [this] { on_edit_xref(); });       // s130
    add_action("xrefs-panel", [this] { open_xrefs_panel(); }); // s133
    add_action("sources-panel", [this] { open_sources_panel(); }); // s144
    add_action("index-mark", [this] { on_index_mark(); });     // s138
    add_action("edit-index", [this] { on_edit_index(); });
    add_action("new-index", [this] { on_new_index(); });
    add_action("fit-composition", [this] { on_fit_composition(); });   // s358 (WK1)
    add_action_bool("fit-live", [this] {   // s362 (WK1): the document's setting; the check follows it (update_undo_ui)
        core::doc::set_fit_live(m_journal, m_doc, !m_doc.settings().fit_live);
    }, false);
    {   // s359 (WK1): the band right-clicked -- a fit accepted / rejected, a problem fitted or kept together
        const auto settle = [this](bool accept, bool all) {
            if (m_fit_at.story.empty()) return;
            const std::vector<int> paras = all ? std::vector<int>{} : std::vector<int>{m_fit_at.para};
            if (core::doc::settle_fits(m_journal, m_doc, m_fit_at.story, paras, accept)) m_canvas_view.canvas().model_changed();
            m_fit_at = {};
        };
        add_action("fit-accept", [settle] { settle(true, false); });
        add_action("fit-reject", [settle] { settle(false, false); });
        add_action("fit-accept-all", [settle] { settle(true, true); });
        add_action("fit-reject-all", [settle] { settle(false, true); });
        add_action("fit-this", [this] {
            if (m_fit_at.story.empty()) return;
            const auto at = m_fit_at;
            m_fit_at = {};
            on_fit_composition(at.story, at.para);
        });
        add_action("fit-keep", [this] {
            if (m_fit_at.story.empty()) return;
            const int p = m_fit_at.para;
            if (core::doc::set_para_local(m_journal, m_doc, m_fit_at.story, {p, 0}, {p, 0}, "Keep Lines Together",
                                          [](core::ParaLocal& o) { o.keep_lines = 2; }))
                m_canvas_view.canvas().model_changed();
            m_fit_at = {};
        });
    }
    add_action("edit-footnote", [this] {
        int p = 0, k = 0;
        auto& c = m_canvas_view.canvas();
        if (!c.note_at_caret(p, k)) {
            alert("No footnote here", "Put the text cursor beside a footnote's number in the text, then Edit Footnote.");
            return;
        }
        edit_note(c.edit_story_id(), p, k);
    });
    add_action("open-sample",   sigc::mem_fun(*this, &Shell::on_sample));   // s019
    add_action("open-big-book", sigc::mem_fun(*this, &Shell::on_big_book)); // s100
    add_action("import-odt", sigc::mem_fun(*this, &Shell::on_import_odt));   // s238
    add_action("import-folio", sigc::mem_fun(*this, &Shell::on_import_folio));   // s370
    add_action("open",          sigc::mem_fun(*this, &Shell::on_open));
    add_action("close-project", sigc::mem_fun(*this, &Shell::on_close_project));   // s145
    add_action("start",         [this] { show_start(); });   // s064
    add_action("zoom-in",       [this] { m_canvas_view.canvas().zoom_step(+1); });
    add_action("zoom-out",      [this] { m_canvas_view.canvas().zoom_step(-1); });
    add_action("zoom-fit",      [this] { m_canvas_view.canvas().zoom_fit(); });
    add_action("zoom-100",      [this] { m_canvas_view.canvas().zoom_to(100); });
    add_action("zoom-200",      [this] { m_canvas_view.canvas().zoom_to(200); });   // s241 (Scott): Ctrl+2
    add_action("zoom-300",      [this] { m_canvas_view.canvas().zoom_to(300); });   // Ctrl+3
    add_action_with_parameter("zoom-at", Glib::Variant<Glib::ustring>::variant_type(), [this](const Glib::VariantBase& p) {   // s241: about where it was asked
        auto& cv = m_canvas_view.canvas();
        const double pct = std::stod(Glib::VariantBase::cast_dynamic<Glib::Variant<Glib::ustring>>(p).get());
        cv.zoom_about(pct, cv.zoom_click_x(), cv.zoom_click_y());
    });
    // s006: what the canvas shows / does -- stateful, so the menu shows a check.
    const auto toggle = [this](const char* name, std::function<void(bool)> apply, bool initial = true) {
        add_action_bool(name, [this, name, apply] {
            auto a = std::dynamic_pointer_cast<Gio::SimpleAction>(lookup_action(name));
            bool on = false;
            a->get_state(on);
            a->change_state(!on);
            apply(!on);
        }, initial);
    };
    toggle("toggle-rulers", [this](bool on) { m_canvas_view.set_rulers(on); });
    toggle("toggle-guides", [this](bool on) { m_canvas_view.canvas().set_show_guides(on); });
    toggle("toggle-snap",   [this](bool on) { m_canvas_view.canvas().set_snap(on); });
    {   // s153: guides locked -- kept between runs.
        const bool on = core::setting_int(m_settings, "view.guides_locked", 0, 0, 1) == 1;
        m_canvas_view.canvas().set_guides_locked(on);
        toggle("toggle-guide-lock", [this](bool v) {
            m_canvas_view.canvas().set_guides_locked(v);
            m_settings["view.guides_locked"] = v ? "1" : "0";
            core::save_settings(m_settings_file, m_settings);
        }, on);
    }
    toggle("toggle-grid",   [this](bool on) {   // s036; s353: on from the start, like guides
        m_canvas_view.canvas().set_show_grid(on);
        if (!on) return;
        bool any = false;   // s353 (G2): nothing to show -- say where it's set
        for (const auto& mid : m_doc.ids_of<core::Master>()) any = any || m_doc.as<core::Master>(mid)->grid >= 1;
        if (!any)
            alert("No master has a baseline grid yet",
                  "A master's grid is set in its rows: pick the master (Masters), or a page or a text frame on it, "
                  "and choose Baseline grid -- your body text's leading is the usual one. Then set Align to grid in "
                  "the paragraph styles that should lock to it (the style's Flow).");
    }, true);
    {   // s357 (WK1): widows, orphans, runts shown -- kept between runs
        const bool on = core::setting_int(m_settings, "view.composition", 1, 0, 1) == 1;
        m_canvas_view.canvas().set_show_comp(on);
        toggle("toggle-composition", [this](bool v) {
            m_settings["view.composition"] = v ? "1" : "0";
            core::save_settings(m_settings_file, m_settings);
            m_canvas_view.canvas().set_show_comp(v);
        }, on);
    }
    {   // s309: misspelled words and links marked in the words -- kept between runs
        const bool sp = core::setting_int(m_settings, "view.spelling", 1, 0, 1) == 1, ln = core::setting_int(m_settings, "view.links", 1, 0, 1) == 1;
        m_canvas_view.canvas().set_marks(sp, ln);
        toggle("toggle-spelling", [this](bool v) {
            m_settings["view.spelling"] = v ? "1" : "0";
            core::save_settings(m_settings_file, m_settings);
            m_canvas_view.canvas().set_marks(v, core::setting_int(m_settings, "view.links", 1, 0, 1) == 1);
        }, sp);
        toggle("toggle-links", [this](bool v) {
            m_settings["view.links"] = v ? "1" : "0";
            core::save_settings(m_settings_file, m_settings);
            m_canvas_view.canvas().set_marks(core::setting_int(m_settings, "view.spelling", 1, 0, 1) == 1, v);
        }, ln);
    }
    add_action_with_parameter("spell-fix", Glib::Variant<Glib::ustring>::variant_type(), [this](const Glib::VariantBase& p) {   // s309
        const std::string with = Glib::VariantBase::cast_dynamic<Glib::Variant<Glib::ustring>>(p).get();
        const auto& w = m_spell_at.word;
        if (m_spell_at.story.empty()) return;
        auto& cv = m_canvas_view.canvas();
        if (core::doc::replace_word(m_journal, m_doc, m_spell_at.story, w.para, w.from, w.to, w.text, with)) {
            cv.model_changed();
            if (const auto* st = m_doc.as<core::Story>(m_spell_at.story))
                cv.place_caret(core::clamp_pos(*st, {w.para, w.from + static_cast<int>(with.size())}));
        }
        if (auto lg = log::get(log::Area::Shell)) lg->info("spelling: '{}' -> '{}'", w.text, with);
        m_spell_at = {};
    });
    add_action("spell-none", [] {});
    add_action("spell-add", [this] {
        if (m_spell_at.story.empty()) return;
        core::spell::add_word(m_spell_at.word.text);
        if (auto lg = log::get(log::Area::Shell)) lg->info("spelling: '{}' added to the user's words", m_spell_at.word.text);
        m_canvas_view.canvas().marks_changed();
        m_spell_at = {};
    });
    add_action("spell-ignore", [this] {
        if (m_spell_at.story.empty()) return;
        core::spell::ignore(m_spell_at.word.text);
        m_canvas_view.canvas().marks_changed();
        m_spell_at = {};
    });
    {   // s059: hidden characters -- kept between runs.
        const bool on = core::setting_int(m_settings, "view.hidden", 0, 0, 1) == 1;
        m_canvas_view.canvas().set_show_hidden(on);
        toggle("toggle-hidden", [this](bool v) {
            m_canvas_view.canvas().set_show_hidden(v);
            m_settings["view.hidden"] = v ? "1" : "0";
            core::save_settings(m_settings_file, m_settings);
        }, on);
    }
    // s099: proof colours -- with the export's press profile (else the first installed) and intent.
    {
        auto a = Gio::SimpleAction::create_bool("toggle-proof", false);
        a->signal_activate().connect([this, a](const Glib::VariantBase&) {
            bool on = false;
            a->get_state(on);
            if (!on && !apply_proof(true)) {
                alert("No press profile", "Proof Colours shows the pages through a CMYK press profile. Install one (your printer's, "
                                          "or GRACoL / FOGRA) in ~/.local/share/icc, or pick one in Export PDF.");
                return;
            }
            if (on) apply_proof(false);
            a->change_state(!on);
        });
        add_action(a);
    }
    {   // s107: the proof simulates the paper (its white, the ink's black) -- kept between runs.
        m_proof_paper = core::setting_int(m_settings, "view.paper", 1, 0, 1) == 1;
        toggle("toggle-paper", [this](bool v) {
            m_proof_paper = v;
            m_settings["view.paper"] = v ? "1" : "0";
            core::save_settings(m_settings_file, m_settings);
            if (m_proofing) apply_proof(true);
        }, m_proof_paper);
    }
    add_action("save",          sigc::mem_fun(*this, &Shell::on_save));
    add_action("save-as",       sigc::mem_fun(*this, &Shell::on_save_as));
    add_action("place",         sigc::mem_fun(*this, &Shell::on_place));   // s009
    // s070: stacking order of the frames picked on the canvas.
    add_action("bring-front",   [this] { on_arrange(core::doc::Arrange::Front); });
    add_action("bring-forward", [this] { on_arrange(core::doc::Arrange::Forward); });
    add_action("send-backward", [this] { on_arrange(core::doc::Arrange::Backward); });
    add_action("send-back",     [this] { on_arrange(core::doc::Arrange::Back); });
    bind_context_actions();   // s074
    bind_path_actions();      // s214
    bind_guide_actions();     // s375
    add_action("export-pdf",    sigc::mem_fun(*this, &Shell::on_export_pdf));   // s013
    add_action("export-image",  sigc::mem_fun(*this, &Shell::on_export_image));   // s377
    add_action("export-epub",   sigc::mem_fun(*this, &Shell::on_export_epub));  // s369
    add_action("color-report",  sigc::mem_fun(*this, &Shell::on_color_report));   // s053
    add_action("dump-registry", sigc::mem_fun(*this, &Shell::on_dump_registry));
    add_action("about",         sigc::mem_fun(*this, &Shell::on_about));
    add_action("shortcuts",     sigc::mem_fun(*this, &Shell::on_shortcuts));
    add_action("quit",          [this]() { close(); });

    // Recents: a "recents" action group with a PARAMETERISED open verb --
    // recents.open(<path>) carries each entry's path as its target, so one
    // action serves every menu row (CANON/Curvz: the proven parameterised-action
    // shape). clear is held so rebuild_recents_menu can grey it when empty.
    auto group = Gio::SimpleActionGroup::create();
    group->add_action_with_parameter(
        "open", Glib::Variant<Glib::ustring>::variant_type(),
        [this](const Glib::VariantBase& param) {
            const std::string p =
                Glib::VariantBase::cast_dynamic<Glib::Variant<Glib::ustring>>(param).get();
            on_recent_open(p);
        });
    m_recents_clear = Gio::SimpleAction::create("clear");
    m_recents_clear->signal_activate().connect(
        [this](const Glib::VariantBase&) { on_recent_clear(); });
    group->add_action(m_recents_clear);
    insert_action_group("recents", group);

    // Now that the group exists, load the persisted list (prunes stale folders).
    m_recents = core::load_recents(m_recents_file);

    // ── undo ────────────────────────────────────────────────────────────────
    // Undo / Redo are held so update_undo_ui can grey them. The journal's door
    // and selection source stay wired from day one (RULES: undo from the first
    // write); s002 writes nothing, so the journal is empty until s003.
    m_act_undo = add_action("undo", sigc::mem_fun(*this, &Shell::on_undo));
    m_act_up = add_action("go-up", sigc::mem_fun(*this, &Shell::on_go_up));   // s068
    m_act_up->set_enabled(false);
    m_act_fwd = add_action("go-forward", sigc::mem_fun(*this, &Shell::on_go_forward));   // s068
    add_action("prev-spread", [this] { step_spread(-1); });   // s277: the head's < >
    add_action("next-spread", [this] { step_spread(+1); });
    // s361 (NV1, Scott): the first / last spread; Alt+Left / Right -- with pages
    // open, the spread before / after (always: Back went "all the way out",
    // Forward took a Back trail first); elsewhere Back / Forward as before.
    add_action("first-spread", [this] { step_spread(-1000000); });
    add_action("last-spread", [this] { step_spread(+1000000); });
    add_action("nav-left", [this] { if (!step_spread(-1)) on_go_up(); });
    add_action("nav-right", [this] { if (!step_spread(+1)) on_go_forward(); });
    add_action("go-to-page", sigc::mem_fun(*this, &Shell::on_go_to_page));   // s277: Ctrl+J
    m_canvas_view.signal_goto().connect(sigc::mem_fun(*this, &Shell::on_goto_typed));
    m_act_fwd->set_enabled(false);
    // s068: the mouse's back / forward (thumb) buttons, anywhere in the window.
    {
        auto thumbs = Gtk::GestureClick::create();
        thumbs->set_button(0);
        thumbs->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
        thumbs->signal_pressed().connect([this, g = thumbs.get()](int, double, double) {
            const auto b = g->get_current_button();
            if (b == 8) activate_action("win.go-up");
            else if (b == 9) activate_action("win.go-forward");
        });
        add_controller(thumbs);
    }
    m_act_redo = add_action("redo", sigc::mem_fun(*this, &Shell::on_redo));
    // The model <-> journal <-> UI wiring (as Cairn's stone): the document asks
    // the journal whether the door is open; the journal reads the selection
    // (what the inspector shows) and tells the UI when Undo / Redo change;
    // every change to the document re-projects, once, after the writes.
    m_doc.set_door([this] { return m_journal.open(); });
    m_doc.set_on_change([this] { queue_refresh(); });
    // s048: every step settles what follows from it -- auto-size frames fit their text.
    m_journal.set_settle([this] {   // s351: page frames follow their master's body frame, then auto-size
        auto out = core::doc::follow_body_frames(m_doc);
        auto fit = layout::fit_frames(m_doc);
        out.insert(out.end(), fit.begin(), fit.end());
        return out;
    });
    m_journal.set_selection_source([this] { return m_inspected; });
    // s057: unsaved = not where it was saved (undo back there and it's clean).
    m_journal.set_on_change([this] {
        update_undo_ui();
        set_dirty(m_journal.mark() != m_saved_mark);
        note_fit_edit();   // s362: fit as you work -- the step's edited paragraphs, the settle timer
        // s255: text reflow, after a step (not an undo / redo: what was undone stays undone)
        if (m_doc.settings().reflow && !m_journal.can_redo() && !m_reflow_queued) {
            m_reflow_queued = true;
            Glib::signal_idle().connect_once([this] { m_reflow_queued = false; check_reflow(); });
        }
    });

    // ── pane toggles: stateful, so the header buttons show the state ────────
    add_action_bool("toggle-nav", [this] {
        if (m_nav_handle) m_nav_handle->set_open(!m_nav_handle->open());   // sync_nav follows
    }, true);
    add_action_bool("toggle-inspector", [this] {
        if (m_insp_handle) m_insp_handle->set_open(!m_insp_handle->open());   // sync_inspector follows
    }, true);

    // ── Ctrl+Z from ANYWHERE but a text box ─────────────────────────────────
    // NOT an accelerator: a set_accels_for_action chord fires before the
    // focused widget, so it would take Ctrl+Z away from every Entry and
    // TextView (jot s016c met that with Ctrl+Delete). Instead the WINDOW
    // hears it in the BUBBLE phase -- only keys nothing else took -- and lets
    // a text box keep its own even when it had nothing to undo. Binding undo
    // to one widget's focus is the other trap: after a menu closes, or the
    // focused row is rebuilt away, the keyboard is nowhere and Ctrl+Z is dead
    // (jot s046a: "undo a delete" did nothing). The registry carries these as
    // doc-only rows for that reason.
    auto keys = Gtk::EventControllerKey::create();
    keys->signal_key_pressed().connect(
        [this](guint keyval, guint, Gdk::ModifierType state) {
            const auto mods = state & (Gdk::ModifierType::CONTROL_MASK |
                                       Gdk::ModifierType::SHIFT_MASK |
                                       Gdk::ModifierType::ALT_MASK);
            const auto CTRL  = Gdk::ModifierType::CONTROL_MASK;
            const auto SHIFT = Gdk::ModifierType::SHIFT_MASK;
            const char* act = nullptr;
            if ((keyval == GDK_KEY_z || keyval == GDK_KEY_Z) && mods == CTRL)               act = "win.undo";
            else if ((keyval == GDK_KEY_z || keyval == GDK_KEY_Z) && mods == (CTRL | SHIFT)) act = "win.redo";
            else if ((keyval == GDK_KEY_y || keyval == GDK_KEY_Y) && mods == CTRL)          act = "win.redo";
            // s282: frames copied / cut / pasted -- the canvas's, while it's not typing (it keeps
            // Ctrl+C / X / V for its text then, and entries for theirs).
            if (!act && !focus_is_text() && m_main.get_visible_child_name() == "canvas" && !m_canvas_view.canvas().editing() &&
                !m_canvas_view.canvas().cell_editing()) {   // s330: nor typing in a cell
                const bool c = keyval == GDK_KEY_c || keyval == GDK_KEY_C, x = keyval == GDK_KEY_x || keyval == GDK_KEY_X,
                           v = keyval == GDK_KEY_v || keyval == GDK_KEY_V;
                const auto ALT = Gdk::ModifierType::ALT_MASK;
                if (mods == CTRL && c) act = "win.copy-frames";
                else if (mods == CTRL && x) act = "win.cut-frames";
                else if (mods == CTRL && v) act = "win.paste-frames";
                else if (mods == (CTRL | ALT | SHIFT) && v) act = "win.paste-in-place";   // as InDesign
            }
            // s027: Page Up / Page Down -- the previous / next spread on the canvas.
            if (!act && mods == Gdk::ModifierType{} && (keyval == GDK_KEY_Page_Up || keyval == GDK_KEY_Page_Down) &&
                !focus_is_text() && m_main.get_visible_child_name() == "canvas" && !m_canvas_view.canvas().editing() &&
                !m_canvas_view.canvas().cell_editing()) {   // s330: nor typing in a cell
                return step_spread(keyval == GDK_KEY_Page_Down ? 1 : -1);
            }
            if (!act || focus_is_text()) return false;
            if (auto lg = log::get(log::Area::Shell)) lg->info("window key -> {}", act);
            activate_action(act);   // the FULL name: "undo" alone would do nothing
            return true;
        }, false);
    add_controller(keys);
    // s265: typing on the canvas, InDesign's spacing keys -- Alt+Left / Right
    // kern the pair at the caret (a selection: track), 20 / 1000 em (Ctrl:
    // 100); Alt+Shift+Up / Down, the baseline shift 1 pt (Ctrl: 5). Caught
    // first (capture), so Back / Forward keep Alt+arrows everywhere else.
    auto spacing = Gtk::EventControllerKey::create();
    spacing->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    spacing->signal_key_pressed().connect(
        [this](guint keyval, guint, Gdk::ModifierType state) {
            const bool alt = (state & Gdk::ModifierType::ALT_MASK) == Gdk::ModifierType::ALT_MASK;
            const bool ctrl = (state & Gdk::ModifierType::CONTROL_MASK) == Gdk::ModifierType::CONTROL_MASK;
            const bool shift = (state & Gdk::ModifierType::SHIFT_MASK) == Gdk::ModifierType::SHIFT_MASK;
            const bool lr = keyval == GDK_KEY_Left || keyval == GDK_KEY_Right;
            const bool ud = keyval == GDK_KEY_Up || keyval == GDK_KEY_Down;
            if (!alt || (!lr && !ud) || (ud && !shift) || (lr && shift)) return false;
            auto& cv = m_canvas_view.canvas();
            if (!cv.editing() || focus_is_text() || m_main.get_visible_child_name() != "canvas") return false;
            const auto [a, b] = cv.edit_range();
            const auto story = cv.edit_story_id();
            if (lr) core::doc::nudge_spacing(m_journal, m_doc, story, a, b, (keyval == GDK_KEY_Left ? -1 : 1) * (ctrl ? 100.0 : 20.0));
            else core::doc::nudge_shift(m_journal, m_doc, story, a, b, (keyval == GDK_KEY_Up ? 1 : -1) * (ctrl ? 5.0 : 1.0));
            return true;
        }, false);
    add_controller(spacing);
    update_undo_ui();
}

}  // namespace composix

namespace composix {

void Shell::bind_views() {  // bindings: navigator / tiles -> handlers
    m_nav.signal_pick().connect(sigc::mem_fun(*this, &Shell::on_nav_pick));
    m_tiles.signal_selection().connect(sigc::mem_fun(*this, &Shell::on_tiles_selection));
    m_tiles.signal_open().connect(sigc::mem_fun(*this, &Shell::on_tiles_open));
    m_tiles.signal_new().connect([this] { open_swatch_editor({}); });   // s058
    m_tiles.signal_libraries().connect([this] { open_libraries(); });   // s172
    // s062: a master dropped on pages (tiles, navigator rows, the canvas).
    const auto master_drop = [this](const std::string& master, const std::vector<std::string>& pages) {
        const bool did = core::doc::set_master(m_journal, m_doc, pages, master);
        if (auto lg = log::get(log::Area::Shell)) lg->info("master drop: {} on {} page(s): {}", master, pages.size(), did ? "step" : "no change");
    };
    m_tiles.signal_master_drop().connect(master_drop);
    m_nav.signal_master_drop().connect(master_drop);
    m_canvas_view.canvas().signal_master_drop().connect(master_drop);
    // s061: the caret's text went onto a page not shown -- show it (its spread).
    // Showing the page moves the keyboard to the navigator: give it back to the text.
    m_canvas_view.canvas().signal_follow().connect([this](const std::string& page) {
        m_nav.select_items({page});
        m_canvas_view.canvas().grab_focus();
    });
    // s052: the Colors view's size, kept between runs; s080: every
    // section's, under "<section>.view" ("colors.view" as before).
    {
        for (const auto& si : core::segments()) {
            const auto it = m_settings.find(si.key + ".view");   // (find: reading adds no empty key)
            const std::string v = it == m_settings.end() ? std::string{} : it->second;
            m_tiles.set_tile_size(si.id, v == "small" ? views::TileSize::Small : v == "list" ? views::TileSize::List
                                                                                              : views::TileSize::Large);
        }
        m_tiles.signal_tile_size().connect([this](core::Segment s, views::TileSize z) {
            m_settings[core::segment_info(s).key + ".view"] =
                z == views::TileSize::Small ? "small" : z == views::TileSize::List ? "list" : "large";
            core::save_settings(m_settings_file, m_settings);
        });
    }
    // s033: the story editor's edits refresh the other views.
    m_story_ed.signal_edited().connect([this] { set_dirty(m_journal.mark() != m_saved_mark); queue_refresh(); });
    // s277: the navigator's cards -- which are open, the pictures' size -- kept between runs.
    m_nav.set_thumb_height(core::setting_int(m_settings, "nav.thumbs", views::Navigator::kMedium, 32, 200));
    if (m_settings.count("nav.cards")) m_nav.set_open_keys(m_settings["nav.cards"]);
    m_nav.signal_thumb_height().connect([this](int px) {
        m_settings["nav.thumbs"] = std::to_string(px);
        core::save_settings(m_settings_file, m_settings);
    });
    if (m_settings.count("nav.order")) m_nav.set_order_keys(m_settings["nav.order"]);   // s278
    m_nav.signal_order_changed().connect([this] {
        m_settings["nav.order"] = m_nav.order_keys();
        core::save_settings(m_settings_file, m_settings);
    });
    m_nav.signal_move_pages().connect(sigc::mem_fun(*this, &Shell::on_nav_move_pages));      // s278
    m_nav.signal_context().connect(sigc::mem_fun(*this, &Shell::on_nav_context));            // s279
    m_nav.signal_master_insert().connect(sigc::mem_fun(*this, &Shell::on_nav_master_insert));
    m_nav.signal_object_pick().connect(sigc::mem_fun(*this, &Shell::on_object_pick));   // s376
    m_nav.signal_layer_move().connect([this](const std::string& layer, const std::string& onto, bool above) {   // s341
        const bool did = core::doc::move_layer_by(m_journal, m_doc, layer, onto, above);
        if (auto lg = log::get(log::Area::Shell)) lg->info("layers: {} dropped {} {}: {}", layer, above ? "above" : "below", onto, did);
        if (did) m_canvas_view.canvas().model_changed();
    });
    m_canvas_view.canvas().signal_table().connect([this](const std::string& story, int para, int row, int col) {   // s323
        if (auto lg = log::get(log::Area::Shell)) lg->info("table: double-click {} para {} cell {},{}", story, para, row, col);
        open_table_editor(story, para, row, col);
    });
    m_nav.signal_layer_toggle().connect([this](const std::string& id, const std::string& key, const std::string& v) {   // s308
        layer_edit(key, v, {id});
    });
    m_nav.signal_open_changed().connect([this] {
        m_settings["nav.cards"] = m_nav.open_keys();
        core::save_settings(m_settings_file, m_settings);
    });
    // s031: the navigator brackets them too.
    m_nav.set_grouping([this] {
        return core::any_facing(m_doc) ? core::spreads(m_doc) : std::vector<std::vector<std::string>>{};   // s147
    });
    // s028: facing pages tile by spread.
    m_tiles.set_grouping([this] {
        return core::any_facing(m_doc) ? core::spreads(m_doc) : std::vector<std::vector<std::string>>{};   // s147
    });
    m_inspector.signal_edit().connect(sigc::mem_fun(*this, &Shell::on_inspector_edit));
    m_inspector.signal_apply().connect(sigc::mem_fun(*this, &Shell::on_inspector_apply));   // s162
    m_inspector.signal_staged().connect([this] { m_item.redraw(); });                        // s164: the specimen, live
    // s161: which inspector groups are open -- kept between runs.
    m_inspector.set_open_groups(m_settings.count("insp.groups") ? m_settings["insp.groups"] : std::string("Text,Paragraph"));
    m_inspector.set_group_order(m_settings.count("insp.order") ? m_settings["insp.order"] : std::string{});   // s280
    m_inspector.signal_group_order().connect([this](const std::string& csv) {
        m_settings["insp.order"] = csv;
        core::save_settings(m_settings_file, m_settings);
    });
    m_inspector.signal_groups().connect([this](const std::string& csv) {
        m_settings["insp.groups"] = csv;
        core::save_settings(m_settings_file, m_settings);
    });

    // s005: the canvas. Its picks drive the inspector; a finished drag or a
    // nudge refreshes the other views (mid-drag only the canvas repaints).
    auto& cv = m_canvas_view.canvas();
    m_tiles.signal_move().connect(sigc::mem_fun(*this, &Shell::on_tiles_move));   // s014
    m_tiles.signal_delete().connect([this](const std::vector<std::string>& ids) { page_action("delete", ids); });
    cv.signal_selection().connect(sigc::mem_fun(*this, &Shell::on_canvas_selection));
    cv.signal_context().connect(sigc::mem_fun(*this, &Shell::on_canvas_context));   // s074
    cv.signal_note().connect([this](int p, int k) {   // s114: a note at the foot double-clicked
        Glib::signal_idle().connect_once([this, p, k] { edit_note(m_canvas_view.canvas().edit_story_id(), p, k); });
    });
    cv.signal_caret().connect(sigc::mem_fun(*this, &Shell::on_canvas_selection));   // s011: the text inspector
    cv.signal_edited().connect([this] { queue_refresh(); });
    // s009: files change behind our back (an image edited in another app):
    // coming back to the window re-reads link status and redraws the pictures.
    property_is_active().signal_changed().connect([this] {
        if (!is_active()) return;
        if (auto lg = log::get(log::Area::Shell)) lg->info("window active again: re-checking linked files");
        queue_refresh();
        m_canvas_view.canvas().queue_draw();
    });
}

}  // namespace composix
