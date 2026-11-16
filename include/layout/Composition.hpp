#pragma once
// s357 (WK1, Scott): composition problems -- what a typesetter fixes by hand.
//   * an ORPHAN: a paragraph's first line alone at the foot of a column (the
//     rest goes on in the next);
//   * a WIDOW: a paragraph's last line alone at the head of a column;
//   * a RUNT: a paragraph's last line a single word.
// Found from a story's flow (what's set, as set): a column is a frame's
// (band, column). Tables' rows and paragraphs of one line are passed by.
#include "core/Doc.hpp"
#include "layout/Flow.hpp"

#include <functional>
#include <string>
#include <vector>

namespace composix::layout {

struct CompProblem {
    // s358: Fitted -- not a problem: a paragraph fitted to make one go,
    // shown (its lines in a frame) until accepted or rejected; `fit` how much.
    enum Kind { Widow, Orphan, Runt, Fitted } kind = Widow;
    std::string frame;   // where the line is set
    int         para = 0;
    core::Rect  box;     // the line, frame coordinates (Fitted: its lines there)
    double      fit = 0;
    bool operator==(const CompProblem&) const = default;
};

// The problems (and, with `fitted`, the fitted paragraphs).
std::vector<CompProblem> composition_problems(const core::Doc& d, const std::string& story, const StoryFlow& f, bool fitted = false);
const char* comp_kind_name(CompProblem::Kind k);   // "Widow", "Orphan", "Runt", "Fitted"

// s358 (WK1): the fits that make problems go -- each problem in turn, the
// paragraph itself and up to `before` paragraphs ahead of it tried tighter
// and looser (`step` at a time, to `limit` thousandths of an em), the
// smallest first; a fit kept when the story's problems come out fewer and
// it runs over no more than it did. Worked out on a copy (a worker's).
// Paragraphs with a fit state (fitted, accepted, rejected), tables and
// one-line paragraphs aren't tried. `tick`: problems done, of all.
struct FitTry {
    int    para = 0;
    double fit = 0;
    bool operator==(const FitTry&) const = default;
};
struct FitPlan {
    std::vector<FitTry> fits;
    int before = 0, after = 0;   // problems before and after
    int tries = 0;               // re-flows tried
};
// s359: `only` >= 0 -- that paragraph's problems only (Fit This Problem).
FitPlan plan_fits(const core::Doc& d, const std::string& story, double limit, double step = 2, int before = 3,
                  const std::function<void(int done, int total)>& tick = {}, int only = -1);
// The fits put in, one step (`label`, "Fit Composition Problems"): each
// paragraph's fit, Fitted. False: nothing to put in.
bool apply_fits(core::DocJournal& j, core::Doc& d, const std::string& story, const std::vector<FitTry>& fits,
                const std::string& label = "Fit Composition Problems");

// s362 (WK1, fitting as you work): a run of paragraphs, both ends in
// (lo < 0: none).
struct ParaSpan {
    int lo = -1, hi = -1;
    bool any() const { return lo >= 0 && hi >= lo; }
    bool has(int p) const { return any() && p >= lo && p <= hi; }
    bool operator==(const ParaSpan&) const = default;
};
// The paragraphs an edit changed: `before` and `after` the same story's two
// pictures; the span in AFTER's numbering (a paragraph deleted: the one now
// at its place). Empty when they're alike in words, styles and runs (a fit
// alone -- fit / fit_state -- is not an edit).
ParaSpan edited_paras(const core::Story& before, const core::Story& after);
// The paragraphs NEAR an edit: every one with a line in the frames from the
// first that holds a line of `edit` through `frames_after` frames past the
// last that does (the lines an edit pushes on land there). Paragraphs past
// the flow's end (overset) are left out. Empty: the edit isn't set.
ParaSpan near_edit(const StoryFlow& f, ParaSpan edit, int frames_after = 1);
// plan_fits for the problems near an edit only (Fit as you work): the
// story flowed on the copy, the span worked out from that flow. `hold`: the
// paragraph being typed in -- neither its problems tried nor it moved (its
// last line comes and goes as the words do).
FitPlan plan_fits_near(const core::Doc& d, const std::string& story, double limit, ParaSpan edit, int hold = -1,
                       int frames_after = 1, double step = 2, int before = 3);
// The label a fit made as you work goes in under (its own step, so Undo
// takes it out alone and the shell doesn't take it for an edit).
inline constexpr const char* kFitAsYouWorkLabel = "Fit as You Work";
// An edit wider than this many paragraphs (a style changed through a book, a
// chapter pasted) isn't fitted as you work -- Type > Fit Composition
// Problems is for that; as you work is for typing.
inline constexpr int kFitLiveMaxParas = 40;

}  // namespace composix::layout
