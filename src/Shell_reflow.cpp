#include "Shell.hpp"
#include "Log.hpp"
#include "layout/Composition.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>

// Shell_reflow.cpp -- HELPERS for s106: the far end of a long story, set on
// a worker. A keystroke re-flows at most a few frames on the spot (the
// shell's FlowCache budget); when the lines haven't resettled by then the
// flow is provisional -- the old far end moved along -- and the whole is
// worked out here from a copy of the document, then handed in
// (FlowCache::complete) and the views drawn again. More typing meanwhile:
// the next run starts from what this one worked out.

namespace composix {

int Shell::reflow_budget() {  // helper
    static const int b = [] {
        if (const char* e = std::getenv("COMPOSIX_REFLOW_BUDGET")) {
            const int v = std::atoi(e);
            if (v > 0) return v;
        }
        return kReflowBudget;
    }();
    return b;
}

struct Shell::FlowJob {
    core::Doc                                  doc;   // records only, as of `rev`
    std::uint64_t                              rev = 0;
    std::vector<layout::FlowCache::Unfinished> todo;
    std::vector<std::pair<std::string, layout::StoryFlow>> done;
    double                                     ms = 0;
    int                                        frames = 0;
    // s356: whole stories (a master, a style changed) and pages to add
    bool                                       whole = false;   // any whole story or plan: the card shows
    std::vector<std::string>                   plans;
    std::vector<std::pair<std::string, int>>   added;   // story, pages reflow adds
    std::atomic<int>                           tick{0}, total{0};   // frames set, of all (the bar)
    std::atomic<bool>                          planning{false};     // working out the pages to add
};

void Shell::finish_flows() {  // helper
    if (m_flow_job || (!m_pf_flows.any_unfinished() && m_reflow_plans.empty())) return;
    if (!m_flow_disp_bound) {
        m_flow_disp_bound = true;
        m_flow_disp.connect([this] {
            if (m_flow_thread.joinable()) m_flow_thread.join();
            auto job = std::move(m_flow_job);
            if (!job) return;
            for (auto& [sid, flow] : job->done) {
                const auto* st = job->doc.as<core::Story>(sid);
                if (st) m_pf_flows.complete(m_doc, sid, job->rev, std::move(flow), *st);
            }
            const bool moved_on = job->rev != m_doc.revision();
            // s356: the pages a long story needs, added as one step (only if nothing changed meanwhile)
            int added = 0;
            if (job->rev == m_doc.revision() && m_doc.settings().reflow && !m_journal.can_redo())
                for (const auto& [sid, n] : job->added) added += layout::add_reflow_pages(m_journal, m_doc, sid, n);
            if (added > 0)
                if (auto lg = log::get(log::Area::Shell)) lg->info("text reflow: {} page(s) added (worked out on the worker)", added);
            if (job->whole && added == 0) check_reflow();   // the whole flows in: empty end pages, overset
            if (auto lg = log::get(log::Area::Shell); lg && !job->done.empty())
                lg->info("reflow: the rest of {} {} set on a worker ({} frames, {:.0f} ms){}", job->done.size(),
                         job->done.size() == 1 ? "story" : "stories", job->frames, job->ms,
                         moved_on ? " -- changed meanwhile" : "");
            queue_refresh();
            m_canvas_view.canvas().queue_draw();
        });
    }
    auto job = std::make_shared<FlowJob>();
    {
        core::Doc::Loading load(job->doc);
        for (const auto& [id, r] : m_doc.records()) job->doc.put(id, r);
    }
    job->rev = m_doc.revision();
    job->todo = m_pf_flows.unfinished();
    job->plans.assign(m_reflow_plans.begin(), m_reflow_plans.end());
    m_reflow_plans.clear();
    int total = 0;
    for (const auto& u : job->todo)
        if (u.whole) total += static_cast<int>(layout::thread_frames(job->doc, u.story).size());
    for (const auto& s : job->plans) total += static_cast<int>(layout::thread_frames(job->doc, s).size());
    job->total = std::max(1, total);
    job->whole = total > 0;
    m_flow_job = job;
    m_flow_thread = std::thread([this, job] {
        const auto t0 = std::chrono::steady_clock::now();
        int before = 0;
        for (const auto& u : job->todo) {
            if (u.whole) {   // s356: a master / style change -- the story whole, the bar told
                const int n = static_cast<int>(layout::thread_frames(job->doc, u.story).size());
                auto f = layout::flow_story(job->doc, u.story, [&](int done, int) { job->tick = before + done; });
                before += n;
                job->frames += static_cast<int>(f.frames.size());
                job->done.emplace_back(u.story, std::move(f));
                continue;
            }
            auto f = layout::reflow_story(job->doc, u.story, u.basis_text, u.basis);
            job->frames += f.filled;
            job->done.emplace_back(u.story, std::move(f));
        }
        job->planning = !job->plans.empty();
        for (const auto& s : job->plans) {   // s356: the pages it needs, worked out on a copy
            const int n = layout::reflow_pages_needed(job->doc, s);
            before += static_cast<int>(layout::thread_frames(job->doc, s).size());
            job->tick = before;
            if (n > 0) job->added.emplace_back(s, n);
        }
        job->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_flow_disp.emit();
    });
}

// s108: what's going on in the background, in the header: the rest of a
// story being set, page tiles, canvas pages. After 400 ms of it (quick work
// never shows); gone when it's done.
void Shell::poll_work() {  // helper
    if (!m_work) return;
    const std::size_t tiles = m_page_thumbs.store().pending();
    const std::size_t pages = m_canvas_view.canvas().pages_pending();
    const bool flowing = m_flow_job != nullptr;
    // s356: the whole book laid out on the worker -- the card over the canvas, after 150 ms
    {
        const bool whole = flowing && m_flow_job->whole;
        static std::chrono::steady_clock::time_point since{};
        static bool was = false;
        const auto t = std::chrono::steady_clock::now();
        if (whole && !was) since = t;
        was = whole;
        const bool card = whole && t - since >= std::chrono::milliseconds(150);
        if (card && m_layout_card) {
            const int total = std::max(1, m_flow_job->total.load()), done = std::min(m_flow_job->tick.load(), total);
            if (m_flow_job->planning) {   // no count to tell: the bar pulses
                m_layout_label->set_text("Adding pages for the text\u2026");
                m_layout_bar->pulse();
            } else {
                m_layout_label->set_text("Laying out the pages \u00b7 " + std::to_string(done) + " of " + std::to_string(total));
                m_layout_bar->set_fraction(static_cast<double>(done) / total);
            }
        }
        if (m_layout_card && card != m_layout_card->get_visible()) m_layout_card->set_visible(card);
    }
    const bool busy = (flowing && !m_flow_job->whole) || tiles > 0 || pages > 0;   // s356: the card says the whole
    const auto now = std::chrono::steady_clock::now();
    if (busy && !m_work_busy) m_work_since = now;
    m_work_busy = busy;
    const bool show = busy && now - m_work_since >= std::chrono::milliseconds(400);
    if (show) {
        std::string what, tip;
        if (flowing && !m_flow_job->whole) {
            what = "Setting the rest of the text\u2026";
            tip = "The pages near your edit are set; the rest of the story follows on in the background.";
        } else if (tiles > 0) {
            what = "Drawing pages \u00b7 " + std::to_string(tiles) + " to go";
            tip = "The page tiles are drawn in the background; each shows as it's ready.";
        } else {
            what = "Drawing pages\u2026";
            tip = "The canvas's pages are drawn again in the background (a zoom, Proof Colours).";
        }
        m_work_label->set_text(what);
        m_work->set_tooltip_text(tip);
    }
    if (show != m_work->get_visible()) {
        m_work->set_visible(show);
        if (show) m_work_spin->start(); else m_work_spin->stop();
    }
}

// s358 (WK1): each story's widows, orphans and runts fitted -- worked out on
// a worker from a copy, behind the progress dialog, then put in as one step
// each (if nothing changed meanwhile), and said how it went.
void Shell::on_fit_composition(const std::string& only_story, int only) {  // handler
    struct Out {
        core::Doc doc;
        std::uint64_t rev = 0;
        std::vector<std::pair<std::string, layout::FitPlan>> plans;
    };
    auto out = std::make_shared<Out>();
    {
        core::Doc::Loading load(out->doc);
        for (const auto& [id, r] : m_doc.records()) out->doc.put(id, r);
    }
    out->rev = m_doc.revision();
    const double limit = m_doc.settings().fit_limit;
    busy_thread("Fitting Composition Problems", "Finding widows, orphans and runts…",
        [out, limit, only_story, only](const Report& report) {
            const auto stories = only_story.empty() ? out->doc.ids_of<core::Story>() : std::vector<std::string>{only_story};
            for (std::size_t i = 0; i < stories.size(); ++i) {
                const double base = static_cast<double>(i) / stories.size(), share = 1.0 / stories.size();
                auto plan = layout::plan_fits(out->doc, stories[i], limit, 2, 3, [&](int done, int total) {
                    report(base + share * done / std::max(1, total), "Fitting problem " + std::to_string(done) + " of " + std::to_string(total) + "…");
                }, only);
                if (plan.before > 0) out->plans.emplace_back(stories[i], std::move(plan));
            }
        },
        "Putting the fits in…",
        [this, out, limit, only] {
            if (out->rev != m_doc.revision()) {
                alert("The document changed while fitting", "Nothing was put in -- run Fit Composition Problems again.");
                return;
            }
            int before = 0, after = 0, fits = 0;
            for (const auto& [sid, plan] : out->plans) {
                before += plan.before;
                after += plan.after;
                if (layout::apply_fits(m_journal, m_doc, sid, plan.fits)) fits += static_cast<int>(plan.fits.size());
            }
            if (auto lg = log::get(log::Area::Shell)) lg->info("fit: {} problem(s) -> {}, {} paragraph(s) fitted", before, after, fits);
            const std::string lim = std::to_string(static_cast<int>(std::lround(limit)));
            if (only >= 0) {   // s359: one problem -- said only when it couldn't be
                if (fits == 0)
                    alert("This one couldn't be fitted", "Not within ±" + lim + "/1000 em of tracking (this paragraph or the three before it). "
                          "A wider Fit limit (the Document item) gives more room -- or Keep Lines Together.");
            } else if (before == 0)
                alert("No widows, orphans or runts", "Nothing to fit.");
            else if (fits == 0)
                alert("Nothing could be fitted", std::to_string(before) + " problem(s), none fitted within ±" + lim +
                      "/1000 em of tracking. A wider Fit limit (the Document item) gives the fit more room.");
            else
                alert("Fitted " + std::to_string(fits) + " paragraph" + (fits == 1 ? "" : "s"),
                      std::to_string(before) + " problem(s) before, " + std::to_string(after) + " now. Each fitted paragraph shows "
                      "a teal band with how much it moved (View > Composition Problems); Edit > Undo takes them all out.");
            queue_refresh();
        });
}

// s362 (WK1): fitting as you work. Each new step that changed a story's
// paragraphs (not a fit's own, not an accept / reject) adds them to the
// pending spans and starts the settle timer again; when kFitSettleMs pass
// with no new step, the problems near the edits are fitted on a worker
// (plan_fits_near, from a copy) and put in as one step each ("Fit as You
// Work") -- only if nothing changed meanwhile; else the spans wait for the
// next settle. The fits show as Fit's do (the teal band, accept / reject).
struct Shell::FitLiveJob {
    core::Doc                                         doc;
    std::uint64_t                                     rev = 0;
    double                                            limit = 10;
    std::map<std::string, layout::ParaSpan>           spans;
    std::map<std::string, int>                        holds;   // the paragraph being typed in, per story
    std::vector<std::pair<std::string, layout::FitPlan>> plans;
    double                                            ms = 0;
};

void Shell::note_fit_edit() {  // helper
    if (!m_journal.can_undo()) {   // a document opened / made: nothing carries over
        m_fit_pending.clear();
        m_fit_seen_mark = m_journal.mark();
        return;
    }
    const auto mark = m_journal.mark();
    if (mark == m_fit_seen_mark) return;
    m_fit_seen_mark = mark;
    if (!m_doc.settings().fit_live || m_journal.can_redo()) return;   // off, or an undo
    const auto* st = m_journal.top();
    if (!st) return;
    const std::string& l = st->label;
    if (l == layout::kFitAsYouWorkLabel || l.starts_with("Fit Composition") || l.starts_with("Accept Fit") || l.starts_with("Reject Fit"))
        return;   // a fit's own step (or its settling) isn't an edit
    bool any = false;
    for (const auto& e : st->entries) {
        if (!e.before || !e.after) continue;
        const auto* a = std::get_if<core::Story>(&*e.before);
        const auto* b = std::get_if<core::Story>(&*e.after);
        if (!a || !b) continue;
        const auto span = layout::edited_paras(*a, *b);
        if (!span.any() || span.hi - span.lo + 1 > layout::kFitLiveMaxParas) continue;   // none, or too wide to be typing
        auto& p = m_fit_pending[e.id];
        p = p.any() ? layout::ParaSpan{std::min(p.lo, span.lo), std::max(p.hi, span.hi)} : span;
        any = true;
    }
    if (!any && m_fit_pending.empty()) return;
    m_fit_timer.disconnect();   // the typing goes on: wait for it to settle
    m_fit_timer = Glib::signal_timeout().connect([this] { run_fit_live(); return false; }, kFitSettleMs);
}

void Shell::run_fit_live() {  // helper
    if (m_fit_pending.empty() || !m_doc.settings().fit_live) return;
    const auto again = [this](int ms) {
        m_fit_timer.disconnect();
        m_fit_timer = Glib::signal_timeout().connect([this] { run_fit_live(); return false; }, ms);
    };
    if (m_fit_job || m_flow_job) { again(400); return; }   // a fit or the rest of a flow under way: in a moment
    // The paragraph the caret is in is held (its last line comes and goes as
    // the words do): fitted once the caret leaves it, or the typing ends.
    const auto& cv = m_canvas_view.canvas();
    const std::string held_story = cv.editing() ? cv.edit_story_id() : std::string{};
    const int held = held_story.empty() ? -1 : cv.edit_range().second.para;
    if (m_fit_pending.size() == 1 && m_fit_pending.begin()->first == held_story &&
        m_fit_pending.begin()->second == layout::ParaSpan{held, held}) {
        again(1000);   // only the paragraph being typed in waits: look again in a moment
        return;
    }
    if (!m_fit_disp_bound) {
        m_fit_disp_bound = true;
        m_fit_disp.connect([this] {
            if (m_fit_thread.joinable()) m_fit_thread.join();
            auto job = std::move(m_fit_job);
            if (!job) return;
            if (job->rev != m_doc.revision() || m_journal.can_redo() || !m_doc.settings().fit_live) {
                // changed meanwhile: the spans wait for the next settle, with the new edit's
                for (const auto& [sid, sp] : job->spans) {
                    auto& p = m_fit_pending[sid];
                    p = p.any() ? layout::ParaSpan{std::min(p.lo, sp.lo), std::max(p.hi, sp.hi)} : sp;
                }
                if (auto lg = log::get(log::Area::Shell)) lg->info("fit as you work: changed meanwhile ({:.0f} ms) -- again at the next settle", job->ms);
                return;
            }
            int fits = 0, before = 0, after = 0;
            for (const auto& [sid, plan] : job->plans) {
                before += plan.before;
                after += plan.after;
                if (layout::apply_fits(m_journal, m_doc, sid, plan.fits, layout::kFitAsYouWorkLabel))
                    fits += static_cast<int>(plan.fits.size());
            }
            if (auto lg = log::get(log::Area::Shell))
                lg->info("fit as you work: {} problem(s) near the edit -> {}, {} paragraph(s) fitted ({:.0f} ms)", before, after, fits, job->ms);
            if (fits > 0) {
                m_canvas_view.canvas().model_changed();
                queue_refresh();
            }
            if (!m_fit_pending.empty() && !m_fit_timer.connected())   // the held paragraph: when the caret leaves it
                m_fit_timer = Glib::signal_timeout().connect([this] { run_fit_live(); return false; }, 1000);
        });
    }
    auto job = std::make_shared<FitLiveJob>();
    {
        core::Doc::Loading load(job->doc);
        for (const auto& [id, r] : m_doc.records()) job->doc.put(id, r);
    }
    job->rev = m_doc.revision();
    job->limit = m_doc.settings().fit_limit;
    job->spans = std::move(m_fit_pending);
    m_fit_pending.clear();
    if (!held_story.empty() && job->spans.count(held_story) && job->spans[held_story].has(held)) {
        job->holds[held_story] = held;
        m_fit_pending[held_story] = {held, held};   // its turn comes when the caret leaves it
    }
    m_fit_job = job;
    m_fit_thread = std::thread([this, job] {
        const auto t0 = std::chrono::steady_clock::now();
        for (const auto& [sid, sp] : job->spans) {
            const auto h = job->holds.find(sid);
            auto plan = layout::plan_fits_near(job->doc, sid, job->limit, sp, h == job->holds.end() ? -1 : h->second);
            if (plan.before > 0) job->plans.emplace_back(sid, std::move(plan));
        }
        job->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_fit_disp.emit();
    });
}

}  // namespace composix
