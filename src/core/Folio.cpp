#include "core/Folio.hpp"
#include "core/Doc.hpp"

#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>

// s370: a Folio project read as an odt::Book -- see Folio.hpp.

namespace composix::core::folio {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void put_utf8(std::string& out, unsigned long cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x110000) {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// The text between tags, entities decoded.
std::string decode(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { out += s[i]; continue; }
        const auto semi = s.find(';', i);
        if (semi == std::string::npos || semi - i > 10) { out += s[i]; continue; }
        const std::string e = s.substr(i + 1, semi - i - 1);
        if (e == "amp") out += '&';
        else if (e == "lt") out += '<';
        else if (e == "gt") out += '>';
        else if (e == "quot") out += '"';
        else if (e == "apos") out += '\'';
        else if (e == "nbsp") out += "\xC2\xA0";
        else if (!e.empty() && e[0] == '#') {
            const unsigned long cp = (e.size() > 1 && (e[1] == 'x' || e[1] == 'X')) ? std::strtoul(e.c_str() + 2, nullptr, 16)
                                                                                   : std::strtoul(e.c_str() + 1, nullptr, 10);
            put_utf8(out, cp);
        } else { out += s.substr(i, semi - i + 1); }
        i = semi;
    }
    return out;
}

std::string attr_of(const std::string& tag, const std::string& name) {
    const auto at = tag.find(name + "=\"");
    if (at == std::string::npos) return {};
    const auto b = at + name.size() + 2;
    const auto e = tag.find('"', b);
    return e == std::string::npos ? std::string{} : decode(tag.substr(b, e - b));
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(0, 1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

// "36px" -> 27 pt (GTK's pixel: 1/96 in); "11pt" -> 11.
double css_len(const std::string& v) {
    const double n = std::atof(v.c_str());
    if (v.find("px") != std::string::npos) return n * 0.75;
    return n;
}

int words_in(const std::string& t) {
    int n = 0;
    bool in = false;
    for (char c : t) {
        const bool sp = std::isspace(static_cast<unsigned char>(c)) != 0;
        if (!sp && !in) ++n;
        in = !sp;
    }
    return n;
}

}  // namespace

std::vector<Para> paragraphs(const std::string& m) {
    std::vector<Para> out;
    struct Open { std::string tag; bool i = false, b = false, u = false, s = false; };
    std::vector<Open> stack;
    Para* p = nullptr;
    const auto look = [&] {
        Open o;
        for (const auto& x : stack) { o.i = o.i || x.i; o.b = o.b || x.b; o.u = o.u || x.u; o.s = o.s || x.s; }
        return o;
    };
    const auto add_text = [&](const std::string& raw) {
        if (raw.empty()) return;
        if (!p) {   // words outside a paragraph -- but the line breaks between </p> and <p> are only layout
            if (std::all_of(raw.begin(), raw.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; })) return;
            out.emplace_back();
            p = &out.back();
        }
        std::string t = decode(raw);
        for (auto& c : t) if (c == '\n' || c == '\r' || c == '\t') c = c == '\t' ? '\t' : ' ';
        const int a = static_cast<int>(p->text.size());
        p->text += t;
        const Open o = look();
        if (o.i || o.b || o.u || o.s) {
            const int e = static_cast<int>(p->text.size());
            if (!p->spans.empty()) {
                auto& last = p->spans.back();
                if (last.end == a && last.italic == o.i && last.bold == o.b && last.underline == o.u && last.strike == o.s) { last.end = e; return; }
            }
            p->spans.push_back({a, e, o.i, o.b, o.u, o.s});
        }
    };
    std::size_t i = 0;
    while (i < m.size()) {
        const auto lt = m.find('<', i);
        if (lt == std::string::npos) { add_text(m.substr(i)); break; }
        add_text(m.substr(i, lt - i));
        const auto gt = m.find('>', lt);
        if (gt == std::string::npos) break;
        const std::string tag = m.substr(lt + 1, gt - lt - 1);
        i = gt + 1;
        if (tag.empty()) continue;
        const bool close = tag[0] == '/';
        std::string name;
        for (std::size_t k = close ? 1 : 0; k < tag.size() && std::isalnum(static_cast<unsigned char>(tag[k])); ++k)
            name += static_cast<char>(std::tolower(static_cast<unsigned char>(tag[k])));
        const bool self = !tag.empty() && tag.back() == '/';
        if (name == "p" || name == "div" || name == "h1" || name == "h2" || name == "h3" || name == "li") {
            if (close) { p = nullptr; stack.clear(); }
            else { out.emplace_back(); p = &out.back(); stack.clear(); }
            continue;
        }
        if (name == "br") { out.emplace_back(); p = &out.back(); if (out.size() > 1) { p->style = out[out.size() - 2].style; p->align = out[out.size() - 2].align; } continue; }
        if (close) {
            for (auto k = stack.size(); k-- > 0;)
                if (stack[k].tag == name) { stack.erase(stack.begin() + static_cast<long>(k), stack.end()); break; }
            continue;
        }
        if (self) continue;
        Open o;
        o.tag = name;
        o.i = name == "i" || name == "em";
        o.b = name == "b" || name == "strong";
        o.u = name == "u";
        o.s = name == "s" || name == "strike" || name == "del";
        if (!p) { out.emplace_back(); p = &out.back(); }
        if (const auto fs = attr_of(tag, "data-folio-style"); !fs.empty() && p->style.empty()) p->style = fs;
        const std::string css = attr_of(tag, "style");
        std::size_t c = 0;
        while (c < css.size()) {   // "key:value;key:value"
            const auto semi = std::min(css.find(';', c), css.size());
            const std::string decl = css.substr(c, semi - c);
            c = semi + 1;
            const auto colon = decl.find(':');
            if (colon == std::string::npos) continue;
            const std::string k = trim(decl.substr(0, colon));
            std::string v = trim(decl.substr(colon + 1));
            if (k == "text-align" && p->align < 0)
                p->align = v == "center" ? 1 : v == "right" ? 2 : v == "justify" || v == "fill" ? 3 : 0;
            else if (k == "font-family" && p->family.empty()) {
                std::erase(v, '\'');
                std::erase(v, '"');
                if (const auto comma = v.find(','); comma != std::string::npos) v.erase(comma);
                p->family = trim(v);
            } else if (k == "font-size" && p->size < 0) p->size = css_len(v);
            else if (k == "font-style" && v == "italic") o.i = true;
            else if (k == "font-weight" && (v == "bold" || std::atoi(v.c_str()) >= 600)) o.b = true;
            else if (k == "text-decoration" && v.find("underline") != std::string::npos) o.u = true;
            else if (k == "text-decoration" && v.find("line-through") != std::string::npos) o.s = true;
        }
        stack.push_back(o);
    }
    return out;
}

std::optional<odt::Book> read(const std::string& dir_in, Info* info, std::string* err) {
    Info local;
    Info& inf = info ? *info : local;
    inf = {};
    fs::path dir = dir_in;
    std::error_code ec;
    if (!fs::exists(dir / "project.json", ec)) {   // a folder holding one .folio
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_directory() && fs::exists(e.path() / "project.json")) { dir = e.path(); break; }
    }
    const std::string pj = read_file(dir / "project.json");
    if (pj.empty()) { if (err) *err = "no project.json -- not a Folio project"; return std::nullopt; }
    json p;
    try { p = json::parse(pj); } catch (const std::exception& e) { if (err) *err = std::string("project.json: ") + e.what(); return std::nullopt; }
    if (!p.contains("manuscript") || !p["manuscript"].is_array()) { if (err) *err = "project.json has no manuscript"; return std::nullopt; }
    const auto str = [](const json& o, const char* k) { return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : std::string{}; };
    odt::Book b;
    b.title = str(p, "project_title");
    if (b.title.empty()) b.title = dir.stem().string();
    b.author = str(p, "author");
    inf.title = b.title;
    inf.author = b.author;

    // Every content file's paragraphs, first: what the book's text is set in.
    struct Node { std::string kind, title; std::vector<Para> text; std::vector<Node> kids; };
    std::map<std::string, int> fam_body, fam_centre;
    std::map<double, int> sizes;
    double body_indent = -1;
    std::function<std::optional<Node>(const json&)> node = [&](const json& n) -> std::optional<Node> {
        if (n.contains("include_in_export") && n["include_in_export"].is_boolean() && !n["include_in_export"].get<bool>()) { ++inf.left_out; return std::nullopt; }
        Node out{str(n, "kind"), str(n, "title"), {}, {}};
        if (n.contains("content_ref") && n["content_ref"].is_object()) {
            const std::string f = str(n["content_ref"], "file");
            if (!f.empty()) out.text = paragraphs(read_file(dir / f));
            for (const auto& q : out.text) {
                if (q.style == "Centered" && !q.family.empty()) ++fam_centre[q.family];
                else if (!q.family.empty() && q.style != "Centered") ++fam_body[q.family];
                if (q.size > 0) ++sizes[q.size];
            }
            if (body_indent < 0) {   // Folio's Body Text indent, as the markup writes it
                const std::string raw = read_file(dir / f);
                const auto at = raw.find("text-indent:");
                if (at != std::string::npos) {
                    const double v = css_len(raw.substr(at + 12, 12));
                    if (v > 0) body_indent = v;
                }
            }
        }
        if (n.contains("children") && n["children"].is_array())
            for (const auto& c : n["children"])
                if (auto k = node(c)) out.kids.push_back(std::move(*k));
        return out;
    };
    std::vector<Node> top;
    for (const auto& n : p["manuscript"])
        if (auto k = node(n)) top.push_back(std::move(*k));
    const auto most = [](const std::map<std::string, int>& m, const std::string& fb) {
        std::string best = fb;
        int n = 0;
        for (const auto& [k, v] : m) if (v > n) { n = v; best = k; }
        return best;
    };
    std::string body_family = most(fam_body, "Serif");
    double body_size = 11;
    { int n = 0; for (const auto& [k, v] : sizes) if (v > n && k >= 6 && k <= 30) { n = v; body_size = k; } }
    if (body_indent <= 0) body_indent = 27;   // Folio's 36 px
    const double leading = std::round(body_size * 1.2 * 1.1 * 10) / 10;   // line-height 1.10 of the font's own

    // The styles (named) -- Folio's two, and what a book needs.
    const auto style = [&](const std::string& name, const std::function<void(odt::Props&)>& f, const std::string& parent = {}) {
        odt::Style s;
        s.name = s.display = name;
        s.family = "paragraph";
        s.parent = parent;
        f(s.props);
        b.styles[name] = s;
    };
    b.defaults["paragraph"].family = body_family;
    b.defaults["paragraph"].size = body_size;
    style("Body Text", [&](odt::Props& r) {
        r.family = body_family; r.size = body_size; r.leading = leading; r.align = 3;
        r.indent = body_indent; r.before = 0; r.after = 0; r.orphans = 2; r.widows = 2;
    });
    style("First Paragraph", [&](odt::Props& r) { r.indent = 0; }, "Body Text");
    style("Centered", [&](odt::Props& r) {
        r.family = most(fam_centre, body_family); r.size = body_size; r.leading = leading; r.align = 1;
        r.indent = 0; r.before = 12; r.after = 12;
    });
    style("Heading 1", [&](odt::Props& r) {
        r.family = body_family; r.size = std::round(body_size * 1.8); r.leading = std::round(body_size * 2.1); r.align = 1;
        r.indent = 0; r.before = 96; r.after = 4; r.page_break = 1; r.keep_next = 1;
    });
    style("Subtitle", [&](odt::Props& r) {
        r.family = body_family; r.size = std::round(body_size * 1.3); r.leading = std::round(body_size * 1.6); r.italic = 1; r.align = 1;
        r.indent = 0; r.before = 0; r.after = 30; r.keep_next = 1;
    });
    style("Heading 2", [&](odt::Props& r) {
        r.family = body_family; r.size = std::round(body_size * 1.2); r.leading = std::round(body_size * 1.5); r.bold = 1; r.align = 1;
        r.indent = 0; r.before = 18; r.after = 8; r.keep_next = 1;
    });
    style("Scene Break", [&](odt::Props& r) {
        r.family = body_family; r.size = body_size; r.leading = leading; r.align = 1; r.indent = 0; r.before = 6; r.after = 6; r.keep_next = 1;
    });
    style("Title", [&](odt::Props& r) {
        r.family = body_family; r.size = std::round(body_size * 2.6); r.leading = std::round(body_size * 3.0); r.align = 1;
        r.indent = 0; r.before = 160; r.after = 18;
    });
    style("Author", [&](odt::Props& r) {
        r.family = body_family; r.size = std::round(body_size * 1.3); r.leading = std::round(body_size * 1.6); r.align = 1; r.indent = 0;
    });
    style("Footer", [&](odt::Props& r) { r.family = body_family; r.size = std::max(7.0, body_size - 2); r.align = 1; r.indent = 0; });
    // Character looks as automatic text styles (the words' own formatting).
    const auto text_style = [&](const Para::Span& s) {
        std::string name = "T";
        if (s.italic) name += "i";
        if (s.bold) name += "b";
        if (s.underline) name += "u";
        if (s.strike) name += "s";
        if (!b.styles.count(name)) {
            odt::Style t;
            t.name = name;
            t.family = "text";
            t.automatic = true;
            if (s.italic) t.props.italic = 1;
            if (s.bold) t.props.bold = 1;
            if (s.underline) t.props.underline = 1;
            if (s.strike) t.props.strike = 1;
            b.styles[name] = t;
        }
        return name;
    };
    std::map<std::pair<std::string, int>, std::string> autos;   // (style, align) -> an automatic paragraph style
    const auto para_style = [&](const std::string& base, int align, int base_align) {
        if (align < 0 || align == base_align) return base;
        auto& name = autos[{base, align}];
        if (name.empty()) {
            name = "P" + std::to_string(autos.size());
            odt::Style s;
            s.name = name;
            s.family = "paragraph";
            s.parent = base;
            s.automatic = true;
            s.props.align = align;
            b.styles[name] = s;
        }
        return name;
    };
    // The page: 6 x 9 in, mirrored, a folio at the foot.
    odt::PageLayout pl;
    pl.w = 432;
    pl.h = 648;
    pl.top = 54;
    pl.bottom = 45;
    pl.left = 63;   // the inside
    pl.right = 45;
    pl.mirrored = true;
    pl.foot = true;
    pl.foot_min = 12;
    pl.foot_gap = 12;
    b.layouts["pm1"] = pl;
    odt::MasterPage mp;
    mp.name = mp.display = "Standard";
    mp.layout = "pm1";
    odt::Para folio;
    folio.style = "Footer";
    folio.text = kMarkPage;
    mp.footer.push_back(folio);
    b.masters.push_back(mp);

    // The body.
    const auto add = [&](const std::string& st, const std::string& text) {
        odt::Para q;
        q.style = st;
        q.text = text;
        b.body.push_back(q);
        ++inf.paragraphs;
    };
    add("Title", b.title);
    if (!b.author.empty()) add("Author", b.author);
    const auto words_of = [&](const std::vector<Para>& ps, bool first_flush) {   // a node's paragraphs; blank ones at its ends dropped
        std::size_t a = 0, e = ps.size();
        while (a < e && trim(ps[a].text).empty()) ++a;
        while (e > a && trim(ps[e - 1].text).empty()) --e;
        bool flush = first_flush;
        for (std::size_t k = a; k < e; ++k) {
            const auto& q = ps[k];
            std::string base = q.style == "Centered" ? "Centered" : "Body Text";
            if (base == "Body Text" && flush) base = "First Paragraph";
            const int base_align = base == "Centered" ? 1 : 3;
            odt::Para o;
            o.style = para_style(base, q.align, base_align);
            o.text = q.text;
            for (const auto& s : q.spans) o.spans.push_back({s.start, s.end, text_style(s)});
            b.body.push_back(o);
            ++inf.paragraphs;
            inf.words += words_in(q.text);
            flush = base == "Centered";   // after a centred line (a sign, a heading in the text) the next starts flush
        }
        return e > a;
    };
    static const std::regex chapter_re(R"(^\s*((?:chapter|part|book|act)\s+[^\s:.\-–—]+)\s*[:.\-–—]+\s*(.+)$)", std::regex::icase);
    std::function<void(const Node&, int)> emit = [&](const Node& n, int depth) {
        if (n.kind == "scene") {
            ++inf.scenes;
            words_of(n.text, true);
            return;
        }
        // a group: a chapter (or a section inside one)
        bool any = false;
        if (depth == 0) {
            ++inf.chapters;
            std::smatch m;
            if (std::regex_match(n.title, m, chapter_re)) {
                add("Heading 1", trim(m[1].str()));
                add("Subtitle", trim(m[2].str()));
            } else {
                add("Heading 1", n.title.empty() ? "Chapter" : n.title);
            }
        } else if (!n.title.empty()) {
            add("Heading 2", n.title);
        }
        any = words_of(n.text, true);
        bool first_scene = true;
        for (const auto& k : n.kids) {
            const bool has = !k.text.empty() || !k.kids.empty();
            if (k.kind == "scene" && has && !first_scene) add("Scene Break", "* * *");
            if (k.kind == "scene" && has) first_scene = false;
            emit(k, depth + 1);
            any = any || has;
        }
        if (depth == 0 && !any) ++inf.empty_chapters;
    };
    bool first_top_scene = true;
    for (const auto& n : top) {
        if (n.kind == "scene") {   // a scene with no chapter
            if (!first_top_scene) add("Scene Break", "* * *");
            first_top_scene = false;
        }
        emit(n, 0);
    }
    return b;
}

}  // namespace composix::core::folio
