#pragma once
// layout::Flow -- real text, flowed through threaded frames (s007).
//
// Its own library (composix_layout): Pango + cairo, NO gtk -- so the flow is
// measured and tested headless, like the core, and the canvas only draws it.
//
// The rules:
//   * Measured at 72 dpi with hinting OFF, so one point is one unit and line
//     breaks do not change with zoom (the canvas scales the drawing, never the
//     measurement).
//   * A story's paragraphs flow through its frames in thread order (the head
//     is the frame nobody points to; `next` from there).
//   * Paragraph by paragraph: each is laid out at the width of the frame it is
//     in; a paragraph that crosses into the next frame is re-broken at that
//     frame's width from where it left off.
//   * Each line advances by its style's leading; the baseline sits centred in
//     the leading.
//   * Text left over after the last frame is OVERSET.
//   * s012: a frame is filled column by column (each at its own width); a
//     BALANCED frame where the story ends gets the shortest column height
//     that still holds the rest, so its columns come out even.
//   * s018: frames with a text wrap push lines aside. Where a column meets
//     one, each line is set on its own at the width left free (both sides of
//     an Around frame, left to right; nothing beside a Jump frame); a band
//     with no room drops to below what covers it.
#include "core/Doc.hpp"

#include <cairo.h>
#include <pango/pango.h>

#include <cstdint>
#include <functional>
#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace composix::layout {

struct Line {
    int    para  = 0;    // paragraph index in the story
    int    start = 0;    // byte range in that paragraph's text
    int    end   = 0;
    double y     = 0;    // top of the line box, frame coordinates (points)
    double h     = 0;    // its leading (s010: the caret's height)
    int    col   = 0;    // s012: the column it is in
    double x     = 0;    // that column's left edge, frame coordinates
    // s018: a line set on its own (text wrap): its width, from x. 0 = the
    // column's, set with the rest of its paragraph in the column.
    double w     = 0;
    // s029: a drop cap's line -- its font size (0: an ordinary line) and
    // its baseline (frame coordinates: the Nth line's).
    double cap   = 0;
    double base  = 0;
    // s038: the line ends inside a word, at a hyphenation point: a hyphen
    // is drawn after it (not in the text). Always a line set on its own.
    bool   hyphen = false;
    // s166: a frame's text in BANDS -- columns, a paragraph spanning them,
    // columns again. `band` tells the bands apart (a column is (band, col));
    // `cw` the width the line was set in when it isn't its column's (a
    // spanning paragraph: all the columns), 0 = the column's.
    int    band = 0;
    double cw   = 0;
    // s315: a table's row (its paragraph a table): which row (-1 not one);
    // x, w the table's left and width, y, h the row's. A header row set again
    // at a column's top is its own row number too.
    int    row  = -1;
};
// s167: the stories whose flow waits on `story`'s notes at a page's foot
// (the other text frames on the pages of its narrow frames).
std::vector<std::string> foot_neighbours(const core::Doc& d, const std::string& story);
// s166: the width a line was set in -- its own (a spanning paragraph's), else its column's.
double line_width_of(const core::Frame& fr, const Line& l);

// s109: a footnote set at the foot of a column: the k-th note of paragraph
// `para`, its number, and its box (frame coordinates).
struct NotePlace {
    int    para = 0, k = 0, number = 0, col = 0;
    double x = 0, y = 0, w = 0, h = 0;
    // s117: a piece of the note -- its words [from, to) (to -1: to the end).
    // `cont`: run on from a column before (no number; a full-width rule).
    int    from = 0, to = -1;
    bool   cont = false;
    // s120: an endnote -- set in the text's column after the story's end, not
    // at the foot. k -1: the endnotes' title.
    bool   end = false;
};

// s117: a note running on -- the rest of paragraph `para`'s k-th note, from
// byte `from` of its words, still to be set (at the next column's foot).
struct NoteRun {
    int para = 0, k = 0, number = 0, from = 0;
    bool operator==(const NoteRun&) const = default;
};

struct FrameText {
    std::string       frame;
    std::vector<Line> lines;
    std::vector<NotePlace> notes;   // s109: in column order, top to bottom
    // s105: where the flow stood when it came to this frame -- the paragraph
    // and byte (from_p -1: the story ended before it) and the page of the
    // last frame that took lines. A re-flow starts at a frame from these.
    int               from_p = -1, from_b = 0;
    std::string       page_before;
    int               note_from = 0;   // s111: notes numbered on its page (section) before it, when numbering restarts
    std::vector<NoteRun> carry_in;     // s117: notes running on into this frame
    bool              ending_in = false;   // s120: ... as endnotes (the story's text ended before it)
    int               end_from_in = 0;     // s122: notes from this paragraph on not yet set as endnotes
    int               from_row = 0;        // s315: a table's row it came to (running on)
};

struct StoryFlow {
    std::vector<FrameText> frames;     // thread order
    bool                   overset = false;
    int                    lines   = 0;
    int                    filled  = 0;   // s105: frames set this time (the rest kept from the last flow)
    // s106: set only so far (a re-flow's budget ran out before the lines
    // resettled): frames from `tail_from` on are the last flow's, moved --
    // what was there, until the whole is worked out (FlowCache::complete).
    bool                   provisional = false;
    int                    tail_from   = -1;
};

// The story's frames in thread order.
std::vector<std::string> thread_frames(const core::Doc& d, const std::string& story);

StoryFlow flow_story(const core::Doc& d, const std::string& story);
// s102: the same, telling `tick` after each frame (done, of total).
using FlowTick = std::function<void(int done, int total)>;
StoryFlow flow_story(const core::Doc& d, const std::string& story, const FlowTick& tick);
// s105: the story re-flowed after an edit to its text: `old_flow` is the
// flow of `old_text` with everything else as now (frames, styles, pages).
// Frames up to the one where the first changed paragraph's predecessor
// starts are kept; from there it is set again until the flow comes to a
// frame just as it did before (past the changed paragraphs) -- the rest is
// the old flow, moved by the paragraphs added or taken away. The same
// lines a whole flow would give.
StoryFlow reflow_story(const core::Doc& d, const std::string& story, const core::Story& old_text,
                       const StoryFlow& old_flow, int budget = 0);
// s363: the same when only paragraph `para` can differ from `old_text`
// (as many paragraphs; a fit's try) -- the whole story isn't compared to
// find it.
StoryFlow reflow_para(const core::Doc& d, const std::string& story, const core::Story& old_text, const StoryFlow& old_flow,
                      int para);
// s106: `budget` > 0 -- set at most that many frames; if the lines haven't
// resettled by then the flow is provisional (see StoryFlow).
// s048: auto-size frames -- each (the last of its thread, one column)
// measured with room to spare and given the height its text needs (top
// fixed; at least 1 pt). What changes, for DocJournal::set_settle.
std::vector<core::DocJournal::Settled> fit_frames(const core::Doc& d);
// s255: text reflow -- `story` overset, its last frame a page's margin frame
// (on a document page, not threaded on): pages added after that page (its
// master), each a margin frame threaded on, until the text fits. One step,
// "Text reflow"; the pages added (0: nothing to do, or the frame isn't one).
int reflow_pages(core::DocJournal& j, core::Doc& d, const std::string& story);
// Whether `story`'s last frame is one reflow adds pages after.
bool reflows(const core::Doc& d, const std::string& story);
// s256: the pages reflow can take away -- from the thread's end back, each
// frame that holds no lines in `f` (the story's flow), a page's margin frame
// (text, unturned), the only frame on its page; never the thread's first.
std::vector<std::string> empty_reflow_pages(const core::Doc& d, const std::string& story, const StoryFlow& f);
// s256: those pages removed (the frame before threads on to nothing), one
// step "Text reflow"; the pages taken away (0: none).
int trim_reflow_pages(core::DocJournal& j, core::Doc& d, const std::string& story, const StoryFlow* flow = nullptr);
// s356: how many pages reflow_pages would add to `story` (worked out on a
// copy -- a worker's), and the adding of them, without a flow (one step).
int reflow_pages_needed(const core::Doc& d, const std::string& story);
int add_reflow_pages(core::DocJournal& j, core::Doc& d, const std::string& story, int count);
// s023: flow `text` (a version of the story's words -- markers filled in)
// through that story's thread.
StoryFlow flow_text(const core::Doc& d, const std::string& story, const core::Story& text);

// s023: a story as a page shows it -- its markers (page number, section
// name, next / previous page) filled in, and flowed. `on_page`: the page a
// MASTER's frame is being drawn on ("" -- the story sits in page frames:
// each marker takes the page its line is set on). `any` false: no
// markers; use the plain flow.
struct Resolved {
    bool        any = false;
    core::Story text;
    StoryFlow   flow;
    // s131: where each cross-reference's words are in `text`: paragraph, its
    // index in Para::refs, bytes [from, to).
    struct RefSpan { int para = 0, k = 0, from = 0, to = 0; };
    std::vector<RefSpan> refs;
};
// s240: running heads -- for each page, the words of the chapter's heading
// and subtitle in force there (the first on the page, else the last before).
struct RunningHeads { std::map<std::string, std::array<std::string, 2>> by_page; };
class FlowCache;
RunningHeads running_heads(const core::Doc& d, FlowCache& flows);
// s348: `plain` -- the story's own flow when the caller has it (else made
// here, and only when a marker needs to know its page); `before` -- an
// earlier resolve of it (text-only edits since): re-flowed from it, as a
// story's own flow is (s105), not whole.
Resolved resolve_story(const core::Doc& d, const std::string& story, const std::string& on_page, const RunningHeads* heads = nullptr,
                       const StoryFlow* plain = nullptr, const Resolved* before = nullptr);
// s128: what a cross-reference shows -- its anchor's page number, its
// paragraph's words, or both ("\u201cwords\u201d on page n"); "??" when the
// anchor is gone or not set. `flows`: stories' flows, made as needed.
std::string ref_value(const core::Doc& d, const core::XRef& r, std::map<std::string, StoryFlow>& flows);
// s130: the same, the flows from a cache (the canvas's hover).
class FlowCache;
std::string ref_value(const core::Doc& d, const core::XRef& r, FlowCache& flows);
// s130: where a reference points, in words for a tooltip -- "Points at
// “Chapter Two”, page 3", "Points at note 1, page 3", or that its place is gone.
std::string ref_where(const core::Doc& d, const core::XRef& r, FlowCache& flows, const std::string& from_story = {});   // (another story: its name too)
// s133: every cross-reference in the document, in story then reading order:
// where it is (its page's folio, "" not on a page), the words round it as
// set (\u2026 at a cut), what it shows, where it points (ref_where), and
// whether it is broken (its place gone, or "??" in what it shows).
struct XRefRow {
    std::string story;
    int para = 0, k = 0, byte = 0;
    std::string page, page_id, context, shows, where;
    bool broken = false;
};
std::vector<XRefRow> xref_list(const core::Doc& d, FlowCache& flows);
// s144: the sources a bibliography gathers, story by story in their order:
// each one's number (as a citation shows it), its words, how many citations
// name it and the pages they are on (folios, in book order, each once).
struct SourceRow {
    std::string story;
    int para = 0, number = 0, cites = 0;
    std::string words;
    std::vector<std::string> pages;
};
std::vector<SourceRow> source_list(const core::Doc& d, FlowCache& flows);
// The value a marker takes on `page` (k as core::marker_at). `frame`: the
// frame it sits in, for next / previous (its thread's neighbours).
std::string marker_value(const core::Doc& d, int k, const std::string& page, const std::string& frame);

// Draw what `flow` put in `frame`, with the frame's top-left at (ox, oy) in the
// cairo context's current user space (points). The caller sets the scale.
// `ink`: the text's grey (screen: near-black; print, s013: 0 = pure black).
// `text`: the words `flow` was made from when not the story's own (s023).
void draw_frame_text(cairo_t* cr, const core::Doc& d, const std::string& story, const StoryFlow& flow,
                     const std::string& frame, double ox, double oy, double ink = 0.08,
                     const core::Story* text = nullptr);
// s218: text on a path -- its line's baseline in the text box and how far
// below the path that baseline sits (the frame's alignment). ok: it has a line.
struct PathLine { double base = 0, shift = 0; bool ok = false; };
PathLine path_line(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame);
double line_ascent(PangoLayoutLine* l);
double line_descent(PangoLayoutLine* l);

// s015: the lines `flow` put in `frame`, exactly as drawn: the Pango line, its
// left and baseline (frame coordinates), the paragraph, and the byte in it
// where the line's layout starts (a run's layout byte + from = a byte in the
// paragraph). The print exporter sets these through Plate.
// s044: the paragraph rules `flow` puts in `frame` -- rectangles in frame
// coordinates, with their swatch ("" black) and tint. Drawn under the text.
struct RuleMark {
    core::Rect  r;
    std::string color;
    double      tint = 1;
};
std::vector<RuleMark> paragraph_rules(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                      const std::string& frame, const core::Story* text = nullptr);
// s055: a text frame's column rules -- one down the middle of each gutter,
// the text area's height less the rule's inset (frame coordinates).
// s168: `ft` -- what the flow set in it: a rule stops at a paragraph
// spanning the columns (Line.cw) and starts again under it.
std::vector<RuleMark> column_rules(const core::Frame& f, const FrameText* ft = nullptr);

// s059: hidden characters -- where the marks that steer the text sit on a
// frame's lines (frame coordinates): spaces, tabs, paragraph ends, a break
// typed before the next paragraph (its kind in `brk`), the story's end.
// For the canvas only: never printed or exported.
struct HiddenMark {
    enum class Kind { Space, Tab, Para, Break, End, Hyphen };   // s065: Hyphen -- a typed (discretionary) one
    Kind   kind = Kind::Para;
    double x0 = 0, x1 = 0;   // the character's span (a paragraph end: x0 only)
    double base = 0, h = 0;  // its line's baseline and leading
    int    brk = 0;          // Break: 1 column, 2 frame, 3 page, 4 right-hand page
    double edge = 0;         // s098: Break -- the column's right edge (frame coords), where its rule ends
};
// s098: a break's name, as the canvas labels it ("Page break").
const char* break_name(int brk);
std::vector<HiddenMark> hidden_marks(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                     const std::string& frame, const core::Story* text = nullptr);

// s364 (K3): a horizontally scaled character is a Pango shape carrying its
// glyphs: the item's font, its glyphs (natural widths, from the pen), the
// scale. True when `item` is one (screen drawing does it by the context's
// shape renderer; the print PDF and text on a path ask here).
struct HScaled {
    PangoFont*              font = nullptr;
    const PangoGlyphString* glyphs = nullptr;
    double                  sx = 1;
};
bool hscaled_item(const PangoItem* item, HScaled& out);
// Each scaled character of `line` (left at x, baseline at `baseline`,
// points): where its glyphs start (a raised run: raised) and its byte in the
// layout's text, in order.
struct HScaledAt {
    HScaled s;
    double  x = 0, baseline = 0;
    int     byte = 0;
};
std::vector<HScaledAt> hscaled_glyphs(PangoLayoutLine* line, double x, double baseline);

struct LineVisit {
    PangoLayoutLine* line = nullptr;
    double           x = 0, baseline = 0;
    int              para = 0, from = 0;   // s026: from -1 = a tab's leader (dots), not the paragraph's words; s045: -2 a list's marker
};
void visit_lines(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                 const std::function<void(const LineVisit&)>& f, const core::Story* text = nullptr);
// s315: a table's widths fitted to `avail` points (its own widths when they
// fit, else narrowed in proportion), and each row's height -- its cells'
// words set at their widths, insets round them, the row's least height.
struct TableGeo {
    std::vector<double> col_x, col_w;   // from the table's left
    std::vector<double> row_h;
    double width = 0;
    std::vector<bool> break_before;     // s319: [r] -- may it break before row r (no merge across)
};
TableGeo table_geo(const core::Doc& d, const core::Para& table_para, double avail);
// s315: what the table rows set in a frame draw, in frame coordinates, in
// order -- the cells' fills, their words line by line, the grid's lines. A
// Text piece's line lives for the call only.
struct TablePiece {
    enum Kind { Fill, Text, Rule } kind = Fill;
    core::Rect  r;                        // Fill: the cell; Rule: the line as a thin box
    std::string color;                    // a swatch id ("" black / none for a fill)
    double      tint = 1;
    PangoLayoutLine* line = nullptr;      // Text
    double      x = 0, baseline = 0;
    const core::Para* para = nullptr;     // Text: the cell's paragraph
    int         row = 0, col = 0, para_index = 0;
};
void visit_tables(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                  const std::function<void(const TablePiece&)>& f, const core::Story* text = nullptr);
// s320: what's at (x, y) in a frame (frame coordinates) when it's a table's:
// its paragraph, the cell (a merge's own cell), and -- within `tol` of one --
// the column edge (1..n-1 between columns, n its right; -1 none) a drag would move.
struct TableHit {
    int para = -1, row = -1, col = -1;
    int edge = -1;
    core::Rect cell;    // the cell, frame coordinates (a merge: all of it in this row's line)
    bool ok() const { return para >= 0; }
};
// s331: a row's bottom edge within `tol` of (x, y) in a frame (frame
// coordinates) -- the table's paragraph, the row whose height a drag sets
// (a merge's last row when the edge is a merge's foot), and that row's height
// as drawn and its top (frame). para -1: none.
struct RowEdge {
    int para = -1, row = -1;
    double height = 0, top = 0;
    bool ok() const { return para >= 0; }
};
RowEdge table_row_edge(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame, double x, double y,
                       double tol);
TableHit table_hit(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame, double x, double y,
                   double tol = 0);
// s261: a line's underlines and strikethroughs, for a writer that sets glyphs
// itself (the print PDF) -- Pango's renderer draws its own. Each run that has
// either: its byte offset in the layout, its left and right, and each
// stroke's top and thickness (points; the line's left at x, its baseline at
// `baseline`, y down; a raised run's strokes raised with it).
struct TextDeco {
    int    start = 0;
    double x0 = 0, x1 = 0;
    bool   under = false, strike = false;
    double under_y = 0, under_t = 0, strike_y = 0, strike_t = 0;
};
std::vector<TextDeco> text_decorations(PangoLayoutLine* line, double x, double baseline);

// ── editing geometry (s010) ─────────────────────────────────────────────────
// All in FRAME coordinates (points), from the same layouts the drawing uses,
// so the caret sits exactly where the glyphs are.
struct Caret {
    bool        ok = false;   // false: the place is overset (in no frame)
    std::string frame;
    double      x = 0, y = 0, h = 0;   // the caret: x, top, height
};
Caret caret_at(const core::Doc& d, const std::string& story, const StoryFlow& flow, core::TextPos p);
// s105: the same frame, top and height, without the x -- read off the flow's
// lines, no text laid out (the contents check asks it per heading).
Caret caret_line(const core::Doc& d, const std::string& story, const StoryFlow& flow, core::TextPos p);
// s119: the number paragraph p's k-th note was given where it's set (by
// page / section numbering, the flow's); 0: not set (overset, not placed).
int laid_note_number(const StoryFlow& flow, int p, int k);
// s114: the footnote set at (x, y) in a frame (frame coordinates, as
// hit_text); nullptr: none there.
const NotePlace* note_hit(const StoryFlow& flow, const std::string& frame, double x, double y);
// The place nearest (x, y) in a frame of the story (clamped to its lines).
core::TextPos hit_text(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                       const std::string& frame, double x, double y);
// Up / down one line (dir -1 / +1) through the whole thread, keeping to
// `goal_x` (the x the caret had when the run of up / downs began).
core::TextPos line_move(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                        core::TextPos p, int dir, double goal_x);
// The start / end of the line the place is on.
core::TextPos line_edge(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                        core::TextPos p, bool end);
// The selection [a, b) as rectangles in one frame.
std::vector<core::Rect> selection_rects(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                        const std::string& frame, core::TextPos a, core::TextPos b,
                                        const core::Story* text = nullptr);   // s131: text -- a resolved story's

// ── s329: a cell's words -- the caret, hits, line moves, a selection ─────────
// Frame coordinates in `frame` (the piece of the table set there; "" the
// first frame its row is in). Places are TextPos over the cell's paragraphs.
// From the cell layouts the drawing uses, so the caret sits on the glyphs.
struct CellRef {
    int para = -1, row = -1, col = -1;   // the table's paragraph, the cell (a merge's own)
};
Caret cell_caret(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                 const CellRef& c, core::TextPos p);
// The place in the cell nearest (x, y).
core::TextPos cell_hit(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                       const CellRef& c, double x, double y);
// A line up / down (dir -1 / +1) inside the cell at `goal_x`; {-1, -1} when
// that leaves the cell (above its first line / below its last).
core::TextPos cell_line_move(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                             const CellRef& c, core::TextPos p, int dir, double goal_x);
// The start / end of the line the place is on.
core::TextPos cell_line_edge(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                             const CellRef& c, core::TextPos p, bool end);
// [a, b) in the cell as rectangles.
std::vector<core::Rect> cell_selection_rects(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                             const std::string& frame, const CellRef& c, core::TextPos a, core::TextPos b);
// The frame the cell's row is set in first ("" none -- overset).
std::string cell_frame(const StoryFlow& flow, const CellRef& c);

// The installed font families (Pango / fontconfig), sorted, with the generic
// Serif / Sans / Monospace first. Read once.
const std::vector<std::string>& font_families();

// Flows, recomputed only when the document changes (Doc::revision()).
class FlowCache;
// s102: every story of `d` flowed into `cache`, `tick` told across all
// their frames (done, of total) -- a long book's layout with a progress bar.
void flow_all(const core::Doc& d, FlowCache& cache, const std::function<void(int done, int total)>& tick);

// s348: lines set one at a time (hyphenation, wraps, drop caps, no-break)
// laid out from a slice of the paragraph, not all its rest. Off only for the
// selftest's comparison (the same lines either way).
void set_line_slicing(bool on);
// s348: what a story's flow depends on outside its own text, as a key --
// its thread's frames (as records), what wraps each (wrap_rects), each
// frame's page / master: its record, baseline grid and the other frames on
// it, and its margins when any story there has footnotes (they decide a
// note's foot). Equal keys: the flow holds (styles and settings aside --
// any change to those lays out again).
struct StoryEnv {
    std::vector<std::pair<std::string, core::Record>> records;
    std::vector<double> numbers;
    bool known = false;
    bool operator==(const StoryEnv&) const = default;
};
StoryEnv story_env(const core::Doc& d, const std::string& story);

class FlowCache {
public:
    const StoryFlow& get(const core::Doc& d, const std::string& story);

    // s023: a story with its markers filled in for a page (see resolve_story).
    const Resolved& resolved(const core::Doc& d, const std::string& story, const std::string& on_page);

    // s102: a flow worked out elsewhere (a worker) for this revision of `d`.
    void put(const core::Doc& d, const std::string& story, StoryFlow f);
    // s102: flows made from a copy with the same records as `d` (loaded on a
    // worker, then copied in): keep them, now as `d`'s.
    void rebase(const core::Doc& d) { m_rev = d.revision(); }
    // s103: what it holds was laid out for this revision of `d`.
    bool fresh_for(const core::Doc& d) const { return m_rev == d.revision(); }
    // s358: counts flows handed in (put, complete) -- a layout that changed with
    // no new revision of the document (a worker's whole replacing a stand-in).
    // What's keyed on the revision (page pictures) keys on this too.
    std::uint64_t generation() const { return m_gen; }

    // s105: how the last get() was had -- for tests and the log.
    enum class How { Kept, Whole, Reflowed };
    How last_how() const { return m_how; }

    // s106: re-flows set at most `frames` frames (0: no limit, the default);
    // past that a flow is provisional until complete() hands in the whole.
    void set_reflow_budget(int frames) { m_budget = frames; }
    // The provisional flows, each with what the whole is worked out from:
    // the last whole flow of the story and the text it was made from.
    struct Unfinished {
        std::string story;
        StoryFlow   basis;
        core::Story basis_text;
        bool        whole = false;   // s356: no basis -- the story flowed whole (a stand-in shows meanwhile)
    };
    std::vector<Unfinished> unfinished() const;
    bool any_unfinished() const;
    // The whole flow of `story`, worked out (on a worker) for revision `rev`
    // of `d` from `text`. Taken as the flow when `d` is still at `rev`; else,
    // if only text changed since, as the basis the next re-flow starts from.
    void complete(const core::Doc& d, const std::string& story, std::uint64_t rev, StoryFlow flow, core::Story text);
    // Work out every provisional flow here and now (before anything that
    // must not read a stand-in: rebuilding a contents list, the export sheet).
    void finish_now(const core::Doc& d);
    // s356: a long story (more frames than the budget) whose surroundings
    // changed -- a master's margins, a style -- isn't flowed whole on the
    // spot: its last flow stands in, on the frames it still has, marked
    // provisional (whole) until complete() hands in the whole from a worker.
    // Off with no budget (the selftest's caches, the bench, a worker's own).

private:
    void check(const core::Doc& d);
    bool check_by_env(const core::Doc& d, const std::vector<core::Doc::Id>& ids);   // s348
    struct Entry {
        StoryFlow   flow;
        core::Story text;   // s105: what it was flowed from -- an edit re-flows from it
        // s106: a provisional flow's basis -- the last whole flow and its text.
        std::shared_ptr<const StoryFlow>   basis;
        std::shared_ptr<const core::Story> basis_text;
        StoryEnv env = {};   // s348: what it was flowed among (its frames, their wraps, grids, margins, pages)
        bool whole = false;  // s356: a stand-in for a whole flow (provisional, no basis)
    };
    std::map<std::string, Entry>     m_stale;      // s356: the last flow of each story whose surroundings changed -- a stand-in
    bool stand_in(const core::Doc& d, const std::string& story, Entry& e);
    std::uint64_t                    m_rev = ~0ull;
    std::map<std::string, Entry>     m_flows;
    std::map<std::string, Entry>     m_prev;       // s105: flows of stories edited since -- re-flowed from
    std::map<std::string, Resolved>  m_resolved;   // story "|" page
    std::map<std::string, Resolved>  m_resolved_prev;   // s348: resolves of before a text edit -- re-flowed from
    std::shared_ptr<RunningHeads>    m_heads;      // s240: worked out as a story needs them, per revision
    How                              m_how = How::Whole;
    int                              m_budget = 0;
    std::uint64_t                    m_gen = 0;   // s358
};

}  // namespace composix::layout
