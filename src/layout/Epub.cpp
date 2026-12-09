#include "layout/Epub.hpp"
#include "core/Zip.hpp"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>

// s367: the EPUB writer -- see Epub.hpp for what it carries and what not.

namespace composix::layout {

namespace {

std::string esc(const std::string& s) {   // text and attribute values
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        default:  o += c;
        }
    }
    return o;
}

std::string num(double v) {   // CSS numbers: 3 places, no trailing zeros
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    std::string s = b;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

std::string slug(const std::string& id) {   // a style id as a CSS class name
    std::string o;
    for (char c : id) o += std::isalnum(static_cast<unsigned char>(c)) ? c : '-';
    return o;
}

std::string hex(std::uint32_t rgb) {
    char b[8];
    std::snprintf(b, sizeof b, "#%06x", rgb & 0xffffff);
    return b;
}

std::string colour_of(const core::Doc& d, const std::string& swatch, double tint) {
    const auto* sw = d.as<core::Swatch>(swatch);
    if (!sw) return {};
    return hex(core::tint_rgb(core::doc::screen_rgb(*sw), tint));
}

const char* align_css(core::Align a) {
    switch (a) {
    case core::Align::Center:  return "center";
    case core::Align::Right:   return "right";
    case core::Align::Justify: return "justify";
    default:                   return "left";
    }
}

std::string family_css(const std::string& f) {
    std::string generic = "serif";
    std::string low = f;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (low.find("sans") != std::string::npos) generic = "sans-serif";
    else if (low.find("mono") != std::string::npos) generic = "monospace";
    if (f.empty() || low == generic) return generic;
    return "\"" + esc(f) + "\", " + generic;
}

// The character look's CSS (what differs from `base`), at `size` points.
void look_css(std::ostringstream& o, const core::CharLook& k, const core::CharLook& base) {
    if (k.tracking != base.tracking) o << "letter-spacing:" << num(k.tracking / 1000.0) << "em;";
    if (k.caps != base.caps) {
        o << (k.caps == 2 ? "font-variant:small-caps;" : "font-variant:normal;");
        o << (k.caps == 1 ? "text-transform:uppercase;" : "text-transform:none;");
    }
    if (k.position != base.position) {
        if (k.position == 1) o << "vertical-align:super;font-size:" << num(core::kScriptSize) << "em;";
        else if (k.position == 2) o << "vertical-align:sub;font-size:" << num(core::kScriptSize) << "em;";
        else o << "vertical-align:baseline;";
    }
    if (k.underline != base.underline || k.strike != base.strike) {
        std::string deco = k.underline ? "underline" : "";
        if (k.strike) deco += deco.empty() ? "line-through" : " line-through";
        o << "text-decoration:" << (deco.empty() ? "none" : deco) << ";";
    }
}

// s373: a family's font files for the book -- regular, bold, italic, bold
// italic, each only when fontconfig has that face of that very family (no
// stand-in, no regular passed off as bold). Skipped, with a note: a licence
// that forbids embedding, a collection (.ttc) or Type 1, a file over 12 MB.
struct FontFace {
    std::string path;
    bool        bold = false, italic = false;
};
bool generic_family(const std::string& f) {
    std::string low = f;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return low.empty() || low == "serif" || low == "sans" || low == "sans-serif" || low == "sans serif" || low == "monospace" ||
           low == "mono" || low == "cursive" || low == "fantasy" || low == "system-ui";
}
bool same_family(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}
std::vector<FontFace> font_faces(const std::string& family, std::vector<std::string>& notes) {
    std::vector<FontFace> out;
    if (!FcInit()) return out;
    FT_Library ft = nullptr;
    if (FT_Init_FreeType(&ft) != 0) return out;
    std::string why;   // why a face was passed over (the first reason)
    for (int k = 0; k < 4; ++k) {
        const bool bold = k & 1, italic = k & 2;
        FcPattern* pat = FcPatternCreate();
        FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
        FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
        FcPatternAddInteger(pat, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
        FcConfigSubstitute(nullptr, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult res = FcResultNoMatch;
        FcPattern* m = FcFontMatch(nullptr, pat, &res);
        FcPatternDestroy(pat);
        if (!m) continue;
        bool fam_ok = false;
        FcChar8* fv = nullptr;
        for (int i = 0; FcPatternGetString(m, FC_FAMILY, i, &fv) == FcResultMatch; ++i)
            if (same_family(reinterpret_cast<const char*>(fv), family)) fam_ok = true;
        int weight = FC_WEIGHT_REGULAR, slant = FC_SLANT_ROMAN, index = 0;
        FcPatternGetInteger(m, FC_WEIGHT, 0, &weight);
        FcPatternGetInteger(m, FC_SLANT, 0, &slant);
        FcPatternGetInteger(m, FC_INDEX, 0, &index);
        FcChar8* file = nullptr;
        std::string path;
        if (FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) path = reinterpret_cast<const char*>(file);
        FcPatternDestroy(m);
        const bool face_ok = (bold ? weight >= FC_WEIGHT_DEMIBOLD : weight < FC_WEIGHT_DEMIBOLD) &&
                             (italic ? slant != FC_SLANT_ROMAN : slant == FC_SLANT_ROMAN);
        if (!fam_ok || !face_ok || path.empty()) continue;   // no such face: the reader makes it
        std::string ext;
        if (const auto dot = path.rfind('.'); dot != std::string::npos) ext = path.substr(dot + 1);
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if ((ext != "ttf" && ext != "otf") || index != 0) {
            if (why.empty()) why = "its file is a " + (ext.empty() ? std::string("kind") : "." + ext) + " a reader can't take";
            continue;
        }
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec || size > 12u * 1024 * 1024) {
            if (why.empty()) why = ec ? "its file couldn't be read" : "its file is over 12 MB";
            continue;
        }
        FT_Face face = nullptr;
        if (FT_New_Face(ft, path.c_str(), 0, &face) != 0) {
            if (why.empty()) why = "its file couldn't be read";
            continue;
        }
        const FT_UShort fs = FT_Get_FSType_Flags(face);
        FT_Done_Face(face);
        if (fs & (FT_FSTYPE_RESTRICTED_LICENSE_EMBEDDING | FT_FSTYPE_BITMAP_EMBEDDING_ONLY)) {
            if (why.empty()) why = "its licence doesn't allow embedding";
            continue;
        }
        bool dup = false;
        for (const auto& f : out) dup = dup || (f.bold == bold && f.italic == italic);
        if (!dup) out.push_back({path, bold, italic});
    }
    FT_Done_FreeType(ft);
    if (out.empty()) notes.push_back("The font " + family + " isn't in the book" + (why.empty() ? " (not on this computer)" : " -- " + why) +
                                     "; a reader uses its own.");
    return out;
}

struct Book {
    const core::Doc&      d;
    const EpubOptions&    o;
    EpubReport&           rep;
    double                body = 11;   // the size most text is set in (points)
    std::string           chapter_style, sub_style;
    std::map<std::string, int> level;  // a style -> its heading level (1 - 3; a contents list's)
    std::set<std::string> used_para, used_char;
    std::set<std::string> used_fam;   // s378b: the words' own fonts
    std::string           title, author, lang;
    bool                  hscale_seen = false;
    bool                  drop_seen = false;   // s374
    // s368
    std::string           file;            // the chapter being written ("text/ch001.xhtml")
    std::string           notes_html;      // its notes, set at its end
    int                   note_n = 0;      // the last note's number
    std::map<std::string, std::string> anchor_file;   // an anchor's id -> the chapter it's in
    std::unique_ptr<FlowCache> flows;      // for a reference's words (made at the first)
};

// s368: an anchor's id as an XHTML id; a link to one, put right once every
// chapter is written (`@@A:id@@` -> "ch003.xhtml#a-id").
std::string anchor_id(const std::string& id) { return "a-" + slug(id); }
std::string anchor_href(const std::string& id) { return "@@A:" + id + "@@"; }

// Its heading level: 0 a paragraph.
int heading_of(const Book& b, const std::string& style) {
    if (style.empty()) return 0;
    if (const auto it = b.level.find(style); it != b.level.end()) return it->second;   // s374: a level of its own first
    if (style == b.chapter_style) return 1;
    return style == b.sub_style ? 2 : 0;
}

// A paragraph's words as XHTML: runs as spans (a character style's class,
// the words' own settings inline), links, marks dropped (a title / author
// field filled in).
// s379: a paragraph with no words -- empty, or only spaces / tabs / NBSPs
// (an ODT's blank line) -- goes out as <p><br/></p>, not <p> </p>: readers
// collapse a space-only paragraph to nothing and the blank line is lost.
bool blank_text(const std::string& t) {
    for (std::size_t i = 0; i < t.size();) {
        const auto c = static_cast<unsigned char>(t[i]);
        if (c == ' ' || c == '\t') { ++i; continue; }
        if (c == 0xC2 && i + 1 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0xA0) { i += 2; continue; }   // U+00A0
        if (i + 2 < t.size()) {
            const auto c1 = static_cast<unsigned char>(t[i + 1]), c2 = static_cast<unsigned char>(t[i + 2]);
            const bool sp = (c == 0xE2 && c1 == 0x80 && (c2 <= 0x8B || c2 == 0xAF)) ||   // U+2000..200B, U+202F
                            (c == 0xE2 && c1 == 0x81 && c2 == 0x9F) ||                    // U+205F
                            (c == 0xE3 && c1 == 0x80 && c2 == 0x80) ||                    // U+3000
                            (c == 0xEF && c1 == 0xBB && c2 == 0xBF);                      // U+FEFF
            if (sp) { i += 3; continue; }
        }
        return false;
    }
    return true;
}

std::string para_html(Book& b, const core::Para& p, const core::Style& ps, bool is_note = false) {
    const std::string& t = p.text;
    const int n = static_cast<int>(t.size());
    std::vector<int> cuts{0, n};
    for (const auto& r : p.runs) {
        cuts.push_back(std::clamp(r.start, 0, n));
        cuts.push_back(std::clamp(r.end, 0, n));
    }
    // s374: a drop cap -- its first letters (marks not counted) a span the
    // style's CSS floats, `drop_lines` tall.
    int drop_end = -1;
    if (!is_note && ps.drop_lines > 0 && ps.drop_chars > 0) {
        int got = 0, i = 0;
        while (i < n && got < ps.drop_chars) {
            const unsigned char c = static_cast<unsigned char>(t[static_cast<std::size_t>(i)]);
            if (c == 0xEE && i + 2 < n) { i += 3; continue; }
            if (c < 0x20) break;   // a tab / line break ends it
            i += c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            ++got;
        }
        if (got > 0) drop_end = std::min(i, n);
    }
    if (drop_end > 0) cuts.push_back(drop_end);
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    std::size_t drop_at = std::string::npos;   // where the drop cap's letters end in `out`
    const core::CharLook plook = core::char_look(ps);
    const double psize = ps.size > 0 ? ps.size : b.body;
    std::string out;
    std::size_t note_k = 0, ref_k = 0, anchor_k = 0;   // s368: the k-th of each mark in the paragraph
    const auto words = [&](int a, int e, bool in_link) {
        std::string s;
        for (int i = a; i < e;) {
            const unsigned char c = static_cast<unsigned char>(t[static_cast<std::size_t>(i)]);
            if (c == 0xEE && i + 2 < n) {   // U+E000..: the app's marks
                const std::string m = t.substr(static_cast<std::size_t>(i), 3);
                if (m == core::kMarkTitle) s += esc(b.title);
                else if (m == core::kMarkAuthor) s += esc(b.author);
                else if (m == core::kMarkNote && !is_note && note_k < p.notes.size()) {   // s368: a noteref; the note at the chapter's end
                    const auto& note = p.notes[note_k++];
                    const int nn = ++b.note_n;
                    ++b.rep.notes_n;
                    const std::string label = core::note_label(nn, b.d.settings().note_style);
                    const std::string id = "fn" + std::to_string(nn);
                    if (in_link) s += "<sup>" + esc(label) + "</sup>";
                    else s += "<a epub:type=\"noteref\" href=\"#" + id + "\" id=\"" + id + "r\"><sup>" + esc(label) + "</sup></a>";
                    core::Para np;
                    np.style = p.style;
                    np.text = note.text;
                    np.runs = note.runs;
                    b.notes_html += "<aside epub:type=\"footnote\" id=\"" + id + "\" class=\"note\"><p><a href=\"#" + id + "r\">" + esc(label) +
                                    "</a> " + para_html(b, np, ps, true) + "</p></aside>\n";
                } else if (m == core::kMarkRef && ref_k < p.refs.size()) {   // s368: a cross-reference -- its words as printed, a link
                    const auto& r = p.refs[ref_k++];
                    if (!b.flows) b.flows = std::make_unique<FlowCache>();
                    const std::string w = esc(ref_value(b.d, r, *b.flows));
                    s += in_link || r.target.empty() ? w : "<a href=\"" + anchor_href(r.target) + "\">" + w + "</a>";
                } else if (m == core::kMarkAnchor && anchor_k < p.anchors.size()) {   // s368: a place references point at
                    const auto& id = p.anchors[anchor_k++];
                    b.anchor_file[id] = b.file;
                    s += "<span id=\"" + anchor_id(id) + "\"></span>";
                }
                i += 3;
                continue;
            }
            if (c == '\t') { s += ' '; ++i; continue; }
            if (c == '\n' || c == '\r') { s += "<br/>"; ++i; continue; }
            if (c < 0x20) { ++i; continue; }   // other controls: not XML
            s += esc(std::string(1, static_cast<char>(c)));
            ++i;
        }
        return s;
    };
    for (std::size_t k = 0; k + 1 < cuts.size(); ++k) {
        const int a = cuts[k], e = cuts[k + 1];
        if (a == drop_end) drop_at = out.size();
        if (a >= e) continue;
        const core::Run* run = nullptr;
        for (const auto& r : p.runs)
            if (r.start <= a && a < r.end) run = &r;
        const bool linked = run && !run->local.link.empty();
        const std::string w = words(a, e, linked);
        if (!run || (run->style.empty() && run->local.empty())) { out += w; continue; }
        const auto* cs = b.d.as<core::Style>(run->style);
        if (cs && cs->kind != core::StyleKind::Character) cs = nullptr;
        if (cs) b.used_char.insert(run->style);
        const auto& l = run->local;
        std::ostringstream st;
        if (l.bold >= 0) st << "font-weight:" << (l.bold ? "bold" : "normal") << ";";
        if (l.italic >= 0) st << "font-style:" << (l.italic ? "italic" : "normal") << ";";
        if (!l.family.empty()) {   // s378b
            std::string fc = family_css(l.family);
            std::replace(fc.begin(), fc.end(), '"', '\'');   // inside style="..."
            st << "font-family:" << fc << ";";
            if (!generic_family(l.family)) b.used_fam.insert(l.family);
        }
        if (l.size > 0) st << "font-size:" << num(l.size / psize) << "em;";
        if (const auto c = colour_of(b.d, l.color, 1); !c.empty()) st << "color:" << c << ";";
        const auto look = core::char_look(ps, cs, &l);
        core::CharLook under = core::char_look(ps, cs);
        look_css(st, look, under);
        if (look.hscale != 100) b.hscale_seen = true;
        std::string inner = w;
        if (!l.link.empty())   // s368: "#id" -- an anchor in the book
            inner = "<a href=\"" + (l.link[0] == '#' ? anchor_href(l.link.substr(1)) : esc(l.link)) + "\">" + inner + "</a>";
        const std::string css = st.str();
        if (!cs && css.empty()) { out += inner; continue; }
        out += "<span";
        if (cs) out += " class=\"c-" + slug(run->style) + "\"";
        if (!css.empty()) out += " style=\"" + css + "\"";
        out += ">" + inner + "</span>";
    }
    (void)plook;
    if (drop_end == n) drop_at = out.size();   // (the whole paragraph its drop cap)
    if (drop_at != std::string::npos && drop_at > 0) {
        out = "<span class=\"dropcap\">" + out.substr(0, drop_at) + "</span>" + out.substr(drop_at);
        b.drop_seen = true;
    }
    return out;
}

// A paragraph's own settings (over its style's), inline.
std::string para_local_css(const core::Para& p, double size) {
    const auto& o = p.over;
    std::ostringstream st;
    if (o.align) st << "text-align:" << align_css(*o.align) << ";";
    if (o.left_indent) st << "margin-left:" << num(*o.left_indent / size) << "em;";
    if (o.right_indent) st << "margin-right:" << num(*o.right_indent / size) << "em;";
    if (o.first_indent) st << "text-indent:" << num(*o.first_indent / size) << "em;";
    if (o.space_before) st << "margin-top:" << num(*o.space_before / size) << "em;";
    if (o.space_after) st << "margin-bottom:" << num(*o.space_after / size) << "em;";
    if (o.leading && *o.leading > 0) st << "line-height:" << num(std::max(1.0, *o.leading / size)) << ";";   // s378
    return st.str();
}

std::string style_css(const Book& b, const std::string& id, const core::Style& s, bool para) {
    std::ostringstream o;
    const double size = s.size > 0 ? s.size : b.body;
    if (para) {
        o << "font-family:" << family_css(s.family) << ";";
        o << "font-size:" << num(size / b.body) << "em;";
        if (s.leading > 0) o << "line-height:" << num(std::max(1.0, s.leading / size)) << ";";   // (a reader's lines never overlap)
        o << "font-weight:" << (s.bold ? "bold" : "normal") << ";font-style:" << (s.italic ? "italic" : "normal") << ";";
        o << "text-align:" << align_css(s.align) << ";";
        o << "margin:" << num(s.space_before / size) << "em " << num(s.right_indent / size) << "em " << num(s.space_after / size) << "em "
          << num(s.left_indent / size) << "em;";
        o << "text-indent:" << num(s.first_indent / size) << "em;";
        if (s.hyphenate) o << "-epub-hyphens:auto;hyphens:auto;";
        if (const auto c = colour_of(b.d, s.color, s.color_tint); !c.empty() && c != "#000000") o << "color:" << c << ";";
        look_css(o, core::char_look(s), core::CharLook{});
    } else {   // a character style: only what it sets
        if (!s.family.empty() && s.family != "Serif") o << "font-family:" << family_css(s.family) << ";";
        if (s.size > 0) o << "font-size:" << num(s.size / b.body) << "rem;";
        if (s.bold) o << "font-weight:bold;";
        if (s.italic) o << "font-style:italic;";
        if (const auto c = colour_of(b.d, s.color, s.color_tint); !c.empty()) o << "color:" << c << ";";
        core::Style none;
        none.tracking = 0;
        look_css(o, core::char_look(none, &s), core::char_look(none));
    }
    (void)id;
    return o.str();
}

// s368: a table as HTML -- header rows in a thead, merged cells spanned, a
// cell's fill; its paragraphs in their styles.
std::string table_html(Book& b, const core::Table& t, const std::string& para_style) {
    const std::size_t rows = t.rows.size();
    std::size_t cols = 0;
    for (const auto& r : t.rows) cols = std::max(cols, r.cells.size());
    std::vector<std::vector<char>> covered(rows, std::vector<char>(cols, 0));
    std::string h = "<table class=\"tbl\">\n";
    for (std::size_t r = 0; r < rows; ++r) {
        const bool head = static_cast<int>(r) < t.header_rows;
        if (r == 0 && head) h += "<thead>\n";
        if (static_cast<int>(r) == t.header_rows) h += (t.header_rows > 0 ? "</thead>\n" : std::string()) + "<tbody>\n";
        h += "<tr>";
        for (std::size_t c = 0; c < t.rows[r].cells.size(); ++c) {
            if (covered[r][c]) continue;
            const auto& cell = t.rows[r].cells[c];
            const int cs = std::max(1, cell.span_cols), rs = std::max(1, cell.span_rows);
            for (std::size_t rr = r; rr < std::min(rows, r + static_cast<std::size_t>(rs)); ++rr)
                for (std::size_t cc = c; cc < std::min(cols, c + static_cast<std::size_t>(cs)); ++cc) covered[rr][cc] = 1;
            const char* tag = head ? "th" : "td";
            h += std::string("<") + tag;
            if (cs > 1) h += " colspan=\"" + std::to_string(cs) + "\"";
            if (rs > 1) h += " rowspan=\"" + std::to_string(rs) + "\"";
            std::string fill = colour_of(b.d, cell.fill, cell.fill_tint);
            if (fill.empty() && head) fill = colour_of(b.d, t.header_fill, t.header_tint);
            if (!fill.empty()) h += " style=\"background-color:" + fill + ";\"";
            h += ">";
            for (const auto& cp : cell.paras) {
                const std::string sty = !cp.style.empty() ? cp.style : !t.cell_style.empty() ? t.cell_style : para_style;
                core::Para q = cp;
                q.style = sty;
                b.used_para.insert(sty);
                const core::Style qs = core::doc::para_style(b.d, q);
                std::string inner = para_html(b, q, qs);
                if (blank_text(q.text)) inner.clear();   // s379
                h += "<p class=\"p-" + slug(sty) + "\">" + (inner.empty() ? "<br/>" : inner) + "</p>";
            }
            h += std::string("</") + tag + ">";
        }
        h += "</tr>\n";
    }
    if (rows > 0) h += static_cast<int>(rows) <= t.header_rows ? "</thead>\n" : "</tbody>\n";
    h += "</table>\n";
    ++b.rep.tables;
    return h;
}

std::string xhtml_head(const Book& b, const std::string& title, const std::string& css_path) {
    return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<!DOCTYPE html>\n"
           "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\" lang=\"" + b.lang + "\" xml:lang=\"" + b.lang +
           "\">\n<head>\n<meta charset=\"utf-8\"/>\n<title>" + esc(title) + "</title>\n<link rel=\"stylesheet\" type=\"text/css\" href=\"" + css_path +
           "\"/>\n</head>\n";
}

std::string uuid_of(const std::string& seed) {   // a name-based urn:uuid (FNV-1a, 128 bits from two seeds)
    std::uint64_t h1 = 1469598103934665603ull, h2 = 1099511628211ull ^ 0x9e3779b97f4a7c15ull;
    for (unsigned char c : seed) {
        h1 = (h1 ^ c) * 1099511628211ull;
        h2 = (h2 ^ c) * 0x100000001b3ull + 0x7f4a7c15;
    }
    char b[40];
    std::snprintf(b, sizeof b, "%08x-%04x-5%03x-%04x-%012llx", static_cast<unsigned>(h1 >> 32), static_cast<unsigned>((h1 >> 16) & 0xffff),
                  static_cast<unsigned>(h1 & 0xfff), static_cast<unsigned>(0x8000 | ((h2 >> 48) & 0x3fff)),
                  static_cast<unsigned long long>(h2 & 0xffffffffffffull));
    return std::string("urn:uuid:") + b;
}

std::string now_utc() {
    const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
    gmtime_r(&t, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return b;
}

}  // namespace

std::vector<std::string> epub_reading_order(const core::Doc& d) {
    std::set<std::string> skip;   // a contents list's / an index's story: the reader's nav stands for one; page numbers point nowhere
    for (const auto& id : d.ids_of<core::GenList>())
        if (const auto* g = d.as<core::GenList>(id); g && g->kind != core::ListKind::Bibliography && !g->story.empty()) skip.insert(g->story);
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const auto& pg : d.pages()) {
        std::vector<const core::Frame*> fs;
        std::vector<std::string> ids;
        for (const auto& fid : d.frames_on(pg))
            if (const auto* f = d.as<core::Frame>(fid); f && f->kind == core::FrameKind::Text && !f->story.empty()) fs.push_back(f);
        std::stable_sort(fs.begin(), fs.end(), [](const core::Frame* a, const core::Frame* b) {
            if (std::abs(a->y - b->y) > 1) return a->y < b->y;
            return a->x < b->x;
        });
        for (const auto* f : fs)
            if (!skip.count(f->story) && d.as<core::Story>(f->story) && seen.insert(f->story).second) out.push_back(f->story);
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> epub_files(const core::Doc& d, const EpubOptions& o, EpubReport* report) {
    EpubReport local;
    EpubReport& rep = report ? *report : local;
    rep = {};
    Book b{d, o, rep};
    const auto& st = d.settings();
    b.title = !o.title.empty() ? o.title : st.title;
    b.author = !o.author.empty() ? o.author : st.author;
    b.lang = !o.language.empty() ? o.language : st.language.empty() ? "en" : st.language;
    std::replace(b.lang.begin(), b.lang.end(), '_', '-');   // en_US -> en-US (BCP 47)
    b.chapter_style = core::running_style(d, 0);
    b.sub_style = core::running_style(d, 1);
    for (const auto& id : d.ids_of<core::GenList>())   // a contents list's levels: h1 - h3
        if (const auto* g = d.as<core::GenList>(id); g && g->kind == core::ListKind::Contents)
            for (std::size_t k = 0; k < g->from_styles.size() && k < 3; ++k)
                if (!b.level.count(g->from_styles[k])) b.level[g->from_styles[k]] = static_cast<int>(k) + 1;
    // s374: a style's own contents level (an ODT's outline level, or set in
    // the style) -- "Chapter Title", "Part"...
    bool any_level = false;
    for (const auto& id : d.ids_of<core::Style>())
        if (const auto* s = d.as<core::Style>(id); s && s->kind == core::StyleKind::Paragraph && s->contents > 0) {
            any_level = true;
            if (!b.level.count(id)) b.level[id] = std::clamp(s->contents, 1, 3);
        }
    // s373: else Heading 1 - 3 are contents levels 1 - 3 (a Subtitle style
    // in the running slot no longer hides Heading 2 from the reader's nav).
    if (!any_level)
        for (const auto& id : d.ids_of<core::Style>())
            if (const auto* s = d.as<core::Style>(id); s && s->kind == core::StyleKind::Paragraph)
                for (int n = 1; n <= 3; ++n)
                    if (s->name == "Heading " + std::to_string(n) && !b.level.count(id)) b.level[id] = n;
    if (const auto cl = b.level.find(b.chapter_style); b.chapter_style.empty() || (any_level && (cl == b.level.end() || cl->second != 1))) {   // s374: no Heading 1: the level-1 style splits the chapters
        double best = 1e18;
        for (const auto& [id, lv] : b.level)
            if (const auto* s = d.as<core::Style>(id); lv == 1 && s && s->pos < best) { best = s->pos; b.chapter_style = id; }
    }
    rep.stories = epub_reading_order(d);
    // The body size: the size the most words are set in.
    {
        std::map<double, std::size_t> by;
        for (const auto& sid : rep.stories)
            for (const auto& p : d.as<core::Story>(sid)->paras) by[core::doc::para_style(d, p).size] += p.text.size();
        std::size_t best = 0;
        for (const auto& [sz, w] : by)
            if (w > best && sz > 0) { best = w; b.body = sz; }
    }
    // s368: pictures -- each after the paragraph set just above it on its page
    // (before the first on its page when none is; else after the last before).
    std::vector<std::pair<std::string, std::string>> pics;   // their files (path, bytes)
    std::string pic_manifest;
    std::map<std::string, std::string> pic_href;   // asset -> "images/img001.jpg" ("" can't be read)
    const auto picture = [&](const std::string& aid) -> std::string {
        if (const auto it = pic_href.find(aid); it != pic_href.end()) return it->second;
        std::string& href = pic_href[aid];
        const bool from_file = aid == kCoverFile;   // s373: a cover picked from disk at export
        const auto* a = d.as<core::Asset>(aid);
        if (!a && !from_file) return {};
        const std::string path = from_file ? o.cover_file : core::resolve_asset(*a, o.project_dir);
        const std::string pname = from_file ? std::filesystem::path(path).filename().string() : a->name;
        std::string ext;
        if (const auto dot = path.rfind('.'); dot != std::string::npos) ext = path.substr(dot + 1);
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        static const std::map<std::string, std::string> media{{"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"png", "image/png"},
                                                              {"gif", "image/gif"}, {"svg", "image/svg+xml"}, {"webp", "image/webp"}};
        std::string bytes, mt;
        if (const auto m = media.find(ext); m != media.end() && !path.empty()) {
            std::ifstream f(path, std::ios::binary);
            if (f) { std::stringstream ss; ss << f.rdbuf(); bytes = ss.str(); mt = m->second; ext = ext == "jpeg" ? "jpg" : ext; }
        }
        if (bytes.empty() && a && o.images) {   // a TIFF, a PSD...: drawn, kept as PNG
            const double w = a->px_w > 0 ? a->px_w : 1200, hh = a->px_h > 0 ? a->px_h : 1200;
            if (cairo_surface_t* s0 = o.images(*a, w, hh)) {
                cairo_surface_t* s = as_image(s0, w, hh, 150);   // s371: a placed PDF drawn as pixels here
                cairo_surface_destroy(s0);
                if (!s) s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
                cairo_surface_write_to_png_stream(s, [](void* c, const unsigned char* data, unsigned int len) {
                    static_cast<std::string*>(c)->append(reinterpret_cast<const char*>(data), len);
                    return CAIRO_STATUS_SUCCESS;
                }, &bytes);
                cairo_surface_destroy(s);
                mt = "image/png";
                ext = "png";
            }
        }
        if (bytes.empty()) { rep.notes.push_back("A picture couldn't be read: " + pname + "."); return {}; }
        char nb[8];
        std::snprintf(nb, sizeof nb, "%03u", static_cast<unsigned>((pics.size() + 1) % 1000000));
        href = std::string("images/img") + nb + "." + ext;
        pics.push_back({"OEBPS/" + href, std::move(bytes)});
        const bool cover = aid == rep.cover;
        pic_manifest += std::string("<item id=\"img") + nb + "\" href=\"" + href + "\" media-type=\"" + mt + "\"" +
                        (cover ? " properties=\"cover-image\"" : "") + "/>\n";
        return href;
    };
    {   // the cover: chosen, or the first page's picture filling most of it
        const auto pages = d.pages();
        if (o.cover == "none") {}
        else if (!o.cover_file.empty()) rep.cover = kCoverFile;
        else if (!o.cover.empty() && d.as<core::Asset>(o.cover)) rep.cover = o.cover;
        else if (!pages.empty())
            if (const auto* pg = d.as<core::Page>(pages.front())) {
                double best = 0;
                for (const auto& fid : d.frames_on(pages.front()))
                    if (const auto* f = d.as<core::Frame>(fid); f && f->kind == core::FrameKind::Image && d.as<core::Asset>(f->asset) && f->w * f->h > best) {
                        best = f->w * f->h;
                        if (best >= 0.5 * pg->w * pg->h) rep.cover = f->asset;
                    }
            }
        if (!rep.cover.empty() && picture(rep.cover).empty()) rep.cover.clear();
    }
    std::map<std::pair<std::string, int>, std::string> fig_after, fig_before;   // (story, para) -> figures
    {
        if (!b.flows) b.flows = std::make_unique<FlowCache>();
        struct LineAt { double y; std::string story; int para; };
        std::map<std::string, std::vector<LineAt>> on_page;   // page -> its lines (page coordinates)
        for (const auto& sid : rep.stories) {
            const auto& fl = b.flows->get(d, sid);
            for (const auto& ft : fl.frames) {
                const auto* f = d.as<core::Frame>(ft.frame);
                if (!f || !d.as<core::Page>(f->owner)) continue;
                for (const auto& l : ft.lines)
                    if (l.para >= 0) on_page[f->owner].push_back({f->y + l.y, sid, l.para});
            }
        }
        std::pair<std::string, int> last{rep.stories.empty() ? std::string() : rep.stories.front(), -1};   // -1: before its first
        for (const auto& pg : d.pages()) {
            auto& lines = on_page[pg];
            std::stable_sort(lines.begin(), lines.end(), [](const LineAt& a, const LineAt& c) { return a.y < c.y; });
            std::vector<const core::Frame*> imgs;
            for (const auto& fid : d.frames_on(pg))
                if (const auto* f = d.as<core::Frame>(fid); f && f->kind == core::FrameKind::Image && d.as<core::Asset>(f->asset)) imgs.push_back(f);
            std::stable_sort(imgs.begin(), imgs.end(), [](const core::Frame* a, const core::Frame* c) { return a->y < c->y; });
            const auto* page = d.as<core::Page>(pg);
            const double text_w = std::max(1.0, core::margin_rect(d, pg).w);
            for (const auto* f : imgs) {
                if (f->asset == rep.cover && pg == d.pages().front()) continue;   // the cover isn't set again
                const std::string href = picture(f->asset);
                if (href.empty() || last.first.empty()) continue;
                const double pct = std::clamp(f->w / text_w * 100, 10.0, 100.0);
                const auto* a = d.as<core::Asset>(f->asset);
                const std::string fig = "<figure class=\"pic\"><img src=\"../" + href + "\" alt=\"" + esc(a->name) + "\" style=\"width:" + num(pct) +
                                        "%;\"/></figure>\n";
                ++rep.pictures;
                const double yc = f->y + f->h / 2;
                const LineAt* above = nullptr;
                for (const auto& l : lines) if (l.y <= yc) above = &l;
                if (above) fig_after[{above->story, above->para}] += fig;
                else if (!lines.empty()) fig_before[{lines.front().story, lines.front().para}] += fig;
                else if (last.second >= 0) fig_after[last] += fig;
                else fig_before[{last.first, 0}] += fig;
                (void)page;
            }
            if (!lines.empty()) {   // the last paragraph set by this page's end
                for (const auto& l : lines) {
                    const auto si = std::find(rep.stories.begin(), rep.stories.end(), l.story) - rep.stories.begin();
                    const auto li = std::find(rep.stories.begin(), rep.stories.end(), last.first) - rep.stories.begin();
                    if (si > li || (si == li && l.para > last.second)) last = {l.story, l.para};
                }
            }
        }
    }
    // Chapters: a story's paragraphs, cut where a chapter starts.
    int h1_at = -2;   // s373: the paragraph count at the last chapter heading (its subtitle joins its entry)
    struct Chap { std::string title; std::string body; int paras = 0; std::vector<std::pair<int, std::string>> heads; };   // heads: (level, "#id\ttitle")
    const auto file_of = [](std::size_t k) {   // the k-th chapter's file (from 0)
        char nb[8];
        std::snprintf(nb, sizeof nb, "%03u", static_cast<unsigned>((k + 1) % 1000000));
        return std::string("text/ch") + nb + ".xhtml";
    };
    const bool notes_restart = d.settings().note_restart != core::NoteRestart::Story;
    const auto close_chapter = [&](auto& cs) {   // its notes at its end
        if (!cs.empty() && !b.notes_html.empty())
            cs.back().body += "<section epub:type=\"footnotes\" class=\"notes\">\n" + b.notes_html + "</section>\n";
        b.notes_html.clear();
    };
    std::vector<Chap> chaps;
    bool any_chapter_style = false;
    for (const auto& sid : rep.stories)
        for (const auto& p : d.as<core::Story>(sid)->paras) any_chapter_style = any_chapter_style || (!b.chapter_style.empty() && p.style == b.chapter_style);
    int head_n = 0;
    for (const auto& sid : rep.stories) {
        const auto& story = *d.as<core::Story>(sid);
        bool fresh = true;   // each story starts a chapter
        for (const auto& p : story.paras) {
            const bool starts = any_chapter_style ? p.style == b.chapter_style : core::page_start(core::doc::start_of(d, p));
            if (fresh || (starts && !(chaps.back().paras == 0))) {
                close_chapter(chaps);
                chaps.emplace_back();
                b.file = file_of(chaps.size() - 1);
                if (notes_restart) b.note_n = 0;
                fresh = false;
            }
            auto& ch = chaps.back();
            const int pi = static_cast<int>(&p - story.paras.data());
            if (const auto fb = fig_before.find({sid, pi}); fb != fig_before.end()) ch.body += fb->second;
            if (const auto fb = fig_before.find({sid, -1}); pi == 0 && fb != fig_before.end()) ch.body += fb->second;
            if (!p.tables.empty() && p.text.find(core::kMarkTable) != std::string::npos) {   // s368: a table's paragraph: the table(s)
                for (const auto& t : p.tables) ch.body += table_html(b, t, p.style);
                ++ch.paras;
                ++rep.paragraphs;
                if (const auto fa = fig_after.find({sid, pi}); fa != fig_after.end()) ch.body += fa->second;
                continue;
            }
            const core::Style ps = core::doc::para_style(d, p);
            const int h = heading_of(b, p.style);
            const std::string tag = h > 0 ? "h" + std::to_string(h) : "p";
            b.used_para.insert(p.style);
            std::string open = "<" + tag;
            if (h > 0) open += " id=\"h" + std::to_string(++head_n) + "\"";
            if (!p.style.empty()) open += " class=\"p-" + slug(p.style) + "\"";
            if (const auto css = para_local_css(p, ps.size > 0 ? ps.size : b.body); !css.empty()) open += " style=\"" + css + "\"";
            std::string inner = para_html(b, p, ps);
            if (inner.empty() || blank_text(p.text)) inner = "<br/>";   // an empty (or spaces-only, s379) paragraph keeps its line
            ch.body += open + ">" + inner + "</" + tag + ">\n";
            if (const auto fa = fig_after.find({sid, pi}); fa != fig_after.end()) ch.body += fa->second;
            ++ch.paras;
            ++rep.paragraphs;
            if (h > 0) {
                std::string words;   // the heading's words, marks out
                for (std::size_t i = 0; i < p.text.size();) {
                    if (static_cast<unsigned char>(p.text[i]) == 0xEE && i + 2 < p.text.size()) { i += 3; continue; }
                    words += p.text[i] == '\t' ? ' ' : p.text[i];
                    ++i;
                }
                while (!words.empty() && words.back() == ' ') words.pop_back();
                const bool subtitle = p.style == b.sub_style && h1_at == rep.paragraphs - 1 && !ch.heads.empty() &&
                                      ch.heads.back().first == 1 && b.level.find(p.style) == b.level.end();
                if (subtitle && !words.empty())   // s373: a chapter's subtitle, just under its heading: one entry ("Chapter 1: The Start")
                    ch.heads.back().second += ": " + words;
                else if (!words.empty()) {
                    ch.heads.push_back({h, "#h" + std::to_string(head_n) + "\t" + words});
                    if (ch.title.empty() && h == 1) ch.title = words;
                    if (h == 1) h1_at = rep.paragraphs;
                }
            }
        }
    }
    close_chapter(chaps);
    // s368: links to anchors -- to the chapter each is in
    for (auto& ch : chaps) {
        std::string& s = ch.body;
        for (std::size_t at = s.find("@@A:"); at != std::string::npos; at = s.find("@@A:", at)) {
            const auto end = s.find("@@", at + 4);
            if (end == std::string::npos) break;
            const std::string id = s.substr(at + 4, end - at - 4);
            const auto f = b.anchor_file.find(id);
            const std::string href = f == b.anchor_file.end() ? std::string("#") : f->second.substr(5) + "#" + anchor_id(id);   // (text/ -- the same folder)
            s.replace(at, end + 2 - at, href);
            at += href.size();
        }
    }
    // The files.
    std::vector<std::pair<std::string, std::string>> files;
    files.push_back({"mimetype", "application/epub+zip"});
    files.push_back({"META-INF/container.xml",
                     "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
                     "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles>\n</container>\n"});
    std::ostringstream css;
    css << "/* " << esc(b.title) << " -- from Composix */\n";
    css << "body{margin:0;padding:0 2%;}\np,h1,h2,h3{orphans:2;widows:2;}\nh1,h2,h3{page-break-after:avoid;break-after:avoid;}\n";
    css << "figure.pic{margin:1em 0;text-align:center;page-break-inside:avoid;break-inside:avoid;}\nfigure.pic img{max-width:100%;height:auto;}\n"
           "table.tbl{border-collapse:collapse;margin:0.5em 0;}\n.tbl td,.tbl th{border:0.5pt solid #000;padding:0.2em 0.4em;vertical-align:top;}\n"
           ".tbl p{margin:0;text-indent:0;}\nsection.notes{margin-top:2em;border-top:0.5pt solid #888;font-size:0.85em;}\n"
           "aside.note p{text-indent:0;margin:0.3em 0;}\n.cover{margin:0;padding:0;text-align:center;}\n.cover img{max-width:100%;max-height:100%;}\n";
    for (const auto& id : b.used_para)
        if (const auto* s = d.as<core::Style>(id)) {
            css << ".p-" << slug(id) << "{" << style_css(b, id, *s, true) << "}\n";
            if (s->drop_lines > 0) {   // s374: its drop cap -- the letters' cap height over `drop_lines` lines
                const double sz = s->size > 0 ? s->size : b.body, ld = s->leading > 0 ? s->leading : sz * 1.2;
                const double lines = std::max(1, s->drop_lines);
                const double em = std::max(1.0, ((lines - 1) * ld + 0.7 * sz) / (0.7 * sz));
                css << ".p-" << slug(id) << "{text-indent:0;}\n.p-" << slug(id) << " .dropcap{float:left;font-size:" << num(em)
                    << "em;line-height:" << num(lines * ld / (em * sz)) << ";margin:0 "
                    << (s->drop_gap >= 0 ? num(s->drop_gap / (em * sz)) : std::string("0.06")) << "em 0 0;padding:0;}\n";   // s374c: its gap
                // (s374d tried initial-letter under @supports; WebKitGTK says it supports it and doesn't draw it --
                // "I t" in Kaflip. s374e: the float alone; Kaflip s013 stops forcing its line height on spans.)
            }
            if (s->skip_after_heading && s->first_indent != 0)   // as novels are set: no indent after a heading
                css << "h1+.p-" << slug(id) << ",h2+.p-" << slug(id) << ",h3+.p-" << slug(id) << "{text-indent:0;}\n";
        }
    for (const auto& id : b.used_char)
        if (const auto* s = d.as<core::Style>(id)) css << ".c-" << slug(id) << "{" << style_css(b, id, *s, false) << "}\n";
    std::string manifest = pic_manifest, spine, font_css;
    if (o.embed_fonts) {   // s373: the styles' fonts, in the book
        std::set<std::string> fams;
        for (const auto* ids : {&b.used_para, &b.used_char})
            for (const auto& id : *ids)
                if (const auto* s = d.as<core::Style>(id); s && !generic_family(s->family)) fams.insert(s->family);
        for (const auto& f : b.used_fam) fams.insert(f);   // s378b
        std::ostringstream faces;
        std::map<std::string, std::string> href_of;   // a file -> its place in the book (a face shared, one copy)
        int fn = 0;
        for (const auto& fam : fams) {
            const auto fl = font_faces(fam, rep.notes);
            if (fl.empty()) continue;
            rep.fonts.push_back(fam);
            for (const auto& f : fl) {
                std::string& href = href_of[f.path];
                if (href.empty()) {
                    std::ifstream in(f.path, std::ios::binary);
                    std::stringstream ss;
                    ss << in.rdbuf();
                    std::string bytes = ss.str();
                    if (bytes.empty()) continue;
                    const std::string ext = f.path.substr(f.path.rfind('.') + 1);
                    const bool otf = ext == "otf" || ext == "OTF";
                    char nb[8];
                    std::snprintf(nb, sizeof nb, "%03u", static_cast<unsigned>(++fn % 1000));
                    href = std::string("fonts/font") + nb + (otf ? ".otf" : ".ttf");
                    manifest += std::string("<item id=\"font") + nb + "\" href=\"" + href + "\" media-type=\"" +
                                (otf ? "font/otf" : "font/ttf") + "\"/>\n";
                    rep.font_bytes += bytes.size();
                    files.push_back({"OEBPS/" + href, std::move(bytes)});
                }
                faces << "@font-face{font-family:\"" << esc(fam) << "\";font-weight:" << (f.bold ? "bold" : "normal")
                      << ";font-style:" << (f.italic ? "italic" : "normal") << ";src:url(\"" << href << "\");}\n";
            }
        }
        font_css = faces.str();   // @font-face first in the stylesheet
    }
    if (!rep.cover.empty()) {   // a cover page, first
        files.push_back({"OEBPS/text/cover.xhtml", xhtml_head(b, b.title, "../style.css") + "<body class=\"cover\">\n<img src=\"../" +
                                                       pic_href[rep.cover] + "\" alt=\"" + esc(b.title) + "\"/>\n</body>\n</html>\n"});
        manifest += "<item id=\"cover\" href=\"text/cover.xhtml\" media-type=\"application/xhtml+xml\"/>\n";
        spine += "<itemref idref=\"cover\"/>\n";
    }
    for (auto& pf : pics) files.push_back(std::move(pf));
    struct NavEntry { int level; std::string href, text; };
    std::vector<NavEntry> entries;
    for (std::size_t k = 0; k < chaps.size(); ++k) {
        char nb[8];
        std::snprintf(nb, sizeof nb, "%03u", static_cast<unsigned>((k + 1) % 1000000));
        const std::string name = std::string("text/ch") + nb + ".xhtml";
        const auto& ch = chaps[k];
        const std::string title = !ch.title.empty() ? ch.title : b.title;
        files.push_back({"OEBPS/" + name, xhtml_head(b, title, "../style.css") + "<body>\n" + ch.body + "</body>\n</html>\n"});
        const std::string idn = std::string("ch") + nb;
        manifest += std::string("<item id=\"") + idn + "\" href=\"" + name + "\" media-type=\"application/xhtml+xml\"/>\n";
        spine += std::string("<itemref idref=\"") + idn + "\"/>\n";
        rep.chapters.push_back({name, ch.title, ch.paras});
        if (ch.heads.empty())   // a chapter with no heading: by its place
            entries.push_back({1, name, k == 0 ? std::string("Start") : b.title + " " + std::to_string(k + 1)});
        for (const auto& [lvl, entry] : ch.heads) {
            const auto tab = entry.find('\t');
            entries.push_back({lvl, name + entry.substr(0, tab), entry.substr(tab + 1)});
        }
    }
    // The nav: the headings nested by level (a level never more than one deeper than the last).
    std::string nav;
    int depth = 0;
    for (const auto& e : entries) {
        int lvl = std::max(1, std::min(e.level, depth + 1));
        if (depth == 0) { nav += "<ol>\n"; depth = lvl = 1; }
        else if (lvl > depth) { nav += "\n<ol>\n"; depth = lvl; }
        else {
            nav += "</li>\n";
            while (depth > lvl) { nav += "</ol>\n</li>\n"; --depth; }
        }
        nav += "<li><a href=\"" + esc(e.href) + "\">" + esc(e.text) + "</a>";
    }
    if (depth > 0) {
        nav += "</li>\n";
        while (depth > 1) { nav += "</ol>\n</li>\n"; --depth; }
        nav += "</ol>\n";
    }
    files.push_back({"OEBPS/style.css", font_css + css.str()});
    files.push_back({"OEBPS/nav.xhtml", xhtml_head(b, b.title, "style.css") +
                                            "<body>\n<nav epub:type=\"toc\" id=\"toc\">\n<h1>Contents</h1>\n" + nav + "</nav>\n</body>\n</html>\n"});
    const std::string id = !o.identifier.empty() ? o.identifier : uuid_of(b.title + "\x1f" + b.author + "\x1f" + "composix");
    std::string opf = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"bookid\" xml:lang=\"" +
                      b.lang + "\">\n<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n<dc:identifier id=\"bookid\">" + esc(id) +
                      "</dc:identifier>\n<dc:title>" + esc(b.title) + "</dc:title>\n<dc:language>" + esc(b.lang) + "</dc:language>\n";
    if (!b.author.empty()) opf += "<dc:creator>" + esc(b.author) + "</dc:creator>\n";
    opf += "<meta property=\"dcterms:modified\">" + esc(!o.modified.empty() ? o.modified : now_utc()) + "</meta>\n</metadata>\n<manifest>\n"
           "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n"
           "<item id=\"css\" href=\"style.css\" media-type=\"text/css\"/>\n" + manifest + "</manifest>\n<spine>\n" + spine + "</spine>\n</package>\n";
    files.push_back({"OEBPS/content.opf", opf});
    if (b.hscale_seen) rep.notes.push_back("Horizontal scale isn't carried -- a reader's CSS can't stretch letters.");
    return files;
}

bool export_epub(const core::Doc& d, const std::string& path, const EpubOptions& o, EpubReport* report, std::string* err) {
    const auto files = epub_files(d, o, report);
    const std::string zip = core::zip::make(files, 1);   // the mimetype stored, first
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { if (err) *err = "can't write " + path; return false; }
    f.write(zip.data(), static_cast<std::streamsize>(zip.size()));
    if (!f) { if (err) *err = "writing " + path + " failed"; return false; }
    return true;
}

}  // namespace composix::layout
