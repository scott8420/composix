// core::project -- the document as the navigator / tiles / inspector see it
// (s004). Replaces s002's fixture through the same seam: the views read an
// Outline and never the Doc.
//
// Everything shown is DERIVED, never stored twice: folios from sections, "used
// by" from pages, word counts from stories, link status from the disk,
// effective ppi from pixels over the placed frame's width, a contents list's
// staleness from its last build against today's headings.
#include "core/Doc.hpp"
#include "core/Outline.hpp"
#include "core/Spell.hpp"
#include "core/Hyphen.hpp"   // s190

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>

namespace composix::core {

namespace fs = std::filesystem;

namespace {
// s257: Keep with next -- Off, or how many of the next paragraph's first lines.
const std::vector<Choice>& keep_next_choices() {
    static const std::vector<Choice> ch{{"0", "Off"}, {"1", "1 line"}, {"2", "2 lines"}, {"3", "3 lines"}, {"4", "4 lines"}, {"5", "5 lines"}};
    return ch;
}
// s267: the OpenType rows -- a style's (keys ot_*; `dflt` the 0 choice's
// label: "Default" / "Inherit"), or the words' own (keys lot_*, "Style's"
// first, `set` false when they have none of their own).
void ot_rows(std::vector<Field>& f, const OtFeatures& o, const std::string& prefix, const std::string& dflt, bool own, bool set) {
    const auto row = [&](const char* label, const char* key, int v, std::vector<std::pair<std::string, std::string>> ch) {
        std::vector<Choice> c;
        if (own) c.push_back({"-1", "Style's"});
        for (auto& [id, lb] : ch) c.push_back({id, lb});
        std::string val = own && !set ? "Style's" : "";
        if (val.empty())
            for (const auto& x : c) if (x.id == std::to_string(v)) val = x.label;
        f.push_back({label, val, prefix + key, c});
    };
    row("Ligatures", "liga", o.liga, {{"0", own ? "On" : dflt == "Inherit" ? "Inherit" : "On"}, {"1", "Off"}});
    row("Kerning", "kern", o.kern, {{"0", own ? "Metrics" : dflt == "Inherit" ? "Inherit" : "Metrics"}, {"1", "None"}});
    row("Figures", "fig", o.figures, {{"0", own ? "Default" : dflt}, {"1", "Lining"}, {"2", "Oldstyle"}});
    row("Figure spacing", "figsp", o.fig_space, {{"0", own ? "Default" : dflt}, {"1", "Proportional"}, {"2", "Tabular"}});
    row("Fractions", "frac", o.frac, {{"0", own ? "Off" : dflt == "Inherit" ? "Inherit" : "Off"}, {"1", "On"}});
    row("Ordinals", "ordn", o.ordn, {{"0", own ? "Off" : dflt == "Inherit" ? "Inherit" : "Off"}, {"1", "On"}});
    if (own) return;   // the words: the everyday ones
    row("Discretionary ligatures", "dlig", o.dlig, {{"0", dflt == "Inherit" ? "Inherit" : "Off"}, {"1", "On"}});
    row("Swash", "swsh", o.swsh, {{"0", dflt == "Inherit" ? "Inherit" : "Off"}, {"1", "On"}});
    std::vector<std::pair<std::string, std::string>> ss{{"0", dflt == "Inherit" ? "Inherit" : "None"}};
    for (int k = 1; k <= 20; ++k) ss.push_back({std::to_string(k), "Set " + std::to_string(k)});
    row("Stylistic set", "sset", o.sset, ss);
}

std::string keep_next_label(int n) {
    for (const auto& c : keep_next_choices()) if (c.id == std::to_string(n)) return c.label;
    return "Off";
}

int words(const std::string& s) {
    std::istringstream in(s);
    std::string w;
    int n = 0;
    while (in >> w) ++n;
    return n;
}

std::string with_commas(int n) {
    std::string s = std::to_string(n), out;
    int c = 0;
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (c && c % 3 == 0) out.insert(out.begin(), ',');
        out.insert(out.begin(), *it);
        ++c;
    }
    return out;
}

// A run of folios: "i–iv", "7", "" when empty.
std::string folio_range(const Doc& d, const std::vector<Doc::Id>& pages) {
    if (pages.empty()) return "—";
    if (pages.size() == 1) return d.folio(pages.front());
    return d.folio(pages.front()) + "–" + d.folio(pages.back());
}

std::string folios(const Doc& d, const std::vector<Doc::Id>& pages) {
    if (pages.empty()) return "—";
    std::string s = pages.size() == 1 ? "Page " : "Pages ";
    for (std::size_t i = 0; i < pages.size(); ++i) s += (i ? ", " : "") + d.folio(pages[i]);
    return s;
}

// s041: the fields whose values can be typed -- by key: the unit a bare
// number is in (points: 1, inches: 72) and the range it must fall in.
// s073: `doc_unit` -- points per the document's unit; the entries marked
// 72 (inches, before s073) take it.
void mark_typed(std::vector<Field>& fields, double doc_unit = kPt) {
    struct T { const char* key; double unit, lo, hi; };
    static const T typed[] = {
        {"ssize", 1, 0, 1296}, {"leading", 1, 0, 1296}, {"before", 1, 0, 1000}, {"after", 1, 0, 1000},
        {"lindent", 1, 0, 1000}, {"rindent", 1, 0, 1000}, {"findent", 1, -1000, 1000},
        {"mtop", 72, 0, 5000}, {"mbottom", 72, 0, 5000}, {"minside", 72, 0, 5000}, {"moutside", 72, 0, 5000},
        {"mgutter", 1, 0, 500}, {"gutter", 1, 0, 500}, {"inset", 1, 0, 500}, {"wrap_off", 1, 0, 500}, {"colw", 1, 1, 20000},
        {"lsize", 1, 0, 1296}, {"bounds", 72, -20000, 20000},
        {"track", 1, -1000, 10000}, {"bshift", 1, -1000, 1000}, {"ltrack", 1, -1000, 10000}, {"lshift", 1, -1000, 1000},   // s263
        {"lkern", 1, -1000, 10000},   // s267
        {"cell_rowh", 1, 0, 2000}, {"cell_border", 1, 0, 72},   // s337
        {"list_hang", 1, 0, 144}, {"rule_a_w", 1, 0, 72}, {"rule_b_w", 1, 0, 72}, {"rule_a_o", 1, -500, 500}, {"rule_b_o", 1, -500, 500},
        {"col_rule", 1, 0, 36}, {"col_rule_inset", 1, 0, 500},   // s055
        {"dnote_rule_w", 1, 0.1, 6}, {"dnote_space", 1, 0, 36},   // s118
        {"dtrim", 72, 36, 5000}, {"dbleed", 72, 0, 72},   // s066
        {"msize", 72, 36, 5000}, {"mbleed", 72, 0, 72}, {"dpsize", 72, 36, 5000},   // s148; s354
        {"mgrid", 1, 0, 144}, {"split_gutter", 1, 0, 500}, {"drop_gap", 1, 0, 72}, {"autosize_min", 1, 0, 20000},   // s254   // s183   // s150 (Scott): a baseline grid of any measure, the presets beside
        {"pic_off", 72, -20000, 20000},   // s076
        {"fx_sdx", 1, -1000, 1000}, {"fx_sdy", 1, -1000, 1000}, {"fx_ssize", 1, 0, 500}, {"fx_feather", 1, 0, 500}, {"fx_blur", 1, 0, 500},   // s375
        {"pleading", 1, 0, 1296},   // s378
        {"plindent", 1, 0, 1000}, {"prindent", 1, 0, 1000}, {"pfindent", 1, -1000, 1000}, {"pbefore", 1, 0, 1000}, {"pafter", 1, 0, 1000},   // s093
        {"ptop", 72, 0, 5000}, {"pbottom", 72, 0, 5000}, {"pinside", 72, 0, 5000}, {"poutside", 72, 0, 5000}};   // s062
    for (auto& f : fields)
        for (const auto& t : typed)
            if (f.edit == t.key) { f.unit = t.unit == 72 ? doc_unit : t.unit; f.lo = t.lo; f.hi = t.hi; }
    // s071: tints and opacity -- percentages typed, the presets beside.
    struct P { const char* key; double lo, hi = 100; };
    static const P pct[] = {{"fill_tint", 1}, {"stroke_tint", 1}, {"color_tint", 1}, {"col_rule_tint", 1},
                            {"rule_a_t", 1}, {"rule_b_t", 1}, {"opacity", 0}, {"fx_sop", 0}, {"cell_tint", 5},   // s337: a cell's fill
                            {"hscale", kMinHScale, kMaxHScale}, {"lhscale", kMinHScale, kMaxHScale}};   // s366 (K3)
    for (auto& f : fields)
        for (const auto& p : pct)
            if (f.edit == p.key) { f.percent = true; f.lo = p.lo; f.hi = p.hi; }
}

std::string style_name(const Doc& d, const Doc::Id& id) {
    const auto* s = d.as<Style>(id);
    return s ? s->name : "—";
}

// Tints for tiles that have no colour of their own (sections, images).
constexpr std::uint32_t kTints[] = {0x5b7fa6, 0x8fa37a, 0xc98f5a, 0x8a7fb0, 0x6b9e9a, 0x9a8f88};
std::uint32_t tint(std::size_t i) { return kTints[i % std::size(kTints)]; }

std::string swatch_value(const Swatch& s) {
    auto n = [](double v) { std::ostringstream o; o << std::lround(v); return o.str(); };
    switch (s.model) {
    case ColorModel::CMYK: return n(s.v[0]) + " / " + n(s.v[1]) + " / " + n(s.v[2]) + " / " + n(s.v[3]);
    case ColorModel::RGB:  return n(s.v[0]) + " / " + n(s.v[1]) + " / " + n(s.v[2]);
    case ColorModel::Gray: return n(s.v[0]) + "%";
    case ColorModel::Spot: return s.spot;
    }
    return {};
}

const char* model_text(ColorModel m) {
    switch (m) {
    case ColorModel::CMYK: return "CMYK";
    case ColorModel::RGB:  return "RGB";
    case ColorModel::Gray: return "Gray";
    case ColorModel::Spot: return "Spot";
    }
    return "?";
}

const char* align_text(Align a) {
    switch (a) {
    case Align::Left:    return "Left";
    case Align::Center:  return "Center";
    case Align::Right:   return "Right";
    case Align::Justify: return "Justified";
    }
    return "?";
}

std::string pts(double v) {
    std::ostringstream o;
    o << v;
    return o.str();
}

// s161 (Scott): a style's rows in groups the inspector folds -- Text,
// Paragraph, Flow, List, Rules, Style.
std::string style_group(const Field& f) {
    static const std::map<std::string, std::string> by_edit{
        {"font", "Text"}, {"ssize", "Text"}, {"leading", "Text"}, {"bold", "Text"}, {"italic", "Text"}, {"nobreak", "Text"},
        {"color", "Text"}, {"color_tint", "Text"}, {"clang", "Text"},
        {"track", "Character"}, {"hscale", "Character"}, {"bshift", "Character"}, {"cpos", "Character"}, {"ccase", "Character"}, {"uline", "Character"},
        {"strike", "Character"},   // s263
        {"ot_liga", "OpenType"}, {"ot_kern", "OpenType"}, {"ot_fig", "OpenType"}, {"ot_figsp", "OpenType"}, {"ot_dlig", "OpenType"},
        {"ot_frac", "OpenType"}, {"ot_ordn", "OpenType"}, {"ot_swsh", "OpenType"}, {"ot_sset", "OpenType"},   // s267
        {"align", "Paragraph"}, {"before", "Paragraph"}, {"after", "Paragraph"}, {"top_space", "Paragraph"}, {"lindent", "Paragraph"}, {"rindent", "Paragraph"},
        {"findent", "Paragraph"}, {"indent_after", "Paragraph"}, {"tabs", "Paragraph"}, {"drop_lines", "Paragraph"},
        {"drop_chars", "Paragraph"}, {"drop_gap", "Paragraph"}, {"span", "Paragraph"}, {"split_gutter", "Paragraph"}, {"split_run", "Paragraph"},
        {"align_grid", "Flow"}, {"hyphenate", "Flow"}, {"lang", "Flow"}, {"hyph_limit", "Flow"}, {"hyph_shortest", "Flow"}, {"hyph_last_word", "Flow"},
        {"keep_next", "Flow"}, {"keep_lines", "Flow"}, {"pstart", "Flow"}, {"contents", "Flow"},
        {"list_type", "List"}, {"list_bullet", "List"}, {"list_num", "List"}, {"list_cont", "List"}, {"list_level", "List"},
        {"list_parent", "List"}, {"list_mstyle", "List"},
        {"list_hang", "List"},
        {"based_on", "Style"}, {"style_base", "Style"}, {"next_style", "Style"}};   // (Duplicate / Delete: under all, always in view)
    if (const auto it = by_edit.find(f.edit); it != by_edit.end()) return it->second;
    if (f.edit.rfind("rule_", 0) == 0) return "Rules";
    if (f.label == "Own settings" || f.label == "Styles on it" || f.label == "Used") return "Style";
    if (f.label == "Font") return "Text";   // (read-only when the fonts aren't known)
    return "";   // Kind: above the groups
}

// s036 / s350 / s353: a master's baseline grid rows -- its step, then (with
// one) where it starts, its colour, and what snaps to it. Shown on the
// master, and (s353, G1: Scott couldn't find them) on its pages and their
// text frames too; the edits go to the master either way.
std::vector<Field> grid_fields(const Doc& d, const Doc::Id& mid) {
    std::vector<Field> f;
    const auto* m = d.as<Master>(mid);
    if (!m) return f;
    std::vector<Choice> grc{{"0", "None"}};
    for (double g : {9.0, 10.0, 11.0, 12.0, 13.0, 14.0, 15.0, 16.0, 18.0, 24.0}) grc.push_back({pts(g), pts(g) + " pt"});
    Field step{"Baseline grid", m->grid >= 1 ? pts(m->grid) + " pt" : "None", "mgrid", grc};
    step.unit = 1;   // typed: any measure (s150), sums (s349)
    step.lo = 0;
    step.hi = 144;
    f.push_back(step);
    if (m->grid >= 1) {   // s350: where its first line falls
        std::vector<Choice> sc;
        for (double v : {0.0, 6.0, 9.0, 12.0, 18.0, 24.0, 36.0}) sc.push_back({pts(v), pts(v) + " pt"});
        Field st{"Grid start", pts(m->grid_start) + " pt", "mgrid_start", sc};
        st.unit = 1;
        st.lo = -1000;
        st.hi = 5000;
        f.push_back(st);
        f.push_back({"Grid from", m->grid_from_page ? "Top of page" : "Top margin", "mgrid_from", {{"0", "Top margin"}, {"1", "Top of page"}}});
        std::vector<Choice> cc;   // s353 (G4)
        for (const auto& c : grid_colours()) cc.push_back({c.key.empty() ? "default" : c.key, c.label});
        f.push_back({"Grid colour", grid_colour(m->grid_color).label, "mgrid_color", cc});
        int snapping = 0;   // s353: what snaps -- the styles set to
        for (const auto& sid : d.ids_of<Style>()) snapping += d.as<Style>(sid)->kind == StyleKind::Paragraph && d.as<Style>(sid)->align_grid;
        f.push_back({"Snaps", snapping == 0 ? "No style yet -- a style's Flow: Align to grid"
                              : std::to_string(snapping) + (snapping == 1 ? " style" : " styles") + " set to Align to grid"});
    }
    return f;
}

// s280: a frame's rows under headings (as a style's, s161) -- what it is and
// where stays on top (Kind, On, Content, Shape, Bounds); the rest folds.
std::string frame_group(const Field& f) {
    static const std::map<std::string, std::string> by_edit{
        {"path_from", "Path"}, {"path_to", "Path"}, {"path_flip", "Path"}, {"path_align", "Path"}, {"path_effect", "Path"},
        {"path_spacing", "Path"},
        {"rot", "Transform"}, {"shear", "Transform"}, {"scale_x", "Transform"}, {"scale_y", "Transform"},
        {"turn_ref", "Transform"}, {"turn", "Transform"},
        {"fill", "Fill & Stroke"}, {"fill_tint", "Fill & Stroke"}, {"stroke", "Fill & Stroke"}, {"stroke_tint", "Fill & Stroke"},
        {"stroke_w", "Fill & Stroke"}, {"dash", "Fill & Stroke"}, {"cap", "Fill & Stroke"}, {"join", "Fill & Stroke"},
        {"end_a", "Fill & Stroke"}, {"end_b", "Fill & Stroke"}, {"radius", "Fill & Stroke"}, {"opacity", "Fill & Stroke"},
        {"columns", "Columns"}, {"gutter", "Columns"}, {"colw", "Columns"}, {"balance", "Columns"},
        {"frole", "Text Frame"}, {"ignore_wrap", "Text Frame"}, {"autosize", "Text Frame"}, {"autosize_from", "Text Frame"},
        {"autosize_min", "Text Frame"}, {"valign", "Text Frame"}, {"inset", "Text Frame"},
        {"wrap", "Wrap"}, {"wrap_off", "Wrap"},
        {"fit", "Picture"}, {"pic_scale", "Picture"}, {"pic_off", "Picture"}, {"clip_path", "Picture"}, {"frame_image", "Picture"}};
    if (const auto it = by_edit.find(f.edit); it != by_edit.end()) return it->second;
    if (f.edit.rfind("fx_", 0) == 0) return "Effects";   // s375
    if (f.edit.rfind("col_rule", 0) == 0) return "Columns";
    if (f.edit.rfind("poly", 0) == 0 || f.edit.rfind("star", 0) == 0) return "Fill & Stroke";
    if (f.label == "Story" || f.label == "Thread") return "Text Frame";
    if (f.edit.rfind("mgrid", 0) == 0 || f.label == "Snaps") return "Baseline Grid";   // s353 (G1)
    if (f.label == "Image" || f.label == "Effective ppi" || f.label == "Status") return "Picture";
    return "";   // Kind, On, Content, Shape, Bounds, Shows on, Overrides: not folded
}

// s073: a unit as the Units dropdown reads it.
std::string unit_label(Units u) {
    switch (u) {
    case Units::Millimetres: return "Millimetres";
    case Units::Picas:       return "Picas";
    case Units::Points:      return "Points";
    default:                 return "Inches";
    }
}

// s067: four sides as a typed compact row, T R B L, with the link.
Field sides_row(const std::string& label, const Sides& s, const std::string& key, std::vector<Choice> presets) {
    Field f{label, pts(s.top) + "\t" + pts(s.right) + "\t" + pts(s.bottom) + "\t" + pts(s.left), key, std::move(presets)};
    f.cols = {"T", "R", "B", "L"};
    f.link = true;
    return f;
}

// s338: a layer's colour row -- the usual blue, then InDesign's list.
std::vector<Choice> layer_color_choices() {
    std::vector<Choice> v{{"", "Usual"}};
    for (const auto& c : doc::layer_colors()) v.push_back({c.hex, c.name});
    return v;
}
}  // namespace

Outline project(const Doc& d, const std::string& dir, const std::vector<std::string>* overset,
                const std::vector<std::string>* fonts, const std::map<std::string, std::string>* stale_lists) {
    Outline o;
    using G = Segment;
    using K = ThumbKind;
    const auto pages = d.pages();

    // ── choices the inspector offers (shared by every item that edits them) ──
    std::vector<Choice> master_choices{{"", "None"}};
    for (const auto& m : d.ids_of<Master>()) master_choices.push_back({m, master_label(d, m)});
    std::vector<Choice> numbering_choices;
    for (int i = 0; i <= static_cast<int>(Numbering::AlphaUpper); ++i)
        numbering_choices.push_back({std::to_string(i), numbering_text(static_cast<Numbering>(i))});
    std::vector<Choice> side_choices;
    for (int i = 0; i <= static_cast<int>(Side::Left); ++i)
        side_choices.push_back({std::to_string(i), side_text(static_cast<Side>(i))});

    // Paragraph counts per style, across every story (styles' "Used", TOC entries).
    std::map<Doc::Id, int> used;
    for (const auto& sid : d.ids_of<Story>())
        for (const auto& p : d.as<Story>(sid)->paras) ++used[p.style];

    // ── Document: its settings (s066), then the sections ────────────────────
    {
        const auto& st = d.settings();
        Field title{"Title", st.title, "dtitle"};
        title.text = true;
        const auto U = st.units;   // s073
        // s148 (Scott): the page settings -- trim, bleed, facing -- are each master's now (Masters).
        Field author{"Author", st.author, "dauthor"};   // s239: a header can show it
        author.text = true;
        // s240: the styles running heads follow
        const auto run_row = [&](int slot) {
            const std::string set = slot == 0 ? st.run_head : st.run_sub;
            const auto* now = d.as<Style>(running_style(d, slot));
            std::vector<Choice> ch{{"", std::string("Auto") + (set.empty() && now ? " (" + now->name + ")" : "")}};
            for (const auto& sid : d.ids_of<Style>())
                if (d.as<Style>(sid)->kind == StyleKind::Paragraph) ch.push_back({sid, d.as<Style>(sid)->name});
            const auto* cur = d.as<Style>(set);
            return Field{slot == 0 ? "Running head" : "Running subhead", cur ? cur->name : ch.front().label, slot == 0 ? "drun1" : "drun2", ch};
        };
        // s309: the language its words are checked in -- the dictionaries installed
        std::vector<Choice> langs{{"", "The app's"}};
        for (const auto& l : spell::languages()) langs.push_back({l, l});
        const Field language{"Language", st.language.empty() ? "The app's" : st.language, "dlang", langs};
        // s354 (N2): the book's page size, in one place -- every master at it follows
        const auto [bw, bh] = doc::book_page_size(d);
        Field psize{"Page size (" + unit_name(U) + ")", length_in(bw, U) + "\t" + length_in(bh, U)};
        psize.cols = {"W", "H"};
        psize.edit = "dpsize";
        std::vector<Choice> trims;
        std::string trim_now = "Custom";
        for (std::size_t i = 0; i < doc::book_trims().size(); ++i) {
            const auto& t = doc::book_trims()[i];
            trims.push_back({std::to_string(i), t.label});
            if (std::abs(t.w - bw) < 0.05 && std::abs(t.h - bh) < 0.05) trim_now = t.label;
        }
        const Field preset{"Book size", trim_now, "dpsize_preset", trims};
        std::vector<Field> f{title, author, psize, preset, language, run_row(0), run_row(1),
                             {"Text reflow", !st.reflow ? "Off" : st.reflow_trim ? "Adds and removes pages" : "Adds pages", "dreflow",   // s255
                              {{"1", "Adds pages"}, {"2", "Adds and removes pages"}, {"0", "Off"}}},   // s256
                             {"Fit limit", "\u00b1" + std::to_string(static_cast<int>(std::lround(st.fit_limit))) + "/1000 em", "dfit_limit",   // s358 (WK1)
                              {{"5", "\u00b15/1000 em"}, {"10", "\u00b110/1000 em"}, {"15", "\u00b115/1000 em"}, {"20", "\u00b120/1000 em"}, {"30", "\u00b130/1000 em"}}},
                             {"Fit as you work", st.fit_live ? "On" : "Off", "dfit_live", {{"1", "On"}, {"0", "Off"}}},   // s362 (WK1)
                             {"Grid shows", st.grid_view <= 0 ? "At any zoom" : "From " + std::to_string(st.grid_view) + "%", "dgrid_view",   // s353 (G4)
                              {{"0", "At any zoom"}, {"50", "From 50%"}, {"75", "From 75%"}, {"100", "From 100%"}, {"150", "From 150%"}}},
                             {"Units", unit_label(U), "dunits",   // s073
                              {{"0", unit_label(Units::Inches)}, {"1", unit_label(Units::Millimetres)},
                               {"2", unit_label(Units::Picas)}, {"3", unit_label(Units::Points)}}},
                             {"Text wrap", st.wrap_beneath ? "Text beneath" : "All text", "dwrap",   // s069
                              {{"0", "All text"}, {"1", "Text beneath"}}},
                             {"Ruler origin", st.ruler_origin == RulerOrigin::Page ? "Page"   // s154
                                              : st.ruler_origin == RulerOrigin::Spine ? "Spine" : "Spread",
                              "dorigin", {{"0", "Spread"}, {"1", "Page"}, {"2", "Spine"}}},
                             {"Footnotes", st.note_restart == NoteRestart::Page ? "Each page"   // s111
                                           : st.note_restart == NoteRestart::Section ? "Each section"
                                           : st.note_restart == NoteRestart::Chapter ? "Each chapter" : "Through the story",   // s124
                              "dnote_restart", {{"0", "Through the story"}, {"1", "Each page"}, {"2", "Each section"}, {"3", "Each chapter"}}},
                             {"In the note", st.note_num == Settings::NoteNum::Period ? "1." : st.note_num == Settings::NoteNum::Paren ? "1)"   // s126
                                             : st.note_num == Settings::NoteNum::Raised ? "Raised" : "1",
                              "dnote_num", {{"0", "1"}, {"1", "1."}, {"2", "1)"}, {"3", "Raised"}}},
                             {"Numbers", st.note_style == NoteStyle::RomanLower ? "i ii iii"
                                         : st.note_style == NoteStyle::AlphaLower ? "a b c"
                                         : st.note_style == NoteStyle::Symbols ? "* \u2020 \u2021" : "1 2 3",
                              "dnote_style", {{"0", "1 2 3"}, {"1", "i ii iii"}, {"2", "a b c"}, {"3", "* \u2020 \u2021"}}},
                             [&] {   // s117: the most of a column the notes may take
                                 Field a{"Footnote area", st.note_area >= 100 ? "Whole column" : std::to_string(st.note_area) + "%",
                                         "dnote_area", {{"100", "Whole column"}, {"75", "75%"}, {"50", "50%"}, {"33", "33%"}, {"25", "25%"}}};
                                 a.percent = true;
                                 a.lo = 10;
                                 a.hi = 100;
                                 return a;
                             }(),
                             [&] {   // s118: the rule over the notes
                                 Field r{"Footnote rule", st.note_rule <= 0 ? "None" : st.note_rule >= 100 ? "Full width"
                                                                                  : std::to_string(st.note_rule) + "%",
                                         "dnote_rule", {{"0", "None"}, {"25", "25%"}, {"33", "33%"}, {"50", "50%"}, {"100", "Full width"}}};
                                 r.percent = true;
                                 r.lo = 0;
                                 r.hi = 100;
                                 return r;
                             }(),
                             {"Rule weight", pts(st.note_rule_w) + " pt", "dnote_rule_w",
                              {{"0.25", "0.25 pt"}, {"0.5", "0.5 pt"}, {"0.75", "0.75 pt"}, {"1", "1 pt"}, {"2", "2 pt"}}},
                             {"Between notes", pts(st.note_space) + " pt", "dnote_space",
                              {{"0", "0 pt"}, {"2", "2 pt"}, {"3", "3 pt"}, {"4", "4 pt"}, {"6", "6 pt"}}},
                             [&] {
                                 Field c{"Continued line", st.note_cont, "dnote_cont", {}};
                                 c.text = true;
                                 return c;
                             }(),
                             {"Notes at", st.note_at == NoteAt::StoryEnd ? "End of the story"   // s120
                                          : st.note_at == NoteAt::ChapterEnd ? "End of each chapter" : "Foot of the column",   // s122
                              "dnote_at", {{"0", "Foot of the column"}, {"1", "End of the story"}, {"2", "End of each chapter"}}},
                             [&] {
                                 Field t{"Endnotes title", st.note_title, "dnote_title", {}};
                                 t.text = true;
                                 return t;
                             }(),
                             {"Length", std::to_string(d.pages().size()) + (d.pages().size() == 1 ? " page" : " pages")}};
        mark_typed(f, unit_pt(d.settings().units));
        Thumb th{K::Section, 6, 9, 0x9a8f88};
        if (!d.pages().empty())   // s149: the first page's master, as a mock-up (else the stock picture)
            if (const auto* m = d.as<Master>(d.as<Page>(d.pages().front())->master)) {
                th.w_in = (m->facing && m->folds.empty() ? 2 * m->w : m->w) / kPt;
                th.h_in = m->h / kPt;
                th.page = "mockup:" + d.as<Page>(d.pages().front())->master;
            }
        o.add({"doc", G::Document, "Document", "", th, f});   // s148: was "Document settings"
    }
    {
        std::size_t i = 0;
        for (const auto& sid : d.ids_of<Section>()) {
            const auto& s = *d.as<Section>(sid);
            // s060: name and first number typed; the master chosen; Remove.
            Field name{"Name", s.name, "sname"};
            name.text = true;
            Field at{"Starts at", std::to_string(s.start_at), "sstart_at"};
            at.text = true;
            std::vector<Choice> mc{{"", "None"}};
            for (const auto& mid : d.ids_of<Master>()) mc.push_back({mid, master_label(d, mid)});
            std::vector<Field> f{name,
                                 {"Pages", folio_range(d, d.pages_of(sid))},
                                 {"Numbering", numbering_text(s.numbering), "numbering", numbering_choices},
                                 at,
                                 {"Starts", side_text(s.starts), "starts", side_choices},
                                 {"Master", master_label(d, s.master), "smaster", mc}};
            const auto pages_all = d.pages();
            if (pages_all.empty() || s.start_page != pages_all.front()) {   // the first section stays
                Field act{"", "", "section", {{"remove", "Remove section"}}};
                act.buttons = true;
                f.push_back(act);
            }
            Thumb th{K::Section, 6, 9, tint(i++)};
            {   // s149: its master as a mock-up (its own, else its first page's)
                std::string mid = s.master;
                if (!d.as<Master>(mid))
                    if (const auto* p = d.as<Page>(s.start_page)) mid = p->master;
                if (const auto* m = d.as<Master>(mid)) {
                    th.w_in = (m->facing && m->folds.empty() ? 2 * m->w : m->w) / kPt;
                    th.h_in = m->h / kPt;
                    th.page = "mockup:" + mid;
                }
            }
            o.add({sid, G::Document, s.name, "", th, f});
        }
    }

    // ── Pages ───────────────────────────────────────────────────────────────
    for (const auto& pid : pages) {
        const auto& p = *d.as<Page>(pid);
        const std::string sec = d.section_of(pid);
        Thumb th{K::Page, p.w / kPt, p.h / kPt, 0xffffff, !p.folds.empty()};
        th.panels = static_cast<int>(p.folds.size()) + 1;
        th.page = pid;   // s020: drawn for real
        // s014: what can be done to pages, as buttons.
        bool starts = false;
        for (const auto& sid : d.ids_of<Section>()) starts = starts || d.as<Section>(sid)->start_page == pid;
        Field acts{"", "", "page", {{"add", "Add page after"}, {"delete", "Delete"}}};
        if (!starts) acts.choices.push_back({"section", "Start section"});
        acts.buttons = true;
        std::vector<Field> pf{{"Folio", d.folio(pid)},
                              {"Size", size_text(p.w, p.h, p.folds.size(), d.settings().units), "size", [&] {   // s148: its master's size the trim
                                   std::vector<Choice> c;
                                   const auto pr = doc::size_presets(d, pid);
                                   for (std::size_t i = 0; i < pr.size(); ++i) c.push_back({std::to_string(i), pr[i].label});
                                   return c;
                               }()},
                              {"Master", master_label(d, p.master), "master", master_choices},
                              {"Section", sec.empty() ? "—" : d.as<Section>(sec)->name},
                              {"Side", side_text(d.side_of(pid))}};
        {   // s062: its own margins, or the master's.
            pf.push_back({"Margins", p.margins ? "This page's own" : "Master's", "pmargins",
                          {{"master", "Master's"}, {"own", "This page's own"}}});
            if (const auto* mg = margins_of(d, pid); mg && p.margins) {
                static const double ms[] = {0, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1, 1.25, 1.5, 2};
                std::vector<Choice> mc;
                const auto U = d.settings().units;   // s073
                for (double v : ms) mc.push_back({pts(v * kPt), length_text(v * kPt, U)});
                pf.push_back({"Top", length_text(mg->top, U), "ptop", mc});
                pf.push_back({"Bottom", length_text(mg->bottom, U), "pbottom", mc});
                pf.push_back({"Inside", length_text(mg->inside, U), "pinside", mc});
                pf.push_back({"Outside", length_text(mg->outside, U), "poutside", mc});
            }
        }
        {   // s072: its master's items -- how many show, how many it has made its own.
            const auto open = doc::overridable_items(d, pid);
            int own = 0;
            for (const auto& f : d.frames_on(pid)) own += d.as<Frame>(f)->overrides.empty() ? 0 : 1;
            if (!open.empty() || own > 0) {
                std::string v = open.empty() ? std::string{} : std::to_string(open.size()) + " from the master";
                if (own) v += (v.empty() ? "" : ", ") + std::to_string(own) + " overridden";
                pf.push_back({"Master items", v});
                Field mi{"", "", "pover", {}};
                if (!open.empty()) mi.choices.push_back({"all", "Override all"});
                if (own > 0) mi.choices.push_back({"none", "Remove overrides"});
                mi.buttons = true;
                pf.push_back(mi);
            }
        }
        for (auto g : grid_fields(d, p.master)) {   // s353 (G1): its master's grid, here too
            g.group = "Baseline Grid";
            pf.push_back(std::move(g));
        }
        pf.push_back(acts);
        mark_typed(pf, unit_pt(d.settings().units));
        o.add({pid, G::Pages, "Page " + d.folio(pid), p.folds.empty() ? "" : "Foldout", th, pf});
    }

    // ── Masters ─────────────────────────────────────────────────────────────
    for (const auto& mid : d.ids_of<Master>()) {
        const auto& m = *d.as<Master>(mid);
        int n = 0;
        for (const auto& pid : pages) n += d.as<Page>(pid)->master == mid;
        // s149 (Scott): a master's tile is its mock-up -- its spread when it faces, the
        // margins, columns, grid and guides over its own items, numbers filled in.
        Thumb th{K::Page, (m.facing && m.folds.empty() ? 2 * m.w : m.w) / kPt, m.h / kPt, 0xffffff, false};
        th.page = "mockup:" + mid;
        // s014: margins and columns, editable.
        static const double margins[] = {0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1, 1.25, 1.5, 2, 2.5, 3};
        std::vector<Choice> mc;
        const auto U = d.settings().units;   // s073
        for (double v : margins) mc.push_back({pts(v * kPt), length_text(v * kPt, U)});
        std::vector<Choice> cc, gc;
        for (int k = 1; k <= 6; ++k) cc.push_back({std::to_string(k), std::to_string(k)});
        for (double g : {6.0, 9.0, 12.0, 14.0, 18.0, 24.0, 36.0}) gc.push_back({pts(g), pts(g) + " pt"});
        const auto in = [U](double v) { return length_text(v, U); };
        // s148 (Scott): every page setting is the master's -- its name, size, bleed, facing, then the rest.
        Field name{"Name", m.name, "mname"};
        name.text = true;
        Field size{"Size (" + unit_name(U) + ")", length_in(m.w, U) + "\t" + length_in(m.h, U)};
        size.cols = {"W", "H"};
        size.edit = "msize";
        std::vector<Choice> bc;
        for (double v : {0.0, 0.0625, 0.125, 0.25}) bc.push_back({pts(v * kPt), length_text(v * kPt, U)});
        std::vector<Field> f{name, size,
                             {"Bleed", length_text(m.bleed, U), "mbleed", bc},
                             {"Pages", m.facing ? "Facing" : "Single", "mfacing", {{"1", "Facing"}, {"0", "Single"}}},
                             {"Columns", std::to_string(m.columns), "mcolumns", cc}};
        if (m.columns > 1) f.push_back({"Gutter", pts(m.gutter) + " pt", "mgutter", gc});
        for (auto& g : grid_fields(d, mid)) f.push_back(std::move(g));   // s036 / s350 / s353
        f.push_back({"Top", in(m.margins.top), "mtop", mc});
        f.push_back({"Bottom", in(m.margins.bottom), "mbottom", mc});
        f.push_back({"Inside", in(m.margins.inside), "minside", mc});
        f.push_back({"Outside", in(m.margins.outside), "moutside", mc});
        f.push_back({"Based on", m.based_on.empty() ? "—" : master_label(d, m.based_on)});
        f.push_back({"Used by", n == 1 ? "1 page" : std::to_string(n) + " pages"});
        mark_typed(f, unit_pt(d.settings().units));   // s041
        o.add({mid, G::Masters, master_label(d, mid), m.folds.empty() ? "" : "Foldout", th, f});
    }

    // ── Stories ─────────────────────────────────────────────────────────────
    for (const auto& sid : d.ids_of<Story>()) {
        const auto& s = *d.as<Story>(sid);
        int w = 0;
        std::map<std::string, int> styles;
        std::string sample;
        for (const auto& p : s.paras) {
            w += words(p.text);
            ++styles[p.style];
            if (sample.size() < 60) {
                std::string t = p.text;   // s119: footnote marks left out (a private-use glyph on the tile)
                for (std::size_t i = t.find(kMarkNote); i != std::string::npos; i = t.find(kMarkNote, i)) t.erase(i, 3);
                sample += (sample.empty() ? "" : " ") + t;
            }
        }
        std::string top;
        int best = 0;
        for (const auto& [st, n] : styles) if (n > best) { best = n; top = st; }
        int frames = 0;
        for (const auto& fid : d.ids_of<Frame>()) frames += d.as<Frame>(fid)->story == sid;
        const bool over = overset && std::find(overset->begin(), overset->end(), sid) != overset->end();
        std::vector<Field> fields{{"Words", with_commas(w)},
                                  {"Paragraphs", std::to_string(s.paras.size())},
                                  {"Frames", frames > 1 ? std::to_string(frames) + ", threaded" : std::to_string(frames)},
                                  {"Style", style_name(d, top)}};
        if (overset) fields.push_back({"Overset", over ? "Yes" : (frames ? "No" : "Not placed")});
        o.add({sid, G::Stories, s.name, over ? "Overset" : "", {K::Text, 6, 9, 0, over, sample}, fields});
    }

    // ── Styles ──────────────────────────────────────────────────────────────
    // s011: every setting editable (dropdowns), plus Duplicate / Delete.
    {
        static const double sizes[] = {6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 18, 20, 24, 28, 32, 36, 42, 48, 60, 72};
        static const double spaces[] = {0, 2, 3, 4, 6, 8, 9, 12, 18, 24, 36};
        const auto pt = [](double v) { return pts(v) + " pt"; };
        std::vector<Choice> size_ch, lead_ch{{"0", "Auto"}}, space_ch;
        for (double v : sizes) { size_ch.push_back({pts(v), pt(v)}); lead_ch.push_back({pts(v), pt(v)}); }
        for (double v : spaces) space_ch.push_back({pts(v), pt(v)});
        std::vector<Choice> font_ch;
        if (fonts) for (const auto& f : *fonts) font_ch.push_back({f, f});
        std::vector<Choice> align_ch;
        for (int i = 0; i < 4; ++i) align_ch.push_back({std::to_string(i), align_text(static_cast<Align>(i))});
        for (const auto& sid : d.ids_of<Style>()) {
            const auto& s = *d.as<Style>(sid);
            const bool para = s.kind == StyleKind::Paragraph;
            Thumb th{K::Style, 6, 9, 0x222222, false, "Aa"};
            th.bold = s.bold;
            th.italic = s.italic;
            th.family = s.family;
            const int uses = doc::style_uses(d, sid);
            std::vector<Field> f{{"Kind", para ? "Paragraph" : "Character"}};
            // A character style leaves unset what it doesn't change ("Inherit").
            auto fc = font_ch, sc = size_ch;
            if (!para) { fc.insert(fc.begin(), {"", "Inherit"}); sc.insert(sc.begin(), {"0", "Inherit"}); }
            if (!fonts) fc.clear();
            f.push_back({"Font", s.family.empty() ? "Inherit" : s.family, fc.empty() ? "" : "font", fc});
            // s041: "ssize" -- "size" is the page's (its handler took this one too).
            f.push_back({"Size", s.size > 0 ? pt(s.size) : "Inherit", "ssize", sc});
            if (para) f.push_back({"Leading", s.leading > 0 ? pt(s.leading) : "Auto", "leading", lead_ch});
            f.push_back({"Weight", s.bold ? "Bold" : "Regular", "bold", {{"0", "Regular"}, {"1", "Bold"}}});
            f.push_back({"Slant", s.italic ? "Italic" : "Roman", "italic", {{"0", "Roman"}, {"1", "Italic"}}});
            if (!para) f.push_back({"No break", s.no_break ? "On" : "Off", "nobreak", {{"0", "Off"}, {"1", "On"}}});   // s075
            if (!para) {   // s226: its words' language -- for hyphenation
                std::vector<Choice> langs{{"", "Inherit"}, {"none", "No language"}};
                for (const auto& l : hyphen_languages()) langs.push_back({l.code, l.name});
                f.push_back({"Language", s.lang.empty() ? "Inherit" : s.lang == "none" ? "No language" : hyphen_language(s.lang).name, "clang", langs});
            }
            // s015: its colour, a swatch.
            {
                std::vector<Choice> col{{"", para ? "Black" : "Inherit"}};
                for (const auto& sw : d.ids_of<Swatch>()) col.push_back({sw, d.as<Swatch>(sw)->name});
                const auto* cur = d.as<Swatch>(s.color);
                f.push_back({"Color", cur ? cur->name : (para ? "Black" : "Inherit"), "color", col});
                if (cur || para) f.push_back({"Tint", tint_text(s.color_tint), "color_tint", tint_choices()});   // s021
            }
            {   // s263: character attributes (a character style's "Inherit": its paragraph's)
                const std::string none = para ? "None" : "Inherit";
                const auto num = [](double v) { return pts(v); };
                std::vector<Choice> tr{{"0", none}};
                for (const double v : {-50.0, -25.0, -10.0, 10.0, 25.0, 50.0, 100.0, 200.0}) tr.push_back({num(v), num(v)});
                f.push_back({"Tracking", s.tracking == 0 ? none : num(s.tracking) + " /1000 em", "track", tr});
                {   // s366 (K3): horizontal scale (a character style's 100%: its paragraph's)
                    std::vector<Choice> hs{{"100", para ? "100%" : "Inherit"}};
                    for (const double v : {50.0, 70.0, 80.0, 90.0, 95.0, 105.0, 110.0, 120.0, 150.0, 200.0}) hs.push_back({num(v), num(v) + "%"});
                    f.push_back({"Horizontal scale", s.hscale == 100 ? (para ? "100%" : "Inherit") : num(s.hscale) + "%", "hscale", hs});
                }
                std::vector<Choice> bs{{"0", none}};
                for (const double v : {-3.0, -2.0, -1.0, 1.0, 2.0, 3.0}) bs.push_back({num(v), num(v) + " pt"});
                f.push_back({"Baseline shift", s.shift == 0 ? none : num(s.shift) + " pt", "bshift", bs});
                static const char* pos[] = {"Normal", "Superscript", "Subscript"};
                static const char* cas[] = {"As typed", "All caps", "Small caps"};
                const std::string p0 = para ? pos[0] : "Inherit", c0 = para ? cas[0] : "Inherit";
                f.push_back({"Position", s.position == 0 ? p0 : pos[s.position], "cpos", {{"0", p0}, {"1", pos[1]}, {"2", pos[2]}}});
                f.push_back({"Case", s.caps == 0 ? c0 : cas[s.caps], "ccase", {{"0", c0}, {"1", cas[1]}, {"2", cas[2]}}});
                const std::string off = para ? "Off" : "Inherit";
                f.push_back({"Underline", s.underline ? "On" : off, "uline", {{"0", off}, {"1", "On"}}});
                f.push_back({"Strikethrough", s.strike ? "On" : off, "strike", {{"0", off}, {"1", "On"}}});
            }
            ot_rows(f, s.ot, "ot_", para ? "Default" : "Inherit", false, true);   // s267
            if (para) {
                f.push_back({"Align", align_text(s.align), "align", align_ch});
                f.push_back({"Space before", pt(s.space_before), "before", space_ch});
                f.push_back({"Space after", pt(s.space_after), "after", space_ch});
                f.push_back({"At a page's top", s.top_space ? "Space kept" : "Space dropped", "top_space",   // s242 (T2c)
                             {{"0", "Space dropped"}, {"1", "Space kept"}}});
                // s026: indents and tabs.
                std::vector<Choice> ind_ch, first_ch;
                for (double v : {0.0, 6.0, 9.0, 12.0, 18.0, 24.0, 36.0, 54.0, 72.0}) ind_ch.push_back({pts(v), pt(v)});
                for (double v : {0.0, 9.0, 12.0, 14.0, 18.0, 24.0, 36.0, -9.0, -12.0, -18.0}) first_ch.push_back({pts(v), pt(v)});
                f.push_back({"Left indent", pt(s.left_indent), "lindent", ind_ch});
                f.push_back({"Right indent", pt(s.right_indent), "rindent", ind_ch});
                f.push_back({"First indent", pt(s.first_indent), "findent", first_ch});
                if (s.first_indent != 0)
                    f.push_back({"Indent when", s.skip_after_heading ? "Not after a heading" : "Always", "indent_after",
                                 {{"0", "Always"}, {"1", "Not after a heading"}}});
                std::vector<Choice> tab_ch;
                for (const auto& [id, label] : tab_presets(d)) tab_ch.push_back({id, label});
                f.push_back({"Tabs", tabs_text(s.tabs), "tabs", tab_ch});
                // s029: drop cap.
                f.push_back({"Drop cap", s.drop_lines >= 2 ? std::to_string(s.drop_lines) + " lines" : "None", "drop_lines",
                             {{"0", "None"}, {"2", "2 lines"}, {"3", "3 lines"}, {"4", "4 lines"}, {"5", "5 lines"}}});
                if (s.drop_lines >= 2) {
                    f.push_back({"Drop letters", std::to_string(s.drop_chars), "drop_chars", {{"1", "1"}, {"2", "2"}, {"3", "3"}}});
                    std::vector<Choice> gc{{"-1", "Automatic"}};   // s374c: the space after the cap
                    for (double v : {2.0, 3.6, 6.0, 9.0}) gc.push_back({pts(v), pt(v)});
                    f.push_back({"Drop gap", s.drop_gap < 0 ? "Automatic" : pt(s.drop_gap), "drop_gap", gc});
                }
                // s166: across all the frame's columns.
                // s183: or split into sub-columns (a one-column frame's).
                f.push_back({"Span columns",
                             s.span ? "All columns" : s.split >= 2 ? "Split into " + std::to_string(s.split) : "Off", "span",
                             {{"0", "Off"}, {"1", "All columns"}, {"s2", "Split into 2"}, {"s3", "Split into 3"}, {"s4", "Split into 4"}}});
                if (s.split >= 2) {
                    std::vector<Choice> g_ch;
                    for (double v : {6.0, 9.0, 12.0, 18.0, 24.0}) g_ch.push_back({pts(v), pt(v)});
                    f.push_back({"Split gutter", pt(s.split_gutter), "split_gutter", g_ch});
                    f.push_back({"Split together", s.split_run ? "With the paragraphs after" : "Each paragraph", "split_run",   // s293
                                 {{"0", "Each paragraph"}, {"1", "With the paragraphs after"}}});
                }
                // s036: lines on the page's baseline grid.
                f.push_back({"Baseline grid", s.align_grid ? "Align to grid" : "Off", "align_grid",
                             {{"0", "Off"}, {"1", "Align to grid"}}});
                // s038: hyphenation.
                f.push_back({"Hyphenate", s.hyphenate ? "On" : "Off", "hyphenate", {{"0", "Off"}, {"1", "On"}}});
                if (s.hyphenate) {   // s065: how
                    std::vector<Choice> langs;   // s190: in which language
                    for (const auto& l : hyphen_languages()) langs.push_back({l.code, l.name});
                    f.push_back({"Language", hyphen_language(s.lang).name, "lang", langs});
                    std::vector<Choice> lim{{"0", "No limit"}};
                    for (int k = 1; k <= 5; ++k) lim.push_back({std::to_string(k), std::to_string(k)});
                    f.push_back({"Hyphens in a row", s.hyph_limit > 0 ? std::to_string(s.hyph_limit) : "No limit", "hyph_limit", lim});
                    std::vector<Choice> sh;
                    for (int k = 5; k <= 10; ++k) sh.push_back({std::to_string(k), std::to_string(k) + " letters"});
                    f.push_back({"Shortest word", std::to_string(s.hyph_shortest) + " letters", "hyph_shortest", sh});
                    f.push_back({"Last word", s.hyph_last_word ? "May break" : "Whole", "hyph_last_word",
                                 {{"0", "Whole"}, {"1", "May break"}}});
                }
                // s039: keeps.
                // s257: as many of the next's first lines (InDesign's 0 - 5).
                f.push_back({"Keep with next", keep_next_label(s.keep_next), "keep_next", keep_next_choices()});
                static const std::vector<Choice> keeps{{"0", "Off"}, {"2", "2 at start and end"}, {"3", "3 at start and end"},
                                                       {"-1", "All together"}};
                std::string kl = "Off";
                for (const auto& k : keeps) if (k.id == std::to_string(s.keep_lines)) kl = k.label;
                f.push_back({"Keep lines", kl, "keep_lines", keeps});
                // s043: where it starts.
                static const std::vector<Choice> starts{{"0", "Anywhere"}, {"1", "Next column"}, {"2", "Next frame"},
                                                        {"3", "Next page"}, {"4", "Next right-hand page"}, {"5", "Next left-hand page"}};
                f.push_back({"Start", starts[static_cast<std::size_t>(s.start)].label, "pstart", starts});
                // s374: its level in the book's contents (the EPUB's nav).
                static const std::vector<Choice> cl{{"0", "Not in contents"}, {"1", "Level 1"}, {"2", "Level 2"}, {"3", "Level 3"}};
                f.push_back({"Contents level", cl[static_cast<std::size_t>(std::clamp(s.contents, 0, 3))].label, "contents", cl});
                // s045: bullets and numbering.
                static const std::vector<Choice> lt{{"0", "None"}, {"1", "Bullets"}, {"2", "Numbers"}};
                f.push_back({"List", lt[static_cast<std::size_t>(s.list.type)].label, "list_type", lt});
                if (s.list.type == ListType::Bullet) {
                    static const std::vector<Choice> bl{{"\u2022", "\u2022  Bullet"}, {"\u2013", "\u2013  Dash"}, {"\u25AA", "\u25AA  Square"},
                                                        {"\u25E6", "\u25E6  Circle"}, {"\u2713", "\u2713  Check"}, {"\u2605", "\u2605  Star"}};
                    std::string shown = s.list.bullet;
                    for (const auto& c : bl) if (c.id == s.list.bullet) shown = c.label;
                    f.push_back({"Bullet", shown, "list_bullet", bl});
                }
                if (s.list.type == ListType::Number) {
                    static const std::vector<Choice> nl{{"0", "1. 2. 3."}, {"1", "i. ii. iii."}, {"2", "I. II. III."},
                                                        {"3", "a. b. c."}, {"4", "A. B. C."}};
                    f.push_back({"Numbers", nl[static_cast<std::size_t>(s.list.numbering)].label, "list_num", nl});
                    // s047: past other paragraphs; a second level.
                    f.push_back({"Numbering", s.list.continues ? "Carries on" : "Restarts after others", "list_cont",
                                 {{"0", "Restarts after others"}, {"1", "Carries on"}}});
                    std::vector<Choice> lv;   // s253: as deep as an imported list goes
                    for (int k = 1; k <= 9; ++k) lv.push_back({std::to_string(k), std::to_string(k)});
                    f.push_back({"Level", std::to_string(s.list.level), "list_level", lv});
                    if (s.list.level > 1)   // s253: "1.2." -- the levels above first
                        f.push_back({"Number as", s.list.with_parent ? "With the levels above (1.2.)" : "Its own (2.)", "list_parent",
                                     {{"0", "Its own (2.)"}, {"1", "With the levels above (1.2.)"}}});
                }
                if (s.list.type != ListType::None) {   // s253: the bullet / number in a character style
                    std::vector<Choice> mc{{"", "Same as the text"}};
                    std::string shown = "Same as the text";
                    for (const auto& cid : d.ids_of<Style>()) {
                        const auto* c = d.as<Style>(cid);
                        if (c->kind != StyleKind::Character) continue;
                        mc.push_back({cid, c->name});
                        if (cid == s.list.marker_style) shown = c->name;
                    }
                    f.push_back({"Marker style", shown, "list_mstyle", mc});
                }
                if (s.list.type != ListType::None) {
                    std::vector<Choice> hc;
                    for (double v : {9.0, 12.0, 14.0, 18.0, 24.0, 36.0}) hc.push_back({pts(v), pt(v)});
                    f.push_back({"Hang", pt(s.list.hang), "list_hang", hc});
                }
                // s044: rules above / below.
                for (const auto& [name, r, k] : {std::tuple{"above", &s.rule_above, "rule_a"}, std::tuple{"below", &s.rule_below, "rule_b"}}) {
                    const std::string key = k, label = std::string(name) == "above" ? "Rule above" : "Rule below";
                    std::vector<Choice> wc{{"0", "None"}};
                    for (double w : {0.25, 0.5, 1.0, 2.0, 4.0, 6.0, 12.0}) wc.push_back({pts(w), pt(w)});
                    f.push_back({label, r->weight > 0 ? pt(r->weight) : "None", key + "_w", wc});
                    if (r->weight <= 0) continue;
                    const std::string cap = std::string(name) == "above" ? "Above" : "Below";
                    std::vector<Choice> col{{"", "Black"}};
                    for (const auto& sw : d.ids_of<Swatch>()) col.push_back({sw, d.as<Swatch>(sw)->name});
                    const auto* cur = d.as<Swatch>(r->color);
                    f.push_back({cap + " colour", cur ? cur->name : "Black", key + "_c", col});
                    f.push_back({cap + " tint", tint_text(r->tint), key + "_t", tint_choices()});
                    std::vector<Choice> oc;
                    for (double v : {0.0, 2.0, 4.0, 6.0, 9.0, 12.0, 18.0, 24.0}) oc.push_back({pts(v), pt(v)});
                    f.push_back({cap + " offset", pt(r->offset), key + "_o", oc});
                    f.push_back({cap + " width", r->text_width ? "Text" : "Column", key + "_x", {{"0", "Column"}, {"1", "Text"}}});
                }
            }
            {   // s037 / s046: built on another style (of its kind); what Enter starts next (paragraphs)
                std::vector<Choice> base_ch{{"", "None"}}, next_ch{{"", "Same style"}};
                for (const auto& o : d.ids_of<Style>()) {
                    const auto* os = d.as<Style>(o);
                    if (doc::can_base_on(d, sid, o)) base_ch.push_back({o, os->name});
                    if (para && os->kind == StyleKind::Paragraph && o != sid) next_ch.push_back({o, os->name});
                }
                const auto* base = d.as<Style>(s.based_on);
                const auto* nx = d.as<Style>(s.next);
                f.push_back({"Based on", base ? base->name : "None", "based_on", base_ch});
                if (base) {
                    std::string mine;
                    for (const auto& k : s.own) mine += (mine.empty() ? "" : ", ") + doc::style_field_label(k);
                    f.push_back({"Own settings", mine.empty() ? "None (all from " + base->name + ")" : mine});
                    if (!s.own.empty()) {
                        Field back{"", "", "style_base", {{"reset", "Reset to " + base->name}}};
                        back.buttons = true;
                        f.push_back(back);
                    }
                }
                if (para) f.push_back({"Next style", nx ? nx->name : "Same style", "next_style", next_ch});
                const auto kids = doc::style_descendants(d, sid);
                if (!kids.empty()) {
                    std::string names;
                    for (const auto& k : kids) names += (names.empty() ? "" : ", ") + d.as<Style>(k)->name;
                    f.push_back({"Styles on it", names});
                }
            }
            f.push_back({"Used", uses ? std::to_string(uses) + "×" : "Not used"});
            Field act{"", "", "style", {{"duplicate", "Duplicate"}}};
            if (!uses) act.choices.push_back({"delete", "Delete"});
            act.buttons = true;
            f.push_back(act);
            mark_typed(f, unit_pt(d.settings().units));   // s041
            for (auto& fl : f) fl.group = style_group(fl);   // s161
            if (d.as<Style>(s.based_on))   // s092: mark the rows that are its own
                for (auto& fl : f)
                    if (const auto k = doc::style_key_of_edit(fl.edit); !k.empty() && std::find(s.own.begin(), s.own.end(), k) != s.own.end())
                        fl.own = k;
            o.add({sid, G::Styles, s.name, uses ? "" : "Unused", th, f});
        }
    }

    // ── s343: table and cell styles, after the text styles ──────────────────
    {
        const auto pt = [](double v) { return pts(v) + " pt"; };
        std::vector<Choice> sw{{"", "None"}};
        for (const auto& id : d.ids_of<Swatch>()) sw.push_back({id, d.as<Swatch>(id)->name});
        const auto sw_name = [&](const std::string& id, const char* none) {
            const auto* x = d.as<Swatch>(id);
            return x ? x->name : std::string(none);
        };
        std::vector<Choice> wc{{"0", "None"}};
        for (double w : {0.25, 0.5, 1.0, 2.0, 3.0}) wc.push_back({pts(w), pt(w)});
        std::vector<Choice> ic;
        for (double w : {0.0, 2.0, 4.0, 6.0, 9.0}) ic.push_back({pts(w), pt(w)});
        std::vector<Choice> cells{{"", "None"}};
        for (const auto& id : d.ids_of<CellStyle>()) cells.push_back({id, d.as<CellStyle>(id)->name});
        const auto cell_name = [&](const std::string& id) {
            const auto* x = d.as<CellStyle>(id);
            return x ? x->name : std::string("None");
        };
        for (const auto& id : d.ids_of<TableStyle>()) {
            const auto& t = *d.as<TableStyle>(id);
            const int uses = doc::table_style_uses(d, id);
            std::vector<Field> f;
            Field name{"Name", t.name, "ts_name"};
            name.text = true;
            f.push_back(name);
            f.push_back({"Kind", "Table style"});
            f.push_back({"Grid", t.rule_w > 0 ? pt(t.rule_w) : "None", "ts_rule_w", wc});
            f.push_back({"Grid colour", sw_name(t.rule_color, "Black"), "ts_rule_color", [&] { auto c = sw; c[0] = {"", "Black"}; return c; }()});
            f.push_back({"Inset", pt(t.inset), "ts_inset", ic});
            f.push_back({"Header fill", sw_name(t.header_fill, "None"), "ts_header_fill", sw});
            if (!t.header_fill.empty()) f.push_back({"Header tint", tint_text(t.header_tint), "ts_header_tint", tint_choices()});
            f.push_back({"Alternate rows", sw_name(t.band_fill, "None"), "ts_band_fill", sw});
            if (!t.band_fill.empty()) {
                f.push_back({"Rows tint", tint_text(t.band_tint), "ts_band_tint", tint_choices()});
                f.push_back({"Every", std::to_string(t.band_every) + (t.band_every == 1 ? " row" : " rows"), "ts_band_every",
                             {{"1", "1 row"}, {"2", "2 rows"}, {"3", "3 rows"}}});
            }
            f.push_back({"Header cells", cell_name(t.header_cell), "ts_header_cell", cells});
            f.push_back({"Body cells", cell_name(t.body_cell), "ts_body_cell", cells});
            f.push_back({"Footer cells", cell_name(t.footer_cell), "ts_footer_cell", cells});
            f.push_back({"Left column", cell_name(t.left_cell), "ts_left_cell", cells});     // s346
            f.push_back({"Right column", cell_name(t.right_cell), "ts_right_cell", cells});
            f.push_back({"Used", uses ? std::to_string(uses) + (uses == 1 ? " table" : " tables") : "Not used"});
            Field act{"", "", "ts_act", {{"duplicate", "Duplicate"}, {"delete", "Delete"}}};
            act.buttons = true;
            f.push_back(act);
            for (auto& fl : f) {
                if (fl.edit == "ts_inset") { fl.unit = 1; fl.lo = 0; fl.hi = 500; }
                if (fl.edit == "ts_rule_w") { fl.unit = 1; fl.lo = 0; fl.hi = 72; }
                if (fl.edit == "ts_header_tint" || fl.edit == "ts_band_tint") { fl.percent = true; fl.lo = 1; fl.hi = 100; }
                fl.group = "Table style";
            }
            Thumb th{K::Table, 6, 4};   // s345: its specimen
            th.panels = 0;
            const auto ink = [&](const std::string& swid, double tintv) {
                const auto* x = d.as<Swatch>(swid);
                return x ? tint_rgb(doc::screen_rgb(*x), tintv) : Thumb::kNoFill;
            };
            th.rgb = ink(t.header_fill, t.header_tint);
            th.rgb2 = ink(t.band_fill, t.band_tint);
            th.rgb3 = d.as<Swatch>(t.rule_color) ? doc::screen_rgb(*d.as<Swatch>(t.rule_color)) : 0x222222;
            th.rule = t.rule_w;
            o.add({id, G::Styles, t.name, uses ? "Table" : "Table \u00b7 Unused", th, f});
        }
        for (const auto& id : d.ids_of<CellStyle>()) {
            const auto& c = *d.as<CellStyle>(id);
            const int uses = doc::cell_style_uses(d, id);
            std::vector<Field> f;
            Field name{"Name", c.name, "cs_name"};
            name.text = true;
            f.push_back(name);
            f.push_back({"Kind", "Cell style"});
            auto fc = sw;
            fc.insert(fc.begin(), Choice{"-", "Not set"});
            f.push_back({"Fill", c.fill ? sw_name(*c.fill, "None") : "Not set", "cs_fill", fc});
            if (c.fill && !c.fill->empty()) f.push_back({"Fill tint", tint_text(c.fill_tint), "cs_tint", tint_choices()});
            static const char* va[] = {"Top", "Middle", "Bottom"};
            f.push_back({"Words", c.valign ? va[std::clamp(*c.valign, 0, 2)] : "Not set", "cs_valign",
                         {{"-1", "Not set"}, {"0", va[0]}, {"1", va[1]}, {"2", va[2]}}});
            const auto& b0 = c.borders[0];
            bool same = true;
            for (const auto& bx : c.borders) same = same && bx == b0;
            std::vector<Choice> bw{{"-1", "Not set"}, {"0", "None"}};
            for (double w : {0.25, 0.5, 1.0, 2.0, 3.0}) bw.push_back({pts(w), pt(w)});
            f.push_back({"Border", !same ? std::string(kMixed) : b0.w < 0 ? "Not set" : b0.w == 0 ? "None" : pt(b0.w), "cs_border", bw});
            auto bc = sw;
            bc[0] = {"", "The grid's"};
            if (same && b0.w > 0) f.push_back({"Border colour", sw_name(b0.color, "The grid's"), "cs_border_color", bc});
            std::vector<Choice> ps{{"", "Not set"}};
            for (const auto& sid : d.ids_of<Style>())
                if (const auto* st = d.as<Style>(sid); st->kind == StyleKind::Paragraph) ps.push_back({sid, st->name});
            const auto* pst = d.as<Style>(c.para_style);
            f.push_back({"Paragraph style", pst ? pst->name : "Not set", "cs_para", ps});
            f.push_back({"Used", uses ? std::to_string(uses) + (uses == 1 ? " cell" : " cells") : "Not used"});
            Field act{"", "", "cs_act", {{"duplicate", "Duplicate"}, {"delete", "Delete"}}};
            act.buttons = true;
            f.push_back(act);
            for (auto& fl : f) {
                if (fl.edit == "cs_border") { fl.unit = 1; fl.lo = 0; fl.hi = 72; }
                if (fl.edit == "cs_tint") { fl.percent = true; fl.lo = 1; fl.hi = 100; }
                fl.group = "Cell style";
            }
            Thumb th{K::Table, 6, 4};   // s345: its cell among others
            th.panels = 1;
            {
                const auto* fx = c.fill ? d.as<Swatch>(*c.fill) : nullptr;
                th.rgb = fx ? tint_rgb(doc::screen_rgb(*fx), c.fill_tint) : Thumb::kNoFill;
                double heavy = -1;
                std::string bcol;
                for (const auto& b : c.borders) if (b.w > heavy) { heavy = b.w; bcol = b.color; }
                th.bold = heavy > 0.5;
                th.rule = 0.5;
                th.rgb3 = d.as<Swatch>(bcol) ? doc::screen_rgb(*d.as<Swatch>(bcol)) : 0x222222;
            }
            o.add({id, G::Styles, c.name, uses ? "Cell" : "Cell \u00b7 Unused", th, f});
        }
    }

    // ── Links & assets ──────────────────────────────────────────────────────
    {
        std::size_t i = 0;
        for (const auto& aid : d.ids_of<Asset>()) {
            const auto& a = *d.as<Asset>(aid);
            // Where it's placed, and how sharp it lands there: the SOFTEST
            // placement's effective ppi (s009: per frame, by its fit).
            std::vector<Doc::Id> on;
            double ppi_low = 0;
            for (const auto& fid : d.ids_of<Frame>()) {
                const auto& f = *d.as<Frame>(fid);
                if (f.asset != aid) continue;
                if (d.as<Page>(f.owner) && std::find(on.begin(), on.end(), f.owner) == on.end())
                    on.push_back(f.owner);
                const double p = effective_ppi(f, a);
                if (p > 0 && (ppi_low == 0 || p < ppi_low)) ppi_low = p;
            }
            std::sort(on.begin(), on.end(),
                      [&](const Doc::Id& x, const Doc::Id& y) { return d.page_index(x) < d.page_index(y); });
            std::string ppi = "—";
            if (a.px_w == 0) ppi = "Vector";
            else if (ppi_low > 0) ppi = std::to_string(static_cast<int>(std::lround(ppi_low)));
            const bool low = ppi_low > 0 && ppi_low < kLowPpi;

            const LinkStatus st = link_status(a, dir);
            const bool bad = st == LinkStatus::Missing || st == LinkStatus::EmbeddedMissing;
            std::string badge = bad ? "Missing" : st == LinkStatus::Modified ? "Modified" : low ? "Low res" : "";

            // What can be done to it (buttons in the inspector).
            std::vector<Choice> acts{{"relink", "Relink…"}};
            if (st == LinkStatus::Modified) acts.push_back({"update", "Update"});
            if (!a.embedded && !bad) acts.push_back({"embed", "Embed"});
            if (a.embedded && !a.source.empty()) acts.push_back({"unembed", "Unembed"});

            const double aw = a.px_w ? a.px_w : 1, ah = a.px_h ? a.px_h : 1;
            Thumb th{K::Image, aw, ah, tint(i++), bad};
            if (!bad) { th.file = resolve_asset(a, dir); th.stamp = file_stamp(th.file); }
            std::vector<Field> fields{
                {"Link", a.embedded ? "Embedded" : "Linked"},
                {"Status", link_status_text(st)},
                {"File", a.path},
                {"Color", a.color},
                {"Pixels", a.px_w ? std::to_string(a.px_w) + " × " + std::to_string(a.px_h) : "Vector"},
                {"Effective ppi", ppi + (low ? "  (low)" : "")},
                {"Placed", folios(d, on)}};
            if (a.embedded && !a.source.empty()) fields.insert(fields.begin() + 3, Field{"From", a.source});
            Field act{"", "", "asset", acts};
            act.buttons = true;
            fields.push_back(act);
            o.add({aid, G::Assets, a.name, badge, th, fields});
        }
    }

    // ── Colors ──────────────────────────────────────────────────────────────
    for (const auto& sid : d.ids_of<Swatch>()) {
        const auto& s = *d.as<Swatch>(sid);
        std::string badge = s.model == ColorModel::Spot ? "Spot" : (s.model == ColorModel::RGB ? "RGB" : "");
        std::string type = s.model == ColorModel::Spot ? "Spot"
                         : s.model == ColorModel::RGB  ? "Process (converts at output)" : "Process";
        // s052: how much it's used, and a heading by kind -- spot inks
        // apart, RGB apart (it converts at output: the CMYK report's list).
        const int uses = doc::swatch_uses(d, sid);
        std::string used = uses == 0 ? "Unused" : uses == 1 ? "1 place" : std::to_string(uses) + " places";
        // Black is what text with no colour prints in, Paper the page itself.
        if (s.name == "Black") used = uses == 0 ? "Text (default)" : "Text, " + used;
        if (s.name == "Paper" && uses == 0) used = "The page";
        const std::string group = s.model == ColorModel::Spot ? "Spot inks"
                                : s.model == ColorModel::RGB  ? "RGB \u2014 converts at output"
                                : s.model == ColorModel::Gray ? "Gray" : "Process (CMYK)";
        // s058: edit it, copy it, delete it (when nothing uses it).
        Field act{"", "", "swatch", {{"edit", "Edit\u2026"}, {"duplicate", "Duplicate"}, {"mine", "Add to My Library"}}};   // s172: mine
        if (uses == 0 && s.name != "Black" && s.name != "Paper") act.choices.push_back({"delete", "Delete"});
        act.buttons = true;
        std::vector<Field> fields{{"Model", model_text(s.model)}, {"Value", swatch_value(s)}, {"Used", used}, {"Type", type}};
        if (!s.from.empty()) fields.push_back({"From", s.from});   // s171: the library it was taken from
        fields.push_back(act);
        o.add({sid, G::Colors, s.name, badge, {K::Swatch, 1, 1, doc::screen_rgb(s)}, fields, group});
    }

    // ── Layers (s308): top first, as they stack ─────────────────────────────
    {
        const auto ls = doc::layers(d);
        const auto active = d.active_layer();
        for (auto it = ls.rbegin(); it != ls.rend(); ++it) {
            const auto& l = *d.as<Layer>(*it);
            const int n = doc::frames_on_layer(d, *it);
            std::string badge = *it == active ? "Active" : "";
            if (!l.visible) badge = badge.empty() ? "Hidden" : badge + " \u00b7 Hidden";
            else if (!l.print) badge = badge.empty() ? "Non-printing" : badge + " \u00b7 Non-printing";
            Field name{"Name", l.name, "lname"};
            name.text = true;
            std::vector<Field> fields{name,
                                      {"Visible", l.visible ? "Shown" : "Hidden", "lvis", {{"1", "Shown"}, {"0", "Hidden"}}},
                                      {"Locked", l.locked ? "Locked" : "No", "llock", {{"0", "No"}, {"1", "Locked"}}},
                                      {"Prints", l.print ? "Yes" : "No", "lprint", {{"1", "Yes"}, {"0", "No"}}},
                                      {"Colour", doc::layer_color_name(l.color), "layer_color", layer_color_choices()},   // s338
                                      {"Frames", n == 1 ? "1 frame" : std::to_string(n) + " frames"}};
            Field act{"", "", "layer", {}};
            if (*it != active) act.choices.push_back({"active", "Make Active"});
            act.choices.push_back({"picked", "Move Picked Frames Here"});
            if (it != ls.rbegin()) act.choices.push_back({"up", "Move Up"});
            if (std::next(it) != ls.rend()) act.choices.push_back({"down", "Move Down"});
            act.choices.push_back({"new", "New Layer"});
            if (ls.size() > 1) {
                act.choices.push_back({"delete_keep", "Delete, Keep Frames"});
                act.choices.push_back({"delete", n ? "Delete with Its Frames" : "Delete"});
            }
            act.buttons = true;
            fields.push_back(act);
            Thumb lth{K::Section, 1, 1};   // s341: its colour, for the row's chip ("" the usual blue)
            lth.rgb = 0x3585e3;
            {
                Frame probe;
                probe.layer = *it;
                double c3[3];
                if (doc::layer_rgb(d, probe, c3))
                    lth.rgb = (static_cast<std::uint32_t>(std::lround(c3[0] * 255)) << 16) | (static_cast<std::uint32_t>(std::lround(c3[1] * 255)) << 8) |
                              static_cast<std::uint32_t>(std::lround(c3[2] * 255));
            }
            o.add({*it, G::Layers, l.name, badge, lth, fields});
        }
        if (ls.empty()) {   // s376 (Scott): no layers made yet -- every frame is on the one the page has; it shows as Layer 1
            const auto n = d.ids_of<Frame>().size();
            Field act{"", "", "layer", {{"new", "New Layer"}}};
            act.buttons = true;
            Thumb lth{K::Section, 1, 1};
            lth.rgb = 0x3585e3;
            o.add({"layer.default", G::Layers, "Layer 1", "Active", lth,
                   {{"Name", "Layer 1"}, {"Frames", n == 1 ? "1 frame" : std::to_string(n) + " frames"}, act}});
        }
    }

    // ── Footnotes (s115): each one, story by story, in order ────────────────
    for (const auto& sid : d.ids_of<Story>()) {
        const auto& st = *d.as<Story>(sid);
        const std::string sname = st.name.empty() ? sid : st.name;
        int n = 0;
        for (int p = 0; p < static_cast<int>(st.paras.size()); ++p) {
            const auto& para = st.paras[static_cast<std::size_t>(p)];
            for (int k = 0; k < static_cast<int>(para.notes.size()); ++k) {
                ++n;
                const auto& words = para.notes[static_cast<std::size_t>(k)].text;
                // Its paragraph's opening words, marks left out (context: where it is).
                std::string in;
                for (std::size_t i = 0; i < para.text.size() && in.size() < 48;) {
                    const auto c = static_cast<unsigned char>(para.text[i]);
                    if (c == 0xEE) { i += 3; continue; }   // a marker / a mark (U+E0xx)
                    in += para.text[i++];
                }
                if (in.size() < para.text.size()) {
                    while (!in.empty() && (static_cast<unsigned char>(in.back()) & 0xC0) == 0x80) in.pop_back();   // whole characters
                    if (!in.empty()) in.pop_back();
                    in += "\u2026";
                }
                // s116: one paragraph -- typed here; several -- shown, edited in the text.
                const bool paras = words.find('\n') != std::string::npos;
                Field w{paras ? "Words (\u00b6 " + std::to_string(std::count(words.begin(), words.end(), '\n') + 1) + ")" : "Words",
                        words, paras ? "" : "note_words"};
                w.text = !paras;
                Field go{"", "", "note", {{"show", "Show in the Text"}}};
                go.buttons = true;
                Thumb th{K::Text, 6, 9};
                th.sample = words.empty() ? std::string("(no words yet)") : words;
                o.add({note_item_id(sid, p, k), G::Notes, "Note " + std::to_string(n) + " \u00b7 " + sname,
                       words.empty() ? "Empty" : "", th,
                       {w, {"Story", sname}, {"Number", std::to_string(n) + " in the story"}, {"In", in.empty() ? "\u2014" : in}, go}});
            }
        }
    }

    // ── s339: Hyperlinks -- each target once, its uses ──────────────────────
    for (const auto& u : doc::link_uses(d)) {
        const auto& first = u.uses.front();
        const std::string where = doc::link_where(d, u.target);
        const int n = static_cast<int>(u.uses.size());
        Field to{"Goes to", u.target, "link_to"};
        to.text = true;
        std::string words;
        for (const auto& l : u.uses) {
            if (!words.empty()) words += " \u00b7 ";
            words += "\u201c" + l.words + "\u201d";
            if (words.size() > 160) { words += " \u2026"; break; }
        }
        const auto* st = d.as<Story>(first.story);
        Field act{"", "", "link_act", {{"first", "Show First"}, {"remove", "Remove Link"}}};
        act.buttons = true;
        Thumb th{K::Text, 6, 9};
        th.sample = first.words;
        o.add({"link:" + u.target, G::Links, where, u.broken ? "Broken" : n > 1 ? std::to_string(n) + " uses" : "", th,
               {to, {"Shows as", where}, {"Used", n == 1 ? "Once" : std::to_string(n) + " times"}, {"Words", words},
                {"First in", (st ? st->name : first.story) + (first.row >= 0 ? " (a table)" : "")}, act}});
    }

    // ── Generated lists ─────────────────────────────────────────────────────
    for (const auto& lid : d.ids_of<GenList>()) {
        const auto& l = *d.as<GenList>(lid);
        int now = 0;
        std::string from;
        for (const auto& st : l.from_styles) {
            now += used[st];
            from += (from.empty() ? "" : ", ") + style_name(d, st);
        }
        if (l.kind == ListKind::Index) {   // s135: an index counts its marks
            now = 0;
            for (const auto& sid : d.ids_of<Story>())
                for (const auto& p : d.as<Story>(sid)->paras) now += static_cast<int>(p.index.size());
        }
        const bool never = l.built_entries < 0;
        bool stale = !never && l.kind == ListKind::Contents && l.built_entries != now;   // s140: a bibliography's lines aren't its paragraphs either   // s138: an index counts entries, not marks -- its staleness is stale_lists' alone
        std::string built = never ? "Never" : stale ? "Stale — built with " + std::to_string(l.built_entries)
                                                    : "Current";
        if (stale_lists && !never) {   // s135: an index too; s140: and a bibliography   // s089: what Build would change
            const auto it = stale_lists->find(lid);
            stale = it != stale_lists->end();
            built = stale ? "Out of date — " + it->second : "Current";
        }
        // s088: the styles it gathers, by level -- add one (the next level), take one out.
        std::string levels;
        for (std::size_t k = 0; k < l.from_styles.size(); ++k)
            levels += (levels.empty() ? "" : "  ·  ") + (l.from_styles.size() > 1 ? std::to_string(k + 1) + " " : std::string()) +
                      style_name(d, l.from_styles[k]);
        std::vector<Choice> add_ch;
        for (const auto& s : d.ids_of<Style>())
            if (d.as<Style>(s)->kind == StyleKind::Paragraph &&
                std::find(l.from_styles.begin(), l.from_styles.end(), s) == l.from_styles.end())
                add_ch.push_back({s, d.as<Style>(s)->name});
        Field add{l.kind == ListKind::Bibliography ? "Add style" : "Add level", "Choose a style…", "list_add", add_ch};   // s140: a bibliography gathers styles, not levels
        Field drop{"", "", "list_remove", {}};
        drop.buttons = true;
        for (const auto& s : l.from_styles) drop.choices.push_back({s, "− " + style_name(d, s)});
        // s090: each level's entry style (Automatic = found or made by Build), and page numbers.
        std::vector<Field> entry_rows;
        if (l.kind == ListKind::Contents) {
            for (std::size_t k = 0; k < l.from_styles.size(); ++k) {
                const std::string lv = std::to_string(k + 1);
                std::vector<Choice> ch{{lv + ":", "Automatic"}};
                for (const auto& s : d.ids_of<Style>())
                    if (d.as<Style>(s)->kind == StyleKind::Paragraph) ch.push_back({lv + ":" + s, d.as<Style>(s)->name});
                const std::string cur = k < l.entry_styles.size() ? l.entry_styles[k] : std::string{};
                const auto* cs = d.as<Style>(cur);
                entry_rows.push_back({l.from_styles.size() > 1 ? "Level " + lv + " in" : "Entries in", cs ? cs->name : "Automatic",
                                      "list_entry", ch});
            }
            entry_rows.push_back({"Page numbers", l.numbers ? "Yes" : "No", "list_numbers", {{"1", "Yes"}, {"0", "No"}}});
        }
        if (l.kind == ListKind::Bibliography)   // s142: its order
            entry_rows.push_back({"Order", l.cite_order ? "First cited" : "Alphabetical", "list_cite_order", {{"0", "Alphabetical"}, {"1", "First cited"}}});
        if (l.kind == ListKind::Index) {   // s138: an index's two levels -- entries and the sub-entries under them
            for (int k = 0; k < 2; ++k) {
                const std::string lv = std::to_string(k + 1);
                std::vector<Choice> ch{{lv + ":", "Automatic"}};
                for (const auto& s2 : d.ids_of<Style>())
                    if (d.as<Style>(s2)->kind == StyleKind::Paragraph) ch.push_back({lv + ":" + s2, d.as<Style>(s2)->name});
                const std::string cur = static_cast<std::size_t>(k) < l.entry_styles.size() ? l.entry_styles[static_cast<std::size_t>(k)] : std::string{};
                const auto* cs = d.as<Style>(cur);
                entry_rows.push_back({k == 0 ? "Entries in" : "Sub-entries in", cs ? cs->name : "Automatic", "list_entry", ch});
            }
            entry_rows.push_back({"Page numbers", l.numbers ? "Yes" : "No", "list_numbers", {{"1", "Yes"}, {"0", "No"}}});
        }
        Item it{lid, G::Generated, l.name, stale || never ? "Stale" : "", {K::Generated, 6, 9, 0, stale || never},
               {{"From", from.empty() ? "—" : levels},
                {"Entries", std::to_string(now)},
                {"Built", built},
                {"Placed", l.placed_on.empty() ? "—" : "Page " + d.folio(l.placed_on)},
                add,
                drop,
                [&] {   // s087: Build -- writes the entries, with their folios, into the list's story
                    Field act{"", "", "genlist", {}};
                    if (!l.story.empty() || !l.placed_on.empty())   // s140: every kind builds
                        act.choices.push_back({"build", never ? "Build" : "Rebuild"});
                    act.buttons = true;
                    return act;
                }()}};
        // s090: the entry rows before the Build action
        it.fields.insert(it.fields.end() - 1, entry_rows.begin(), entry_rows.end());
        if (l.kind == ListKind::Index) {   // s135: made from index marks, not styles -- no levels to pick
            std::erase_if(it.fields, [](const Field& f) { return f.edit == "list_add" || f.edit == "list_remove"; });
            for (auto& f : it.fields)
                if (f.label == "From") f.value = "Index marks";
                else if (f.label == "Entries") f.label = "Marks";
        }
        o.add(std::move(it));
    }

    return o;
}

// s021: tints / opacities, 100% down (opacity also 0%).
std::vector<Choice> tint_choices(int least) {
    std::vector<Choice> c;
    for (int t : tint_steps()) c.push_back({std::to_string(t), std::to_string(t) + "%"});
    if (least == 0) c.push_back({"0", "0%"});
    return c;
}

std::vector<Choice> turn_ref_choices() {   // s231: the nine places a turn is about
    return {{"0", "Top left"}, {"1", "Top"}, {"2", "Top right"}, {"3", "Left"}, {"4", "Centre"}, {"5", "Right"},
            {"6", "Bottom left"}, {"7", "Bottom"}, {"8", "Bottom right"}};
}

std::vector<Item> frame_items(const Doc& d, const std::vector<std::string>& ids, const std::string& dir) {
    std::vector<Item> out;
    for (const auto& id : ids) {
        const auto* f = d.as<Frame>(id);
        if (!f) continue;
        const char* kind = f->kind == FrameKind::Text ? "Text" : f->kind == FrameKind::Image ? "Image" : "Shape";
        std::string on = d.as<Page>(f->owner) ? "Page " + d.folio(f->owner) : master_label(d, f->owner);
        std::vector<Field> fields{{"Kind", kind}, {"On", on}};
        if (const auto ls = doc::layers(d); !ls.empty()) {   // s308: its layer, and the others to move it to
            std::vector<Choice> lc;
            for (auto it = ls.rbegin(); it != ls.rend(); ++it) lc.push_back({*it, d.as<Layer>(*it)->name});
            const auto* l = doc::layer_of(d, *f);
            fields.push_back({"Layer", l ? l->name : "", "flayer", lc});
        }
        // s210: what it holds -- a shape made a text or picture frame, and back
        fields.push_back({"Content", f->on_path && f->kind == FrameKind::Text ? "Text on path"   // s217
                                     : f->kind == FrameKind::Text ? "Text" : f->kind == FrameKind::Image ? "Picture" : "None", "content",
                          {{"0", "Text"}, {"3", "Text on path"}, {"1", "Picture"}, {"2", "None"}}});
        if (f->on_path && f->kind == FrameKind::Text) {   // s217: where along the path it starts
            std::vector<Choice> sc;
            for (double v : {0.0, 6.0, 12.0, 18.0, 24.0, 36.0, 48.0, 72.0, 96.0, 144.0}) sc.push_back({pts(v), pts(v) + " pt"});
            fields.push_back({"Path start", pts(f->path_from) + " pt", "path_from", sc});
            {   // s221: where it stops -- the path's end, or short of it
                const double len = doc::path_track(*f).length();
                std::vector<Choice> ec{{"0", "End of path"}};
                for (double q : {0.25, 0.5, 0.75}) {
                    const double v = std::round(len * q);
                    if (v > f->path_from + 1) ec.push_back({pts(v), pts(v) + " pt"});
                }
                fields.push_back({"Path end", f->path_to > 0 ? pts(doc::path_end(*f, doc::path_track(*f))) + " pt" : std::string("End of path"),
                                  "path_to", ec});
            }
            // s218: its side of the path, and what of the line sits on it
            fields.push_back({"Side", f->path_flip ? "Flipped" : "As drawn", "path_flip", {{"0", "As drawn"}, {"1", "Flipped"}}});
            static const char* on[] = {"Baseline", "Middle", "Top", "Bottom"};
            fields.push_back({"On the path", on[std::clamp(f->path_align, 0, 3)], "path_align",
                              {{"0", "Baseline"}, {"1", "Middle"}, {"2", "Top"}, {"3", "Bottom"}}});
            static const char* fx[] = {"Rainbow", "Skew", "3D Ribbon", "Stair Step", "Gravity"};   // s223 (s224 Gravity)
            fields.push_back({"Effect", fx[std::clamp(f->path_effect, 0, 4)], "path_effect",
                              {{"0", "Rainbow"}, {"1", "Skew"}, {"2", "3D Ribbon"}, {"3", "Stair Step"}, {"4", "Gravity"}}});
            // s225: room round turns toward the words
            fields.push_back({"Corner spacing", f->path_spacing > 0 ? pts(f->path_spacing) + " pt" : std::string("None"), "path_spacing",
                              {{"0", "None"}, {"3", "3 pt"}, {"6", "6 pt"}, {"9", "9 pt"}, {"12", "12 pt"}}});
        }
        {   // s197: its outline -- a rectangle and an oval trade places (s210: any frame's)
            if (f->shape == ShapeKind::Path) {
                const bool line = f->open && f->path.size() == 2;
                fields.push_back({"Shape", line ? std::string("Line")
                                       : !f->subs.empty() ? "Compound path, " + std::to_string(f->subs.size() + 1) + " parts"   // s212
                                                : (f->open ? "Open path, " : "Closed path, ") + std::to_string(f->path.size()) + " points"});
            } else {
                fields.push_back({"Shape", f->shape == ShapeKind::Oval ? "Oval" : "Rectangle", "shape", {{"0", "Rectangle"}, {"1", "Oval"}}});
            }
        }
        // One compact row (Scott): X Y W H over their values, inches.
        const auto U = d.settings().units;   // s073
        // s154: X / Y from the rulers' zero (the origin and the dragged zero point).
        const Zero z = ruler_zero(d, f->owner, f->side);
        Field box{"Bounds (" + unit_name(U) + ")", length_in(f->x - z.x, U) + "\t" + length_in(f->y - z.y, U) + "\t" + length_in(f->w, U) + "\t" +
                                                       length_in(f->h, U)};
        box.cols = {"X", "Y", "W", "H"};
        box.edit = "bounds";   // s041: each typed
        fields.push_back(box);
        {   // s231: its turn -- typed or picked; about the reference place (the Shell fills which)
            const auto deg = [](double v) {
                std::ostringstream o;
                o << std::round(v * 100) / 100 << "\u00B0";
                return o.str();
            };
            std::vector<Choice> rc;
            for (int v : {0, 15, 30, 45, 90, 180, -15, -30, -45, -90}) rc.push_back({std::to_string(v), deg(v)});
            fields.push_back({"Rotation", deg(f->rot), "rot", rc});
            std::vector<Choice> shc;
            for (int v : {0, 5, 10, 15, 20, 30, -5, -10, -15, -20, -30}) shc.push_back({std::to_string(v), deg(v)});
            fields.push_back({"Shear", deg(f->shear), "shear", shc});
            // s234: its scale with contents -- across and down
            const auto pc = [](double v) {
                std::ostringstream o;
                o << std::round(v * 1000) / 10 << "%";
                return o.str();
            };
            std::vector<Choice> scc;
            for (int v : {25, 50, 75, 100, 125, 150, 200, 300, 400}) scc.push_back({std::to_string(v), std::to_string(v) + "%"});
            fields.push_back({"Scale across", pc(f->sx), "scale_x", scc});
            fields.push_back({"Scale down", pc(f->sy), "scale_y", scc});
            fields.push_back({"Turn about", "Centre", "turn_ref", turn_ref_choices()});
            Field act{"", "", "turn", {{"ccw", "\u21BA 90\u00B0"}, {"cw", "\u21BB 90\u00B0"}, {"fliph", "Flip \u2194"}, {"flipv", "Flip \u2195"},
                                       {"unscale", "100%"}}};
            act.buttons = true;
            fields.push_back(act);
        }
        std::string title = std::string(kind) + " frame";
        if (f->kind == FrameKind::Shape && f->shape != ShapeKind::Rect)   // s197
            title = f->shape == ShapeKind::Oval ? "Oval" : f->open && f->path.size() == 2 ? "Line" : "Path";
        // s016: fill and stroke, from the swatches.
        {
            std::vector<Choice> sw{{"", "None"}};
            for (const auto& id : d.ids_of<Swatch>()) sw.push_back({id, d.as<Swatch>(id)->name});
            const auto name = [&](const std::string& id) { const auto* x = d.as<Swatch>(id); return x ? x->name : std::string("None"); };
            fields.push_back({"Fill", name(f->fill), "fill", sw});
            if (!f->fill.empty()) fields.push_back({"Fill tint", tint_text(f->fill_tint), "fill_tint", tint_choices()});   // s021
            fields.push_back({"Stroke", name(f->stroke), "stroke", sw});
            if (!f->stroke.empty()) fields.push_back({"Stroke tint", tint_text(f->stroke_tint), "stroke_tint", tint_choices()});
            if (!f->stroke.empty()) {
                std::vector<Choice> wc;
                for (double w : {0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0, 4.0, 6.0}) wc.push_back({pts(w), pts(w) + " pt"});
                fields.push_back({"Weight", pts(f->stroke_w) + " pt", "stroke_w", wc});
                // s204: the stroke's style
                static const char* dashes[] = {"Solid", "Dashed", "Dotted"};
                fields.push_back({"Dash", dashes[std::clamp(f->dash, 0, 2)], "dash", {{"0", "Solid"}, {"1", "Dashed"}, {"2", "Dotted"}}});
                static const char* caps[] = {"Butt", "Round", "Square"};
                if (f->dash != 2) fields.push_back({"Line ends", caps[std::clamp(f->cap, 0, 2)], "cap", {{"0", "Butt"}, {"1", "Round"}, {"2", "Square"}}});
                static const char* joins[] = {"Mitre", "Round", "Bevel"};
                const bool open = f->kind == FrameKind::Shape && f->shape == ShapeKind::Path && f->open;
                if (!(open && f->path.size() == 2))
                    fields.push_back({"Corners", joins[std::clamp(f->join, 0, 2)], "join", {{"0", "Mitre"}, {"1", "Round"}, {"2", "Bevel"}}});
                if (open) {   // an open path's two ends
                    static const char* ends[] = {"None", "Arrow", "Circle", "Bar"};
                    const std::vector<Choice> ec{{"0", "None"}, {"1", "Arrow"}, {"2", "Circle"}, {"3", "Bar"}};
                    fields.push_back({"Start", ends[std::clamp(f->end_a, 0, 3)], "end_a", ec});
                    fields.push_back({"End", ends[std::clamp(f->end_b, 0, 3)], "end_b", ec});
                }
            }
        }
        if (!(f->kind == FrameKind::Shape && f->shape != ShapeKind::Rect)) {   // s205: rounded corners (a box's)
            std::vector<Choice> rc;
            for (double v : {0.0, 3.0, 6.0, 9.0, 12.0, 18.0, 24.0, 36.0}) rc.push_back({pts(v), v > 0 ? pts(v) + " pt" : std::string("Square")});
            fields.push_back({"Corner radius", f->radius > 0 ? pts(f->radius) + " pt" : std::string("Square"), "radius", rc});
        }
        fields.push_back({"Opacity", tint_text(f->opacity), "opacity", tint_choices(0)});   // s021
        {   // s375 (Scott): effects -- a drop shadow, a feathered edge, a blur
            const auto& e = f->fx;
            const auto ptv = [&](double v, const char* none) { return v > 0 ? pts(v) + " pt" : std::string(none); };
            const auto presets = [&](std::initializer_list<double> vs, const char* none) {
                std::vector<Choice> c;
                for (double v : vs) c.push_back({pts(v), v > 0 ? pts(v) + " pt" : std::string(none)});
                return c;
            };
            fields.push_back({"Shadow", e.shadow ? "On" : "Off", "fx_shadow", {{"0", "Off"}, {"1", "On"}}});
            if (e.shadow) {
                std::vector<Choice> sw{{"", "Black"}};
                for (const auto& id : d.ids_of<Swatch>()) sw.push_back({id, d.as<Swatch>(id)->name});
                const auto* ss = d.as<Swatch>(e.shadow_swatch);
                fields.push_back({"Shadow colour", ss ? ss->name : std::string("Black"), "fx_swatch", sw});
                fields.push_back({"Shadow opacity", tint_text(e.shadow_opacity), "fx_sop", tint_choices(0)});
                fields.push_back({"Shadow across", pts(e.shadow_dx) + " pt", "fx_sdx", presets({-6, -4, -2, 0, 2, 4, 6, 9}, "0 pt")});
                fields.push_back({"Shadow down", pts(e.shadow_dy) + " pt", "fx_sdy", presets({-6, -4, -2, 0, 2, 4, 6, 9}, "0 pt")});
                fields.push_back({"Shadow size", ptv(e.shadow_size, "Hard"), "fx_ssize", presets({0, 2, 5, 9, 14, 24}, "Hard")});
            }
            fields.push_back({"Feather", ptv(e.feather, "None"), "fx_feather", presets({0, 3, 6, 12, 18, 36}, "None")});
            fields.push_back({"Blur", ptv(e.blur, "None"), "fx_blur", presets({0, 1, 2, 4, 8, 16}, "None")});
        }
        // s025: a master's item shows on both sides, or one; a page's copy
        // of one says so and can go back.
        if (const auto* m = d.as<Master>(f->owner)) {
            static const char* sides[] = {"Every page", "Right pages", "Left pages"};
            std::vector<Choice> ch{{"0", "Every page"}, {"1", "Right pages"}, {"2", "Left pages"}};
            if (m->facing && m->folds.empty()) ch.push_back({"3", "Across the spine"});   // s155
            fields.push_back({"Shows on", f->across ? "Across the spine" : sides[static_cast<int>(f->side)], "side", ch});
        }
        {   // s018: text wrap -- how this frame pushes OTHER frames' text aside.
            static const char* names[] = {"None", "Around", "Jump", "Shape"};
            std::vector<Choice> wc{{"0", "None"}, {"1", "Around"}, {"2", "Jump"}};
            if (f->kind == FrameKind::Image || doc::has_outline(*f)) wc.push_back({"3", "Shape"});   // s173: the picture's own outline; s200: a shape's
            fields.push_back({"Wrap", names[static_cast<int>(f->wrap)], "wrap", wc});
            if (f->wrap == Wrap::Shape && f->kind == FrameKind::Image) {
                const auto* a = d.as<Asset>(f->asset);
                if (!a || a->shape.empty())
                    fields.push_back({"Shape", "Nothing to trace \u2014 wraps the frame"});
            }
            if (f->wrap != Wrap::None) {
                std::vector<Choice> oc;
                for (double v : {0.0, 3.0, 6.0, 9.0, 12.0, 18.0, 24.0, 36.0}) oc.push_back({pts(v), pts(v) + " pt"});
                fields.push_back(sides_row("Wrap offset (pt)", f->wrap_off, "wrap_off", oc));   // s067: per side
            }
        }
        if (f->kind == FrameKind::Text) {
            const auto* st = d.as<Story>(f->story);
            fields.push_back({"Story", st ? st->name : "\u2014"});
            const auto [at, n] = thread_place(d, id);
            fields.push_back({"Thread", n > 1 ? std::to_string(at) + " of " + std::to_string(n) : "Not threaded"});
            // s012: columns.
            const int cols = column_count(*f);
            std::vector<Choice> cc;
            for (int k = 1; k <= 6; ++k) cc.push_back({std::to_string(k), std::to_string(k)});
            fields.push_back({"Columns", std::to_string(cols), "columns", cc});
            if (cols > 1) {
                std::vector<Choice> gc;
                for (double g : {6.0, 9.0, 12.0, 14.0, 18.0, 24.0, 36.0}) gc.push_back({pts(g), pts(g) + " pt"});
                fields.push_back({"Gutter", pts(f->gutter) + " pt", "gutter", gc});
                // s067: Widths -- each column's width typed (points), one
                // column each; the ratio presets ("=2:1") in a menu beside.
                std::vector<Choice> wc{{"=", "Equal"}};
                if (cols == 2) for (const char* p : {"2:1", "1:2", "3:2", "2:3", "3:1", "1:3"}) wc.push_back({std::string("=") + p, std::string(p).replace(1, 1, " : ")});
                if (cols == 3) for (const char* p : {"2:1:1", "1:2:1", "1:1:2"}) {
                    std::string l = p;
                    for (std::size_t i = 0; (i = l.find(':', i)) != std::string::npos; i += 3) l.replace(i, 1, " : ");
                    wc.push_back({std::string("=") + p, l});
                }
                Field widths{"Widths (pt)", "", "colw", wc};
                for (int c = 0; c < cols; ++c) {
                    widths.value += (c ? "\t" : "") + pts(std::round(column_width(*f, c) * 10) / 10);
                    widths.cols.push_back(std::to_string(c + 1));
                }
                fields.push_back(widths);
                fields.push_back({"Balance", f->balance ? "On" : "Off", "balance", {{"0", "Off"}, {"1", "On"}}});
                // s055: a rule between the columns -- its weight, then (when on) its ink and inset.
                {
                    const auto& r = f->col_rule;
                    std::vector<Choice> wc{{"0", "None"}};
                    for (double v : {0.25, 0.5, 0.75, 1.0, 1.5, 2.0}) wc.push_back({pts(v), pts(v) + " pt"});
                    fields.push_back({"Column rule", r.weight > 0 ? pts(r.weight) + " pt" : "None", "col_rule", wc});
                    if (r.weight > 0) {
                        std::vector<Choice> sw{{"", "Black"}};
                        for (const auto& sid : d.ids_of<Swatch>()) sw.push_back({sid, d.as<Swatch>(sid)->name});
                        const auto* cur = d.as<Swatch>(r.color);
                        fields.push_back({"Rule colour", cur ? cur->name : "Black", "col_rule_color", sw});
                        fields.push_back({"Rule tint", tint_text(r.tint), "col_rule_tint", tint_choices()});
                        std::vector<Choice> ic;
                        for (double v : {0.0, 3.0, 6.0, 9.0, 12.0, 18.0, 24.0}) ic.push_back({pts(v), pts(v) + " pt"});
                        fields.push_back({"Rule inset", pts(r.inset) + " pt", "col_rule_inset", ic});
                    }
                }
            }
            // s275: on a master -- its header, its footer, or neither.
            if (d.as<Master>(f->owner))
                fields.push_back({"Role", f->role == 1 ? "Header" : f->role == 2 ? "Footer" : "None", "frole",
                                  {{"0", "None"}, {"1", "Header"}, {"2", "Footer"}}});
            // s069: other frames' wrap -- pushes this text, or not.
            fields.push_back({"Others' wrap", f->ignore_wrap ? "Ignored" : "Pushes the text", "ignore_wrap",
                              {{"0", "Pushes the text"}, {"1", "Ignored"}}});
            {   // s048: the height follows the text (the last frame of a thread, one column).
                const bool can = f->next.empty() && column_count(*f) == 1;
                static const std::vector<Choice> as{{"0", "Off"}, {"1", "Height"}, {"2", "Width"}, {"3", "Height and width"}};   // s254
                const std::string shown = f->autosize ? as[static_cast<std::size_t>(1 + std::clamp(f->autosize_dims, 0, 2))].label : "Off";
                fields.push_back({"Auto-size", f->autosize && !can ? shown + " (not here)" : shown, "autosize", as});
                if (f->autosize && f->autosize_dims != 1) {
                    static const std::vector<Choice> from{{"0", "Top"}, {"1", "Centre"}, {"2", "Bottom"}};
                    fields.push_back({"Keeps its", from[static_cast<std::size_t>(std::clamp(f->autosize_from, 0, 2))].label, "autosize_from", from});
                    std::vector<Choice> mins{{"0", "None"}};
                    for (double v : {36.0, 72.0, 144.0, 288.0}) mins.push_back({pts(v), pts(v) + " pt"});
                    fields.push_back({"Min height", f->autosize_min > 0 ? pts(f->autosize_min) + " pt" : "None", "autosize_min", mins});
                }
            }
            {   // s042: where the text sits, up and down.
                static const std::vector<Choice> va{{"0", "Top"}, {"1", "Centre"}, {"2", "Bottom"}, {"3", "Justify"}};
                fields.push_back({"Vertical", va[static_cast<std::size_t>(f->valign)].label, "valign", va});
            }
            if (d.as<Master>(f->owner)) {   // s351: a master's text frame -- its side's body frame?
                fields.push_back({"Body frame", f->body ? "Yes -- pages follow it" : "No", "fbody", {{"1", "Yes"}, {"0", "No"}}});
                if (f->body)   // s352: and its margins
                    fields.push_back({"Keeps to", f->fit_margins ? "The margins" : "Its own place", "fbody_fit", {{"1", "The margins"}, {"0", "Its own place"}}});
            } else if (d.as<Page>(f->owner) && !f->story.empty()) {   // a page's: following its master's?
                const bool has = !doc::body_frame_for(d, f->owner).empty();
                fields.push_back({"Follows", f->follow_body ? (has ? "The master's body frame" : "The body frame (none on this master)") : "Its own place",
                                  "ffollow", {{"1", "The master's body frame"}, {"0", "Its own place"}}});
                Field mk{"", "", "fbody_make", {{"story", "Make Body Frames from This Story"}}};
                mk.buttons = true;
                fields.push_back(mk);
            }
            if (const auto mid = master_id_of(d, f->owner); !mid.empty())   // s353 (G1): the grid its text lines up to
                for (auto& g : grid_fields(d, mid)) fields.push_back(std::move(g));
            {   // s040: the text held in from the frame's edges.
                std::vector<Choice> ic;
                for (double v : {0.0, 3.0, 4.0, 6.0, 9.0, 12.0, 18.0, 24.0}) ic.push_back({pts(v), pts(v) + " pt"});
                fields.push_back(sides_row("Inset (pt)", f->inset, "inset", ic));   // s067: per side
            }
            if (st) title += " \u2014 " + st->name;
        } else if (f->kind == FrameKind::Image) {
            const auto* a = d.as<Asset>(f->asset);
            fields.push_back({"Image", a ? a->name : "Empty"});
            if (a) {
                title += " \u2014 " + a->name;
                static const std::vector<Choice> fits{{"0", "Fill frame"}, {"1", "Fit in frame"}};
                fields.push_back({"Fit", f->fit == ImageFit::Custom ? "By hand" : fits[static_cast<int>(f->fit)].label, "fit", fits});
                // s035: its scale (of its own size at 300 ppi); the Direct tool moves it in the frame (s186; Alt+drag copies since s344).
                std::vector<Choice> sc;
                for (int v : {10, 25, 50, 75, 100, 125, 150, 200, 300, 400}) sc.push_back({std::to_string(v), std::to_string(v) + "%"});
                fields.push_back({"Scale", std::to_string(static_cast<int>(std::lround(picture_scale(*f, *a)))) + "%", "pic_scale", sc});
                {   // s076: where it sits in the frame, typed (the document's unit).
                    const Rect r = picture_rect({0, 0, f->w, f->h}, *f, picture_aspect(*a).w, picture_aspect(*a).h);
                    Field off{"Offset (" + unit_name(U) + ")", length_in(r.x, U) + "\t" + length_in(r.y, U)};
                    off.cols = {"X", "Y"};
                    off.edit = "pic_off";
                    fields.push_back(off);
                }
                if (!a->clip.empty() || !a->path_names.empty()) {   // s227 (G3): which of its paths clips it
                    std::string marked;
                    for (std::size_t k = 0; k < a->path_names.size() && k < a->path_clips.size(); ++k)
                        if (!a->clip.empty() && a->path_clips[k] == a->clip) marked = a->path_names[k];
                    const std::string own = a->clip.empty() ? std::string("None (as saved)")
                                            : marked.empty() ? std::string("As saved") : "As saved (" + marked + ")";
                    std::vector<Choice> pc{{"", own}};
                    for (const auto& n : a->path_names) pc.push_back({n, n});
                    if (!a->clip.empty()) pc.push_back({"none", "None"});
                    std::string cur = own;
                    if (f->clip_path == "none") cur = "None";
                    else if (!f->clip_path.empty() && std::find(a->path_names.begin(), a->path_names.end(), f->clip_path) != a->path_names.end())
                        cur = f->clip_path;
                    fields.push_back({"Clipping path", cur, "clip_path", pc});
                }
                const double p = effective_ppi(*f, *a);
                fields.push_back({"Effective ppi", a->px_w == 0 ? "Vector"
                                  : std::to_string(static_cast<int>(std::lround(p))) + (p < kLowPpi ? "  (low)" : "")});
                fields.push_back({"Status", link_status_text(link_status(*a, dir))});
            }
            Field act{"", "", "frame_image", {{"place", a ? "Replace\u2026" : "Place\u2026"}}};
            if (a && link_status(*a, dir) == LinkStatus::Modified) act.choices.push_back({"update", "Update"});
            act.buttons = true;
            fields.push_back(act);
        }
        // s025: last -- what it overrides, and the way back.
        if (!f->overrides.empty()) {
            const auto* mf = d.as<Frame>(f->overrides);
            fields.push_back({"Overrides", mf ? master_label(d, mf->owner) + " item" : "a removed master item"});
            Field back{"", "", "override", {{"remove", "Remove override"}}};
            back.buttons = true;
            fields.push_back(back);
        }
        mark_typed(fields, unit_pt(d.settings().units));   // s041
        for (auto& fl : fields) fl.group = frame_group(fl);   // s280
        out.push_back({id, Segment::Pages, title, "", {}, fields});
    }
    return out;
}

namespace {
// s030 (s336: shared with a cell's words): formatting on the words
// themselves, over the styles -- [a, b) of `stv` (a story, or a cell's
// paragraphs as one).
void word_rows(std::vector<Field>& out, const Doc& d, const Story& stv, TextPos a, TextPos b, const std::vector<std::string>* fonts) {
    const Story* st = &stv;
    // s030: formatting on the words themselves (over the styles).
    {
        const auto& para = st->paras[static_cast<std::size_t>(a.para)];
        const Local l = local_at(para, a == b ? a.byte : a.byte + 1);
        const auto pt = [](double v) { return pts(v) + " pt"; };
        std::vector<Choice> sz{{"0", "Style's"}};
        for (double v : {8.0, 9.0, 10.0, 11.0, 12.0, 14.0, 18.0, 24.0, 36.0}) sz.push_back({pts(v), pt(v)});
        std::vector<Choice> co{{"", "Style's"}};
        for (const auto& id : d.ids_of<Swatch>()) co.push_back({id, d.as<Swatch>(id)->name});
        const auto* sw = d.as<Swatch>(l.color);
        {   // s378b (Scott): the words' own font, above Size
            std::vector<Choice> fc{{"", "Style's"}};
            if (fonts) for (const auto& f : *fonts) fc.push_back({f, f});
            out.push_back({"Font", l.family.empty() ? "Style's" : l.family, "lfont", fc});
        }
        out.push_back({"Size", l.size > 0 ? pt(l.size) : "Style's", "lsize", sz});
        out.push_back({"Colour", sw ? sw->name : "Style's", "lcolor", co});
        // s159: No break on the words themselves (a character style's before).
        out.push_back({"No break", l.no_break < 0 ? "Style's" : l.no_break ? "On" : "Off", "lnobreak",
                       {{"-1", "Style's"}, {"1", "On"}, {"0", "Off"}}});
        {   // s263: the words' own character attributes ("Style's": none of their own)
            const auto num = [](double v) { return pts(v); };
            std::vector<Choice> tr{{"style", "Style's"}, {"0", "0"}};
            for (const double v : {-50.0, -25.0, -10.0, 10.0, 25.0, 50.0, 100.0, 200.0}) tr.push_back({num(v), num(v)});
            out.push_back({"Tracking", l.tracking ? num(*l.tracking) + " /1000 em" : "Style's", "ltrack", tr});
            std::vector<Choice> hs{{"style", "Style's"}, {"100", "100%"}};   // s366 (K3)
            for (const double v : {50.0, 70.0, 80.0, 90.0, 95.0, 105.0, 110.0, 120.0, 150.0, 200.0}) hs.push_back({num(v), num(v) + "%"});
            out.push_back({"Horizontal scale", l.hscale ? num(*l.hscale) + "%" : "Style's", "lhscale", hs});
            std::vector<Choice> bs{{"style", "Style's"}, {"0", "0 pt"}};
            for (const double v : {-3.0, -2.0, -1.0, 1.0, 2.0, 3.0}) bs.push_back({num(v), num(v) + " pt"});
            out.push_back({"Baseline shift", l.shift ? num(*l.shift) + " pt" : "Style's", "lshift", bs});
            static const char* pos[] = {"Normal", "Superscript", "Subscript"};
            static const char* cas[] = {"As typed", "All caps", "Small caps"};
            out.push_back({"Position", l.position < 0 ? "Style's" : pos[std::clamp(l.position, 0, 2)], "lpos",
                           {{"-1", "Style's"}, {"0", pos[0]}, {"1", pos[1]}, {"2", pos[2]}}});
            out.push_back({"Case", l.caps < 0 ? "Style's" : cas[std::clamp(l.caps, 0, 2)], "lcase",
                           {{"-1", "Style's"}, {"0", cas[0]}, {"1", cas[1]}, {"2", cas[2]}}});
            out.push_back({"Underline", l.underline < 0 ? "Style's" : l.underline ? "On" : "Off", "luline",
                           {{"-1", "Style's"}, {"1", "On"}, {"0", "Off"}}});
            out.push_back({"Strikethrough", l.strike < 0 ? "Style's" : l.strike ? "On" : "Off", "lstrike",
                           {{"-1", "Style's"}, {"1", "On"}, {"0", "Off"}}});
            // s267: the pair's kerning at a caret (on the character before it).
            if (a == b && a.byte > 0) {
                const Local kl = local_at(para, a.byte);
                std::vector<Choice> kc{{"0", "0"}};
                for (const double v : {-100.0, -50.0, -20.0, -10.0, 10.0, 20.0, 50.0, 100.0}) kc.push_back({num(v), num(v)});
                Field kf{"Kerning (pair)", kl.kern ? num(*kl.kern) + " /1000 em" : "0", "lkern", kc};
                out.push_back(kf);
            }
            ot_rows(out, l.ot ? *l.ot : OtFeatures{}, "lot_", "Default", true, l.ot.has_value());
        }
        mark_typed(out, unit_pt(d.settings().units));   // s041: Size typed
        Field fx{"", "", "local", {{"bold", "Bold"}, {"italic", "Italic"}, {"clear", "Clear overrides"}}};
        fx.buttons = true;
        out.push_back(fx);
    }
}
}  // namespace

std::vector<Field> text_fields(const Doc& d, const std::string& story, TextPos a, TextPos b, const std::vector<std::string>* fonts) {
    std::vector<Field> out;
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return out;
    a = clamp_pos(*st, a);
    b = clamp_pos(*st, b);
    if (b < a) std::swap(a, b);
    std::vector<Choice> pc, cc{{"", "None"}};
    for (const auto& id : d.ids_of<Style>()) {
        const auto* s = d.as<Style>(id);
        (s->kind == StyleKind::Paragraph ? pc : cc).push_back({id, s->name});
    }
    // The paragraph style: one, or Mixed.
    std::string ps = st->paras[static_cast<std::size_t>(a.para)].style;
    for (int p = a.para; p <= b.para; ++p)
        if (st->paras[static_cast<std::size_t>(p)].style != ps) { ps = "\x01"; break; }
    // The character style over the selection (at the caret: what typing gets).
    std::string cs;
    if (a == b) {
        cs = char_style_at(st->paras[static_cast<std::size_t>(a.para)], a.byte);
    } else {
        bool first = true;
        for (TextPos q = a; q < b; q = next_char(*st, q)) {
            const auto& para = st->paras[static_cast<std::size_t>(q.para)];
            if (q.byte >= static_cast<int>(para.text.size())) continue;   // a paragraph break
            const std::string here = char_style_at(para, q.byte + 1);
            if (first) { cs = here; first = false; }
            else if (here != cs) { cs = "\x01"; break; }
        }
    }
    const auto name = [&](const std::string& id, const char* none) {
        if (id == "\x01") return std::string(kMixed);
        const auto* s = d.as<Style>(id);
        return s ? s->name : std::string(none);
    };
    out.push_back({"Paragraph style", name(ps, "None"), "pstyle", pc});
    // s047: a numbered paragraph's number -- counted, or set by hand.
    {
        const auto& para = st->paras[static_cast<std::size_t>(a.para)];
        const auto* pst = d.as<Style>(para.style);
        if (pst && pst->list.type == ListType::Number) {
            std::vector<Choice> nc{{"0", "Counted"}};
            for (int k = 1; k <= 20; ++k) nc.push_back({std::to_string(k), "Restart at " + std::to_string(k)});
            out.push_back({"Number", para.restart > 0 ? "Restart at " + std::to_string(para.restart)
                                                      : "Counted (" + doc::list_marker(d, *st, a.para) + ")",
                           "list_from", nc});
        }
    }
    // s093: the paragraph's own settings over its style -- the effective
    // value (Mixed across a selection that differs), marked when it's the
    // paragraph's own (the first paragraph's), with a reset.
    {
        const auto ptx = [](double v) { return pts(v) + " pt"; };
        std::vector<Choice> al;
        for (int i = 0; i < 4; ++i) al.push_back({std::to_string(i), align_text(static_cast<Align>(i))});
        std::vector<Choice> len;
        for (double v : {0.0, 6.0, 12.0, 18.0, 24.0, 36.0}) len.push_back({pts(v), ptx(v)});
        struct Row { const char* label; const char* edit; const char* key; };
        static const Row rows[] = {{"Align", "palign", "align"}, {"Left indent", "plindent", "left_indent"},
                                   {"Right indent", "prindent", "right_indent"}, {"First indent", "pfindent", "first_indent"},
                                   {"Space before", "pbefore", "space_before"}, {"Space after", "pafter", "space_after"}};
        const auto value = [&](const Para& p, const std::string& key) -> std::string {
            const Style e = doc::para_style(d, p);
            if (key == "align") return align_text(e.align);
            return ptx(key == "left_indent" ? e.left_indent : key == "right_indent" ? e.right_indent
                     : key == "first_indent" ? e.first_indent : key == "space_before" ? e.space_before : e.space_after);
        };
        const auto has = [](const ParaLocal& o, const std::string& key) {
            return key == "align" ? o.align.has_value() : key == "left_indent" ? o.left_indent.has_value()
                 : key == "right_indent" ? o.right_indent.has_value() : key == "first_indent" ? o.first_indent.has_value()
                 : key == "space_before" ? o.space_before.has_value() : o.space_after.has_value();
        };
        const auto& p0 = st->paras[static_cast<std::size_t>(a.para)];
        // s094: keeps and hyphenation too (choices, not lengths).
        static const std::vector<Choice> onoff{{"0", "Off"}, {"1", "On"}};
        static const std::vector<Choice> keeps{{"0", "Off"}, {"2", "2 at start and end"}, {"3", "3 at start and end"}, {"-1", "All together"}};
        const auto choice_text = [](const std::vector<Choice>& ch, const std::string& id) {
            for (const auto& c : ch) if (c.id == id) return c.label;
            return id;
        };
        struct Row2 { const char* label; const char* edit; const char* key; const std::vector<Choice>* ch; };
        const Row2 rows2[] = {{"Keep with next", "pkeep_next", "keep_next", &keep_next_choices()}, {"Keep lines", "pkeep_lines", "keep_lines", &keeps},
                              {"Hyphenate", "phyphenate", "hyphenate", &onoff}};
        const auto value2 = [&](const Para& p, const std::string& key, const std::vector<Choice>& ch) {
            const Style e = doc::para_style(d, p);
            return choice_text(ch, key == "keep_next" ? std::to_string(e.keep_next)
                                 : key == "hyphenate" ? std::to_string(e.hyphenate ? 1 : 0) : std::to_string(e.keep_lines));
        };
        const auto has2 = [](const ParaLocal& o, const std::string& key) {
            return key == "keep_next" ? o.keep_next.has_value() : key == "hyphenate" ? o.hyphenate.has_value() : o.keep_lines.has_value();
        };
        std::vector<Field> extra;
        for (const auto& r : rows2) {
            std::string v = value2(p0, r.key, *r.ch);
            for (int p = a.para + 1; p <= b.para; ++p)
                if (value2(st->paras[static_cast<std::size_t>(p)], r.key, *r.ch) != v) { v = kMixed; break; }
            Field f{r.label, v, r.edit, *r.ch};
            if (has2(p0.over, r.key)) f.own = std::string("para.") + r.key;
            extra.push_back(f);
        }
        for (const auto& r : rows) {
            std::string v = value(p0, r.key);
            for (int p = a.para + 1; p <= b.para; ++p)
                if (value(st->paras[static_cast<std::size_t>(p)], r.key) != v) { v = kMixed; break; }
            Field f{r.label, v, r.edit, std::string(r.key) == "align" ? al : len};
            if (has(p0.over, r.key)) f.own = std::string("para.") + r.key;
            out.push_back(f);
        }
        out.insert(out.end(), extra.begin(), extra.end());
    }
    out.push_back({"Character style", name(cs, "None"), "cstyle", cc});
    const std::string sel = text_between(*st, a, b);
    std::size_t chars = 0;
    for (unsigned char c : sel) chars += (c & 0xC0) != 0x80;
    out.push_back({"Selection", a == b ? "Caret" : std::to_string(chars) + (chars == 1 ? " character" : " characters")});
    word_rows(out, d, *st, a, b, fonts);
    {   // s378 (Scott): the paragraph's own leading, under Size -- "Style's" when it has none
        const auto ptx = [](double v) { return pts(v) + " pt"; };
        const auto lead = [&](const Para& p) { return p.over.leading ? ptx(*p.over.leading) : std::string("Style's"); };
        std::string v = lead(st->paras[static_cast<std::size_t>(a.para)]);
        for (int p = a.para + 1; p <= b.para; ++p)
            if (lead(st->paras[static_cast<std::size_t>(p)]) != v) { v = kMixed; break; }
        std::vector<Choice> lc{{"0", "Style's"}};
        for (double x : {8.0, 9.0, 10.0, 11.0, 12.0, 13.0, 14.0, 15.0, 16.0, 18.0, 20.0, 24.0, 28.0, 36.0}) lc.push_back({pts(x), ptx(x)});
        std::vector<Field> one{{"Leading", v, "pleading", lc}};
        mark_typed(one, unit_pt(d.settings().units));   // typed, as Size
        const Field f = one.front();
        auto at = std::find_if(out.begin(), out.end(), [](const Field& x) { return x.edit == "lsize"; });
        out.insert(at == out.end() ? at : at + 1, f);
    }
    return out;
}

std::vector<Field> cell_text_fields(const Doc& d, const std::string& story, int para, int row, int col, TextPos a, TextPos b,
                                    const std::vector<std::string>* fonts) {   // s336
    std::vector<Field> out;
    const auto* t = doc::table_at(d, story, para);
    if (!t || doc::owner_of(*t, row, col) != std::pair<int, int>{row, col}) return out;
    Story st;
    st.paras = t->rows[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(col)].paras;
    if (st.paras.empty()) st.paras.emplace_back();
    a = clamp_pos(st, a);
    b = clamp_pos(st, b);
    if (b < a) std::swap(a, b);
    std::vector<Choice> cc{{"", "None"}};
    for (const auto& id : d.ids_of<Style>())
        if (const auto* s = d.as<Style>(id); s->kind == StyleKind::Character) cc.push_back({id, s->name});
    std::string cs;
    bool first = true;
    if (a == b) cs = char_style_at(st.paras[static_cast<std::size_t>(a.para)], a.byte);
    else
        for (int p = a.para; p <= b.para; ++p) {
            const auto& pp = st.paras[static_cast<std::size_t>(p)];
            const int from = p == a.para ? a.byte : 0, to = p == b.para ? b.byte : static_cast<int>(pp.text.size());
            for (int k = from; k < to; ++k) {
                const auto x = char_style_at(pp, k + 1);
                if (first) { cs = x; first = false; }
                else if (x != cs) { cs = "\x01"; break; }
            }
        }
    const auto* csty = d.as<Style>(cs);
    {   // s337: the cell itself -- fill, words' place, its row's height, borders, rows / columns / merges
        const auto& cell = t->rows[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(col)];
        const auto pt = [](double v) { return pts(v) + " pt"; };
        std::vector<Choice> sw{{"", "None"}};
        for (const auto& id : d.ids_of<Swatch>()) sw.push_back({id, d.as<Swatch>(id)->name});
        const auto name_of = [&](const std::string& id, const char* none) {
            const auto* x = d.as<Swatch>(id);
            return x ? x->name : std::string(none);
        };
        std::vector<Field> cf;
        std::string where = "Row " + std::to_string(row + 1) + ", column " + std::to_string(col + 1);
        if (cell.span_cols > 1 || cell.span_rows > 1)
            where += " (" + std::to_string(cell.span_cols) + " \u00d7 " + std::to_string(cell.span_rows) + ")";
        cf.push_back({"Cell", where});
        cf.push_back({"Fill", name_of(cell.fill, "None"), "cell_fill", sw});
        if (!cell.fill.empty())
            cf.push_back({"Fill tint", std::to_string(static_cast<int>(std::lround(cell.fill_tint * 100))) + "%", "cell_tint",
                          {{"100", "100%"}, {"75", "75%"}, {"50", "50%"}, {"25", "25%"}, {"10", "10%"}}});
        static const char* va[] = {"Top", "Middle", "Bottom"};
        cf.push_back({"Words", va[std::clamp(cell.valign, 0, 2)], "cell_valign", {{"0", va[0]}, {"1", va[1]}, {"2", va[2]}}});
        const double mh = t->rows[static_cast<std::size_t>(row)].min_h;
        cf.push_back({"Row at least", mh > 0 ? pt(mh) : "As its words", "cell_rowh",
                      {{"0", "As its words"}, {"12", pt(12)}, {"18", pt(18)}, {"24", pt(24)}, {"36", pt(36)}, {"48", pt(48)}}});
        // the four sides: one value when they agree
        const auto& b0 = cell.borders[0];
        bool same = true;
        for (const auto& bx : cell.borders) same = same && bx == b0;
        const std::string bw = !same ? std::string(kMixed) : b0.w < 0 ? "As the grid" : b0.w == 0 ? "None" : pt(b0.w);
        cf.push_back({"Border", bw, "cell_border",
                      {{"-1", "As the grid"}, {"0", "None"}, {"0.25", pt(0.25)}, {"0.5", pt(0.5)}, {"1", pt(1)}, {"2", pt(2)}, {"3", pt(3)}}});
        std::vector<Choice> bc{{"", "The grid's"}};
        for (std::size_t k = 1; k < sw.size(); ++k) bc.push_back(sw[k]);
        cf.push_back({"Border colour", !same ? std::string(kMixed) : name_of(b0.color, "The grid's"), "cell_border_color", bc});
        {   // s343: its styles -- the table's, the cell's; new ones from these
            std::vector<Choice> tsc{{"", "None"}}, csc{{"", "None"}};
            for (const auto& id : d.ids_of<TableStyle>()) tsc.push_back({id, d.as<TableStyle>(id)->name});
            for (const auto& id : d.ids_of<CellStyle>()) csc.push_back({id, d.as<CellStyle>(id)->name});
            const auto* ts = d.as<TableStyle>(t->style);
            const auto* cs = d.as<CellStyle>(cell.style);
            cf.push_back({"Table style", ts ? ts->name : "None", "cell_tstyle", tsc});
            cf.push_back({"Cell style", cs ? cs->name : "None", "cell_cstyle", csc});
            Field ns{"New style", "", "cell_newstyle", {{"table", "Table Style from This"}, {"cell", "Cell Style from This"}}};
            ns.buttons = true;
            cf.push_back(ns);
            if (ts || cs) {   // s347: the styles in use -- redefined from here, or what's here put back to them
                Field rs{"Styles", "", "cell_restyle", {}};
                if (ts) rs.choices.push_back({"redefine_table", "Redefine Table Style"});
                if (cs) rs.choices.push_back({"redefine_cell", "Redefine Cell Style"});
                rs.choices.push_back({"clear", "Clear Overrides"});
                rs.buttons = true;
                cf.push_back(rs);
            }
        }
        Field rows_f{"Rows", "", "cell_rows", {{"above", "Above"}, {"below", "Below"}, {"delete", "Delete"}}};
        rows_f.buttons = true;
        cf.push_back(rows_f);
        Field cols_f{"Columns", "", "cell_cols", {{"left", "Left"}, {"right", "Right"}, {"delete", "Delete"}}};
        cols_f.buttons = true;
        cf.push_back(cols_f);
        Field mg{"Merge", "", "cell_merge", {{"across", "Across \u2192"}, {"down", "Down \u2193"}, {"unmerge", "Unmerge"}}};
        mg.buttons = true;
        cf.push_back(mg);
        mark_typed(cf, unit_pt(d.settings().units));
        for (auto& f : cf) f.group = "Cell";
        out.insert(out.end(), cf.begin(), cf.end());
    }
    out.push_back({"Character style", cs == "\x01" ? kMixed : csty ? csty->name : "None", "cstyle", cc});
    const std::string sel = text_between(st, a, b);
    std::size_t chars = 0;
    for (unsigned char c : sel) chars += (c & 0xC0) != 0x80;
    out.push_back({"Selection", a == b ? "Caret" : std::to_string(chars) + (chars == 1 ? " character" : " characters")});
    word_rows(out, d, st, a, b, fonts);
    return out;
}

std::string frames_title(const std::vector<Item>& items) {
    if (items.empty()) return "Nothing selected";
    if (items.size() == 1) return items.front().title;
    return std::to_string(items.size()) + " frames";
}

}  // namespace composix::core
