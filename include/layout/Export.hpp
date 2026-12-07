#pragma once
// layout::export_pdf -- the document as a PDF (s013).
//
// In the layout library (cairo + Pango, no GTK) so it is selftested headless.
// Every page at its own size (a foldout is a wide page), in page order, its
// masters' items under its own; text drawn by the SAME Pango layouts the
// canvas draws (layout::Flow), so the PDF breaks exactly as the screen does,
// with the fonts embedded (subset) by cairo; images at full resolution,
// cropped by their frames. Optionally the bleed, and crop marks outside it.
// Page labels are the folios ("iv", "7").
//
// The core never opens image files, and neither does this: the app hands an
// ImageSource that decodes one (gdk-pixbuf) -- the selftest hands a fake.
#include "core/Doc.hpp"
#include "layout/Flow.hpp"

#include <cairo.h>

#include <functional>
#include <string>
#include <map>
#include <set>
#include <vector>

namespace composix::layout {

enum class plate_standard { None, X1a, X4 };

struct PdfOptions {
    bool        bleed = true;    // extend the media by the document's bleed
    bool        marks = false;   // crop marks outside the bleed
    std::string title;           // the PDF's title ("" = the document's)
    bool        compress = true; // print writer: false leaves content streams readable (tests, debugging)
    // s016, print writer: the press's CMYK profile ("" = none: device CMYK,
    // RGB untouched); convert RGB images / colours to it; perceptual intent
    // (else relative colorimetric with black point compensation).
    std::string profile;
    bool        convert = false;
    bool        perceptual = false;
    // s017: PDF/X conformance (needs a profile). X-1a converts everything to
    // CMYK and flattens transparency; X-4 keeps RGB images ICC-tagged.
    plate_standard standard = plate_standard::None;
    // s054: just these pages (ids, document order; empty = all), and
    // bookmarks from the contents list.
    std::vector<std::string> only;
    bool bookmarks = true;
    // s082: the generated lists the outline comes from (ids; empty = the
    // first Contents list, as s054).
    std::vector<std::string> mark_lists;
    // s084: facing pages as one sheet each (a spread's written pages side by
    // side, tops aligned; bleed on the outer edges only, the trim around the
    // whole spread).
    bool spreads = false;
    // s102: how far along (0..1) and what it's doing, from the writer's
    // thread (the app exports on a worker, with a progress bar).
    std::function<void(double, const std::string&)> progress;
};

// s084: the PDF's sheets -- each one page, or (spreads) a spread's pages
// from `pages`, in order: each page's x on the sheet, the sheet's size
// (trim, no bleed), and its label ("ii\u2013iii").
struct Sheet {
    std::vector<std::string> pages;
    std::vector<double>      x;
    double                   w = 0, h = 0;
    std::string              label;
};
std::vector<Sheet> pdf_sheets(const core::Doc& d, const std::vector<std::string>& pages, bool spreads);
// Where a page went: its sheet (index) and x there; sheet -1 = not written.
struct SheetAt { int sheet = -1; double x = 0; };
SheetAt sheet_of(const std::vector<Sheet>& sheets, const std::string& page);

// s054: the reader's outline -- each paragraph in a contents list's styles
// (the first Contents list; its first style level 1, the next level 2 ...),
// where it lands: its page and how far down (points from the page's top).
// In reading order; overset or unplaced paragraphs are left out.
struct Bookmark {
    std::string title;
    int         level = 1;
    std::string page;
    double      y = 0;
    bool operator==(const Bookmark&) const = default;
};
std::vector<Bookmark> bookmarks(const core::Doc& d, FlowCache& flows);
// s082: from these lists (ids; empty or none still there = the first
// Contents list), in the document's list order. The first with entries gives the
// top level as above; each further list nests under one bookmark named for it
// (pointing where its first entry lands). `only`: just entries on these
// pages (empty = every page) -- so a group points at a page that's written.
std::vector<Bookmark> bookmarks(const core::Doc& d, FlowCache& flows, const std::vector<std::string>& lists,
                                const std::vector<std::string>& only = {});
// s082: the lists that can give bookmarks (they gather styles), in order.
std::vector<std::string> bookmark_lists(const core::Doc& d);
// s082: of those, the ones `picked` names -- or, when none, the default.
std::vector<std::string> bookmark_lists_used(const core::Doc& d, const std::vector<std::string>& picked);

// s083: the contents page's links. On the page a Contents list is placed
// on, each paragraph whose text before its first tab (trimmed) is the title
// of a heading the list gathers -- the k-th such entry to the k-th such
// heading -- is a box (its lines, on that page) going to where the heading
// lands. Paragraphs in the list's own heading styles are not entries.
struct PdfLink {
    std::string page;            // the entry's page
    core::Rect  box;             // on it, points from its top-left
    std::string to;              // the heading's page
    double      to_y = 0;        // ... how far down
    std::string uri;             // s303: set -- out of the document (to unused)
    bool operator==(const PdfLink&) const = default;
};
std::vector<PdfLink> contents_links(const core::Doc& d, FlowCache& flows);
// s123: each note's links -- its number in the text (a box round the mark)
// to where its note is set (foot or endnote), and the note's number back to
// the mark. Frames turned (rot) are left out.
std::vector<PdfLink> note_links(const core::Doc& d, FlowCache& flows);
// s131: each cross-reference's words (a box round them, on each line they
// take) to the place it points at -- the anchor's line; a note's, the note
// where it is set. Gone or not on a page: no link. Frames turned left out.
std::vector<PdfLink> xref_links(const core::Doc& d, FlowCache& flows);
// s137: a built index's page numbers -- each number (a range: its first
// page) a link to its page, at the entry's mark there. Only paragraphs
// that read as the marks make them now (a stale index: what still matches).
std::vector<PdfLink> index_links(const core::Doc& d, FlowCache& flows);
// s303: hyperlinks in text -- a box round each link's words on each line
// (frames turned left out): a web address out, "#id" to its anchor (s304;
// gone or not set: no link).
std::vector<PdfLink> hyperlink_links(const core::Doc& d, FlowCache& flows);
// s309: what the screen marks in a text frame's words -- a misspelled word
// (core::spell; nothing without a dictionary) and a hyperlink's words: a box
// round each on each line, frame coordinates (as selection_rects).
struct TextMark {
    enum Kind { Misspelled, Link } kind = Misspelled;
    core::Rect box;
    int para = 0, from = 0, to = 0;   // in the story (its words as drawn: a resolved story's)
    int row = -1, col = -1, cpara = -1;   // s340: in a table's cell (para: the table's; from / to in its paragraph cpara)
    bool operator==(const TextMark&) const = default;
};
std::vector<TextMark> text_marks(const core::Doc& d, FlowCache& flows, const std::string& frame, bool spelling = true, bool links = true);

// s134: the index as the marks make it -- one entry for each term (and
// each sub-entry under it), sorted as a reader looks them up (case folded,
// then as written), with the pages its marks land on: in page order, each
// once. A mark on no page (overset, a story not placed) counts its entry
// but adds no page.
struct IndexEntry {
    std::string term, sub;                 // sub "": the term's own line
    std::vector<std::string> pages;        // page ids
    std::vector<std::string> folios;       // ... as numbered
    std::string pages_text;                // s136: the folios, runs of 3+ joined ("1, 3\u20135")
    // s137: pages_text piece by piece -- each number or range, the page it
    // goes to (a range: its first) and how far down that page the entry's
    // first mark there is.
    struct Run { std::string text, page; double y = 0; bool operator==(const Run&) const = default; };
    std::vector<Run> runs;
    std::vector<std::string> see, also;    // s136: where else to look (sorted)
    int marks = 0;
    bool operator==(const IndexEntry&) const = default;
};
std::vector<IndexEntry> index_entries(const core::Doc& d, FlowCache& flows);

// s087: a generated list's entries -- each paragraph it gathers, in reading
// order: its text (tabs as spaces, trimmed) and the folio of the page it
// lands on. Overset / master paragraphs left out.
std::vector<core::doc::ListEntry> list_entries(const core::Doc& d, FlowCache& flows, const std::string& list);
// s087: Build the list (core::doc::build_list) with entries that hold once
// written -- worked out on a copy until the folios stop moving (a longer
// contents page can push the headings on), at most a few rounds. One step.
bool build_list(core::DocJournal& j, core::Doc& d, const std::string& list);
// s258: build_list's slow half, apart -- the settled entries of each list in
// `lists`, in order, each written into `scratch` before the next is settled
// (a contents page grown by one pushes the next list's pages on, as building
// them one by one does). `scratch` is the caller's own copy (records only, so
// it may be worked on a worker thread); `progress` (0..1, a line) as it goes.
// Then core::doc::build_list(j, d, l.list, l.entries) for each, in order,
// writes what building them one by one would have.
struct ListBuild {
    std::string                       list;
    std::vector<core::doc::ListEntry> entries;
};
using ListProgress = std::function<void(double fraction, const std::string& line)>;
std::vector<ListBuild> settle_lists(core::Doc& scratch, const std::vector<std::string>& lists, const ListProgress& progress = {});

// s089: the Contents lists whose written entries no longer say what the
// headings do -- a heading renamed, moved to another page, added or gone --
// or that were never built. (The words and page numbers; not the styles.)
// `why`: the first difference, in words ("Chapter Two: page 3 \u2192 4",
// "Not built yet"). Lists with neither a story nor a page are left out.
struct StaleList {
    std::string list, why;
    bool operator==(const StaleList&) const = default;
};
std::vector<StaleList> stale_lists(const core::Doc& d, FlowCache& flows);

// s086: what an export will give, in words, for the Export sheet -- worked
// out from the options as they stand (no file written). `print`: Plate (else
// the screen writer); `profile_name`: the output profile's ("" = none).
struct ExportSummary {
    int pages = 0, sheets = 0, bookmarks = 0, links = 0;
    int note_links = 0;   // s123
    int xref_links = 0;   // s131
    int hyperlinks = 0;   // s303
    int index_links = 0;  // s137
    std::string size;     // "16 pages \u2192 9 sheets \u00b7 6 \u00d7 9 in + 0.125 in bleed"
    std::string colour;   // "CMYK for FOGRA39 \u2014 RGB converted, perceptual"
    std::string nav;      // "5 bookmarks \u00b7 2 contents links"
};
ExportSummary export_summary(const core::Doc& d, FlowCache& flows, const PdfOptions& opt, bool print,
                             const std::string& profile_name);

struct PdfReport {
    int                      pages = 0;
    std::vector<std::string> warnings;   // overset text, missing / low-res images
};

// An asset's picture for print: a NEW cairo surface reference (the exporter
// destroys it), or nullptr when it can't be read. `want_w` / `want_h`: the
// placed size in points (a vector renders to suit; a raster ignores it).
using ImageSource = std::function<cairo_surface_t*(const core::Asset& a, double want_w, double want_h)>;
// s187: a CMYK picture's own separations, riding on its surface as mime
// data -- ink, 4 bytes a pixel (C M Y K, 0 none .. 255 full), the surface's
// w x h, rows packed. The print PDF embeds them as they are (DeviceCMYK)
// instead of the surface's RGB.
inline constexpr const char* kCmykMime = "application/x-composix-cmyk";
// s371: a placed PDF (Klimt's go-to format) comes as a cairo RECORDING
// surface -- its first page drawn by poppler, vectors and type kept -- whose
// extents are the page in points, carrying this mime data: the file's path.
// The plain PDF replays it as vectors; the print PDF carries the page itself
// (a plate form) -- except PDF/X-1a, and wherever pixels are needed, which
// take it as an image (as_image).
inline constexpr const char* kPdfMime = "application/x-composix-pdf";
// s371: a picture's size -- an image's pixels, a recording's extents (points).
bool picture_size(cairo_surface_t* s, double& w, double& h);
// s371: the picture as an IMAGE surface (a new reference): an image as it is;
// a recording drawn for `want_w` x `want_h` points at `ppi` (at most 8000 px a
// side). nullptr when it can't be had.
cairo_surface_t* as_image(cairo_surface_t* s, double want_w, double want_h, double ppi = 300);
// s371: the placed PDF's path, when this is one ("" otherwise).
std::string pdf_source(cairo_surface_t* s);

// s020: one page (or master) as the cairo writer draws it -- its masters'
// items, then its own: fills, text, images, strokes -- in its own points
// from (0, 0). Shared by the screen PDF and the page thumbnails.
// `placeholders` draws a soft plate where a picture can't be had (thumbs).
struct PageDraw {
    bool placeholders = false;
    // s193: draw up to and including this frame, then stop (the PDF/X-1a
    // flattener's "everything to here"); "" = all of it.
    std::string stop_after;
    // s375: this frame alone (its effects drawn) -- the print PDF's picture of it.
    std::string only;
};
void draw_page(cairo_t* cr, const core::Doc& d, const core::Doc::Id& page_or_master, FlowCache& flows,
               const ImageSource& images, std::set<std::string>* missing = nullptr, const PageDraw& how = {});
// s180: the eyedropper -- the colour at (x, y) on a page or master (its own
// points) as it prints: its masters' items and its own, drawn as draw_page
// draws them on paper white, averaged over a square `across` points wide
// (the canvas passes three screen pixels' worth, at most 1 pt). 0xRRGGBB.
std::uint32_t sample_page(const core::Doc& d, const core::Doc::Id& page_or_master, FlowCache& flows,
                          const ImageSource& images, double x, double y, double across);
// s163 (Scott): a style shown greeked -- ON ITS OWN (a few paragraphs set
// in it; a character style on some words of the body) and IN USE (a page of
// the document's styles mixed -- a heading, body, the style among them --
// its own paragraphs marked in the margin). A scratch document: the
// document's settings, styles and swatches, one page, one frame, a story of
// placeholder text. `in_use` picks which; w / h the page's size (points).
// s164: `over` -- styles as they'd be (changes waiting for Set), shown in their place.
using StyleOver = std::map<core::Doc::Id, core::Style>;
core::Doc style_specimen_doc(const core::Doc& d, const core::Doc::Id& style, bool in_use, double w, double h,
                             const StyleOver* over = nullptr);
// Both, side by side, fitted into W x H (cairo units): "On its own" and
// "In use", each on paper, labelled.
void draw_style_specimen(cairo_t* cr, const core::Doc& d, const core::Doc::Id& style, double W, double H,
                         const StyleOver* over = nullptr);

// s149 (Scott): a master as a mock-up, fitted into x, y, w, h (the paper's
// box, in `cr`'s units): its pages -- a facing master as its spread, left
// and right -- with the margins, the columns and gutters, the baseline grid
// and its guides drawn over its own items; running heads and page numbers
// filled in as on a page that uses it (a page made for the purpose when
// none does). mockup_size: its width and height in points (a spread: two
// pages wide).
void draw_master_mockup(cairo_t* cr, const core::Doc& d, const core::Doc::Id& master, FlowCache& flows,
                        const ImageSource& images, double x, double y, double w, double h);
struct MockupSize { double w = 0, h = 0; };
MockupSize mockup_size(const core::Doc& d, const core::Doc::Id& master);

// s020: everything that decides how a page LOOKS, to compare: its record,
// its masters', the frames on them and their assets, every style and swatch,
// and the text lines set in its text frames (with their words). Two equal
// keys draw the same page -- a thumbnail is redrawn only when its key moves.
struct PageKey {
    std::vector<std::pair<std::string, core::Record>> recs;
    std::vector<std::string>                          lines;
    bool operator==(const PageKey&) const = default;
};
PageKey page_key(const core::Doc& d, FlowCache& flows, const core::Doc::Id& page_or_master);

bool export_pdf(const core::Doc& d, const std::string& path, const PdfOptions& opt, const ImageSource& images,
                PdfReport* report = nullptr, std::string* err = nullptr);

// s015: the PRINT PDF, written by Plate (libs/plate) instead of cairo: the
// same pages, plus a TrimBox / BleedBox on every page, colour as the swatches
// say (process CMYK stays CMYK; RGB stays RGB; black text is 100 K; crop marks
// in registration), fonts subset by HarfBuzz. Spot colours go as their CMYK
// for now (separations: s016).
bool export_print_pdf(const core::Doc& d, const std::string& path, const PdfOptions& opt, const ImageSource& images,
                      PdfReport* report = nullptr, std::string* err = nullptr);

// s377 (Scott): pages as pictures -- PNG (its compression level, 0 - 9) or
// JPEG (its quality, 1 - 100), at a resolution, each page one file (several:
// "<base>-<folio>.<ext>"), the resolution written in it so it prints at size.
// `pages` empty = every page. Bleed: the page and its bleed. Transparent: a
// PNG's paper left clear. A side over 32000 px is lowered (and said).
struct ImageOptions {
    bool   jpeg = false;
    int    quality = 90;        // JPEG
    int    level = 6;           // PNG
    double ppi = 300;
    bool   bleed = false;
    bool   transparent = false; // PNG
    std::vector<std::string> pages;
    std::function<void(double, const std::string&)> progress;
};
struct ImageReport { std::vector<std::string> files; std::vector<std::string> notes; };
bool export_images(const core::Doc& d, const std::string& path, const ImageOptions& opt, const ImageSource& images,
                   ImageReport* report = nullptr, std::string* err = nullptr);
// The file each page goes to: `path` itself for one page; else its stem,
// "-" and the page's folio, then its extension.
std::vector<std::string> image_paths(const core::Doc& d, const std::string& path, const std::vector<std::string>& pages);

// What's worth a look after an export (shared by both writers).
void preflight(const core::Doc& d, const std::vector<std::string>& missing, int pages, PdfReport* report);

}  // namespace composix::layout
