// core::Doc <-> document.json, and the project folder (s004).
//
// The project is a FOLDER (REQUIREMENTS §8, as Folio): <name>/document.json
// plus assets/ for embedded files. The JSON is a list of records, each
// {"id", "kind", ...fields}, so a hand-read diff shows what changed and an
// unknown kind from a newer Composix is skipped, not fatal.
#include "core/Doc.hpp"

#include "json.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <set>
#include <fstream>
#include <ctime>
#include <chrono>
#include <sstream>

namespace composix::core {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr int kFormat = 1;

template <class E> int en(E e) { return static_cast<int>(e); }
template <class E> E de(const json& j, const char* k, E dflt) {
    return j.contains(k) ? static_cast<E>(j.at(k).get<int>()) : dflt;
}
template <class T> T val(const json& j, const char* k, T dflt) {
    return j.contains(k) ? j.at(k).get<T>() : dflt;
}

// s264: OpenType features -- what's set only.
json ot_json(const OtFeatures& f) {
    json o = json::object();
    if (f.liga) o["liga"] = f.liga;
    if (f.kern) o["kern"] = f.kern;
    if (f.figures) o["figures"] = f.figures;
    if (f.fig_space) o["fig_space"] = f.fig_space;
    if (f.sset) o["sset"] = f.sset;
    if (f.dlig) o["dlig"] = true;
    if (f.frac) o["frac"] = true;
    if (f.ordn) o["ordn"] = true;
    if (f.swsh) o["swsh"] = true;
    return o;
}
OtFeatures ot_of_json(const json& o) {
    OtFeatures f;
    if (!o.is_object()) return f;
    f.liga = std::clamp(val(o, "liga", 0), 0, 1);
    f.kern = std::clamp(val(o, "kern", 0), 0, 1);
    f.figures = std::clamp(val(o, "figures", 0), 0, 2);
    f.fig_space = std::clamp(val(o, "fig_space", 0), 0, 2);
    f.sset = std::clamp(val(o, "sset", 0), 0, 20);
    f.dlig = val(o, "dlig", false);
    f.frac = val(o, "frac", false);
    f.ordn = val(o, "ordn", false);
    f.swsh = val(o, "swsh", false);
    return f;
}

// s030 / s159 / s260: a run's own formatting, as written (what's set only, past the first four).
json local_json(const Local& l) {
    json o = {{"bold", l.bold}, {"italic", l.italic}, {"size", l.size}, {"color", l.color}};
    if (l.no_break >= 0) o["no_break"] = l.no_break;
    if (l.tracking) o["tracking"] = *l.tracking;
    if (l.shift) o["shift"] = *l.shift;
    if (l.position >= 0) o["position"] = l.position;
    if (l.caps >= 0) o["caps"] = l.caps;
    if (l.underline >= 0) o["underline"] = l.underline;
    if (l.strike >= 0) o["strike"] = l.strike;
    if (l.ot) o["ot"] = ot_json(*l.ot);   // s264
    if (l.kern) o["kern"] = *l.kern;     // s265
    if (l.hscale) o["hscale"] = *l.hscale;   // s364
    if (!l.family.empty()) o["family"] = l.family;   // s378b
    if (!l.link.empty()) o["link"] = l.link;   // s303
    return o;
}
Local local_of_json(const json& l) {
    Local o{val(l, "bold", -1), val(l, "italic", -1), val(l, "size", 0.0), val<std::string>(l, "color", "")};
    o.no_break = val(l, "no_break", -1);
    if (l.contains("tracking") && l.at("tracking").is_number()) o.tracking = l.at("tracking").get<double>();
    if (l.contains("shift") && l.at("shift").is_number()) o.shift = l.at("shift").get<double>();
    o.position = std::clamp(val(l, "position", -1), -1, 2);
    o.caps = std::clamp(val(l, "caps", -1), -1, 2);
    o.underline = std::clamp(val(l, "underline", -1), -1, 1);
    o.strike = std::clamp(val(l, "strike", -1), -1, 1);
    if (l.contains("ot")) o.ot = ot_of_json(l.at("ot"));   // s264
    if (l.contains("kern") && l.at("kern").is_number()) o.kern = l.at("kern").get<double>();   // s265
    if (l.contains("hscale") && l.at("hscale").is_number()) o.hscale = std::clamp(l.at("hscale").get<double>(), kMinHScale, kMaxHScale);   // s364
    if (l.contains("family") && l.at("family").is_string()) o.family = l.at("family").get<std::string>();   // s378b
    o.link = val<std::string>(l, "link", "");   // s303
    return o;
}

// s314: a table -- its columns, rows, cells (each cell's paragraphs: style, words, runs).
json runs_json(const std::vector<Run>& runs) {
    json out = json::array();
    for (const auto& r : runs) {
        json jr = {{"start", r.start}, {"end", r.end}, {"style", r.style}};
        if (!r.local.empty()) jr["local"] = local_json(r.local);
        out.push_back(jr);
    }
    return out;
}
std::vector<Run> runs_of_json(const json& a) {
    std::vector<Run> out;
    if (!a.is_array()) return out;
    for (const auto& r : a) {
        Run run{val(r, "start", 0), val(r, "end", 0), val<std::string>(r, "style", "")};
        if (r.contains("local")) run.local = local_of_json(r.at("local"));
        out.push_back(run);
    }
    return out;
}
json table_json(const Table& t) {
    json rows = json::array();
    for (const auto& row : t.rows) {
        json cells = json::array();
        for (const auto& c : row.cells) {
            json ps = json::array();
            for (const auto& p : c.paras) {
                json jp = {{"style", p.style}, {"text", p.text}};
                if (!p.runs.empty()) jp["runs"] = runs_json(p.runs);
                ps.push_back(jp);
            }
            json jc = {{"paras", ps}};
            if (!c.fill.empty()) { jc["fill"] = c.fill; jc["tint"] = c.fill_tint; }
            if (c.span_cols > 1) jc["span_cols"] = c.span_cols;   // s319
            if (c.span_rows > 1) jc["span_rows"] = c.span_rows;
            if (c.valign) jc["valign"] = c.valign;                // s321
            if (!c.style.empty()) jc["style"] = c.style;          // s342
            {   // s334: its own borders (top, right, bottom, left), only those set
                json jb = json::array();
                bool any = false;
                for (const auto& b : c.borders) {
                    if (b.w < 0) { jb.push_back(nullptr); continue; }
                    json x = {{"w", b.w}};
                    if (!b.color.empty()) x["color"] = b.color;
                    if (b.tint < 1) x["tint"] = b.tint;
                    jb.push_back(x);
                    any = true;
                }
                if (any) jc["borders"] = jb;
            }
            cells.push_back(jc);
        }
        json jr = {{"cells", cells}};
        if (row.min_h > 0) jr["min_h"] = row.min_h;
        rows.push_back(jr);
    }
    json j = {{"widths", t.widths}, {"rows", rows}, {"header", t.header_rows}, {"inset", t.inset}, {"rule_w", t.rule_w}};
    if (!t.rule_color.empty()) j["rule_color"] = t.rule_color;
    if (!t.cell_style.empty()) j["cell_style"] = t.cell_style;
    if (!t.header_fill.empty()) { j["header_fill"] = t.header_fill; j["header_tint"] = t.header_tint; }
    if (t.align) j["align"] = t.align;   // s321
    if (t.footer_rows > 0) j["footer"] = t.footer_rows;   // s326
    if (!t.style.empty()) j["style"] = t.style;   // s342
    if (!t.band_fill.empty()) { j["band_fill"] = t.band_fill; j["band_tint"] = t.band_tint; j["band_every"] = t.band_every; }   // s325
    return j;
}
Table table_of_json(const json& j) {
    Table t;
    if (j.contains("widths") && j.at("widths").is_array())
        for (const auto& w : j.at("widths")) if (w.is_number()) t.widths.push_back(w.get<double>());
    if (j.contains("rows") && j.at("rows").is_array())
        for (const auto& jr : j.at("rows")) {
            TableRow row;
            row.min_h = val(jr, "min_h", 0.0);
            if (jr.contains("cells") && jr.at("cells").is_array())
                for (const auto& jc : jr.at("cells")) {
                    TableCell c;
                    c.fill = val<std::string>(jc, "fill", "");
                    c.fill_tint = val(jc, "tint", 1.0);
                    c.span_cols = std::max(1, val(jc, "span_cols", 1));   // s319
                    c.span_rows = std::max(1, val(jc, "span_rows", 1));
                    c.valign = std::clamp(val(jc, "valign", 0), 0, 2);   // s321
                    c.style = val<std::string>(jc, "style", "");   // s342
                    if (jc.contains("borders") && jc.at("borders").is_array())   // s334
                        for (std::size_t k = 0; k < 4 && k < jc.at("borders").size(); ++k) {
                            const auto& x = jc.at("borders")[k];
                            if (!x.is_object()) continue;
                            c.borders[k].w = std::clamp(val(x, "w", 0.0), 0.0, 72.0);
                            c.borders[k].color = val<std::string>(x, "color", "");
                            c.borders[k].tint = std::clamp(val(x, "tint", 1.0), 0.0, 1.0);
                        }
                    if (jc.contains("paras") && jc.at("paras").is_array())
                        for (const auto& jp : jc.at("paras")) {
                            Para p;
                            p.style = val<std::string>(jp, "style", "");
                            p.text = val<std::string>(jp, "text", "");
                            if (jp.contains("runs")) p.runs = runs_of_json(jp.at("runs"));
                            c.paras.push_back(std::move(p));
                        }
                    row.cells.push_back(std::move(c));
                }
            t.rows.push_back(std::move(row));
        }
    t.header_rows = std::max(0, val(j, "header", 0));
    t.inset = val(j, "inset", 4.0);
    t.rule_w = val(j, "rule_w", 0.5);
    t.rule_color = val<std::string>(j, "rule_color", "");
    t.style = val<std::string>(j, "style", "");   // s342
    t.cell_style = val<std::string>(j, "cell_style", "");
    t.header_fill = val<std::string>(j, "header_fill", "");
    t.header_tint = val(j, "header_tint", 0.2);
    t.align = std::clamp(val(j, "align", 0), 0, 2);   // s321
    t.footer_rows = std::max(0, val(j, "footer", 0));   // s326
    t.band_fill = val<std::string>(j, "band_fill", "");   // s325
    t.band_tint = val(j, "band_tint", 0.1);
    t.band_every = std::clamp(val(j, "band_every", 1), 1, 99);
    return t;
}

json to(const Record& r) {
    return std::visit([](const auto& v) -> json {
        using T = std::decay_t<decltype(v)>;
        json j;
        if constexpr (std::is_same_v<T, Settings>) {
            j = {{"kind", "settings"}, {"title", v.title}, {"trim_w", v.trim_w}, {"trim_h", v.trim_h},
                 {"bleed", v.bleed}, {"facing", v.facing}, {"wrap_beneath", v.wrap_beneath}, {"units", static_cast<int>(v.units)},
                 {"export", {{"print", v.exp.print}, {"bleed", v.exp.bleed}, {"marks", v.exp.marks},
                             {"profile", v.exp.profile}, {"convert", v.exp.convert}, {"standard", v.exp.standard},
                             {"range", v.exp.range}, {"bookmarks", v.exp.bookmarks}}}};
            if (v.note_restart != NoteRestart::Story) j["note_restart"] = static_cast<int>(v.note_restart);   // s111
            if (v.note_style != NoteStyle::Arabic) j["note_style"] = static_cast<int>(v.note_style);
            if (v.note_area != 100) j["note_area"] = v.note_area;   // s117
            if (v.note_rule != 33) j["note_rule"] = v.note_rule;   // s118
            if (v.note_rule_w != 0.5) j["note_rule_w"] = v.note_rule_w;
            if (v.note_space != 0) j["note_space"] = v.note_space;
            if (!v.note_cont.empty()) j["note_cont"] = v.note_cont;
            if (v.note_at != NoteAt::Foot) j["note_at"] = static_cast<int>(v.note_at);   // s120
            if (v.note_title != "Notes") j["note_title"] = v.note_title;
            if (!v.author.empty()) j["author"] = v.author;   // s239
            if (v.reflow) j["reflow"] = true;                // s255
            if (v.reflow_trim) j["reflow_trim"] = true;      // s256
            if (v.fit_limit != 10) j["fit_limit"] = v.fit_limit;   // s358
            if (v.fit_live) j["fit_live"] = true;                  // s362
            if (v.grid_view > 0) j["grid_view"] = v.grid_view;   // s353
            if (!v.language.empty()) j["language"] = v.language;   // s307
            if (!v.run_head.empty()) j["run_head"] = v.run_head;   // s240
            if (!v.run_sub.empty()) j["run_sub"] = v.run_sub;
            if (v.note_num != Settings::NoteNum::Plain) j["note_num"] = static_cast<int>(v.note_num);   // s126
            if (v.ruler_origin != RulerOrigin::Spread) j["ruler_origin"] = static_cast<int>(v.ruler_origin);   // s154
            if (v.zero_x != 0 || v.zero_y != 0) j["zero"] = {v.zero_x, v.zero_y};
            if (!v.exp.mark_lists.empty()) j["export"]["mark_lists"] = v.exp.mark_lists;   // s082
            if (v.exp.spreads) j["export"]["spreads"] = true;                              // s084
            if (v.exp.perceptual) j["export"]["perceptual"] = true;                        // s085
            if (!v.exp.rebuild) j["export"]["rebuild"] = false;                            // s089
            if (!v.queries.empty()) {   // s078
                json qs = json::array();
                for (const auto& q : v.queries)
                    qs.push_back({{"name", q.name}, {"what", q.what}, {"with", q.with}, {"case", q.match_case}, {"word", q.whole_word},
                                  {"mode", q.mode}, {"format", q.format}, {"in", q.in_style}, {"apply", q.apply_style}});
                j["queries"] = qs;
            }
        } else if constexpr (std::is_same_v<T, Section>) {
            j = {{"kind", "section"}, {"name", v.name}, {"start_page", v.start_page},
                 {"numbering", en(v.numbering)}, {"start_at", v.start_at}, {"starts", en(v.starts)},
                 {"master", v.master}};
        } else if constexpr (std::is_same_v<T, Page>) {
            j = {{"kind", "page"}, {"pos", v.pos}, {"w", v.w}, {"h", v.h}, {"folds", v.folds},
                 {"master", v.master}};
            if (v.margins)   // s062
                j["margins"] = {v.margins->top, v.margins->bottom, v.margins->inside, v.margins->outside};
        } else if constexpr (std::is_same_v<T, Master>) {
            j = {{"kind", "master"}, {"prefix", v.prefix}, {"name", v.name}, {"pos", v.pos}, {"w", v.w},
                 {"h", v.h}, {"folds", v.folds}, {"columns", v.columns}, {"based_on", v.based_on},
                 {"margins", {v.margins.top, v.margins.bottom, v.margins.inside, v.margins.outside}},
                 {"gutter", v.gutter}, {"grid", v.grid}, {"bleed", v.bleed}, {"facing", v.facing}};   // s147
            if (v.grid_start != 0) j["grid_start"] = v.grid_start;   // s350
            if (v.grid_from_page) j["grid_from_page"] = true;
            if (!v.grid_color.empty()) j["grid_color"] = v.grid_color;   // s353
        } else if constexpr (std::is_same_v<T, Frame>) {
            j = {{"kind", "frame"}, {"owner", v.owner}, {"type", en(v.kind)}, {"x", v.x}, {"y", v.y},
                 {"w", v.w}, {"h", v.h}, {"rot", v.rot}, {"z", v.z}, {"story", v.story},
                 {"next", v.next}, {"asset", v.asset}, {"fit", en(v.fit)},
                 {"pic_x", v.pic_x}, {"pic_y", v.pic_y}, {"pic_w", v.pic_w},
                 {"columns", v.columns}, {"gutter", v.gutter}, {"balance", v.balance}, {"widths", v.widths},
                 {"fill", v.fill}, {"stroke", v.stroke}, {"stroke_w", v.stroke_w},
                 {"fill_tint", v.fill_tint}, {"stroke_tint", v.stroke_tint}, {"opacity", v.opacity},
                 {"side", en(v.side)}, {"overrides", v.overrides},
                 {"wrap", en(v.wrap)},
                 {"wrap_off", {v.wrap_off.top, v.wrap_off.right, v.wrap_off.bottom, v.wrap_off.left}}};
            if (v.valign != VAlign::Top) j["valign"] = en(v.valign);   // s042
            if (v.autosize) j["autosize"] = true;                      // s048
            if (v.autosize_dims) j["autosize_dims"] = v.autosize_dims;   // s254
            if (v.autosize_from) j["autosize_from"] = v.autosize_from;
            if (v.autosize_min > 0) j["autosize_min"] = v.autosize_min;
            if (v.across) j["across"] = true;                          // s155
            if (v.shape != ShapeKind::Rect) j["shape"] = en(v.shape);   // s197
            if (v.open) j["open"] = true;
            if (v.cap) j["cap"] = v.cap;   // s204
            if (v.join) j["join"] = v.join;
            if (v.dash) j["dash"] = v.dash;
            if (v.end_a) j["end_a"] = v.end_a;
            if (v.end_b) j["end_b"] = v.end_b;
            if (v.radius > 0) j["radius"] = v.radius;   // s205
            if (v.fx != Effects{}) {   // s375
                const auto& e = v.fx;
                j["fx"] = {{"shadow", e.shadow}, {"shadow_swatch", e.shadow_swatch}, {"shadow_opacity", e.shadow_opacity},
                           {"shadow_dx", e.shadow_dx}, {"shadow_dy", e.shadow_dy}, {"shadow_size", e.shadow_size},
                           {"feather", e.feather}, {"blur", e.blur}};
            }
            if (!v.subs.empty()) j["subs"] = v.subs;      // s211
            if (v.on_path) { j["on_path"] = true; j["path_from"] = v.path_from; }   // s216
            if (v.path_flip) j["path_flip"] = true;          // s218
            if (v.path_align) j["path_align"] = v.path_align;
            if (v.path_to > 0) j["path_to"] = v.path_to;     // s221
            if (v.path_effect) j["path_effect"] = v.path_effect;   // s223
            if (v.path_spacing > 0) j["path_spacing"] = v.path_spacing;   // s225
            if (!v.clip_path.empty()) j["clip_path"] = v.clip_path;       // s227
            if (v.rot != 0) j["rot"] = v.rot;                              // s228
            if (v.shear != 0) j["shear"] = v.shear;
            if (v.flip) j["flip"] = true;
            if (v.sx != 1) j["sx"] = v.sx;   // s232
            if (v.sy != 1) j["sy"] = v.sy;
            if (!v.path.empty()) {
                json pts = json::array();
                for (const auto& p : v.path) pts.push_back({p.x, p.y, p.ix, p.iy, p.ox, p.oy, p.smooth ? 1 : 0});
                j["path"] = pts;
            }
            if (v.ignore_wrap) j["ignore_wrap"] = true;                // s069
            if (!v.group.empty()) j["group"] = v.group;               // s300
            if (v.locked) j["locked"] = true;                         // s301
            if (!v.layer.empty()) j["layer"] = v.layer;               // s305
            if (v.body) j["body"] = true;                             // s351
            if (v.follow_body) j["follow_body"] = true;
            if (v.fit_margins) j["fit_margins"] = json::array({v.fit_x, v.fit_y, v.fit_w, v.fit_h});   // s352: the margins it was fitted to
            if (v.role) j["role"] = v.role;                            // s275
            if (!(v.inset == Sides{})) j["inset"] = {v.inset.top, v.inset.right, v.inset.bottom, v.inset.left};   // s040
            if (!(v.col_rule == ColumnRule{}))   // s055
                j["col_rule"] = {{"weight", v.col_rule.weight}, {"color", v.col_rule.color},
                                 {"tint", v.col_rule.tint}, {"inset", v.col_rule.inset}};
        } else if constexpr (std::is_same_v<T, Story>) {
            json paras = json::array();
            for (const auto& p : v.paras) {
                json jp = {{"style", p.style}, {"text", p.text}};
                if (!p.runs.empty()) {
                    json runs = json::array();
                    for (const auto& r : p.runs) {
                        json jr = {{"start", r.start}, {"end", r.end}, {"style", r.style}};
                        if (!r.local.empty()) jr["local"] = local_json(r.local);   // s030; s159, s260: all of it
                        runs.push_back(jr);
                    }
                    jp["runs"] = runs;
                }
                if (p.restart > 0) jp["restart"] = p.restart;   // s047
                if (p.fit != 0) jp["fit"] = p.fit;              // s358
                if (p.fit_state != FitState::None) jp["fit_state"] = static_cast<int>(p.fit_state);
                if (p.brk != ParaStart::Anywhere) jp["brk"] = en(p.brk);   // s055
                if (!p.over.empty()) {   // s093
                    json o = json::object();
                    if (p.over.align) o["align"] = en(*p.over.align);
                    if (p.over.left_indent) o["left_indent"] = *p.over.left_indent;
                    if (p.over.right_indent) o["right_indent"] = *p.over.right_indent;
                    if (p.over.first_indent) o["first_indent"] = *p.over.first_indent;
                    if (p.over.space_before) o["space_before"] = *p.over.space_before;
                    if (p.over.space_after) o["space_after"] = *p.over.space_after;
                    if (p.over.keep_next) o["keep_next"] = *p.over.keep_next;     // s094
                    if (p.over.keep_lines) o["keep_lines"] = *p.over.keep_lines;
                    if (p.over.hyphenate) o["hyphenate"] = *p.over.hyphenate;
                    if (p.over.leading) o["leading"] = *p.over.leading;   // s378
                    if (p.over.tabs) {   // s157
                        json tabs = json::array();
                        for (const auto& t : *p.over.tabs) tabs.push_back({{"pos", t.pos}, {"align", en(t.align)}, {"leader", t.leader}});
                        o["tabs"] = tabs;
                    }
                    jp["own"] = o;
                }
                if (!p.notes.empty()) {   // s109
                    json ns = json::array();
                    for (const auto& n : p.notes) {
                        json jn = {{"text", n.text}};
                        if (!n.runs.empty()) {
                            json runs = json::array();
                            for (const auto& r : n.runs) {
                                json jr = {{"start", r.start}, {"end", r.end}, {"style", r.style}};
                                if (!r.local.empty()) jr["local"] = local_json(r.local);   // s030; s159, s260: all of it
                                runs.push_back(jr);
                            }
                            jn["runs"] = runs;
                        }
                        ns.push_back(jn);
                    }
                    jp["notes"] = ns;
                }
                if (!p.refs.empty()) {   // s128
                    json rs = json::array();
                    for (const auto& r : p.refs) {
                        json jr = {{"to", r.target}, {"show", static_cast<int>(r.show)}};
                        if (!r.pattern.empty()) jr["pattern"] = r.pattern;   // s129
                        if (!r.more.empty()) jr["more"] = r.more;            // s143
                        rs.push_back(jr);
                    }
                    jp["refs"] = rs;
                }
                if (!p.anchors.empty()) jp["anchors"] = p.anchors;   // s128
                if (!p.copy_of.empty()) jp["copy_of"] = p.copy_of;   // s201
                if (!p.tables.empty()) {   // s314
                    json ts = json::array();
                    for (const auto& t : p.tables) ts.push_back(table_json(t));
                    jp["tables"] = ts;
                }
                if (!p.index.empty()) {   // s134
                    json xs = json::array();
                    for (const auto& m : p.index) {
                        json jm = {{"term", m.term}};
                        if (!m.sub.empty()) jm["sub"] = m.sub;
                        if (!m.see.empty()) jm["see"] = m.see;   // s136
                        if (m.also) jm["also"] = true;
                        if (m.span != IndexSpan::Point) jm["span"] = static_cast<int>(m.span);   // s139
                        if (m.span == IndexSpan::Paragraphs) jm["count"] = m.count;
                        xs.push_back(jm);
                    }
                    jp["index"] = xs;
                }
                paras.push_back(jp);
            }
            j = {{"kind", "story"}, {"name", v.name}, {"paras", paras}};
        } else if constexpr (std::is_same_v<T, Style>) {
            j = {{"kind", "style"}, {"name", v.name}, {"type", en(v.kind)}, {"pos", v.pos},
                 {"family", v.family}, {"size", v.size}, {"leading", v.leading}, {"bold", v.bold},
                 {"italic", v.italic}, {"align", en(v.align)}, {"space_before", v.space_before},
                 {"space_after", v.space_after}, {"color", v.color},
                 {"color_tint", v.color_tint},
                 {"left_indent", v.left_indent}, {"right_indent", v.right_indent}, {"first_indent", v.first_indent},
                 {"skip_after_heading", v.skip_after_heading},
                 {"drop_lines", v.drop_lines}, {"drop_chars", v.drop_chars}, {"align_grid", v.align_grid}, {"hyphenate", v.hyphenate},
                 {"hyph_limit", v.hyph_limit}, {"hyph_shortest", v.hyph_shortest}, {"hyph_last_word", v.hyph_last_word},
                 {"keep_next", v.keep_next}, {"keep_lines", v.keep_lines}, {"start", en(v.start)}};
            if (v.no_break) j["no_break"] = true;   // s075
            if (v.tracking != 0) j["tracking"] = v.tracking;   // s260
            if (v.hscale != 100) j["hscale"] = v.hscale;       // s364
            if (v.shift != 0) j["shift"] = v.shift;
            if (v.position != 0) j["position"] = v.position;
            if (v.caps != 0) j["caps"] = v.caps;
            if (v.underline) j["underline"] = true;
            if (v.strike) j["strike"] = true;
            if (v.ot.any()) j["ot"] = ot_json(v.ot);   // s264
            if (v.span) j["span"] = true;           // s166
            if (v.split >= 2) j["split"] = v.split;   // s183
            if (!v.lang.empty()) j["lang"] = v.lang;   // s190
            if (v.top_space) j["top_space"] = true;   // s242
            if (v.contents > 0) j["contents"] = v.contents;   // s374
            if (v.drop_gap >= 0) j["drop_gap"] = v.drop_gap;   // s374c
            if (v.split >= 2 && v.split_gutter != 12) j["split_gutter"] = v.split_gutter;
            if (v.split >= 2 && v.split_run) j["split_run"] = true;   // s293
            if (!v.tabs.empty()) {
                json tabs = json::array();
                for (const auto& t : v.tabs) tabs.push_back({{"pos", t.pos}, {"align", en(t.align)}, {"leader", t.leader}});
                j["tabs"] = tabs;
            }
            if (!v.based_on.empty()) { j["based_on"] = v.based_on; j["own"] = v.own; }   // s037
            if (v.list.type != ListType::None)   // s045
                j["list"] = {{"type", en(v.list.type)}, {"bullet", v.list.bullet}, {"numbering", en(v.list.numbering)},
                             {"after", v.list.after}, {"hang", v.list.hang}, {"continues", v.list.continues}, {"level", v.list.level}};
            if (v.list.type != ListType::None && v.list.with_parent) j["list"]["with_parent"] = true;   // s251
            if (v.list.type != ListType::None && !v.list.marker_style.empty()) j["list"]["marker_style"] = v.list.marker_style;
            for (const auto& [key, r] : {std::pair{"rule_above", &v.rule_above}, std::pair{"rule_below", &v.rule_below}})   // s044
                if (r->weight > 0)
                    j[key] = {{"weight", r->weight}, {"color", r->color}, {"tint", r->tint}, {"offset", r->offset}, {"text", r->text_width}};
            if (!v.next.empty()) j["next"] = v.next;
        } else if constexpr (std::is_same_v<T, Swatch>) {
            j = {{"kind", "swatch"}, {"name", v.name}, {"pos", v.pos}, {"model", en(v.model)},
                 {"v", v.v}, {"spot", v.spot}, {"preview", v.preview}};
            if (!v.from.empty()) j["from"] = v.from;   // s171
        } else if constexpr (std::is_same_v<T, Asset>) {
            j = {{"kind", "asset"}, {"name", v.name}, {"pos", v.pos}, {"path", v.path},
                 {"embedded", v.embedded}, {"color", v.color}, {"px_w", v.px_w}, {"px_h", v.px_h},
                 {"source", v.source}, {"stamp", v.stamp}};
            if (v.vec_w > 0 && v.vec_h > 0) { j["vec_w"] = v.vec_w; j["vec_h"] = v.vec_h; }   // s188
            if (!v.clip.empty()) {   // s189: its clipping path (counts exact, points rounded)
                json c = json::array();
                for (float f : v.clip) c.push_back(std::round(f * 100000.0) / 100000.0);
                j["clip"] = c;
            }
            if (!v.shape.empty()) {   // s173: rounded -- it's an outline, not a measurement
                json s = json::array();
                for (float f : v.shape) s.push_back(std::round(f * 10000.0) / 10000.0);
                j["shape"] = s;
            }
            if (!v.path_names.empty()) {   // s227: all its paths -- name, points (as clip), wrap outline (as shape)
                json ps = json::array();
                for (std::size_t k = 0; k < v.path_names.size(); ++k) {
                    json c = json::array(), s = json::array();
                    if (k < v.path_clips.size()) for (float f : v.path_clips[k]) c.push_back(std::round(f * 100000.0) / 100000.0);
                    if (k < v.path_shapes.size()) for (float f : v.path_shapes[k]) s.push_back(std::round(f * 10000.0) / 10000.0);
                    ps.push_back({{"name", v.path_names[k]}, {"clip", c}, {"shape", s}});
                }
                j["paths"] = ps;
            }
        } else if constexpr (std::is_same_v<T, CellStyle>) {   // s342
            j = {{"kind", "cellstyle"}, {"name", v.name}, {"pos", v.pos}};
            if (v.fill) { j["fill"] = *v.fill; j["tint"] = v.fill_tint; }
            if (v.valign) j["valign"] = *v.valign;
            json jb = json::array();
            bool any = false;
            for (const auto& b : v.borders) {
                if (b.w < 0) { jb.push_back(nullptr); continue; }
                json x = {{"w", b.w}};
                if (!b.color.empty()) x["color"] = b.color;
                if (b.tint < 1) x["tint"] = b.tint;
                jb.push_back(x);
                any = true;
            }
            if (any) j["borders"] = jb;
            if (!v.para_style.empty()) j["para_style"] = v.para_style;
        } else if constexpr (std::is_same_v<T, TableStyle>) {   // s342
            j = {{"kind", "tablestyle"}, {"name", v.name}, {"pos", v.pos}, {"rule_w", v.rule_w}, {"inset", v.inset},
                 {"header_tint", v.header_tint}, {"band_tint", v.band_tint}, {"band_every", v.band_every}};
            if (!v.rule_color.empty()) j["rule_color"] = v.rule_color;
            if (!v.header_fill.empty()) j["header_fill"] = v.header_fill;
            if (!v.band_fill.empty()) j["band_fill"] = v.band_fill;
            if (!v.header_cell.empty()) j["header_cell"] = v.header_cell;
            if (!v.body_cell.empty()) j["body_cell"] = v.body_cell;
            if (!v.footer_cell.empty()) j["footer_cell"] = v.footer_cell;
            if (!v.left_cell.empty()) j["left_cell"] = v.left_cell;     // s346
            if (!v.right_cell.empty()) j["right_cell"] = v.right_cell;
        } else if constexpr (std::is_same_v<T, Layer>) {   // s305
            j = {{"kind", "layer"}, {"name", v.name}, {"pos", v.pos}, {"visible", v.visible}, {"locked", v.locked}, {"print", v.print}};
            if (!v.color.empty()) j["color"] = v.color;
        } else if constexpr (std::is_same_v<T, Guide>) {
            j = {{"kind", "guide"}, {"owner", v.owner}, {"vertical", v.vertical}, {"pos", v.pos}};
        } else if constexpr (std::is_same_v<T, GenList>) {
            j = {{"kind", "list"}, {"name", v.name}, {"type", en(v.kind)}, {"pos", v.pos},
                 {"from_styles", v.from_styles}, {"placed_on", v.placed_on},
                 {"built_entries", v.built_entries}};
            if (!v.story.empty()) j["story"] = v.story;   // s087
            if (!v.entry_styles.empty()) j["entry_styles"] = v.entry_styles;   // s088
            if (!v.numbers) j["numbers"] = false;                              // s090
            if (v.cite_order) j["cite_order"] = true;                          // s142
        }
        return j;
    }, r);
}

std::optional<Record> from(const json& j) {
    const std::string k = val<std::string>(j, "kind", "");
    if (k == "settings") {
        Settings v;
        v.title = val(j, "title", v.title);
        v.trim_w = val(j, "trim_w", v.trim_w);
        v.trim_h = val(j, "trim_h", v.trim_h);
        v.bleed = val(j, "bleed", v.bleed);
        v.facing = val(j, "facing", v.facing);
        v.wrap_beneath = val(j, "wrap_beneath", false);   // s069
        v.units = static_cast<Units>(std::clamp(val(j, "units", 0), 0, 3));   // s073
        v.ruler_origin = static_cast<RulerOrigin>(std::clamp(val(j, "ruler_origin", 0), 0, 2));   // s154
        if (j.contains("zero") && j["zero"].is_array() && j["zero"].size() == 2 && j["zero"][0].is_number() && j["zero"][1].is_number()) {
            v.zero_x = j["zero"][0].get<double>();
            v.zero_y = j["zero"][1].get<double>();
        }
        v.note_restart = static_cast<NoteRestart>(std::clamp(val(j, "note_restart", 0), 0, 3));   // s124: chapter   // s111
        v.note_style = static_cast<NoteStyle>(std::clamp(val(j, "note_style", 0), 0, 3));
        v.note_area = std::clamp(val(j, "note_area", 100), 10, 100);   // s117
        v.note_rule = std::clamp(val(j, "note_rule", 33), 0, 100);   // s118
        v.note_rule_w = std::clamp(val(j, "note_rule_w", 0.5), 0.1, 6.0);
        v.note_space = std::clamp(val(j, "note_space", 0.0), 0.0, 36.0);
        v.note_cont = val(j, "note_cont", std::string{});
        v.note_at = static_cast<NoteAt>(std::clamp(val(j, "note_at", 0), 0, 2));   // s120
        v.note_title = val(j, "note_title", std::string("Notes"));
        v.author = val(j, "author", std::string{});   // s239
        v.reflow = val(j, "reflow", false);           // s255
        v.reflow_trim = val(j, "reflow_trim", false); // s256
        v.fit_limit = std::clamp(val(j, "fit_limit", 10.0), 1.0, 50.0);   // s358
        v.fit_live = val(j, "fit_live", false);                            // s362
        v.grid_view = val(j, "grid_view", 0);          // s353
        v.language = val<std::string>(j, "language", "");   // s307
        v.run_head = val(j, "run_head", std::string{});   // s240
        v.run_sub = val(j, "run_sub", std::string{});
        v.note_num = static_cast<Settings::NoteNum>(std::clamp(val(j, "note_num", 0), 0, 3));   // s126
        if (j.contains("export")) {   // s032
            const auto& e = j.at("export");
            v.exp = {val(e, "print", true), val(e, "bleed", true), val(e, "marks", false),
                     val<std::string>(e, "profile", ""), val(e, "convert", false), val(e, "standard", 0),
                     val<std::string>(e, "range", ""), val(e, "bookmarks", true)};   // s077
            if (e.contains("mark_lists") && e.at("mark_lists").is_array())   // s082
                for (const auto& m : e.at("mark_lists"))
                    if (m.is_string()) v.exp.mark_lists.push_back(m.get<std::string>());
            v.exp.spreads = val(e, "spreads", false);   // s084
            v.exp.perceptual = val(e, "perceptual", false);   // s085
            v.exp.rebuild = val(e, "rebuild", true);          // s089
        }
        if (j.contains("queries") && j.at("queries").is_array())   // s078
            for (const auto& q : j.at("queries"))
                v.queries.push_back({val<std::string>(q, "name", ""), val<std::string>(q, "what", ""), val<std::string>(q, "with", ""),
                                     val(q, "case", false), val(q, "word", false), val(q, "mode", 0), val(q, "format", 0),
                                     val<std::string>(q, "in", ""), val<std::string>(q, "apply", "")});
        return v;
    }
    if (k == "section") {
        Section v;
        v.name = val<std::string>(j, "name", "");
        v.start_page = val<std::string>(j, "start_page", "");
        v.numbering = de(j, "numbering", Numbering::Arabic);
        v.start_at = val(j, "start_at", 1);
        v.starts = de(j, "starts", Side::Any);
        v.master = val<std::string>(j, "master", "");
        return v;
    }
    if (k == "page") {
        Page v;
        v.pos = val(j, "pos", 0.0);
        v.w = val(j, "w", v.w);
        v.h = val(j, "h", v.h);
        v.folds = val(j, "folds", std::vector<double>{});
        v.master = val<std::string>(j, "master", "");
        if (j.contains("margins") && j["margins"].is_array() && j["margins"].size() == 4) {   // s062
            const auto& a = j["margins"];
            v.margins = Margins{a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()};
        }
        return v;
    }
    if (k == "master") {
        Master v;
        v.prefix = val<std::string>(j, "prefix", "");
        v.name = val<std::string>(j, "name", "");
        v.pos = val(j, "pos", 0.0);
        v.w = val(j, "w", v.w);
        v.h = val(j, "h", v.h);
        v.folds = val(j, "folds", std::vector<double>{});
        v.columns = val(j, "columns", 1);
        v.based_on = val<std::string>(j, "based_on", "");
        if (j.contains("margins") && j.at("margins").is_array() && j.at("margins").size() == 4) {
            const auto& m = j.at("margins");
            v.margins = {m[0].get<double>(), m[1].get<double>(), m[2].get<double>(), m[3].get<double>()};
        }
        v.gutter = val(j, "gutter", 12.0);
        v.grid = val(j, "grid", 0.0);   // s036
        v.grid_start = val(j, "grid_start", 0.0);   // s350
        v.grid_from_page = val(j, "grid_from_page", false);
        v.grid_color = val(j, "grid_color", std::string{});   // s353
        // s147: its bleed and facing; a file from before has neither -- -1, the document's (from_json).
        v.bleed = j.contains("bleed") ? val(j, "bleed", v.bleed) : -1.0;
        v.facing = val(j, "facing", true);
        return v;
    }
    if (k == "frame") {
        Frame v;
        v.owner = val<std::string>(j, "owner", "");
        v.kind = de(j, "type", FrameKind::Text);
        v.x = val(j, "x", 0.0); v.y = val(j, "y", 0.0);
        v.w = val(j, "w", 0.0); v.h = val(j, "h", 0.0);
        v.rot = val(j, "rot", 0.0); v.z = val(j, "z", 0.0);
        v.story = val<std::string>(j, "story", "");
        v.next = val<std::string>(j, "next", "");
        v.asset = val<std::string>(j, "asset", "");
        v.fit = de(j, "fit", ImageFit::Fill);
        v.pic_x = val(j, "pic_x", 0.0);
        v.pic_y = val(j, "pic_y", 0.0);
        v.pic_w = val(j, "pic_w", 0.0);
        v.columns = val(j, "columns", 1);
        v.gutter = val(j, "gutter", 12.0);
        v.balance = val(j, "balance", false);
        v.widths = val(j, "widths", std::vector<double>{});
        v.fill = val<std::string>(j, "fill", "");
        v.stroke = val<std::string>(j, "stroke", "");
        v.stroke_w = val(j, "stroke_w", 1.0);
        v.fill_tint = val(j, "fill_tint", 1.0);
        v.stroke_tint = val(j, "stroke_tint", 1.0);
        v.opacity = val(j, "opacity", 1.0);
        v.side = de(j, "side", Side::Any);
        v.overrides = val<std::string>(j, "overrides", "");
        v.wrap = de(j, "wrap", Wrap::None);
        v.valign = de(j, "valign", VAlign::Top);   // s042
        v.autosize = val(j, "autosize", false);    // s048
        v.autosize_dims = std::clamp(val(j, "autosize_dims", 0), 0, 2);   // s254
        v.autosize_from = std::clamp(val(j, "autosize_from", 0), 0, 2);
        v.autosize_min = std::max(0.0, val(j, "autosize_min", 0.0));
        v.ignore_wrap = val(j, "ignore_wrap", false);   // s069
        v.group = val(j, "group", std::string{});      // s300
        v.locked = val(j, "locked", false);            // s301
        v.layer = val<std::string>(j, "layer", "");    // s305
        v.body = val(j, "body", false);                // s351
        v.follow_body = val(j, "follow_body", false);
        if (j.contains("fit_margins") && j["fit_margins"].is_array() && j["fit_margins"].size() == 4) {   // s352
            v.fit_margins = true;
            v.fit_x = j["fit_margins"][0].get<double>();
            v.fit_y = j["fit_margins"][1].get<double>();
            v.fit_w = j["fit_margins"][2].get<double>();
            v.fit_h = j["fit_margins"][3].get<double>();
        }
        v.role = std::clamp(val(j, "role", 0), 0, 2);   // s275
        v.across = val(j, "across", false);   // s155
        v.shape = de(j, "shape", ShapeKind::Rect);   // s197
        v.open = val(j, "open", false);
        v.cap = val(j, "cap", 0); v.join = val(j, "join", 0); v.dash = val(j, "dash", 0);   // s204
        v.end_a = val(j, "end_a", 0); v.end_b = val(j, "end_b", 0);
        v.radius = val(j, "radius", 0.0);   // s205
        if (j.contains("fx") && j["fx"].is_object()) {   // s375
            const auto& x = j["fx"];
            auto& e = v.fx;
            e.shadow = val(x, "shadow", false);
            e.shadow_swatch = val<std::string>(x, "shadow_swatch", "");
            e.shadow_opacity = std::clamp(val(x, "shadow_opacity", 0.75), 0.0, 1.0);
            e.shadow_dx = std::clamp(val(x, "shadow_dx", 4.0), -1000.0, 1000.0);
            e.shadow_dy = std::clamp(val(x, "shadow_dy", 4.0), -1000.0, 1000.0);
            e.shadow_size = std::clamp(val(x, "shadow_size", 5.0), 0.0, 500.0);
            e.feather = std::clamp(val(x, "feather", 0.0), 0.0, 500.0);
            e.blur = std::clamp(val(x, "blur", 0.0), 0.0, 500.0);
        }
        v.subs = val(j, "subs", std::vector<int>{});   // s211
        v.on_path = val(j, "on_path", false); v.path_from = val(j, "path_from", 0.0);   // s216
        v.path_flip = val(j, "path_flip", false); v.path_align = val(j, "path_align", 0);   // s218
        v.path_to = val(j, "path_to", 0.0);   // s221
        v.path_effect = std::clamp(val(j, "path_effect", 0), 0, 4);
        v.path_spacing = std::max(0.0, val(j, "path_spacing", 0.0));   // s225
        v.clip_path = val(j, "clip_path", std::string{});   // s227
        v.rot = val(j, "rot", 0.0);   // s228
        v.shear = std::clamp(val(j, "shear", 0.0), -85.0, 85.0);
        v.flip = val(j, "flip", false);
        v.sx = std::clamp(val(j, "sx", 1.0), 0.01, 100.0);   // s232
        v.sy = std::clamp(val(j, "sy", 1.0), 0.01, 100.0);   // s223
        if (j.contains("path") && j["path"].is_array())
            for (const auto& a : j["path"])
                if (a.is_array() && a.size() >= 6)
                    v.path.push_back({a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>(),
                                      a[4].get<double>(), a[5].get<double>(), a.size() > 6 && a[6].get<int>() != 0});
        if (j.contains("wrap_off") && j["wrap_off"].is_array() && j["wrap_off"].size() == 4) {
            const auto& a = j["wrap_off"];
            v.wrap_off = {a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()};
        }
        if (j.contains("inset") && j["inset"].is_array() && j["inset"].size() == 4) {   // s040
            const auto& a = j["inset"];
            v.inset = {a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()};
        }
        if (j.contains("col_rule") && j["col_rule"].is_object()) {   // s055
            const auto& r = j["col_rule"];
            v.col_rule = {val(r, "weight", 0.0), val<std::string>(r, "color", ""), val(r, "tint", 1.0), val(r, "inset", 0.0)};
        }
        return v;
    }
    if (k == "story") {
        Story v;
        v.name = val<std::string>(j, "name", "");
        if (j.contains("paras"))
            for (const auto& p : j.at("paras"))
            {
                Para para{val<std::string>(p, "style", ""), val<std::string>(p, "text", ""), {}};
                if (p.contains("runs"))
                    for (const auto& r : p.at("runs")) {
                        Run run{val(r, "start", 0), val(r, "end", 0), val<std::string>(r, "style", "")};
                        if (r.contains("local")) {
                            const auto& l = r.at("local");
                            run.local = local_of_json(l);   // s030; s159, s260
                        }
                        para.runs.push_back(run);
                    }
                para.restart = val(p, "restart", 0);   // s047
                para.fit = val(p, "fit", 0.0);         // s358
                para.fit_state = static_cast<FitState>(std::clamp(val(p, "fit_state", 0), 0, 3));
                para.brk = de(p, "brk", ParaStart::Anywhere);   // s055
                if (p.contains("own") && p.at("own").is_object()) {   // s093
                    const auto& o = p.at("own");
                    if (o.contains("align")) para.over.align = de(o, "align", Align::Left);
                    for (const auto& [k, slot] : {std::pair<const char*, std::optional<double>*>{"left_indent", &para.over.left_indent},
                                                  {"right_indent", &para.over.right_indent}, {"first_indent", &para.over.first_indent},
                                                  {"space_before", &para.over.space_before}, {"space_after", &para.over.space_after},
                                                  {"leading", &para.over.leading}})   // s378
                        if (o.contains(k) && o.at(k).is_number()) *slot = o.at(k).get<double>();
                    if (o.contains("keep_next") && o.at("keep_next").is_boolean()) para.over.keep_next = o.at("keep_next").get<bool>() ? 1 : 0;   // s094
                    if (o.contains("keep_next") && o.at("keep_next").is_number_integer())   // s257: lines
                        para.over.keep_next = std::clamp(o.at("keep_next").get<int>(), 0, 5);
                    if (o.contains("hyphenate") && o.at("hyphenate").is_boolean()) para.over.hyphenate = o.at("hyphenate").get<bool>();
                    if (o.contains("keep_lines") && o.at("keep_lines").is_number_integer()) para.over.keep_lines = o.at("keep_lines").get<int>();
                    if (o.contains("tabs") && o.at("tabs").is_array()) {   // s157
                        std::vector<TabStop> tabs;
                        for (const auto& t : o.at("tabs"))
                            tabs.push_back({val(t, "pos", 0.0), de(t, "align", TabAlign::Left), val<std::string>(t, "leader", "")});
                        para.over.tabs = tabs;
                    }
                }
                if (p.contains("notes") && p.at("notes").is_array())   // s109
                    for (const auto& n : p.at("notes")) {
                        Note note{val<std::string>(n, "text", ""), {}};
                        if (n.contains("runs"))
                            for (const auto& r : n.at("runs")) {
                                Run run{val(r, "start", 0), val(r, "end", 0), val<std::string>(r, "style", "")};
                                if (r.contains("local")) {
                                    const auto& l = r.at("local");
                                    run.local = local_of_json(l);   // s030; s159, s260
                                }
                                note.runs.push_back(run);
                            }
                        para.notes.push_back(std::move(note));
                    }
                fit_notes(para);   // a mark without its note (or the other way): made to match
                if (p.contains("refs") && p.at("refs").is_array())   // s128
                    for (const auto& r : p.at("refs")) {
                        para.refs.push_back({val<std::string>(r, "to", ""), static_cast<RefShow>(std::clamp(val(r, "show", 0), 0, 5)),
                                             val<std::string>(r, "pattern", "")});   // s129
                        if (r.contains("more") && r.at("more").is_array())   // s143
                            for (const auto& m : r.at("more")) para.refs.back().more.push_back(m.is_string() ? m.get<std::string>() : std::string{});
                    }
                if (p.contains("copy_of") && p.at("copy_of").is_string()) para.copy_of = p.at("copy_of").get<std::string>();   // s201
                if (p.contains("anchors") && p.at("anchors").is_array())
                    for (const auto& a : p.at("anchors")) para.anchors.push_back(a.is_string() ? a.get<std::string>() : std::string{});
                if (p.contains("index") && p.at("index").is_array())   // s134
                    for (const auto& m : p.at("index")) para.index.push_back({val<std::string>(m, "term", ""), val<std::string>(m, "sub", ""),
                                             val<std::string>(m, "see", ""), val(m, "also", false),
                                             static_cast<IndexSpan>(std::clamp(val(m, "span", 0), 0, 4)), val(m, "count", 1)});   // s136, s139
                if (p.contains("tables") && p.at("tables").is_array())   // s314
                    for (const auto& t : p.at("tables")) para.tables.push_back(table_of_json(t));
                fit_marks(para);
                v.paras.push_back(std::move(para));
            }
        return v;
    }
    if (k == "style") {
        Style v;
        v.name = val<std::string>(j, "name", "");
        v.kind = de(j, "type", StyleKind::Paragraph);
        v.pos = val(j, "pos", 0.0);
        v.family = val(j, "family", v.family);
        v.size = val(j, "size", v.size);
        v.leading = val(j, "leading", v.leading);
        v.bold = val(j, "bold", false);
        v.italic = val(j, "italic", false);
        v.no_break = val(j, "no_break", false);   // s075
        v.tracking = val(j, "tracking", 0.0);   // s260
        v.hscale = std::clamp(val(j, "hscale", 100.0), kMinHScale, kMaxHScale);   // s364
        v.shift = val(j, "shift", 0.0);
        v.position = std::clamp(val(j, "position", 0), 0, 2);
        v.caps = std::clamp(val(j, "caps", 0), 0, 2);
        v.underline = val(j, "underline", false);
        v.strike = val(j, "strike", false);
        v.ot = j.contains("ot") ? ot_of_json(j["ot"]) : OtFeatures{};   // s264
        v.span = val(j, "span", false);           // s166
        v.split = std::clamp(val(j, "split", 0), 0, 4);   // s183
        v.lang = val(j, "lang", std::string{});   // s190
        v.top_space = val(j, "top_space", false);   // s242
        v.split_gutter = val(j, "split_gutter", 12.0);
        v.split_run = val(j, "split_run", false);   // s293
        v.align = de(j, "align", Align::Left);
        v.space_before = val(j, "space_before", 0.0);
        v.space_after = val(j, "space_after", 0.0);
        v.color = val<std::string>(j, "color", "");
        v.color_tint = val(j, "color_tint", 1.0);
        v.left_indent = val(j, "left_indent", 0.0);
        v.right_indent = val(j, "right_indent", 0.0);
        v.first_indent = val(j, "first_indent", 0.0);
        v.skip_after_heading = val(j, "skip_after_heading", val(j, "indent_after_same", false));   // s026 files said indent_after_same
        v.drop_lines = val(j, "drop_lines", 0);
        v.drop_chars = val(j, "drop_chars", 1);
        v.align_grid = val(j, "align_grid", false);   // s036
        v.hyphenate = val(j, "hyphenate", false);     // s038
        v.hyph_limit = val(j, "hyph_limit", 2);        // s065
        v.hyph_shortest = val(j, "hyph_shortest", 5);
        v.hyph_last_word = val(j, "hyph_last_word", false);
        if (j.contains("keep_next") && j["keep_next"].is_boolean()) v.keep_next = j["keep_next"].get<bool>() ? 1 : 0;   // s039
        else if (j.contains("keep_next") && j["keep_next"].is_number_integer()) v.keep_next = std::clamp(j["keep_next"].get<int>(), 0, 5);   // s257
        else v.keep_next = 0;
        v.keep_lines = val(j, "keep_lines", 0);
        v.start = de(j, "start", ParaStart::Anywhere);   // s043
        v.contents = std::clamp(val(j, "contents", 0), 0, 3);   // s374
        v.drop_gap = val(j, "drop_gap", -1.0);   // s374c
        if (v.drop_gap >= 0) v.drop_gap = std::min(v.drop_gap, 72.0);
        if (j.contains("tabs") && j["tabs"].is_array())
            for (const auto& t : j["tabs"])
                v.tabs.push_back({val(t, "pos", 0.0), de(t, "align", TabAlign::Left), val<std::string>(t, "leader", "")});
        for (const auto& [key, r] : {std::pair{"rule_above", &v.rule_above}, std::pair{"rule_below", &v.rule_below}})   // s044
            if (j.contains(key) && j[key].is_object()) {
                const auto& o = j[key];
                *r = {val(o, "weight", 0.0), val<std::string>(o, "color", ""), val(o, "tint", 1.0), val(o, "offset", 0.0), val(o, "text", false)};
            }
        if (j.contains("list") && j["list"].is_object()) {   // s045
            const auto& o = j["list"];
            v.list = {de(o, "type", ListType::None), val<std::string>(o, "bullet", "\u2022"), de(o, "numbering", Numbering::Arabic),
                      val<std::string>(o, "after", "."), val(o, "hang", 18.0), val(o, "continues", false), val(o, "level", 1),
                      val(o, "with_parent", false), val<std::string>(o, "marker_style", "")};
        }
        v.based_on = val<std::string>(j, "based_on", "");   // s037
        v.next = val<std::string>(j, "next", "");
        if (j.contains("own") && j["own"].is_array())
            for (const auto& k : j["own"]) if (k.is_string()) v.own.push_back(k.get<std::string>());
        std::sort(v.own.begin(), v.own.end());
        return v;
    }
    if (k == "swatch") {
        Swatch v;
        v.name = val<std::string>(j, "name", "");
        v.pos = val(j, "pos", 0.0);
        v.model = de(j, "model", ColorModel::CMYK);
        v.v = val(j, "v", std::array<double, 4>{});
        v.spot = val<std::string>(j, "spot", "");
        v.preview = val(j, "preview", v.preview);
        v.from = val<std::string>(j, "from", "");   // s171
        return v;
    }
    if (k == "asset") {
        Asset v;
        v.name = val<std::string>(j, "name", "");
        v.pos = val(j, "pos", 0.0);
        v.path = val<std::string>(j, "path", "");
        v.embedded = val(j, "embedded", false);
        v.color = val(j, "color", v.color);
        v.px_w = val(j, "px_w", 0);
        v.vec_w = val(j, "vec_w", 0.0);   // s188
        v.vec_h = val(j, "vec_h", 0.0);
        v.px_h = val(j, "px_h", 0);
        v.source = val<std::string>(j, "source", "");
        v.stamp = val(j, "stamp", std::int64_t{0});
        if (j.contains("clip") && j["clip"].is_array())   // s189
            for (const auto& e : j["clip"]) if (e.is_number()) v.clip.push_back(e.get<float>());
        if (j.contains("shape") && j["shape"].is_array())   // s173
            for (const auto& e : j["shape"]) if (e.is_number()) v.shape.push_back(e.get<float>());
        if (j.contains("paths") && j["paths"].is_array())   // s227
            for (const auto& p : j["paths"]) {
                if (!p.is_object()) continue;
                v.path_names.push_back(val<std::string>(p, "name", ""));
                auto& c = v.path_clips.emplace_back();
                auto& s = v.path_shapes.emplace_back();
                if (p.contains("clip") && p["clip"].is_array()) for (const auto& e : p["clip"]) if (e.is_number()) c.push_back(e.get<float>());
                if (p.contains("shape") && p["shape"].is_array()) for (const auto& e : p["shape"]) if (e.is_number()) s.push_back(e.get<float>());
            }
        return v;
    }
    if (k == "cellstyle") {   // s342
        CellStyle v;
        v.name = val<std::string>(j, "name", "Cell Style");
        v.pos = val(j, "pos", 0.0);
        if (j.contains("fill") && j["fill"].is_string()) { v.fill = j["fill"].get<std::string>(); v.fill_tint = std::clamp(val(j, "tint", 1.0), 0.0, 1.0); }
        if (j.contains("valign") && j["valign"].is_number()) v.valign = std::clamp(j["valign"].get<int>(), 0, 2);
        if (j.contains("borders") && j["borders"].is_array())
            for (std::size_t k2 = 0; k2 < 4 && k2 < j["borders"].size(); ++k2) {
                const auto& x = j["borders"][k2];
                if (!x.is_object()) continue;
                v.borders[k2].w = std::clamp(val(x, "w", 0.0), 0.0, 72.0);
                v.borders[k2].color = val<std::string>(x, "color", "");
                v.borders[k2].tint = std::clamp(val(x, "tint", 1.0), 0.0, 1.0);
            }
        v.para_style = val<std::string>(j, "para_style", "");
        return v;
    }
    if (k == "tablestyle") {   // s342
        TableStyle v;
        v.name = val<std::string>(j, "name", "Table Style");
        v.pos = val(j, "pos", 0.0);
        v.rule_w = std::clamp(val(j, "rule_w", 0.5), 0.0, 72.0);
        v.rule_color = val<std::string>(j, "rule_color", "");
        v.inset = std::clamp(val(j, "inset", 4.0), 0.0, 500.0);
        v.header_fill = val<std::string>(j, "header_fill", "");
        v.header_tint = val(j, "header_tint", 0.2);
        v.band_fill = val<std::string>(j, "band_fill", "");
        v.band_tint = val(j, "band_tint", 0.1);
        v.band_every = std::max(1, val(j, "band_every", 1));
        v.header_cell = val<std::string>(j, "header_cell", "");
        v.body_cell = val<std::string>(j, "body_cell", "");
        v.footer_cell = val<std::string>(j, "footer_cell", "");
        v.left_cell = val<std::string>(j, "left_cell", "");   // s346
        v.right_cell = val<std::string>(j, "right_cell", "");
        return v;
    }
    if (k == "layer") {   // s305
        Layer v;
        v.name = val<std::string>(j, "name", "Layer");
        v.pos = val(j, "pos", 0.0);
        v.visible = val(j, "visible", true);
        v.locked = val(j, "locked", false);
        v.print = val(j, "print", true);
        v.color = val<std::string>(j, "color", "");
        return v;
    }
    if (k == "guide") {
        Guide v;
        v.owner = val<std::string>(j, "owner", "");
        v.vertical = val(j, "vertical", true);
        v.pos = val(j, "pos", 0.0);
        return v;
    }
    if (k == "list") {
        GenList v;
        v.name = val<std::string>(j, "name", "");
        v.kind = de(j, "type", ListKind::Contents);
        v.pos = val(j, "pos", 0.0);
        v.from_styles = val(j, "from_styles", std::vector<std::string>{});
        v.placed_on = val<std::string>(j, "placed_on", "");
        v.built_entries = val(j, "built_entries", -1);
        v.story = val<std::string>(j, "story", "");   // s087
        v.numbers = val(j, "numbers", true);   // s090
        v.cite_order = val(j, "cite_order", false);   // s142
        if (j.contains("entry_styles") && j.at("entry_styles").is_array())   // s088
            for (const auto& e : j.at("entry_styles")) v.entry_styles.push_back(e.is_string() ? e.get<std::string>() : std::string{});
        return v;
    }
    return std::nullopt;   // a kind this Composix doesn't know: skipped
}

}  // namespace

std::string record_json(const Doc& d, const Doc::Id& id) {   // s348
    const auto& recs = d.records();
    const auto it = recs.find(id);
    return it == recs.end() ? std::string{} : to(it->second).dump();
}

std::string to_json(const Doc& d) {
    json recs = json::array();
    for (const auto& [id, r] : d.records()) {   // std::map: stable id order, clean diffs
        json j = to(r);
        j["id"] = id;
        recs.push_back(std::move(j));
    }
    json root = {{"composix", kFormat}, {"records", recs}};
    return root.dump(2);
}

bool from_json(Doc& d, const std::string& text, std::string* err) {
    json root;
    try {
        root = json::parse(text);
    } catch (const std::exception& e) {
        if (err) *err = std::string("not JSON: ") + e.what();
        return false;
    }
    if (!root.is_object() || !root.contains("records") || !root.at("records").is_array()) {
        if (err) *err = "not a Composix document (no records)";
        return false;
    }
    if (val(root, "composix", 0) > kFormat) {
        if (err) *err = "written by a newer Composix (format " + std::to_string(val(root, "composix", 0)) + ")";
        return false;
    }
    try {
        d.reset();
        Doc::Loading load(d);
        for (const auto& j : root.at("records")) {
            const std::string id = val<std::string>(j, "id", "");
            if (id.empty()) continue;
            if (auto r = from(j)) d.put(id, *r);
        }
        // s147: masters from before had no bleed / facing of their own -- the document's.
        const auto& st = d.settings();
        for (const auto& mid : d.ids_of<Master>()) {
            Master m = *d.as<Master>(mid);
            if (m.bleed >= 0) continue;
            m.bleed = st.bleed;
            m.facing = st.facing;
            d.put(mid, m);
        }
    } catch (const std::exception& e) {
        if (err) *err = std::string("bad record: ") + e.what();
        return false;
    }
    return true;
}

namespace {
bool ends_with_ext(const std::string& s) {
    const std::string ext = kProjectExt;
    if (s.size() <= ext.size()) return false;
    for (std::size_t i = 0; i < ext.size(); ++i) {
        char c = s[s.size() - ext.size() + i];
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        if (c != ext[i]) return false;
    }
    return true;
}
std::string trim_slashes(std::string s) {
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}
}  // namespace

std::string project_path(const std::string& typed) {
    std::string s = trim_slashes(typed);
    if (s.empty() || s == "/") return s;
    return ends_with_ext(s) ? s : s + kProjectExt;
}

std::string project_name(const std::string& dir) {
    std::string n = fs::path(trim_slashes(dir)).filename().string();
    if (ends_with_ext(n)) n.resize(n.size() - std::string(kProjectExt).size());
    return n;
}

bool save_project(const Doc& d, const std::string& dir, std::string* err, const std::string& from_dir) {
    std::error_code ec;
    fs::create_directories(fs::path(dir) / "assets", ec);
    if (ec) { if (err) *err = ec.message(); return false; }
    // Save As: the embedded files come along (s009).
    if (!from_dir.empty() && fs::path(from_dir) != fs::path(dir)) {
        for (const auto& aid : d.ids_of<Asset>()) {
            const auto* a = d.as<Asset>(aid);
            if (!a->embedded || fs::path(a->path).is_absolute()) continue;
            const fs::path src = fs::path(from_dir) / a->path, dst = fs::path(dir) / a->path;
            if (!fs::exists(src, ec) || fs::exists(dst, ec)) continue;
            fs::create_directories(dst.parent_path(), ec);
            fs::copy_file(src, dst, ec);
            if (ec) { if (err) *err = "copying " + a->name + ": " + ec.message(); return false; }
        }
    }
    // Write beside, then rename: a crash mid-save never leaves half a document.
    const fs::path out = fs::path(dir) / "document.json";
    const fs::path tmp = fs::path(dir) / "document.json.tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { if (err) *err = "cannot write " + tmp.string(); return false; }
        f << to_json(d) << '\n';
        if (!f) { if (err) *err = "write failed: " + tmp.string(); return false; }
    }
    fs::rename(tmp, out, ec);
    if (ec) { if (err) *err = ec.message(); return false; }
    return true;
}

bool load_project(Doc& d, const std::string& dir, std::string* err) {
    const fs::path in = fs::path(dir) / "document.json";
    std::ifstream f(in, std::ios::binary);
    if (!f) { if (err) *err = "no document.json in " + dir; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    return from_json(d, ss.str(), err);
}

std::vector<UnusedFile> unused_asset_files(const Doc& d, const std::string& dir, const std::vector<std::string>& also_used) {   // s097
    std::vector<UnusedFile> out;
    if (dir.empty()) return out;
    std::error_code ec;
    const fs::path folder = fs::path(dir) / "assets";
    if (!fs::is_directory(folder, ec)) return out;
    std::set<std::string> used;
    const auto norm = [&](const std::string& p) {
        fs::path q(p);
        if (q.is_relative()) q = fs::path(dir) / q;
        return fs::weakly_canonical(q, ec).string();
    };
    for (const auto& id : d.ids_of<Asset>()) used.insert(norm(d.as<Asset>(id)->path));
    for (const auto& p : also_used) used.insert(norm(p));
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        if (!e.is_regular_file(ec)) continue;
        if (used.count(norm(e.path().string()))) continue;
        out.push_back({e.path().string(), e.file_size(ec)});
    }
    std::sort(out.begin(), out.end(), [](const UnusedFile& a, const UnusedFile& b) { return a.path < b.path; });
    return out;
}

std::string bytes_text(std::uintmax_t n) {   // s097
    char b[32];
    if (n < 1024) return std::to_string(n) + " bytes";
    if (n < 1024 * 1024) { std::snprintf(b, sizeof b, "%.0f KB", static_cast<double>(n) / 1024); return b; }
    std::snprintf(b, sizeof b, "%.1f MB", static_cast<double>(n) / (1024.0 * 1024.0));
    return b;
}

ProjectSummary summarize_project(const std::string& dir, Doc* keep) {
    ProjectSummary out;
    Doc d;
    if (!load_project(d, dir)) return out;
    out.ok = true;
    out.title = d.settings().title.empty() ? fs::path(dir).filename().string() : d.settings().title;
    out.trim_w = d.settings().trim_w;
    out.units = d.settings().units;   // s096
    out.trim_h = d.settings().trim_h;
    if (!d.pages().empty())   // s148: the first page's size (its master's) -- the document's trim is only a default now
        if (const auto* p = d.as<Page>(d.pages().front())) { out.trim_w = p->w; out.trim_h = p->h; }
    out.pages = static_cast<int>(d.pages().size());
    std::error_code ec;
    const auto t = fs::last_write_time(fs::path(dir) / "document.json", ec);
    if (!ec) {
        const auto sys = std::chrono::time_point_cast<std::chrono::seconds>(
            t - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
        out.saved = sys.time_since_epoch().count();
    }
    if (keep) *keep = std::move(d);
    return out;
}

std::string ago_text(long long now, long long then) {
    const long long s = now - then;
    if (s < 60) return "just now";
    if (s < 3600) { const long long m = s / 60; return std::to_string(m) + (m == 1 ? " minute ago" : " minutes ago"); }
    if (s < 86400) { const long long h = s / 3600; return std::to_string(h) + (h == 1 ? " hour ago" : " hours ago"); }
    if (s < 2 * 86400) return "yesterday";
    if (s < 7 * 86400) return std::to_string(s / 86400) + " days ago";
    const std::time_t tt = static_cast<std::time_t>(then);
    std::tm tm{};
    localtime_r(&tt, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%b %e, %Y", &tm);
    std::string r = b;
    if (const auto at = r.find("  "); at != std::string::npos) r.erase(at, 1);   // "Oct  3" -> "Oct 3"
    return r;
}

}  // namespace composix::core
