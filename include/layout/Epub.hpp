#pragma once
// s367 (REQUIREMENTS 6, "maybe EPUB"): the document as a reflowable EPUB 3.
//
// What a reader reflows is the TEXT, not the pages: the stories set on
// pages (not masters' -- running heads and folios mean nothing without
// pages), in reading order (the page of their first frame, then top to
// bottom, left to right); a generated contents list or index left out (the
// reader's own contents is the nav; an index's page numbers point nowhere).
// Each story is split into chapters where a chapter starts -- a paragraph
// in the running head's chapter style (s240), else one that starts a page
// -- one XHTML file a chapter. Paragraph and character styles become CSS
// classes (sizes in em of the book's body size, so the reader's own size
// governs); a paragraph's and the words' own settings ride inline. The
// headings (the chapter style h1, its subtitle h2, a contents list's
// levels h1 - h3) make the nav.
//
// s368: footnotes as EPUB 3 notes (a noteref, the note at the chapter's
// end), cross-references and links to anchors across the files (a
// reference's words as printed), tables as HTML tables (merged cells,
// header rows), pictures in reading order -- after the paragraph set just
// above them on their page, as wide as on the page -- and a cover.
//
// Not carried (CSS can't, or a page is needed): horizontal scale, baseline
// grid, columns, text wrap, drop caps (the letters stay, unenlarged).
#include "core/Doc.hpp"
#include "layout/Export.hpp"   // s368: ImageSource

#include <string>
#include <utility>
#include <vector>

namespace composix::layout {

struct EpubOptions {
    std::string title, author, language;   // "" = the document's (language "" -> "en")
    std::string identifier;                // "" = urn:uuid made from the title and author (the same each export)
    std::string modified;                  // dcterms:modified ("" = now, UTC)
    // s368: pictures -- read from their files (JPEG, PNG, GIF, SVG, WebP go
    // as they are); others (TIFF, PSD...) drawn by `images` and kept as PNG.
    std::string project_dir;
    ImageSource images;
    // The cover: an asset's id; "" = the first page's picture when it fills
    // most of the page; "none" = no cover.
    std::string cover;
    // s373: a picture file chosen at export (JPEG, PNG, GIF, SVG, WebP) --
    // the cover over `cover` ("" none). The report's cover reads kCoverFile.
    std::string cover_file;
    // s373: the font files of the families the book's styles use go in the
    // book (@font-face), so a reader sets it in them -- not a generic
    // (Serif / Sans / Monospace), not a font whose licence forbids it, not a
    // collection (.ttc) or a Type 1.
    bool embed_fonts = true;
};
inline constexpr const char* kCoverFile = "@cover-file";

struct EpubChapter {
    std::string file;    // "text/ch001.xhtml"
    std::string title;   // its heading's words ("" none)
    int         paras = 0;
};
struct EpubReport {
    std::vector<std::string> stories;    // in reading order
    std::vector<EpubChapter> chapters;
    int paragraphs = 0;
    int pictures = 0, notes_n = 0, tables = 0;   // s368
    std::string cover;                           // the cover's asset ("" none)
    std::vector<std::string> fonts;      // s373: the families carried in, by name
    std::size_t font_bytes = 0;          //   and their files' size
    std::vector<std::string> notes;      // what didn't come across, in words
};

// The stories an EPUB reads, in order.
std::vector<std::string> epub_reading_order(const core::Doc& d);
// The book's files (path in the zip, bytes), the mimetype first.
std::vector<std::pair<std::string, std::string>> epub_files(const core::Doc& d, const EpubOptions& o, EpubReport* report = nullptr);
// Written to `path` (a .epub). False and `err` when it can't be.
bool export_epub(const core::Doc& d, const std::string& path, const EpubOptions& o, EpubReport* report = nullptr,
                 std::string* err = nullptr);

}  // namespace composix::layout
