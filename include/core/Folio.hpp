#pragma once
// core/Folio -- a Folio project (Scott's manuscript app, s370) read as a
// book: its manuscript -- groups (chapters), scenes, and each one's text --
// made the same in-memory book an ODT reads into (core::odt::Book), so
// layout::import_odt sets it: pages, a master with a folio, chapters on new
// pages, body frames, text reflow, the front matter's own section.
//
// A Folio project is a folder ("Name.folio"): project.json (the manuscript
// tree, title, author) and content/<id>.md -- each node's text, despite the
// name a run of <p> paragraphs with <span style=...> / <i> / <b> / <u> /
// <s> and data-folio-style="Body Text" / "Centered" (Folio's paragraph
// styles, by name). The story bible (characters, places, references), its
// gallery pictures, annotations and snapshots are Folio's, not the book's.
//
// The book: a title page (the project's title and author); each group a
// chapter -- "Chapter 1: The Hell You Say" set as "Chapter 1" (Heading 1)
// over "The Hell You Say" (Subtitle), the names running heads and EPUB
// export follow -- then its own words, then its scenes with a scene break
// between them; a group inside a group a Heading 2. Nodes marked "not in
// export" are left out. Folio's styles as paragraph styles of the same
// names; a scene's first paragraph (and one after a break) set flush.
#include "core/Odt.hpp"

#include <optional>
#include <string>

namespace composix::core::folio {

struct Info {
    int chapters = 0, scenes = 0, paragraphs = 0, words = 0;
    int empty_chapters = 0;    // a chapter with no words yet (its heading kept)
    int left_out = 0;          // nodes not in export
    std::string title, author;
};

// The project in `dir` (the .folio folder, or a folder holding one).
// nullopt with `err` when it isn't one.
std::optional<odt::Book> read(const std::string& dir, Info* info = nullptr, std::string* err = nullptr);

// One content file's paragraphs (its HTML-ish markup), each with Folio's
// style ("" none), its alignment from the markup (-1 none: 0 left 1 centre
// 2 right 3 justify), its words, and the italic / bold / underline /
// strike spans (bytes). For the reader and the selftest.
struct Para {
    std::string style;
    int         align = -1;
    std::string text;
    struct Span { int start = 0, end = 0; bool italic = false, bold = false, underline = false, strike = false; };
    std::vector<Span> spans;
    std::string family;        // a font-family the markup names ("" none)
    double      size = -1;     // its font-size (points; -1 none)
};
std::vector<Para> paragraphs(const std::string& markup);

}  // namespace composix::core::folio
