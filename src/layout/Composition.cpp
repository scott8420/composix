#include "layout/Composition.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace composix::layout {

const char* comp_kind_name(CompProblem::Kind k) {
    switch (k) {
    case CompProblem::Widow:  return "Widow";
    case CompProblem::Orphan: return "Orphan";
    case CompProblem::Runt:   return "Runt";
    case CompProblem::Fitted: return "Fitted";
    }
    return "";
}

namespace {
struct At {
    std::size_t frame;   // index in the flow
    int         band, col;
    const Line* line;
    bool same_column(const At& o) const { return frame == o.frame && band == o.band && col == o.col; }
};

// The line's words, trimmed -- a single word when there's no space inside.
bool one_word(const std::string& text, int start, int end) {
    start = std::clamp(start, 0, static_cast<int>(text.size()));
    end = std::clamp(end, start, static_cast<int>(text.size()));
    int a = start, b = end;
    const auto space = [&](int i) { return std::isspace(static_cast<unsigned char>(text[static_cast<std::size_t>(i)])) != 0; };
    while (a < b && space(a)) ++a;
    while (b > a && space(b - 1)) --b;
    if (a >= b) return false;   // nothing on it
    for (int i = a; i < b; ++i)
        if (space(i)) return false;
    return true;
}
}  // namespace

std::vector<CompProblem> composition_problems(const core::Doc& d, const std::string& story, const StoryFlow& f, bool fitted) {
    std::vector<CompProblem> out;
    const auto* st = d.as<core::Story>(story);
    if (!st) return out;
    std::map<int, std::vector<At>> by_para;   // each paragraph's lines, in flow order
    for (std::size_t i = 0; i < f.frames.size(); ++i)
        for (const auto& l : f.frames[i].lines) {
            if (l.row >= 0) continue;   // a table's
            by_para[l.para].push_back({i, l.band, l.col, &l});
        }
    const auto box_of = [&](const At& a) {
        const auto* fr = d.as<core::Frame>(f.frames[a.frame].frame);
        const double w = a.line->w > 0 ? a.line->w : (fr ? line_width_of(*fr, *a.line) : 0);
        return core::Rect{a.line->x, a.line->y, w, a.line->h};
    };
    for (const auto& [para, ls] : by_para) {
        if (fitted && para >= 0 && para < static_cast<int>(st->paras.size()) &&
            st->paras[static_cast<std::size_t>(para)].fit_state == core::FitState::Fitted) {   // s358: its lines, frame by frame
            std::size_t k = 0;
            while (k < ls.size()) {
                std::size_t e = k;
                core::Rect r = box_of(ls[k]);
                while (e + 1 < ls.size() && ls[e + 1].frame == ls[k].frame) {
                    ++e;
                    const core::Rect b = box_of(ls[e]);
                    const double x0 = std::min(r.x, b.x), y0 = std::min(r.y, b.y);
                    const double x1 = std::max(r.x + r.w, b.x + b.w), y1 = std::max(r.y + r.h, b.y + b.h);
                    r = {x0, y0, x1 - x0, y1 - y0};
                }
                CompProblem cp{CompProblem::Fitted, f.frames[ls[k].frame].frame, para, r};
                cp.fit = st->paras[static_cast<std::size_t>(para)].fit;
                out.push_back(cp);
                k = e + 1;
            }
        }
        if (ls.size() < 2) continue;   // one line: none of these
        if (!ls[0].same_column(ls[1]))
            out.push_back({CompProblem::Orphan, f.frames[ls[0].frame].frame, para, box_of(ls[0])});
        const auto& last = ls.back();
        if (!last.same_column(ls[ls.size() - 2])) {
            out.push_back({CompProblem::Widow, f.frames[last.frame].frame, para, box_of(last)});
            continue;   // a widow's the bigger fault
        }
        if (para >= 0 && para < static_cast<int>(st->paras.size()) &&
            one_word(st->paras[static_cast<std::size_t>(para)].text, last.line->start, last.line->end))
            out.push_back({CompProblem::Runt, f.frames[last.frame].frame, para, box_of(last)});
    }
    return out;
}

namespace {
// s358: how many problems -- as composition_problems finds them, counted in
// one pass (no map, no boxes): the fit's tries ask it thousands of times.
int count_problems(const core::Story& st, const StoryFlow& f) {
    struct P { int n = 0; long first = -1, second = -1, prev = -1, last = -1; const Line* line = nullptr; };
    std::vector<P> ps(st.paras.size());
    for (std::size_t i = 0; i < f.frames.size(); ++i)
        for (const auto& l : f.frames[i].lines) {
            if (l.row >= 0 || l.para < 0 || l.para >= static_cast<int>(ps.size())) continue;
            auto& p = ps[static_cast<std::size_t>(l.para)];
            const long key = (static_cast<long>(i) << 20) | (static_cast<long>(l.band & 0x3ff) << 10) | (l.col & 0x3ff);
            if (p.n == 0) p.first = key;
            else if (p.n == 1) p.second = key;
            p.prev = p.last;
            p.last = key;
            p.line = &l;
            ++p.n;
        }
    int n = 0;
    for (std::size_t k = 0; k < ps.size(); ++k) {
        const auto& p = ps[k];
        if (p.n < 2) continue;
        if (p.first != p.second) ++n;
        if (p.last != p.prev) { ++n; continue; }
        if (one_word(st.paras[k].text, p.line->start, p.line->end)) ++n;
    }
    return n;
}
}  // namespace

namespace {
// s362: plan_fits's body -- `span` picks, from the first flow, the paragraphs
// whose problems are tried (empty: every one).
FitPlan plan_impl(const core::Doc& src, const std::string& story, double limit, double step, int before,
                  const std::function<void(int, int)>& tick, const std::function<ParaSpan(const StoryFlow&)>& span,
                  int hold = -1) {
    FitPlan plan;
    core::Doc d;   // a copy -- fits tried in it, the source untouched
    {
        core::Doc::Loading load(d);
        for (const auto& [id, r] : src.records()) d.put(id, r);
    }
    if (!d.as<core::Story>(story) || limit <= 0 || step <= 0) return plan;
    StoryFlow flow = flow_story(d, story);
    const ParaSpan only = span ? span(flow) : ParaSpan{};
    if (span && !only.any()) return plan;   // nothing near: nothing to try
    auto probs = composition_problems(d, story, flow);
    if (only.any())   // s362: the problems counted are the span's
        std::erase_if(probs, [&](const CompProblem& p) { return !only.has(p.para); });
    std::erase_if(probs, [&](const CompProblem& p) { return p.para == hold; });   // s362: the one being typed in
    core::Story base = *d.as<core::Story>(story);   // the story as the flow in hand has it
    plan.before = static_cast<int>(probs.size());
    const int total = plan.before;
    std::set<std::pair<int, int>> seen;   // (kind, para) tried
    int done = 0;
    for (;;) {
        // the first problem not tried yet
        const CompProblem* at = nullptr;
        for (const auto& p : probs)
            if (!seen.count({static_cast<int>(p.kind), p.para})) { at = &p; break; }
        if (!at) break;
        seen.insert({static_cast<int>(at->kind), at->para});
        if (tick) tick(++done, std::max(total, done));
        const core::Story* st = d.as<core::Story>(story);
        std::vector<int> cands;
        for (int p = at->para; p >= 0 && p >= at->para - before; --p) {
            const auto& para = st->paras[static_cast<std::size_t>(p)];
            if (para.fit_state != core::FitState::None || !para.tables.empty() || p == hold) continue;
            cands.push_back(p);
        }
        const int have = count_problems(*st, flow);   // the whole story's (s362: probs may be the span's)
        // One try: the fit put in the copy, the story re-flowed from the flow in
        // hand; kept (and the flow, the problems with it) when it's better.
        // s363: the one paragraph changed where it stands and put back -- no
        // copy of the story a try (a long book's was a tenth of the time).
        const auto attempt = [&](int c, double fit, bool keep) {
            const auto k = static_cast<std::size_t>(c);
            d.modify_story(story, [&](core::Story& s) {
                s.paras[k].fit = fit;
                s.paras[k].fit_state = core::FitState::Fitted;
            });
            StoryFlow f2 = reflow_para(d, story, base, flow, c);   // s363: only c moved
            ++plan.tries;
            const bool better = count_problems(*d.as<core::Story>(story), f2) < have && (!f2.overset || flow.overset);
            if (better && keep) {
                flow = std::move(f2);
                base.paras[k].fit = fit;   // the basis is the story as it now stands
                base.paras[k].fit_state = core::FitState::Fitted;
                probs = composition_problems(d, story, flow);
                if (only.any()) std::erase_if(probs, [&](const CompProblem& p) { return !only.has(p.para); });
                std::erase_if(probs, [&](const CompProblem& p) { return p.para == hold; });
                return true;
            }
            d.modify_story(story, [&](core::Story& s) {   // back as it was
                s.paras[k].fit = base.paras[k].fit;
                s.paras[k].fit_state = base.paras[k].fit_state;
            });
            return better;
        };
        // s358: the limit first, each way -- a paragraph that can't be helped at
        // the most it may move can't by less (a line comes or goes with more
        // room or less); then the smallest that does it, among those that can.
        std::vector<std::pair<int, double>> live;   // candidate, sign
        for (int c : cands)
            for (double sign : {-1.0, 1.0})
                if (attempt(c, sign * limit, false)) live.push_back({c, sign});
        if (live.empty()) continue;
        bool fixed = false;
        for (double m = step; m < limit - 1e-9 && !fixed; m += step)
            for (const auto& [c, sign] : live)
                if (attempt(c, sign * m, true)) {
                    plan.fits.push_back({c, sign * m});
                    fixed = true;
                    break;
                }
        if (!fixed && attempt(live.front().first, live.front().second * limit, true))
            plan.fits.push_back({live.front().first, live.front().second * limit});
    }
    plan.after = static_cast<int>(probs.size());
    return plan;
}
}  // namespace

FitPlan plan_fits(const core::Doc& d, const std::string& story, double limit, double step, int before,
                  const std::function<void(int, int)>& tick, int only) {
    if (only < 0) return plan_impl(d, story, limit, step, before, tick, {});
    return plan_impl(d, story, limit, step, before, tick, [only](const StoryFlow&) { return ParaSpan{only, only}; });
}

FitPlan plan_fits_near(const core::Doc& d, const std::string& story, double limit, ParaSpan edit, int hold, int frames_after,
                       double step, int before) {
    if (!edit.any()) return {};
    return plan_impl(d, story, limit, step, before, {}, [edit, frames_after](const StoryFlow& f) { return near_edit(f, edit, frames_after); },
                     hold);
}

ParaSpan edited_paras(const core::Story& a, const core::Story& b) {
    const auto same = [](const core::Para& x, const core::Para& y) {
        if (x == y) return true;   // (no copy on the way: a keystroke compares every paragraph)
        if (x.fit == y.fit && x.fit_state == y.fit_state) return false;
        core::Para u = x, v = y;   // a fit alone isn't an edit
        u.fit = v.fit = 0;
        u.fit_state = v.fit_state = core::FitState::None;
        return u == v;
    };
    const int na = static_cast<int>(a.paras.size()), nb = static_cast<int>(b.paras.size());
    int head = 0;
    while (head < na && head < nb && same(a.paras[static_cast<std::size_t>(head)], b.paras[static_cast<std::size_t>(head)])) ++head;
    if (head == na && head == nb) return {};
    int tail = 0;   // alike at the end, not reaching into the head
    while (tail < na - head && tail < nb - head &&
           same(a.paras[static_cast<std::size_t>(na - 1 - tail)], b.paras[static_cast<std::size_t>(nb - 1 - tail)]))
        ++tail;
    if (nb == 0) return {};
    const int lo = std::min(head, nb - 1);
    const int hi = std::max(lo, nb - 1 - tail);   // only deleted: the one now at its place
    return {lo, hi};
}

ParaSpan near_edit(const StoryFlow& f, ParaSpan edit, int frames_after) {
    if (!edit.any()) return {};
    int first = -1, last = -1;   // frames holding a line of the edit
    for (std::size_t i = 0; i < f.frames.size(); ++i)
        for (const auto& l : f.frames[i].lines)
            if (l.row < 0 && edit.has(l.para)) {
                if (first < 0) first = static_cast<int>(i);
                last = static_cast<int>(i);
                break;
            }
    if (first < 0) return {};
    last = std::min(static_cast<int>(f.frames.size()) - 1, last + std::max(0, frames_after));
    ParaSpan out;
    for (int i = first; i <= last; ++i)
        for (const auto& l : f.frames[static_cast<std::size_t>(i)].lines) {
            if (l.row >= 0 || l.para < 0) continue;
            if (out.lo < 0 || l.para < out.lo) out.lo = l.para;
            if (l.para > out.hi) out.hi = l.para;
        }
    return out;
}

bool apply_fits(core::DocJournal& j, core::Doc& d, const std::string& story, const std::vector<FitTry>& fits,
                const std::string& label) {
    const auto* st = d.as<core::Story>(story);
    if (!st || fits.empty()) return false;
    core::Story s = *st;
    bool any = false;
    for (const auto& f : fits) {
        if (f.para < 0 || f.para >= static_cast<int>(s.paras.size())) continue;
        auto& p = s.paras[static_cast<std::size_t>(f.para)];
        p.fit = f.fit;
        p.fit_state = core::FitState::Fitted;
        any = true;
    }
    if (!any) return false;
    return j.run(label, {story}, [&] { d.put(story, s); });
}

}  // namespace composix::layout
