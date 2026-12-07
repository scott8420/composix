#include "layout/Flow.hpp"
#include "core/Hyphen.hpp"

#include <pango/pangocairo.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <memory>

namespace composix::layout {

// ── s364 (K3): horizontal scale ─────────────────────────────────────────────
// Pango has no per-run horizontal scale. A scaled paragraph is laid out
// once plain; then each scaled character (cluster) becomes a Pango SHAPE as
// wide as its glyphs scaled -- so breaks, carets, justification and
// alignment all see the true width -- carrying its glyphs and font. The
// glyphs are drawn scaled: on screen (and the cairo PDF) by the context's
// shape renderer; in the print PDF by PlateExport (hscaled_item).
namespace {
struct HScaleShape {
    PangoFont*        font = nullptr;
    PangoGlyphString* glyphs = nullptr;
    double            sx = 1;
};
gpointer hs_copy(gconstpointer p) {
    const auto* s = static_cast<const HScaleShape*>(p);
    return new HScaleShape{PANGO_FONT(g_object_ref(s->font)), pango_glyph_string_copy(s->glyphs), s->sx};
}
void hs_free(gpointer p) {
    auto* s = static_cast<HScaleShape*>(p);
    g_object_unref(s->font);
    pango_glyph_string_free(s->glyphs);
    delete s;
}
// The shape renderer (every measuring context's): our scaled glyphs, at the
// pen, in the colour set. A note's mark (a shape with no data) stays empty --
// its number is drawn by the frame's drawing.
void hs_render(cairo_t* cr, PangoAttrShape* attr, gboolean do_path, gpointer) {
    if (!attr->data || attr->copy_func != hs_copy) return;
    const auto* s = static_cast<const HScaleShape*>(attr->data);
    double x = 0, y = 0;
    if (cairo_has_current_point(cr)) cairo_get_current_point(cr, &x, &y);
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s->sx, 1);
    cairo_move_to(cr, 0, 0);
    if (do_path) pango_cairo_glyph_string_path(cr, s->font, s->glyphs);
    else pango_cairo_show_glyph_string(cr, s->font, s->glyphs);
    cairo_restore(cr);
}
}  // namespace

bool hscaled_item(const PangoItem* item, HScaled& out) {
    if (!item) return false;
    for (GSList* l = item->analysis.extra_attrs; l; l = l->next) {
        const auto* a = static_cast<const PangoAttribute*>(l->data);
        if (a->klass->type != PANGO_ATTR_SHAPE) continue;
        const auto* sh = reinterpret_cast<const PangoAttrShape*>(a);
        if (!sh->data || sh->copy_func != hs_copy) continue;
        const auto* s = static_cast<const HScaleShape*>(sh->data);
        out = {s->font, s->glyphs, s->sx};
        return true;
    }
    return false;
}

std::vector<HScaledAt> hscaled_glyphs(PangoLayoutLine* line, double x, double baseline) {
    std::vector<HScaledAt> out;
    if (!line) return out;
    int pen = 0;   // Pango units from x
    for (GSList* r = line->runs; r; r = r->next) {
        auto* gi = static_cast<PangoGlyphItem*>(r->data);
        HScaled s;
        const bool sc = hscaled_item(gi->item, s);
        double y = baseline;
#if PANGO_VERSION_CHECK(1, 50, 0)
        y -= gi->y_offset / static_cast<double>(PANGO_SCALE);
#endif
        for (int i = 0; i < gi->glyphs->num_glyphs; ++i) {
            const auto& g = gi->glyphs->glyphs[i];
            if (sc && i == 0) out.push_back({s, x + (pen + g.geometry.x_offset) / static_cast<double>(PANGO_SCALE), y, gi->item->offset});
            pen += g.geometry.width;
        }
    }
    return out;
}

namespace {

// One measuring context a thread: 72 dpi (1 unit = 1 pt), no hinting, so
// the same text breaks the same way at every zoom. s102: per thread (was
// one for the process) -- Pango contexts aren't thread safe, and its default
// font map is already per thread; layout off the UI thread gets its own.
PangoContext* measure_context() {
    struct Held {   // let go when the thread ends (a worker's font map with it)
        PangoContext* c;
        ~Held() { if (c) g_object_unref(c); }
    };
    thread_local Held ctx{[] {
        PangoFontMap* fm = pango_cairo_font_map_get_default();
        PangoContext* c = pango_font_map_create_context(fm);
        pango_cairo_context_set_resolution(c, 72.0);
        cairo_font_options_t* fo = cairo_font_options_create();
        cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
        cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_OFF);
        cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
        pango_cairo_context_set_font_options(c, fo);
        cairo_font_options_destroy(fo);
        pango_cairo_context_set_shape_renderer(c, hs_render, nullptr, nullptr);   // s364: scaled glyphs
        return c;
    }()};
    return ctx.c;
}

struct LayoutDel { void operator()(PangoLayout* l) const { g_object_unref(l); } };
using LayoutPtr = std::unique_ptr<PangoLayout, LayoutDel>;

// s109: the story being flowed or drawn on this thread, so a paragraph's
// footnote marks know their numbers (counted through the story).
thread_local const core::Story* tl_story = nullptr;
thread_local const core::Doc* tl_doc = nullptr;   // s124: chapter numbering reads its starts
// s348: each paragraph's span / split, read once a flow (every frame asked
// for every paragraph after it -- a Style copied each time: frames x
// paragraphs of them, a second on a 300-page novel).
struct BandFlags {
    const core::Story* st = nullptr;
    const core::Doc* d = nullptr;
    std::vector<signed char> span, split;   // split: its sub-columns (0 none)
};
thread_local BandFlags* tl_bands = nullptr;
struct StoryScope {
    const core::Story* prev;
    const core::Doc* prev_d;
    BandFlags* prev_bands;
    BandFlags bands;
    StoryScope(const core::Doc& d, const core::Story* s) : prev(tl_story), prev_d(tl_doc), prev_bands(tl_bands) {
        tl_story = s;
        tl_doc = &d;
        bands.st = s;
        bands.d = &d;
        tl_bands = &bands;
    }
    ~StoryScope() { tl_story = prev; tl_doc = prev_d; tl_bands = prev_bands; }
};
int first_note_of(const core::Para& p) {
    if (tl_story && !tl_story->paras.empty() && &p >= tl_story->paras.data() &&
        &p < tl_story->paras.data() + tl_story->paras.size())
        return tl_doc ? core::note_number(*tl_doc, *tl_story, static_cast<int>(&p - tl_story->paras.data()), 0)
                      : core::note_number(*tl_story, static_cast<int>(&p - tl_story->paras.data()), 0);
    return 1;
}
// s111: the number of the next footnote mark a layout meets, when the
// numbering starts again by page or section (the flow knows it; -1: count
// through the story).
thread_local int tl_note_first = -1;
struct NoteFirst {
    int prev;
    explicit NoteFirst(int n) : prev(tl_note_first) { tl_note_first = n; }
    ~NoteFirst() { tl_note_first = prev; }
};
// A footnote's number as it is set by its mark: smaller, raised.
constexpr double kRefSize = 0.62, kRefRise = 0.36;

// The style a paragraph is set in (Body 11/14 when it names none).
core::Style style_of(const core::Doc& d, const std::string& id) {
    if (const auto* s = d.as<core::Style>(id)) return *s;
    return core::Style{};
}

// s093: ... with the paragraph's own settings over it.
core::Style style_of(const core::Doc& d, const core::Para& p) { return core::doc::para_style(d, p); }
int split_end(const core::Doc& d, const core::Story& st, int p);   // s293 (below); s295: the in-column split too

double leading_of(const core::Style& s) { return s.leading > 0 ? s.leading : std::max(1.0, s.size * 1.2); }

// s011: a paragraph's character styles, as Pango attributes over the part of
// its text this layout holds (bytes from `from`).
void add_mark_shapes(PangoLayout* l, PangoAttrList* attrs, const core::Doc& d, const core::Para& p, int from);

// s260: a character look over [a, b) of the layout's bytes, set `size`
// points: tracking, baseline shift, super- / subscript, caps, underline,
// strikethrough. `base`: the look already under it (the paragraph's) --
// what it sets and this doesn't is set back.
void add_look(PangoAttrList* attrs, const core::CharLook& k, const core::CharLook& base, int a, int b, double size) {
    const auto add = [&](PangoAttribute* at) {
        at->start_index = static_cast<guint>(a);
        at->end_index = static_cast<guint>(b);
        pango_attr_list_insert(attrs, at);
    };
    if (k.tracking != 0 || base.tracking != 0)
        add(pango_attr_letter_spacing_new(static_cast<int>(std::lround(k.tracking / 1000.0 * size * PANGO_SCALE))));
    const auto rise_of = [&](const core::CharLook& x) {
        return x.shift + (x.position == 1 ? core::kSuperRise * size : x.position == 2 ? -core::kSubDrop * size : 0.0);
    };
    if (rise_of(k) != 0 || rise_of(base) != 0) add(pango_attr_rise_new(static_cast<int>(std::lround(rise_of(k) * PANGO_SCALE))));
    if (k.position != 0 || base.position != 0) add(pango_attr_scale_new(k.position != 0 ? core::kScriptSize : 1.0));
    if (k.caps == 2 || base.caps == 2) add(pango_attr_variant_new(k.caps == 2 ? PANGO_VARIANT_SMALL_CAPS : PANGO_VARIANT_NORMAL));
#if PANGO_VERSION_CHECK(1, 50, 0)
    if (k.caps == 1 || base.caps == 1)
        add(pango_attr_text_transform_new(k.caps == 1 ? PANGO_TEXT_TRANSFORM_UPPERCASE : PANGO_TEXT_TRANSFORM_NONE));
#endif
    if (k.underline || base.underline) add(pango_attr_underline_new(k.underline ? PANGO_UNDERLINE_SINGLE : PANGO_UNDERLINE_NONE));
    if (k.strike || base.strike) add(pango_attr_strikethrough_new(k.strike ? TRUE : FALSE));
    if (const auto feats = core::ot_settings(k.ot, base.ot); !feats.empty()) add(pango_attr_font_features_new(feats.c_str()));   // s264
}

// s265: manual kerning. Pango's letter spacing goes half before a character
// and half after it; a kern is space AFTER it. So the kerned character gets
// letter spacing (its tracking + the kern -- the line is broken knowing the
// whole of it) and then its glyph is moved back by the kern's share of the
// left half, so the character stays and what follows moves. A line's first
// character: Pango trims its left half from the width as well, so the kern's
// share of it goes back into the width (the glyph already stands still).
struct KernAt { int byte; int total, track; };   // layout bytes; Pango units
void kern_fixup(PangoLayout* l, const std::vector<KernAt>& ks) {
    if (ks.empty()) return;
    const auto left = [](int ls) {   // as Pango splits letter spacing
        int a = ls / 2;
        if ((ls & (PANGO_SCALE - 1)) == 0) a = PANGO_UNITS_ROUND(a);
        return a;
    };
    for (GSList* li = pango_layout_get_lines(l); li; li = li->next) {
        auto* line = static_cast<PangoLayoutLine*>(li->data);
        for (GSList* r = line->runs; r; r = r->next) {
            auto* gi = static_cast<PangoGlyphItem*>(r->data);
            for (int i = 0; i < gi->glyphs->num_glyphs; ++i) {
                if (!gi->glyphs->glyphs[i].attr.is_cluster_start) continue;
                const int byte = gi->item->offset + gi->glyphs->log_clusters[i];
                for (const auto& k : ks) {
                    if (k.byte != byte) continue;
                    auto& g = gi->glyphs->glyphs[i].geometry;
                    if (byte == line->start_index) g.width += left(k.total) - left(k.track);
                    else g.x_offset -= left(k.total) - left(k.track);
                    break;
                }
            }
        }
    }
}

// s260: a line's logical box without its runs' rise -- a raised or lowered
// word (superscript, baseline shift) doesn't move its line in the leading.
// (ascent above the baseline, height; points)
struct LineBox { double asc, h; };
LineBox line_box(PangoLayoutLine* line) {
    PangoRectangle lg;
    pango_layout_line_get_extents(line, nullptr, &lg);
    LineBox out{-lg.y / static_cast<double>(PANGO_SCALE), lg.height / static_cast<double>(PANGO_SCALE)};
#if PANGO_VERSION_CHECK(1, 50, 0)
    bool risen = false;
    for (GSList* l = line->runs; l && !risen; l = l->next) risen = static_cast<PangoGlyphItem*>(l->data)->y_offset != 0;
    if (!risen) return out;
    int top = 0, bot = 0;
    bool any = false;
    for (GSList* l = line->runs; l; l = l->next) {
        auto* gi = static_cast<PangoGlyphItem*>(l->data);
        PangoRectangle r;
        pango_glyph_string_extents(gi->glyphs, gi->item->analysis.font, nullptr, &r);
        if (r.height <= 0) continue;
        top = any ? std::min(top, r.y) : r.y;
        bot = any ? std::max(bot, r.y + r.height) : r.y + r.height;
        any = true;
    }
    if (any) out = {-top / static_cast<double>(PANGO_SCALE), (bot - top) / static_cast<double>(PANGO_SCALE)};
#endif
    return out;
}

// s364 (K3): the scaled characters' shapes put in `attrs`. Laid out once
// with the attributes as they are -- no letter spacing (a shape takes its
// own after), not justified (a space's natural width) -- each scaled
// cluster's glyphs read; then a shape the glyphs' width times its scale,
// as tall as its font. Tabs, line ends, a discretionary hyphen and a
// footnote's mark keep their own (unscaled) handling.
void hscale_shapes(PangoLayout* l, PangoAttrList* attrs, const std::vector<double>& hs) {
    const char* text = pango_layout_get_text(l);
    const int tlen = static_cast<int>(std::strlen(text));
    PangoAttrList* plain = pango_attr_list_copy(attrs);
    PangoAttrList* gone = pango_attr_list_filter(plain, [](PangoAttribute* a, gpointer) -> gboolean {
        return a->klass->type == PANGO_ATTR_LETTER_SPACING || a->klass->type == PANGO_ATTR_SHAPE;
    }, nullptr);
    if (gone) pango_attr_list_unref(gone);
    const bool just = pango_layout_get_justify(l);
    pango_layout_set_justify(l, FALSE);
    pango_layout_set_attributes(l, plain);
    pango_attr_list_unref(plain);
    struct Metrics { int asc, desc; };
    std::vector<std::pair<PangoFont*, Metrics>> metrics;   // a few fonts a paragraph
    const auto metrics_of = [&](PangoFont* f) {
        for (const auto& [k, m] : metrics) if (k == f) return m;
        PangoFontMetrics* fm = pango_font_get_metrics(f, nullptr);
        const Metrics m{pango_font_metrics_get_ascent(fm), pango_font_metrics_get_descent(fm)};
        pango_font_metrics_unref(fm);
        metrics.emplace_back(f, m);
        return m;
    };
    for (GSList* li = pango_layout_get_lines_readonly(l); li; li = li->next) {
        auto* line = static_cast<PangoLayoutLine*>(li->data);
        for (GSList* r = line->runs; r; r = r->next) {
            auto* gi = static_cast<PangoGlyphItem*>(r->data);
            const PangoItem* item = gi->item;
            const PangoGlyphString* gs = gi->glyphs;
            for (int i = 0; i < gs->num_glyphs;) {
                int j = i + 1;   // the cluster: glyphs i .. j-1
                while (j < gs->num_glyphs && gs->log_clusters[j] == gs->log_clusters[i]) ++j;
                const int a = item->offset + gs->log_clusters[i];
                int b = item->offset + item->length;   // its characters: a .. b-1
                for (int k = 0; k < gs->num_glyphs; ++k)
                    if (gs->log_clusters[k] > gs->log_clusters[i]) { b = std::min(b, item->offset + gs->log_clusters[k]); }
                const int at = i;
                i = j;
                if (a < 0 || a >= static_cast<int>(hs.size()) || a >= tlen || hs[static_cast<std::size_t>(a)] == 100) continue;
                const unsigned char c0 = static_cast<unsigned char>(text[a]);
                if (c0 == '\t' || c0 == '\n' || c0 == '\r') continue;
                if (c0 == 0xC2 && a + 1 < tlen && static_cast<unsigned char>(text[a + 1]) == 0xAD) continue;   // a discretionary hyphen
                if (std::strncmp(text + a, core::kMarkNote, 3) == 0) continue;   // a note's mark
                int adv = 0;
                bool drawn = false;
                for (int k = at; k < j; ++k) {
                    adv += gs->glyphs[k].geometry.width;
                    drawn = drawn || !(gs->glyphs[k].glyph == PANGO_GLYPH_EMPTY || (gs->glyphs[k].glyph & PANGO_GLYPH_UNKNOWN_FLAG));
                }
                if (!drawn) continue;
                const double sx = hs[static_cast<std::size_t>(a)] / 100.0;
                auto* g = pango_glyph_string_new();
                pango_glyph_string_set_size(g, j - at);
                for (int k = at; k < j; ++k) {
                    g->glyphs[k - at] = gs->glyphs[k];
                    g->log_clusters[k - at] = 0;
                }
                const Metrics m = metrics_of(item->analysis.font);
                PangoRectangle box{0, -m.asc, static_cast<int>(std::lround(adv * sx)), m.asc + m.desc};
                auto* data = new HScaleShape{PANGO_FONT(g_object_ref(item->analysis.font)), g, sx};
                // the cluster's first character carries it; a ligature's others take no room
                const int first_end = static_cast<int>(g_utf8_next_char(text + a) - text);
                PangoAttribute* sh = pango_attr_shape_new_with_data(&box, &box, data, hs_copy, hs_free);
                sh->start_index = static_cast<guint>(a);
                sh->end_index = static_cast<guint>(first_end);
                pango_attr_list_insert(attrs, sh);
                if (b > first_end) {
                    PangoRectangle none{0, -m.asc, 0, m.asc + m.desc};
                    PangoAttribute* z = pango_attr_shape_new(&none, &none);
                    z->start_index = static_cast<guint>(first_end);
                    z->end_index = static_cast<guint>(b);
                    pango_attr_list_insert(attrs, z);
                }
            }
        }
    }
    pango_layout_set_justify(l, just ? TRUE : FALSE);
}

void apply_runs(PangoLayout* l, const core::Doc& d, const core::Para& p, int from) {
    // s109: a footnote's mark holds the room its number takes.
    const bool marks = p.text.find(core::kMarkNote, static_cast<std::size_t>(std::max(0, from))) != std::string::npos;
    // s260: the paragraph's own character look (its style's), under its runs'.
    const core::Style ps = core::doc::para_style(d, p);
    const core::CharLook plook = core::char_look(ps);
    if (p.runs.empty() && !marks && plook == core::CharLook{}) return;
    PangoAttrList* attrs = pango_attr_list_new();
    const int n = static_cast<int>(p.text.size());
    const double psize = ps.size > 0 ? ps.size : 11;
    if (plook != core::CharLook{} && n > from) add_look(attrs, plook, {}, 0, n - from, psize);
    std::vector<KernAt> kerns;   // s265
    // s364 (K3): each byte's horizontal scale (percent), the paragraph's under its runs'
    const int len = std::max(0, n - from);
    std::vector<double> hs;
    if (plook.hscale != 100) hs.assign(static_cast<std::size_t>(len), plook.hscale);
    for (const auto& r : p.runs) {
        const int a = std::max(r.start, from), b = std::min(r.end, n);
        if (b <= a) continue;
        const auto* cs = d.as<core::Style>(r.style);
        const auto add = [&](PangoAttribute* at) {
            at->start_index = static_cast<guint>(a - from);
            at->end_index = static_cast<guint>(b - from);
            pango_attr_list_insert(attrs, at);
        };
        const auto colour = [&](const core::Swatch* sw, double tint) {
            const auto c = core::tint_rgb(core::doc::screen_rgb(*sw), tint);   // s021: at its tint
            add(pango_attr_foreground_new(static_cast<guint16>(((c >> 16) & 0xff) * 257),
                                          static_cast<guint16>(((c >> 8) & 0xff) * 257),
                                          static_cast<guint16>((c & 0xff) * 257)));
        };
        if (cs) {
            if (!cs->family.empty()) add(pango_attr_family_new(cs->family.c_str()));
            if (cs->size > 0) add(pango_attr_size_new(static_cast<int>(std::lround(cs->size * PANGO_SCALE))));
            if (cs->bold) add(pango_attr_weight_new(PANGO_WEIGHT_BOLD));
            if (cs->italic) add(pango_attr_style_new(PANGO_STYLE_ITALIC));
            if (const auto* sw = d.as<core::Swatch>(cs->color)) colour(sw, cs->color_tint);   // s015: its colour
        }
        // s030: local formatting, over the styles (later attributes win).
        const auto& l = r.local;
        if (l.bold >= 0) add(pango_attr_weight_new(l.bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL));
        if (l.italic >= 0) add(pango_attr_style_new(l.italic ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL));
        if (!l.family.empty()) add(pango_attr_family_new(l.family.c_str()));   // s378b
        if (l.size > 0) add(pango_attr_size_new(static_cast<int>(std::lround(l.size * PANGO_SCALE))));
        if (const auto* sw = d.as<core::Swatch>(l.color)) colour(sw, 1);
        // s260: its character look, where it differs from the paragraph's (or its size does).
        const double rsize = l.size > 0 ? l.size : cs && cs->size > 0 ? cs->size : psize;
        const auto look = core::char_look(ps, cs, &l);
        if (look != plook || (rsize != psize && look != core::CharLook{})) add_look(attrs, look, plook, a - from, b - from, rsize);
        if (look.hscale != plook.hscale) {   // s364
            if (hs.empty()) hs.assign(static_cast<std::size_t>(len), plook.hscale);
            for (int i = a; i < b; ++i) hs[static_cast<std::size_t>(i - from)] = look.hscale;
        }
        if (l.kern && *l.kern != 0) {   // s265: the kern on each of its characters (one, as set)
            const int track = static_cast<int>(std::lround(look.tracking / 1000.0 * rsize * PANGO_SCALE));
            const int total = track + static_cast<int>(std::lround(*l.kern / 1000.0 * rsize * PANGO_SCALE));
            add(pango_attr_letter_spacing_new(total));
            for (int i = a; i < b;) {
                kerns.push_back({i - from, total, track});
                ++i;
                while (i < b && (static_cast<unsigned char>(p.text[static_cast<std::size_t>(i)]) & 0xC0) == 0x80) ++i;
            }
        }
    }
    if (marks) add_mark_shapes(l, attrs, d, p, from);
    if (std::any_of(hs.begin(), hs.end(), [](double v) { return v != 100; })) hscale_shapes(l, attrs, hs);   // s364
    pango_layout_set_attributes(l, attrs);
    pango_attr_list_unref(attrs);
    kern_fixup(l, kerns);   // s265
}

LayoutPtr make_layout(const core::Style& st, const char* text, int len, double width, bool justify_last,
                      double indent);
// s251: a list's marker -- the paragraph's face, then its marker style over it.
LayoutPtr marker_layout(const core::Doc& d, const core::Style& st, const std::string& mk) {
    auto ml = make_layout(st, mk.c_str(), static_cast<int>(mk.size()), 1e6, false, 0);
    if (const auto* cs = d.as<core::Style>(st.list.marker_style); cs && cs->kind == core::StyleKind::Character) {
        core::Para p;
        p.text = mk;
        p.runs.push_back({0, static_cast<int>(mk.size()), st.list.marker_style});
        apply_runs(ml.get(), d, p, 0);
    }
    return ml;
}

// s109: the number's layout -- the paragraph's face, smaller.
LayoutPtr ref_layout(const PangoFontDescription* base, const std::string& digits) {
    LayoutPtr l(pango_layout_new(measure_context()));
    PangoFontDescription* fd = base ? pango_font_description_copy(base) : pango_font_description_from_string("Serif 11");
    const double size = pango_font_description_get_size(fd) / static_cast<double>(PANGO_SCALE);
    pango_font_description_set_size(fd, static_cast<int>(std::lround(std::max(4.0, size * kRefSize) * PANGO_SCALE)));
    pango_layout_set_font_description(l.get(), fd);
    pango_font_description_free(fd);
    pango_layout_set_text(l.get(), digits.c_str(), static_cast<int>(digits.size()));
    return l;
}

void add_mark_shapes(PangoLayout* l, PangoAttrList* attrs, const core::Doc& d, const core::Para& p, int from) {
    const PangoFontDescription* fd = pango_layout_get_font_description(l);
    const double size = fd ? pango_font_description_get_size(fd) / static_cast<double>(PANGO_SCALE) : 11;
    const int first = first_note_of(p);
    const auto& t = p.text;
    const auto fromz = static_cast<std::size_t>(std::max(0, from));
    for (std::size_t i = t.find(core::kMarkNote, fromz); i != std::string::npos; i = t.find(core::kMarkNote, i + 3)) {
        const int n = tl_note_first >= 0 ? tl_note_first + core::notes_in(t, fromz, i) : first + core::notes_in(t, 0, i);
        const std::string digits = core::note_label(n, d.settings().note_style);
        auto rl = ref_layout(fd, digits);
        PangoRectangle ext;
        pango_layout_get_extents(rl.get(), nullptr, &ext);
        // s114: above the baseline only -- reaching below it (deeper than the
        // font's descent) made the line a hair taller, and the lines after it
        // left the baseline grid. The number is raised; it needs no descent.
        PangoRectangle r{0, static_cast<int>(-size * 0.7 * PANGO_SCALE), ext.width + PANGO_SCALE / 4,
                         static_cast<int>(size * 0.7 * PANGO_SCALE)};
        PangoAttribute* a = pango_attr_shape_new(&r, &r);
        a->start_index = static_cast<guint>(static_cast<int>(i) - from);
        a->end_index = a->start_index + 3;
        pango_attr_list_insert(attrs, a);
    }
}

// s026: a paragraph's indents, where it is in its story (the first-line
// indent may be skipped: at the story's start / after another style).
struct Indents { double left = 0, right = 0, first = 0; };
Indents indents_of(const core::Doc& d, const core::Style& st, const core::Story& s, int p) {
    Indents in{std::max(0.0, st.left_indent), std::max(0.0, st.right_indent), st.first_indent};
    if (st.list.type != core::ListType::None) in.first = 0;   // s045: a list's first line starts with the rest (its marker hangs)
    if (st.skip_after_heading) {
        bool heading = p == 0;   // the story's start counts as one
        if (p > 0) {
            const auto prev = style_of(d, s.paras[static_cast<std::size_t>(p - 1)]);
            heading = (prev.size > 0 ? prev.size : 11) > (st.size > 0 ? st.size : 11) + 0.01;
        }
        if (heading) in.first = 0;
    }
    return in;
}

// Where a paragraph's layout sits in a column `cw` wide: its left offset,
// its width and Pango's indent. Pango hangs a NEGATIVE indent by
// indenting the other lines, so a hanging paragraph's layout starts at
// left + first (the first line's place) and Pango moves the rest in.
struct Geo { double dx, width, indent; };
Geo geo_of(const Indents& in, double cw, bool at_start) {
    const double first = at_start ? in.first : 0;
    const double dx = in.left + std::min(0.0, first);
    return {dx, std::max(1.0, cw - dx - in.right), first};
}

// s026: the style's tab stops on a layout (positions from its left edge).
void apply_tabs(PangoLayout* l, const core::Style& st) {
    if (st.tabs.empty()) return;
    PangoTabArray* tabs = pango_tab_array_new(static_cast<int>(st.tabs.size()), FALSE);
    for (std::size_t i = 0; i < st.tabs.size(); ++i) {
        const auto& t = st.tabs[i];
        PangoTabAlign a = PANGO_TAB_LEFT;
#if PANGO_VERSION_CHECK(1, 50, 0)
        switch (t.align) {
        case core::TabAlign::Left:    a = PANGO_TAB_LEFT; break;
        case core::TabAlign::Center:  a = PANGO_TAB_CENTER; break;
        case core::TabAlign::Right:   a = PANGO_TAB_RIGHT; break;
        case core::TabAlign::Decimal: a = PANGO_TAB_DECIMAL; break;
        }
#endif
        pango_tab_array_set_tab(tabs, static_cast<int>(i), a, static_cast<int>(std::lround(t.pos * PANGO_SCALE)));
#if PANGO_VERSION_CHECK(1, 50, 0)
        if (t.align == core::TabAlign::Decimal) pango_tab_array_set_decimal_point(tabs, static_cast<int>(i), '.');
#endif
    }
    pango_layout_set_tabs(l, tabs);
    pango_tab_array_free(tabs);
}

LayoutPtr make_layout(const core::Style& st, const char* text, int len, double width, bool justify_last,
                      double indent = 0) {
    LayoutPtr l(pango_layout_new(measure_context()));
    PangoFontDescription* fd = pango_font_description_new();
    pango_font_description_set_family(fd, st.family.empty() ? "Serif" : st.family.c_str());
    pango_font_description_set_size(fd, static_cast<int>(std::lround((st.size > 0 ? st.size : 11) * PANGO_SCALE)));
    pango_font_description_set_weight(fd, st.bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
    pango_font_description_set_style(fd, st.italic ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL);
    pango_layout_set_font_description(l.get(), fd);
    pango_font_description_free(fd);
    pango_layout_set_width(l.get(), static_cast<int>(std::max(1.0, width) * PANGO_SCALE));
    pango_layout_set_wrap(l.get(), PANGO_WRAP_WORD_CHAR);
    switch (st.align) {
    case core::Align::Left:    pango_layout_set_alignment(l.get(), PANGO_ALIGN_LEFT); break;
    case core::Align::Center:  pango_layout_set_alignment(l.get(), PANGO_ALIGN_CENTER); break;
    case core::Align::Right:   pango_layout_set_alignment(l.get(), PANGO_ALIGN_RIGHT); break;
    case core::Align::Justify:
        pango_layout_set_alignment(l.get(), PANGO_ALIGN_LEFT);
        pango_layout_set_justify(l.get(), TRUE);
#if PANGO_VERSION_CHECK(1, 50, 0)
        // A paragraph that continues in the next frame: its last line HERE is
        // not the paragraph's last line, so it is justified too.
        pango_layout_set_justify_last_line(l.get(), justify_last ? TRUE : FALSE);
#endif
        break;
    }
    (void)justify_last;
    if (indent != 0) pango_layout_set_indent(l.get(), static_cast<int>(std::lround(indent * PANGO_SCALE)));   // s026
    apply_tabs(l.get(), st);
    // s023: markers show as a sign of the same byte length, so every byte
    // place (caret, runs) holds.
    std::string shown(text, static_cast<std::size_t>(len));
    for (std::size_t i = 0; i + 3 <= shown.size(); ++i)
        if (const int k = core::marker_at(shown, i); k >= 0) {
            shown.replace(i, 3, core::marker_sign(k));   // ＃ ⸹ 》 《, s128: → and an unseen anchor
            i += 2;
        }
    pango_layout_set_text(l.get(), shown.c_str(), len);
    return l;
}

}  // namespace

// ── s315: tables ────────────────────────────────────────────────────────────
namespace {
// A cell paragraph's style: its own, else the table's cell style, else the
// table paragraph's.
core::Style cell_style(const core::Doc& d, const core::Table& t, const core::Para& tp, const core::Para& cp) {
    if (const auto* s = d.as<core::Style>(cp.style)) return *s;
    if (const auto* s = d.as<core::Style>(t.cell_style)) return *s;
    // the table paragraph's face, set plainly: flush left, no indents, no drop cap, no space round it
    core::Style st = core::doc::para_style(d, tp);
    if (st.align != core::Align::Center && st.align != core::Align::Right) st.align = core::Align::Left;
    st.first_indent = st.left_indent = st.right_indent = 0;
    st.space_before = st.space_after = 0;
    st.drop_lines = 0;
    st.list.type = core::ListType::None;
    return st;
}
// Each line of a cell's words: its layout (kept), its line, its top.
struct CellLine { std::shared_ptr<PangoLayout> lay; PangoLayoutLine* line; double top, h; const core::Para* para; int pi; };
std::vector<CellLine> cell_lines(const core::Doc& d, const core::Table& t, const core::Para& tp, const core::TableCell& c, double w) {
    std::vector<CellLine> out;
    double y = 0;
    static const core::Para empty_para;
    const std::size_t n = std::max<std::size_t>(1, c.paras.size());
    for (std::size_t i = 0; i < n; ++i) {
        const core::Para& cp = c.paras.empty() ? empty_para : c.paras[i];
        const auto st = cell_style(d, t, tp, cp);
        const double lead = leading_of(st);
        if (i > 0) y += st.space_before;
        auto lay = make_layout(st, cp.text.c_str(), static_cast<int>(cp.text.size()), std::max(1.0, w), false, 0);
        apply_runs(lay.get(), d, cp, 0);
        std::shared_ptr<PangoLayout> keep(static_cast<PangoLayout*>(g_object_ref(lay.get())), [](PangoLayout* l) { g_object_unref(l); });
        const int nl = std::max(1, pango_layout_get_line_count(lay.get()));
        for (int k = 0; k < nl; ++k) {
            out.push_back({keep, pango_layout_get_line_readonly(lay.get(), k), y, lead, &cp, static_cast<int>(i)});
            y += lead;
        }
        y += st.space_after;
    }
    return out;
}
double cell_height(const std::vector<CellLine>& ls) { return ls.empty() ? 0 : ls.back().top + ls.back().h; }
}  // namespace

TableGeo table_geo(const core::Doc& d, const core::Para& tp, double avail) {
    TableGeo g;
    if (tp.tables.empty()) return g;
    const auto& t = tp.tables.front();
    const int n = core::doc::table_cols(t);
    double total = 0;
    for (double w : t.widths) total += std::max(0.0, w);
    const double k = total > avail && total > 0 ? avail / total : 1;
    double x = 0;
    for (int c = 0; c < n; ++c) {
        const double w = std::max(1.0, t.widths[static_cast<std::size_t>(c)] * k);
        g.col_x.push_back(x);
        g.col_w.push_back(w);
        x += w;
    }
    g.width = x;
    const double in = std::max(0.0, t.inset);
    const int R = static_cast<int>(t.rows.size());
    const auto span_w = [&](int c, int sc) {
        double w = 0;
        for (int k = c; k < std::min(n, c + sc); ++k) w += g.col_w[static_cast<std::size_t>(k)];
        return w;
    };
    // s319: a row's height from the cells in it alone (a cell over several rows: after)
    for (int r = 0; r < R; ++r) {
        const auto& row = t.rows[static_cast<std::size_t>(r)];
        double h = 0;
        for (int c = 0; c < n && c < static_cast<int>(row.cells.size()); ++c) {
            if (core::doc::owner_of(t, r, c) != std::pair<int, int>{r, c}) continue;   // covered
            const auto& x = row.cells[static_cast<std::size_t>(c)];
            if (x.span_rows > 1) continue;
            h = std::max(h, cell_height(cell_lines(d, t, tp, x, span_w(c, x.span_cols) - 2 * in)));
        }
        g.row_h.push_back(std::max(row.min_h, h + 2 * in));
    }
    for (int r = 0; r < R; ++r)   // a cell over several rows: their sum at least its words -- the last of them taller
        for (int c = 0; c < n && c < static_cast<int>(t.rows[static_cast<std::size_t>(r)].cells.size()); ++c) {
            const auto& x = t.rows[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
            if (x.span_rows <= 1 || core::doc::owner_of(t, r, c) != std::pair<int, int>{r, c}) continue;
            const int last = std::min(R, r + x.span_rows) - 1;
            double sum = 0;
            for (int k = r; k <= last; ++k) sum += g.row_h[static_cast<std::size_t>(k)];
            const double need = cell_height(cell_lines(d, t, tp, x, span_w(c, x.span_cols) - 2 * in)) + 2 * in;
            if (need > sum) g.row_h[static_cast<std::size_t>(last)] += need - sum;
        }
    // s319: where the table may break -- before a row no merge reaches across
    g.break_before.assign(static_cast<std::size_t>(R) + 1, true);
    for (int r = 0; r < R; ++r)
        for (int c = 0; c < n && c < static_cast<int>(t.rows[static_cast<std::size_t>(r)].cells.size()); ++c) {
            const auto& x = t.rows[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
            if (core::doc::owner_of(t, r, c) != std::pair<int, int>{r, c}) continue;
            for (int k = r + 1; k < std::min(R, r + x.span_rows); ++k) g.break_before[static_cast<std::size_t>(k)] = false;
        }
    return g;
}

// s348: every story's thread worked out in one pass over the frames, kept
// for the document's revision (a page's markers resolved story by story,
// page by page asked for it hundreds of times a change -- each a scan of
// every frame, the head found in a scan of the thread for each frame).
std::vector<std::string> thread_frames(const core::Doc& d, const std::string& story) {
    struct Threads {
        std::uint64_t serial = 0, rev = ~0ull;
        std::map<std::string, std::vector<std::string>> by_story;
    };
    thread_local Threads tl;
    if (tl.serial != d.serial() || tl.rev != d.shape_revision()) {   // (the Doc's own number: not its address -- s348's first try met a new Doc where an old one had been)
        tl = Threads{d.serial(), d.shape_revision(), {}};   // s363: frames and threads -- typing doesn't move them
        std::map<std::string, std::vector<std::string>> mine;
        std::set<std::string> pointed;
        for (const auto& id : d.ids_of<core::Frame>()) {
            const auto& f = *d.as<core::Frame>(id);
            if (f.kind != core::FrameKind::Text || f.story.empty()) continue;
            mine[f.story].push_back(id);
            if (!f.next.empty()) pointed.insert(f.next);
        }
        for (const auto& [sid, frames] : mine) {
            std::string head;
            for (const auto& o : frames)
                if (!pointed.count(o)) { head = o; break; }
            // (a frame of another story pointing here doesn't make it a middle: check the pointer's story)
            if (head.empty())
                for (const auto& o : frames) {
                    bool by_own = false;
                    for (const auto& q : frames) by_own = by_own || d.as<core::Frame>(q)->next == o;
                    if (!by_own) { head = o; break; }
                }
            std::vector<std::string> out;
            std::set<std::string> seen;
            for (std::string k = head; !k.empty() && out.size() <= frames.size();) {
                const auto* f = d.as<core::Frame>(k);
                if (!f || seen.count(k)) break;   // a broken or looping thread stops
                out.push_back(k);
                seen.insert(k);
                k = f->next;
            }
            tl.by_story.emplace(sid, std::move(out));
        }
    }
    const auto it = tl.by_story.find(story);
    return it == tl.by_story.end() ? std::vector<std::string>{} : it->second;
}

namespace {
struct Cursor {
    int p = 0;
    int start = 0;
    std::vector<NoteRun> carry;   // s117: notes running on into what comes next
    bool ending = false;          // s120: the carry is the endnotes (set in the column, not the foot)
    int  end_from = 0;            // s122: the first paragraph whose notes aren't set as endnotes yet
    int  row = 0;                 // s315: a table's rows set already (it runs on from here)
};

// s018: the free spans of [x0, x1) across the band [y0, y1) -- what the
// wraps leave, narrow scraps dropped. `blocked` gets the lowest bottom of
// what covers the band (where to look next) when nothing is left.
struct Span { double x0, x1; };
std::vector<Span> free_spans(const std::vector<core::WrapRect>& wraps, double x0, double x1, double y0, double y1,
                             double* next_y) {
    std::vector<Span> spans{{x0, x1}};
    double lowest = 0;
    for (const auto& r : wraps) {
        if (r.y1 <= y0 || r.y0 >= y1 || r.x1 <= x0 || r.x0 >= x1) continue;
        lowest = lowest == 0 ? r.y1 : std::min(lowest, r.y1);
        const double cx0 = r.jump ? x0 : r.x0, cx1 = r.jump ? x1 : r.x1;
        std::vector<Span> cut;
        for (const auto& s : spans) {
            if (cx1 <= s.x0 || cx0 >= s.x1) { cut.push_back(s); continue; }
            if (cx0 > s.x0) cut.push_back({s.x0, cx0});
            if (cx1 < s.x1) cut.push_back({cx1, s.x1});
        }
        spans = std::move(cut);
    }
    const double least = std::min(x1 - x0, 18.0);   // a scrap narrower than this takes no text
    std::erase_if(spans, [&](const Span& s) { return s.x1 - s.x0 < least - 0.01; });
    if (spans.empty()) *next_y = std::max(lowest, y0 + 1);
    return spans;
}

// Where a body line's baseline sits in its line box `lead` tall (as
// walk_frame places it: the line's logical box centred in the leading).
// s038: a line set alone from `pos` took `took` bytes and stopped before a
// word that didn't fit. The most of that word that does fit with a hyphen,
// at one of its hyphenation points: the line's new length (0: none fits,
// or the line didn't stop at a word).
int hyphen_cut(const core::Doc& d, const core::Para& para, const core::Style& style, int pos, int took, double w,
               double indent) {
    const std::string& t = para.text;
    const int n = static_cast<int>(t.size());
    const int a = pos + took;   // where the next line would start
    if (took <= 0 || a >= n || a <= pos) return 0;
    // s190 (G4): letters in UTF-8 -- accented ones too (the patterns of more
    // languages than English); the bytes of the letter at i, 0: not a letter.
    const auto letter_len = [&](int i) -> int {
        if (i < 0 || i >= n) return 0;
        const auto c = static_cast<unsigned char>(t[static_cast<std::size_t>(i)]);
        if (c < 0x80) return std::isalpha(c) ? 1 : 0;
        const char* p = t.c_str() + i;
        const gunichar u = g_utf8_get_char_validated(p, n - i);
        if (u == static_cast<gunichar>(-1) || u == static_cast<gunichar>(-2) || !g_unichar_isalpha(u)) return 0;
        return static_cast<int>(g_utf8_next_char(p) - p);
    };
    const auto letter = [&](int i) { return letter_len(i) > 0; };
    // s065: a discretionary hyphen (U+00AD, typed) is part of the word.
    const auto shy = [&](int i) { return i >= 0 && i + 1 < n && static_cast<unsigned char>(t[static_cast<std::size_t>(i)]) == 0xC2 &&
                                         static_cast<unsigned char>(t[static_cast<std::size_t>(i + 1)]) == 0xAD; };
    if (!(letter(a) || shy(a)) || t[static_cast<std::size_t>(a - 1)] != ' ') return 0;   // not a break before a word
    // s226: the word's language -- its character style's, else the paragraph's.
    std::string lang = style.lang;
    if (const auto* cs = d.as<core::Style>(core::char_style_at(para, a + 1)); cs && !cs->lang.empty()) lang = cs->lang;
    const bool no_lang = lang == "none";
    int b = a, letters = 0;
    std::vector<int> typed;   // after each discretionary hyphen (offsets in the word)
    while (letter(b) || shy(b)) {
        if (shy(b)) { b += 2; typed.push_back(b - a); }
        else { b += letter_len(b); ++letters; }
    }
    // s190: a French word runs on past an apostrophe (l'eau, aujourd'hui).
    if (!no_lang && core::hyphen_language(lang).code == std::string_view("fr"))
        while (b < n && (t[static_cast<std::size_t>(b)] == '\'' || t.compare(static_cast<std::size_t>(b), 3, "\xE2\x80\x99") == 0) && letter(b + (t[static_cast<std::size_t>(b)] == '\'' ? 1 : 3))) {
            b += t[static_cast<std::size_t>(b)] == '\'' ? 1 : 3;
            while (letter(b)) { b += letter_len(b); ++letters; }
        }
    if (b < n && static_cast<unsigned char>(t[static_cast<std::size_t>(b)]) >= 0x80 && t.compare(static_cast<std::size_t>(b), 2, "\xC2\xAD") != 0 &&
        !std::isspace(static_cast<unsigned char>(t[static_cast<std::size_t>(b)])))
        return 0;   // a word going on in other characters (not a letter we know)
    std::vector<int> at;
    if (!typed.empty()) {
        // Typed hyphens are the only places it breaks; one at its start: never.
        if (typed.front() == 2) return 0;
        at = typed;
        at.erase(std::remove_if(at.begin(), at.end(), [&](int k) { return a + k >= b; }), at.end());   // not after its last letter
    } else {
        if (no_lang) return 0;   // s226: No language -- only typed hyphens break it
        if (letters < std::max(1, style.hyph_shortest)) return 0;
        if (!style.hyph_last_word) {   // the paragraph's last word stays whole
            int e = b;
            while (e < n && !std::isalnum(static_cast<unsigned char>(t[static_cast<std::size_t>(e)]))) ++e;
            if (e >= n) return 0;
        }
        at = core::hyphen_points(std::string_view(t).substr(static_cast<std::size_t>(a), static_cast<std::size_t>(b - a)), -1, -1,
                                 lang);   // s190: in its style's language (s226: or its character style's)
    }
    for (auto k = at.rbegin(); k != at.rend(); ++k) {
        std::string s = t.substr(static_cast<std::size_t>(pos), static_cast<std::size_t>(a + *k - pos)) + "-";
        auto lay = make_layout(style, s.c_str(), static_cast<int>(s.size()), 1e6, false, indent);
        apply_runs(lay.get(), d, para, pos);
        PangoRectangle ext;
        pango_layout_line_get_extents(pango_layout_get_line_readonly(lay.get(), 0), nullptr, &ext);
        if ((ext.x + ext.width) / static_cast<double>(PANGO_SCALE) + indent <= w + 0.01) return a + *k - pos;
    }
    return 0;
}

double baseline_in_box(const core::Style& style, double lead) {
    auto probe = make_layout(style, "X", 1, 1e6, false);
    PangoLayoutIter* pit = pango_layout_get_iter(probe.get());
    PangoRectangle pr;
    pango_layout_iter_get_line_extents(pit, nullptr, &pr);
    const double off = (lead - pr.height / static_cast<double>(PANGO_SCALE)) / 2 +
                       (pango_layout_iter_get_baseline(pit) - pr.y) / static_cast<double>(PANGO_SCALE);
    pango_layout_iter_free(pit);
    return off;
}

// s348 (Scott: "sluggish with 305 pages"): a line set alone took a layout of
// the WHOLE rest of its paragraph -- every line of a hyphenated paragraph
// shaped the rest again (quadratic in its length). Its first line needs only
// a slice reaching past that line: Pango breaks greedily, so the text after
// the break doesn't move it. A slice the line fills is doubled and set again.
bool& slicing() { static bool on = true; return on; }
LayoutPtr first_line_layout(const core::Doc& d, const core::Para& para, const core::Style& style, int pos, double w, double indent,
                            int& took) {
    const int len = static_cast<int>(para.text.size());
    const int rest = len - pos;
    const double size = style.size > 0 ? style.size : 11;
    int n = slicing() ? std::max(64, static_cast<int>(w / (size * 0.22)) * 2) : rest;
    for (;;) {
        n = std::min(n, rest);
        while (n < rest && n > 0 && (static_cast<unsigned char>(para.text[static_cast<std::size_t>(pos + n)]) & 0xC0) == 0x80) --n;   // a whole character
        auto lay = make_layout(style, para.text.c_str() + pos, n, w, false, indent);
        apply_runs(lay.get(), d, para, pos);
        took = pango_layout_get_line_readonly(lay.get(), 0)->length;
        if (n >= rest || took < n) return lay;
        n *= 2;   // the line took the whole slice: it may reach further
    }
}

bool touches(const std::vector<core::WrapRect>& wraps, double x0, double x1) {
    return std::any_of(wraps.begin(), wraps.end(), [&](const core::WrapRect& r) { return r.x1 > x0 && r.x0 < x1; });
}

// s039: how many lines the rest of a paragraph (from byte `from`, not its
// first line) takes at width `w` -- as the flow would set it.
int lines_left(const core::Doc& d, const core::Para& para, const core::Style& style, int from, double w) {
    const int len = static_cast<int>(para.text.size());
    if (from >= len) return 0;
    const auto nb = core::no_break_spans(d, para);   // s075
    if (!style.hyphenate && nb.empty()) {
        auto lay = make_layout(style, para.text.c_str() + from, len - from, w, false);
        apply_runs(lay.get(), d, para, from);
        return pango_layout_get_line_count(lay.get());
    }
    int n = 0, run = 0;   // s065: hyphens in a row
    for (int pos = from; pos < len && n < 1000; ++n) {
        int took = 0;
        auto lay = first_line_layout(d, para, style, pos, w, 0, took);   // s348: a slice, not the whole rest
        const bool may = style.hyph_limit <= 0 || run < style.hyph_limit;
        int cut = style.hyphenate && may ? hyphen_cut(d, para, style, pos, took, w, 0) : 0;
        if (cut > 0 && core::keep_together(para.text, nb, pos, cut) != cut) cut = 0;   // s075: not inside a no-break span
        if (cut > 0) took = cut;
        else took = core::keep_together(para.text, nb, pos, took);
        run = cut > 0 ? run + 1 : 0;
        pos += std::max(1, took);
    }
    return n;
}

// s039: keeps, applied where column `col` broke before paragraph `c.p`
// (byte `c.start`). Lines are sent on to the next column -- never all of
// a column's lines (a rule that can't be kept here is let go).
//   * Keep lines N at a paragraph's start: fewer than N of a paragraph that
//     starts here (or fewer than its drop cap's lines) -> the whole of it
//     goes on. -1 (All together): any split of one that starts here.
//   * N at its end: fewer than N lines left for the next column -> lines go
//     on with them, if N stay here at its start (else the whole of it).
//   * Keep with next: a paragraph ending here whose next starts in the next
//     column goes on with it (and one before it that keeps with it, too).
//     s257: N lines -- also when the next starts here with fewer than N of
//     its lines (all it has, if fewer) before the break: both go on.
void apply_keeps(const core::Doc& d, const core::Story& st, const core::Frame& fr, int col, Cursor& c, FrameText& ft) {
    const int paras = static_cast<int>(st.paras.size());
    if (c.p >= paras) return;
    if (c.row > 0) return;   // s315: a table running on -- it breaks between rows, as it is
    auto& L = ft.lines;
    std::size_t begin = L.size();
    const int band = L.empty() ? 0 : L.back().band;   // s166: this band's column
    while (begin > 0 && L[begin - 1].col == col && L[begin - 1].band == band) --begin;
    const auto here_of = [&](int p) {   // the column's lines of paragraph p: [first, end)
        std::size_t a = L.size();
        while (a > begin && L[a - 1].para == p) --a;
        return a;
    };
    const auto send_on = [&](std::size_t from_line, int p, int start) {
        L.erase(L.begin() + static_cast<std::ptrdiff_t>(from_line), L.end());
        c.p = p;
        c.start = start;
        c.row = 0;   // s315
    };
    // The paragraph split here.
    if (c.start > 0) {
        const int q = c.p;
        const auto style = style_of(d, st.paras[static_cast<std::size_t>(q)]);
        const std::size_t a = here_of(q);
        if (style.keep_lines != 0 && a < L.size()) {
            const bool starts_here = L[a].start == 0;
            int here = 0;
            for (std::size_t i = a; i < L.size(); ++i) here += L[i].cap <= 0;
            const int need = std::max(style.keep_lines < 0 ? here + 1 : style.keep_lines,
                                      starts_here && style.drop_lines >= 2 ? style.drop_lines : 0);
            const bool others = a > begin;
            if (starts_here && here < need) {
                if (others) send_on(a, q, 0);
            } else if (style.keep_lines > 0) {
                const Indents ind = indents_of(d, style, st, q);
                const double w = std::max(1.0, core::column_width(fr, col) - ind.left - ind.right);
                const int rest = lines_left(d, st.paras[static_cast<std::size_t>(q)], style, c.start, w);
                if (rest < style.keep_lines) {
                    const int pull = style.keep_lines - rest;
                    const int floor = starts_here ? need : 1;
                    if (here - pull >= floor) {
                        std::size_t cut = L.size();
                        for (int k = 0; k < pull; ++k) {
                            do --cut; while (cut > a && L[cut].cap > 0);
                        }
                        send_on(cut, q, L[cut].start);
                    } else if (starts_here && others) {
                        send_on(a, q, 0);
                    }
                }
            }
        }
    }
    // s257: keep with next N lines -- the paragraph split here began in this
    // column with fewer than N lines, under one that keeps with it and is
    // wholly here (not all the column holds): that one goes on, and this
    // with it. (One split before this column is let be, as for N = 1.)
    if (c.start > 0 && c.p > 0) {
        const int q = c.p, prev = q - 1;
        const std::size_t a = here_of(q);
        const int n = style_of(d, st.paras[static_cast<std::size_t>(prev)]).keep_next;
        if (n > 1 && a < L.size() && L[a].start == 0 && a > begin) {
            int here = 0;
            for (std::size_t i = a; i < L.size(); ++i) here += L[i].cap <= 0;
            std::size_t ap = a;
            while (ap > begin && L[ap - 1].para == prev) --ap;
            if (here < n && ap < a && L[ap].start == 0 && ap > begin) send_on(ap, prev, 0);
        }
    }
    // Keep with next: the paragraph before one that starts in the next column.
    while (c.start == 0 && c.p > 0) {
        const int prev = c.p - 1;
        const std::size_t a = here_of(prev);
        if (a == L.size() || L[a].start != 0 || a == begin) break;   // not wholly here, or all the column holds
        if (style_of(d, st.paras[static_cast<std::size_t>(prev)]).keep_next <= 0) break;
        send_on(a, prev, 0);
    }
}

// s109: the style a paragraph's footnotes are set in -- a paragraph style
// named "Footnote" when there is one, else the paragraph's own, smaller.
core::Style note_style_of(const core::Doc& d, const core::Style& body) {
    for (const auto& id : d.ids_of<core::Style>()) {
        const auto* s = d.as<core::Style>(id);
        if (s->kind != core::StyleKind::Paragraph) continue;
        std::string n = s->name;
        for (auto& ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (n == "footnote" || n == "footnotes") return *s;
    }
    core::Style n = body;
    n.size = std::max(6.0, (body.size > 0 ? body.size : 11) * 0.8);
    n.leading = n.size * 1.25;
    n.first_indent = n.left_indent = n.right_indent = n.space_before = n.space_after = 0;
    n.drop_lines = 0;
    n.align = core::Align::Left;
    n.list = {};
    n.tabs.clear();
    return n;
}

// s126: what comes before a note's words -- its number as the document
// writes it ("1", "1.", "1)", raised), then an en space.
std::string note_prefix(const core::Doc& d, int number) {
    std::string n = core::note_label(number, d.settings().note_style);
    switch (d.settings().note_num) {
    case core::Settings::NoteNum::Period: n += "."; break;
    case core::Settings::NoteNum::Paren:  n += ")"; break;
    default: break;
    }
    return n + "\u2002";
}

// s125: a chapter's head among endnotes -- the words of its first paragraph
// (p), markers and marks left out, tabs as spaces, 80 bytes at most.
std::string chapter_head_text(const core::Story& st, int p) {
    if (p < 0 || p >= static_cast<int>(st.paras.size())) return {};
    const auto& t = st.paras[static_cast<std::size_t>(p)].text;
    std::string out;
    for (std::size_t i = 0; i < t.size() && out.size() < 80;) {
        if (static_cast<unsigned char>(t[i]) == 0xEE && i + 2 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0x80) { i += 3; continue; }
        out += t[i] == '\t' ? ' ' : t[i];
        ++i;
    }
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();   // a cut character
    return out;
}

// The note's words, after its number, at width w. s117: a piece of them --
// [from, to) (to -1: the end); a piece from past the start has no number.
LayoutPtr note_layout(const core::Doc& d, const core::Story& st, int p, int k, int number, double w, int from = 0, int to = -1) {
    const auto& para = st.paras[static_cast<std::size_t>(p)];
    const auto ns = note_style_of(d, style_of(d, para));
    const core::Note* note = k >= 0 && k < static_cast<int>(para.notes.size()) ? &para.notes[static_cast<std::size_t>(k)] : nullptr;
    if (k == -2) {   // s125: a chapter's head among story endnotes -- its first paragraph's words, italic
        auto hs = ns;
        hs.italic = true;
        hs.bold = false;
        const auto t = chapter_head_text(st, p);
        return make_layout(hs, t.c_str(), static_cast<int>(t.size()), w, false);
    }
    if (k == -1) {   // s120: the endnotes' title -- the note style, bold, a little larger
        auto hs = ns;
        hs.bold = true;
        hs.size = (ns.size > 0 ? ns.size : 9) * 1.2;
        hs.leading = hs.size * 1.25;
        const auto& t = d.settings().note_title;
        return make_layout(hs, t.c_str(), static_cast<int>(t.size()), w, false);
    }
    const std::string words = note ? note->text : std::string{};
    const int n = static_cast<int>(words.size());
    from = std::clamp(from, 0, n);
    const int end = to < 0 ? n : std::clamp(to, from, n);
    const std::string prefix = from == 0 ? note_prefix(d, number) : std::string{};   // the number, an en space (s126: its look)
    core::Para np{para.style, prefix + words.substr(static_cast<std::size_t>(from), static_cast<std::size_t>(end - from)), {}};
    if (to >= 0 && !d.settings().note_cont.empty()) np.text += "\n" + d.settings().note_cont;   // s118: cut -- the continued line
    const int shift = static_cast<int>(prefix.size()) - from;
    if (note)
        for (auto r : note->runs) {
            r.start = std::max(r.start, from);
            r.end = std::min(r.end, end);
            if (r.end <= r.start) continue;
            r.start += shift;
            r.end += shift;
            np.runs.push_back(r);
        }
    auto lay = make_layout(ns, np.text.c_str(), static_cast<int>(np.text.size()), w, false);
    apply_runs(lay.get(), d, np, 0);
    if (!prefix.empty() && d.settings().note_num == core::Settings::NoteNum::Raised) {   // s126: the number raised, smaller
        PangoAttrList* al = pango_layout_get_attributes(lay.get());
        PangoAttrList* mine = al ? pango_attr_list_copy(al) : pango_attr_list_new();
        const double size = ns.size > 0 ? ns.size : 9;
        const auto end = static_cast<guint>(prefix.size() - 3);   // the number, not the space
        PangoAttribute* sc = pango_attr_scale_new(0.7);
        sc->start_index = 0;
        sc->end_index = end;
        pango_attr_list_insert(mine, sc);
        PangoAttribute* up = pango_attr_rise_new(static_cast<int>(size * 0.35 * PANGO_SCALE));
        up->start_index = 0;
        up->end_index = end;
        pango_attr_list_insert(mine, up);
        pango_layout_set_attributes(lay.get(), mine);
        pango_attr_list_unref(mine);
    }
    return lay;
}

double note_height(const core::Doc& d, const core::Story& st, int p, int k, int number, double w, int from = 0, int to = -1) {
    auto lay = note_layout(d, st, p, k, number, w, from, to);
    PangoRectangle ext;
    pango_layout_get_extents(lay.get(), nullptr, &ext);
    return ext.height / static_cast<double>(PANGO_SCALE);
}

// s118: the continued line's height under a cut piece (0: none set).
double cont_extra(const core::Doc& d, const core::Story& st, int p, double w) {
    const auto& c = d.settings().note_cont;
    if (c.empty()) return 0;
    const auto ns = note_style_of(d, style_of(d, st.paras[static_cast<std::size_t>(p)]));
    auto lay = make_layout(ns, c.c_str(), static_cast<int>(c.size()), w, false);
    PangoRectangle ext;
    pango_layout_get_extents(lay.get(), nullptr, &ext);
    return ext.height / static_cast<double>(PANGO_SCALE);
}

// s117: where a note (from byte `from` of its words) may be cut: after each
// of its lines -- the byte the next line starts at (the last: the end) and
// the height down to there.
struct NoteCut { int at = 0; double h = 0; };
std::vector<NoteCut> note_cuts(const core::Doc& d, const core::Story& st, int p, int k, int number, double w, int from) {
    std::vector<NoteCut> out;
    auto lay = note_layout(d, st, p, k, number, w, from);
    const auto& para = st.paras[static_cast<std::size_t>(p)];
    const int n = k >= 0 && k < static_cast<int>(para.notes.size()) ? static_cast<int>(para.notes[static_cast<std::size_t>(k)].text.size())
                  : k == -1 ? static_cast<int>(d.settings().note_title.size())
                  : k == -2 ? static_cast<int>(chapter_head_text(st, p).size()) : 0;   // s125
    const int prefix = from == 0 && k >= 0 ? static_cast<int>(note_prefix(d, number).size()) : 0;   // s126
    std::vector<int> starts;
    PangoLayoutIter* it = pango_layout_get_iter(lay.get());
    do {
        int y0 = 0, y1 = 0;
        pango_layout_iter_get_line_yrange(it, &y0, &y1);
        starts.push_back(pango_layout_iter_get_line_readonly(it)->start_index);
        out.push_back({n, y1 / static_cast<double>(PANGO_SCALE)});
    } while (pango_layout_iter_next_line(it));
    pango_layout_iter_free(it);
    // Each cut: where the next line starts (a paragraph break stays with the line before).
    for (std::size_t i = 0; i + 1 < out.size(); ++i) out[i].at = std::clamp(starts[i + 1] - prefix + from, from, n);
    return out;
}

// The room above a column's first note (its rule sits in it).
double note_gap(const core::Doc& d, const core::Story& st, int p) {
    const auto ns = note_style_of(d, style_of(d, st.paras[static_cast<std::size_t>(p)]));
    return std::max(4.0, (ns.size > 0 ? ns.size : 9) * 0.9);
}

// s109: the column's notes -- those its lines (as kept) refer to, in order,
// stacked up from its foot.
// s111: notes numbered by page / section -- how many the page (section) has so far.
struct NoteCount {
    int next = 0;
};

// s117: what the fill decided about a column's notes, for place_notes: the
// pieces run on from before (set first), what is still to run on after
// them, and a note of this column's cut short (its mark's place, where).
struct ColNotes {
    std::vector<NotePlace> cont;     // run-on pieces, in order
    std::vector<NoteRun>   left;     // still running on after them
    bool split = false;
    int  sp = 0, sk = 0, scut = 0;   // the note cut: paragraph, index, where in its words
};

// s156 (Scott: footnotes are always page width): a frame of several
// columns sets its notes in ONE foot under all of them, the width of its
// text. The columns all stop above it; filled again with the room it took
// until that holds (fill_frame). `reserve`: the room kept in every column;
// `used`: the notes so far (each column's added as it ends); `pending`:
// them, stacked at the frame's end; a note cut short runs on to the next
// frame (`carry_out`) and nothing new comes after it here (`split`).
struct FootShare {
    double x = 0, w = 0;
    double floor = 0;   // s166: the frame's foot -- a band above it is filled to less, its notes still go here
    // s167 (Scott): a narrow frame's notes leave it for the PAGE's foot --
    // they take no room in it, are never cut, and are set at the margins' width.
    bool away = false;
    double reserve = 0, used = 0;
    std::vector<NotePlace> pending;
    std::vector<NoteRun>   carry_out;
    bool split = false;
};

// s109 / s117: the column's notes at its foot -- the run-on pieces first,
// then those its lines (as kept) refer to, in order; a note cut short sends
// its rest on (c.carry). Stacked up from `hmax`.
void place_notes(const core::Doc& d, const core::Story& st, const core::Frame& fr, int col, double cx, double cw,
                 double hmax, FrameText& ft, NoteCount* nc, const ColNotes& cn, Cursor& c, FootShare* fs = nullptr, int band = 0) {
    (void)fr;
    if (fs) { cx = fs->x; cw = fs->w; }   // s156: under all the columns
    std::vector<NotePlace> here = cn.cont;
    for (auto& x : here) { x.col = col; x.x = cx; x.w = cw; }
    std::vector<NoteRun> out = cn.left;
    const bool endnotes = d.settings().note_at != core::NoteAt::Foot;   // s120 / s122: none at the foot
    for (const auto& l : ft.lines) {
        if (endnotes) break;
        if (l.col != col || l.band != band || l.para < 0 || l.para >= static_cast<int>(st.paras.size())) continue;
        const auto& t = st.paras[static_cast<std::size_t>(l.para)].text;
        for (std::size_t i = t.find(core::kMarkNote, static_cast<std::size_t>(l.start)); i != std::string::npos &&
             static_cast<int>(i) < l.end; i = t.find(core::kMarkNote, i + 3)) {
            const int k = core::notes_in(t, 0, i);
            const int num = nc ? ++nc->next : core::note_number(d, st, l.para, k);
            NotePlace np{l.para, k, num, col, cx, 0, cw, 0};
            if (cn.split && l.para == cn.sp && k == cn.sk) {
                np.to = cn.scut;
                out.push_back({l.para, k, num, cn.scut});
            }
            np.h = note_height(d, st, l.para, k, num, cw, 0, np.to);
            here.push_back(np);
        }
    }
    if (fs) {   // s156: kept for the frame's end; a cut note runs on from the frame, not the column
        if (!out.empty()) fs->split = true;
        if (!c.ending) { fs->carry_out.insert(fs->carry_out.end(), out.begin(), out.end()); c.carry.clear(); }
        fs->pending.insert(fs->pending.end(), here.begin(), here.end());
        const double space = std::max(0.0, d.settings().note_space);
        double used = 0;
        for (const auto& n : fs->pending) used += n.h;
        if (!fs->pending.empty()) used += note_gap(d, st, fs->pending.front().para) + space * static_cast<double>(fs->pending.size() - 1);
        fs->used = used;
        return;
    }
    if (!c.ending) c.carry = std::move(out);   // s122: an endnotes carry isn't the foot's to change
    if (here.empty()) return;
    const double space = std::max(0.0, d.settings().note_space);   // s118: between notes
    double total = space * static_cast<double>(here.size() - 1);
    for (const auto& n : here) total += n.h;
    double y = hmax - total;
    for (auto& n : here) {
        n.y = y;
        y += n.h + space;
        ft.notes.push_back(n);
    }
}

// s191: inside a paragraph's in-column split (fill_cols on its sub-columns):
// no splitting again there. (Per thread: the flow runs on workers too.)
thread_local int g_split_depth = 0;

// s156: one frame's columns (fill_frame, below); `fs` -- one foot under all
// of them, else each column's own.
bool fill_cols(const core::Doc& d, const core::Story& st, const core::Frame& fr, const std::vector<core::WrapRect>& wraps,
               Cursor& c, double hmax, FrameText& ft, NoteCount* nc, bool notes_only, FootShare* fs,
               double top0 = -1, int stop_para = -1, int band = 0) {   // s166: a band -- its top, the paragraph it stops before
    const int n = core::column_count(fr);
    const int paras = static_cast<int>(st.paras.size());
    // s036: the baseline grid of the page (or master) the frame is on.
    const core::BaselineGrid grid = fr.rot == 0 ? core::baseline_grid(d, fr.owner) : core::BaselineGrid{};
    for (int col = 0; col < n; ++col) {
        const double cw = core::column_width(fr, col), cx = core::column_x(fr, col);
        const double nx = fs ? fs->x : cx, nw = fs ? fs->w : cw;   // s156: where its notes go -- under all the columns
        const bool wrapped = touches(wraps, cx, cx + cw);
        const double top = top0 >= 0 ? top0 : std::max(0.0, fr.inset.top);   // s040: the text starts below the top inset (s166: a band's top)
        double y = top;
        // s109: footnotes -- the room the column's notes take from its foot.
        // s156: under all the columns -- what the columns before took too.
        double notes_h = fs ? fs->used : 0;
        int in_col = 0;     // lines set in this column
        int col_marks = 0;  // s111: footnote marks in them (numbers by page / section count on from these)
        // s117: the most the notes may take (the document's footnote area).
        const double area = std::max(1.0, (hmax - top) * std::clamp(d.settings().note_area, 10, 100) / 100.0);
        ColNotes cn;
        const double space = std::max(0.0, d.settings().note_space);   // s118: between notes
        int col_notes = 0;                                               // pieces at this foot so far
        if (!c.carry.empty() && !c.ending) {   // notes running on: first, as much as the area holds (a line at least -- on it goes)
            auto runs = std::move(c.carry);
            c.carry.clear();
            for (std::size_t i = 0; i < runs.size(); ++i) {
                const auto& r = runs[i];
                if (r.para < 0 || r.para >= static_cast<int>(st.paras.size())) continue;
                const double gap = notes_h <= 0 ? note_gap(d, st, r.para) : 0;
                const double sp = cn.cont.empty() ? 0 : space;   // s118
                const auto cuts = note_cuts(d, st, r.para, r.k, r.number, nw, r.from);
                const double extra = cont_extra(d, st, r.para, nw);
                const double room = area - notes_h - gap - sp;
                std::size_t take = 0;
                while (take < cuts.size() && cuts[take].h + (take + 1 < cuts.size() ? extra : 0) <= room + 0.01) ++take;
                if (take == 0 && cn.cont.empty()) take = 1;
                if (take == 0 || cuts.empty()) { cn.left.assign(runs.begin() + static_cast<std::ptrdiff_t>(i), runs.end()); break; }
                NotePlace np{r.para, r.k, r.number, col, nx, 0, nw, 0};
                np.from = r.from;
                np.cont = true;
                if (take < cuts.size()) np.to = cuts[take - 1].at;
                np.h = note_height(d, st, r.para, r.k, r.number, nw, np.from, np.to);
                notes_h += gap + sp + np.h;
                ++col_notes;
                if (take < cuts.size()) {
                    cn.cont.push_back(np);
                    cn.left.push_back({r.para, r.k, r.number, np.to});
                    cn.left.insert(cn.left.end(), runs.begin() + static_cast<std::ptrdiff_t>(i) + 1, runs.end());
                    break;
                }
                cn.cont.push_back(np);
            }
        }
        // The notes a line [a, b) of paragraph p brings, its bottom at `bottom`:
        // false -- they can't come (the line goes to the next column). Whole
        // when they fit; else the last one cut after the lines that do (s117),
        // the rest running on. Nothing new while a note runs on.
        const auto take_notes = [&](int p, int a, int b, double bottom) {
            const auto& t = st.paras[static_cast<std::size_t>(p)].text;
            if (t.find(core::kMarkNote, static_cast<std::size_t>(a)) == std::string::npos) return true;
            if (d.settings().note_at != core::NoteAt::Foot) return true;   // s120 / s122: endnotes -- nothing at the foot
            if (fs && fs->away) return true;   // s167: they go to the page's foot -- no room taken here
            struct M { int k, num; double h; };
            std::vector<M> ms;
            int j = 0;
            for (std::size_t i = t.find(core::kMarkNote, static_cast<std::size_t>(a)); i != std::string::npos && static_cast<int>(i) < b;
                 i = t.find(core::kMarkNote, i + 3), ++j) {
                const int k = core::notes_in(t, 0, i);
                const int num = nc ? nc->next + col_marks + j + 1 : core::note_number(d, st, p, k);
                ms.push_back({k, num, note_height(d, st, p, k, num, nw)});
            }
            if (ms.empty()) return true;
            if (!cn.left.empty() || cn.split || (fs && fs->split)) return false;
            const double gap = notes_h <= 0 ? note_gap(d, st, p) : 0;
            const double room = std::min(area, (fs ? fs->floor : hmax) - bottom) - notes_h - gap;
            const int n_m = static_cast<int>(ms.size());
            const double spaces = space * (col_notes > 0 ? n_m : n_m - 1);   // s118
            double sum = spaces;
            for (const auto& m : ms) sum += m.h;
            if (sum <= room + 0.01) { notes_h += gap + sum; col_notes += n_m; return true; }
            const double others = sum - ms.back().h;
            const auto cuts = note_cuts(d, st, p, ms.back().k, ms.back().num, nw, 0);
            const double extra = cont_extra(d, st, p, nw);
            std::size_t take = 0;
            while (take < cuts.size() && cuts[take].h + (take + 1 < cuts.size() ? extra : 0) <= room - others + 0.01) ++take;
            // Cut only with two of its lines on each side -- else, as before, the
            // line goes on with its note.
            if (take < cuts.size()) {
                if (cuts.size() - take < 2) take = cuts.size() >= 4 ? cuts.size() - 2 : 0;   // two to run on
                if (take < 2) take = 0;                                                      // two to stay
            }
            const bool first = in_col == 0;   // the column's first line always goes
            if (take == 0 && !first) return false;
            if (take == 0) take = 1;
            col_notes += n_m;
            if (take >= cuts.size()) { notes_h += gap + sum; return true; }
            cn.split = true;
            cn.sp = p;
            cn.sk = ms.back().k;
            cn.scut = cuts[take - 1].at;
            notes_h += gap + others + cuts[take - 1].h + extra;
            return true;
        };
        const auto lim = [&] {   // s156: the shared foot's room (s166: a band above the foot -- its own height)
            if (fs && fs->away) return hmax;   // s167: its notes are set at the page's foot, not here
            return fs ? std::min(hmax, fs->floor - std::max(notes_h, fs->reserve)) : hmax - notes_h;
        };
        // s111: the number the next mark a layout meets will take.
        const auto next_num = [&] { return nc ? nc->next + col_marks + 1 : -1; };
        const auto marks_in = [&](int p, int a, int b) {
            return core::notes_in(st.paras[static_cast<std::size_t>(p)].text, static_cast<std::size_t>(a), static_cast<std::size_t>(b));
        };
        // s120 / s122: endnotes -- the notes of paragraphs [c.end_from, upto) as
        // a carry (the title first), to be set in the column.
        const auto build_end = [&](int upto) {
            std::vector<NoteRun> runs;
            for (int p = std::max(0, c.end_from); p < upto && p < paras; ++p)
                for (int k = 0; k < static_cast<int>(st.paras[static_cast<std::size_t>(p)].notes.size()); ++k)
                    runs.push_back({p, k, core::note_number(d, st, p, k), 0});
            c.end_from = upto;
            if (runs.empty()) return false;
            c.carry.clear();
            if (!d.settings().note_title.empty()) c.carry.push_back({runs.front().para, -1, 0, 0});
            // s125: story endnotes numbered by chapter -- each chapter's group under
            // its head (the numbers start again; the head tells them apart).
            const bool heads = d.settings().note_at == core::NoteAt::StoryEnd && d.settings().note_restart == core::NoteRestart::Chapter;
            const auto chapter_of = [&](int p) {
                for (int i = p; i > 0; --i) {
                    const auto sa = core::doc::start_of(d, st.paras[static_cast<std::size_t>(i)]);
                    if (core::page_start(sa)) return i;
                }
                return 0;
            };
            int chap = -1;
            for (const auto& r : runs) {
                if (heads) {
                    const int ch = chapter_of(r.para);
                    if (ch != chap && !chapter_head_text(st, ch).empty()) c.carry.push_back({ch, -2, 0, 0});
                    chap = ch;
                }
                c.carry.push_back(r);
            }
            c.ending = true;
            return true;
        };
        // Set the endnotes carry from y down; true when all are set.
        const auto set_endnotes = [&] {
            const double space = std::max(0.0, d.settings().note_space);
            std::size_t i = 0;
            for (; i < c.carry.size(); ++i) {
                auto& r = c.carry[i];
                const auto cuts = note_cuts(d, st, r.para, r.k, r.number, cw, r.from);
                if (cuts.empty()) continue;
                const double room = hmax - y;
                std::size_t take = 0;
                while (take < cuts.size() && cuts[take].h <= room + 0.01) ++take;
                // The title goes with the first note's first lines.
                if (r.k < 0 && take == cuts.size() && i + 1 < c.carry.size()) {   // (s125: a chapter's head too)
                    const auto& nx = c.carry[i + 1];
                    const auto nc2 = note_cuts(d, st, nx.para, nx.k, nx.number, cw, nx.from);
                    const double first = nc2.empty() ? 0 : nc2[std::min<std::size_t>(1, nc2.size() - 1)].h;
                    if (cuts.back().h + space + first > room + 0.01 && y > top + 0.01) take = 0;
                }
                if (take < cuts.size() && take > 0 && take < 2 && cuts.size() > 2) take = 0;   // two lines here, or the next column
                if (take == 0 && y <= top + 0.01) take = 1;                                     // a line at least: on it goes
                if (take == 0) break;
                NotePlace np{r.para, r.k, r.number, col, cx, y, cw, 0};
                np.from = r.from;
                np.cont = r.from > 0;
                np.end = true;
                if (take < cuts.size()) np.to = cuts[take - 1].at;
                np.h = cuts[take - 1].h;
                ft.notes.push_back(np);
                y += np.h + space;
                if (take < cuts.size()) { r.from = np.to; break; }
            }
            c.carry.erase(c.carry.begin(), c.carry.begin() + static_cast<std::ptrdiff_t>(i));
            if (!c.carry.empty()) return false;
            c.ending = false;
            return true;
        };
        const auto col_has_end = [&] {
            return std::any_of(ft.notes.begin(), ft.notes.end(), [&](const NotePlace& n) { return n.end && n.col == col; });
        };
        // s122: endnotes running on from the column before: first.
        if (c.ending && !c.carry.empty()) {
            if (!set_endnotes()) continue;
            if (c.p >= paras) return true;
        }
        const auto chapters = d.settings().note_at == core::NoteAt::ChapterEnd;
        while (c.p < paras && !notes_only) {
            if (stop_para >= 0 && c.p >= stop_para && (c.start == 0 && c.row == 0)) {   // s166: the band ends before this paragraph
                place_notes(d, st, fr, col, cx, cw, hmax, ft, nc, cn, c, fs, band);
                return false;
            }
            const auto& para = st.paras[static_cast<std::size_t>(c.p)];
            const auto style = style_of(d, para);
            const double lead = leading_of(style);
            // s122: a paragraph that starts a new page ends a chapter -- its
            // notes first, set here.
            if (chapters && (c.start == 0 && c.row == 0) && !c.ending) {
                const auto sa0 = core::doc::start_of(d, para);
                if (core::page_start(sa0) && build_end(c.p)) {
                    if (y > top) y += 2 * note_gap(d, st, c.p - 1);
                    if (!set_endnotes()) break;   // on in the next column
                }
            }
            // s043: a paragraph that starts afresh -- not where something is set already.
            // s055: or a break typed before it (its own, over the style's).
            if (const auto sa = (c.start == 0 && c.row == 0) ? core::doc::start_of(d, para) : core::ParaStart::Anywhere; sa != core::ParaStart::Anywhere) {
                if (sa == core::ParaStart::NextColumn && y > top) break;
                if (sa != core::ParaStart::NextColumn && (!ft.lines.empty() || col_has_end())) {   // flow_text finds the frame (s122: endnotes count)
                    place_notes(d, st, fr, col, cx, cw, hmax, ft, nc, cn, c, fs, band);   // s109
                    return false;
                }
            }
            // s191 (G1b): a paragraph split into sub-columns WITHIN this column
            // (a frame of 2+ columns): its own band here, balanced over them;
            // the column goes on below it. Too tall for the room left under
            // text already here: the next column, whole.
            if (n >= 2 && style.split >= 2 && g_split_depth == 0) {   // (its rest, on from a column before, splits too)
                const double above = c.start == 0 && (y > top || style.top_space) ? style.space_before : 0;
                core::Frame sub = fr;
                sub.columns = std::min(style.split, 4);
                sub.gutter = std::max(0.0, style.split_gutter);
                sub.widths.clear();
                sub.balance = false;
                sub.inset.left = cx;
                sub.inset.right = std::max(0.0, fr.w - (cx + cw));
                int sband = 1000;   // in-column bands: apart from fill_bands' own numbers
                for (const auto& l : ft.lines) if (l.band >= 1000) sband = std::max(sband, l.band + 1);
                const int p0 = c.p;
                const int pe = split_end(d, st, p0);   // s295: one paragraph, or the run split alike
                ++g_split_depth;
                const auto holds = [&](double h) {
                    Cursor t = c;
                    FrameText tmp = ft;
                    NoteCount tc = nc ? *nc : NoteCount{};
                    FootShare tf = fs ? *fs : FootShare{};
                    fill_cols(d, st, sub, wraps, t, h, tmp, nc ? &tc : nullptr, false, fs ? &tf : nullptr, y + above, pe, sband);
                    return t.p >= pe;
                };
                const double room = lim();
                const bool fits = holds(room);
                if (!fits && y > top + 0.01) { --g_split_depth; break; }   // the next column, whole
                double h = room;
                if (fits) {
                    double lo = y + above, hi = room;
                    for (int it = 0; it < 20 && hi - lo > 0.5; ++it) {
                        const double mid = (lo + hi) / 2;
                        if (holds(mid)) hi = mid; else lo = mid;
                    }
                    h = hi;
                }
                const std::size_t from = ft.lines.size();
                fill_cols(d, st, sub, wraps, c, h, ft, nc, false, fs, y + above, pe, sband);
                --g_split_depth;
                double bottom = y;
                for (std::size_t i = from; i < ft.lines.size(); ++i) {
                    ft.lines[i].cw = core::column_width(sub, ft.lines[i].col);
                    ft.lines[i].band = sband;
                    bottom = std::max(bottom, ft.lines[i].y + ft.lines[i].h);
                }
                in_col += static_cast<int>(ft.lines.size() - from);
                if (c.p < pe) break;   // it didn't all fit (a fresh column too small): its rest in the next, split there too
                y = bottom + style.space_after;
                continue;
            }
            // s315: a table -- its rows, each whole; on into the next column
            // between rows, its header rows set again at the top there.
            if (!para.tables.empty() && para.text == core::kMarkTable) {
                const auto& tb = para.tables.front();
                const Indents tin = indents_of(d, style, st, c.p);
                const double avail = std::max(12.0, cw - tin.left - tin.right);
                const TableGeo tg = table_geo(d, para, avail);
                const int nrows = static_cast<int>(tg.row_h.size());
                const int heads = std::clamp(tb.header_rows, 0, nrows);
                // s326: the footer -- its last rows, set again at the foot of each piece (none when
                // it would leave no body row, or a merge reaches into it from the body)
                int feet = std::clamp(tb.footer_rows, 0, std::max(0, nrows - heads - 1));
                if (feet > 0 && !tg.break_before[static_cast<std::size_t>(nrows - feet)]) feet = 0;
                const int body_end = nrows - feet;
                double fy = 0;
                for (int k = body_end; k < nrows; ++k) fy += tg.row_h[static_cast<std::size_t>(k)];
                const double tx = cx + tin.left + std::max(0.0, avail - tg.width) * std::clamp(tb.align, 0, 2) / 2.0;   // s321: left / centre / right
                const int len3 = static_cast<int>(para.text.size());
                double yy = y + ((c.row == 0 && (y > top || style.top_space)) ? style.space_before : 0);
                const bool fresh = y <= top + 0.01;   // nothing above it in this column
                const auto put = [&](int r, double at) {
                    ft.lines.push_back({c.p, 0, len3, at, tg.row_h[static_cast<std::size_t>(r)], col, tx, tg.width});
                    ft.lines.back().band = band;
                    ft.lines.back().row = r;
                    ++in_col;
                };
                int r = c.row;
                double hy = 0;   // the header rows' height, set again on a continuation
                if (r > 0 && r >= heads) for (int h = 0; h < heads; ++h) hy += tg.row_h[static_cast<std::size_t>(h)];
                // what fits: rows from r (at least one body row with the headers; a fresh column takes one regardless)
                double room = lim() - yy - hy - fy;
                int last = r;
                while (last < body_end) {   // s319: rows a merge holds together go together
                    int e = last + 1;
                    while (e < body_end && !tg.break_before[static_cast<std::size_t>(e)]) ++e;
                    double gh = 0;
                    for (int k = last; k < e; ++k) gh += tg.row_h[static_cast<std::size_t>(k)];
                    if (gh > room + 0.01) break;
                    room -= gh;
                    last = e;
                }
                if (last <= std::max(r, heads) && last < body_end) {   // not even one body row here
                    if (!fresh) break;          // the next column
                    last = std::max(r, heads) + 1;   // a fresh column: one row anyway (it may hang over) -- with what a merge holds to it
                    while (last < body_end && !tg.break_before[static_cast<std::size_t>(last)]) ++last;
                    if (last > body_end) last = body_end;
                }
                if (r > 0 && r >= heads)
                    for (int h = 0; h < heads; ++h) { put(h, yy); yy += tg.row_h[static_cast<std::size_t>(h)]; }
                for (int k = r; k < last; ++k) { put(k, yy); yy += tg.row_h[static_cast<std::size_t>(k)]; }
                for (int k = body_end; k < nrows; ++k) { put(k, yy); yy += tg.row_h[static_cast<std::size_t>(k)]; }   // s326: the footer, here too
                if (last >= body_end) {
                    y = yy + style.space_after;
                    ++c.p;
                    c.start = 0;
                    c.row = 0;
                    continue;
                }
                c.row = last;
                break;
            }
            // s011: space before a paragraph -- not at the top of a column.
            const double before = (c.start == 0 && (y > top || style.top_space)) ? style.space_before : 0;   // s242: or kept there
            const int len = static_cast<int>(para.text.size());
            const Indents ind = indents_of(d, style, st, c.p);   // s026
            double yy = y + before;
            // s036: a line's top moved down so its baseline lands on the
            // next grid line (page coords: the frame's y + the line's).
            const bool on_grid = style.align_grid && grid.step > 0;
            const double boff = on_grid ? baseline_in_box(style, lead) : 0;
            const auto snap = [&](double ly) {
                if (!on_grid) return ly;
                const double k = std::max(0.0, std::ceil((fr.y + ly + boff - grid.start) / grid.step - 1e-6));
                return grid.start + k * grid.step - fr.y - boff;
            };
            // s029: a drop cap -- the first characters `drop_lines` lines tall.
            // Its box joins the wraps for this paragraph, so the lines beside
            // it are set line by line at the width it leaves (as a wrap's).
            std::vector<core::WrapRect> local;
            const bool drop = c.start == 0 && style.drop_lines >= 2 && len > 0;
            double cap_bottom = 0;   // a short paragraph still clears its cap
            if (drop) {
                const int n = std::min(style.drop_lines, 8);
                yy = snap(yy);
                if (yy + n * lead > lim() + 0.01 && y > top) break;   // no room for it here: the next column
                const char* t = para.text.c_str();
                int k = 0;
                for (int ch = 0; ch < std::max(1, style.drop_chars) && k < len; ++ch)
                    k = static_cast<int>(g_utf8_next_char(t + k) - t);
                const double body = style.size > 0 ? style.size : 11;
                core::Style cs = style;
                cs.size = (n - 1) * lead / 0.7 + body;   // its cap height spans the lines (caps ~0.7 em)
                cs.leading = 0;
                cs.tabs.clear();
                auto cl = make_layout(cs, t, k, 1e6, false);
                PangoRectangle ext;
                pango_layout_get_extents(cl.get(), nullptr, &ext);
                const double wc = std::max(1.0, ext.width / static_cast<double>(PANGO_SCALE));
                const double off = baseline_in_box(style, lead);   // where a body line's baseline sits
                const double capx = cx + ind.left, gap = style.drop_gap >= 0 ? style.drop_gap : std::max(3.0, body * 0.3);   // s374c: the style's own
                ft.lines.push_back({c.p, 0, k, yy, n * lead, col, capx, wc, cs.size, yy + (n - 1) * lead + off});
                ft.lines.back().band = band;
                ++in_col;
                local = wraps;
                local.push_back({cx - 1, yy, capx + wc + gap, yy + n * lead - 0.01, false});
                cap_bottom = yy + n * lead;
                c.start = k;
            }
            // s038: a hyphenating paragraph is set line by line too (each
            // line may end inside a word).
            const auto nobreak = core::no_break_spans(d, para);   // s075: kept on one line -- set line by line too
            if (wrapped || drop || style.hyphenate || !nobreak.empty()) {   // s018: line by line, each at the width the wraps leave
                const auto& wraps_here = drop ? local : wraps;
                int pos = c.start;
                bool ended = false, full = false, stop = false;
                int hy_run = 0;   // s065: hyphenated lines in a row
                while (!ended) {
                    yy = snap(yy);
                    if (yy + lead > lim() + 0.01) { full = true; break; }
                    double next = 0;
                    const auto spans = free_spans(wraps_here, cx, cx + cw, yy, yy + lead, &next);
                    if (spans.empty()) { yy = next; continue; }
                    for (const auto& sp : spans) {
                        // s026: the indents where the span meets the column's edges.
                        // (A line set alone is its layout's first line: a hanging
                        // first line just starts further left.)
                        const double hang = pos == 0 ? std::min(0.0, ind.first) : 0;
                        const double x0 = sp.x0 + (sp.x0 <= cx + 0.01 ? std::max(0.0, ind.left + hang) : 0);
                        const double x1 = sp.x1 - (sp.x1 >= cx + cw - 0.01 ? ind.right : 0);
                        const double w = std::max(1.0, x1 - x0);
                        const NoteFirst nf(next_num());   // s111
                        int took = 0;
                        auto lay = first_line_layout(d, para, style, pos, w, pos == 0 ? std::max(0.0, ind.first) : 0, took);   // s348
                        const bool may = style.hyph_limit <= 0 || hy_run < style.hyph_limit;
                        int cut = style.hyphenate && may ? hyphen_cut(d, para, style, pos, took, w,
                                                                      pos == 0 ? std::max(0.0, ind.first) : 0) : 0;
                        if (cut > 0 && core::keep_together(para.text, nobreak, pos, cut) != cut) cut = 0;   // s075
                        if (cut > 0) took = cut;
                        else took = core::keep_together(para.text, nobreak, pos, took);
                        // s065: Pango broke at a typed hyphen -- draw it as a hyphen too.
                        const bool at_shy = took >= 3 && pos + took < len &&   // (after a letter: one at a word's start isn't a break)
                                            std::isalpha(static_cast<unsigned char>(para.text[static_cast<std::size_t>(pos + took - 3)])) &&
                                            static_cast<unsigned char>(para.text[static_cast<std::size_t>(pos + took - 2)]) == 0xC2 &&
                                            static_cast<unsigned char>(para.text[static_cast<std::size_t>(pos + took - 1)]) == 0xAD;
                        // s109: its notes must fit at the foot too (the column's first line always goes).
                        if (!take_notes(c.p, pos, pos + took, std::max(yy + lead, cap_bottom))) { stop = true; break; }   // s117 (below a drop cap)
                        ++in_col;
                        col_marks += marks_in(c.p, pos, pos + took);
                        hy_run = cut > 0 || at_shy ? hy_run + 1 : 0;
                        ft.lines.push_back({c.p, pos, pos + took, yy, lead, col, x0, w});
                        ft.lines.back().band = band;
                        ft.lines.back().hyphen = cut > 0 || at_shy;
                        pos += took;
                        if (pos >= len) { ended = true; break; }
                    }
                    if (stop) { full = true; break; }
                    yy += lead;
                }
                if (ended) {
                    y = std::max(yy, cap_bottom) + style.space_after;
                    ++c.p;
                    c.start = 0;
                    continue;
                }
                (void)full;
                c.start = pos;
                break;
            }
            const Geo g = geo_of(ind, cw, c.start == 0);
            const NoteFirst nf(next_num());   // s111
            auto lay = make_layout(style, para.text.c_str() + c.start, len - c.start, g.width, false, g.indent);
            apply_runs(lay.get(), d, para, c.start);
            const int nl = pango_layout_get_line_count(lay.get());
            int placed = 0;
            for (int i = 0; i < nl; ++i) {
                yy = snap(yy);
                if (yy + lead > lim() + 0.01) break;   // the column is full
                PangoLayoutLine* line = pango_layout_get_line_readonly(lay.get(), i);
                const int a = c.start + line->start_index;
                if (!take_notes(c.p, a, a + line->length, yy + lead)) break;   // s109 / s117
                ++in_col;
                col_marks += marks_in(c.p, a, a + line->length);
                ft.lines.push_back({c.p, a, a + line->length, yy, lead, col, cx + g.dx});
                ft.lines.back().band = band;
                yy += lead;
                ++placed;
            }
            if (placed == nl) {   // the whole (rest of the) paragraph fit
                y = yy + style.space_after;
                ++c.p;
                c.start = 0;
                continue;
            }
            // Continue in the next column from the first line that didn't fit.
            c.start += pango_layout_get_line_readonly(lay.get(), placed)->start_index;
            break;
        }
        if (c.p >= paras && !notes_only && d.settings().note_at != core::NoteAt::Foot) {   // s120: endnotes at the story's end
            if (!c.ending && build_end(paras) && y > top) y += 2 * note_gap(d, st, paras - 1);   // room above them
            if (c.ending && !set_endnotes()) continue;   // the rest in the next column
            return true;
        }
        if (c.p >= paras || notes_only) {
            place_notes(d, st, fr, col, cx, cw, hmax, ft, nc, cn, c, fs, band);   // s109
            if (notes_only) { if (c.carry.empty()) return false; continue; }
            if (c.carry.empty()) return true;
            continue;   // s117: the text has ended, a note runs on
        }
        if (!col_has_end()) apply_keeps(d, st, fr, col, c, ft);   // s039 (not under endnotes set after the lines)
        place_notes(d, st, fr, col, cx, cw, hmax, ft, nc, cn, c, fs, band);
    }
    return false;
}

// Fill one frame's columns from `c`, each column at most `hmax` tall. True
// when the story ended inside this frame.
// s117: `notes_only` -- the frame takes the notes running on and no text
// (the next paragraph starts on a later page).
// s156: several columns, footnotes at the foot: one foot under them all --
// filled, then again with the room the notes took kept in every column,
// until it holds (a few times at most; the last keeps the most it needed).
// s166: is paragraph p one that spans the columns?
// s348: the flags of the story being flowed, worked out at the first ask.
const BandFlags* band_flags(const core::Doc& d, const core::Story& st) {
    if (!tl_bands || tl_bands->st != &st || tl_bands->d != &d) return nullptr;
    if (tl_bands->span.size() != st.paras.size()) {
        tl_bands->span.assign(st.paras.size(), 0);
        tl_bands->split.assign(st.paras.size(), 0);
        // s363: span / split are the style's alone (a paragraph's own settings
        // don't set them) -- read where the style stands, not a Style made per
        // paragraph (a long book's fit made 1400 a try).
        const core::Style* last = nullptr;
        const std::string* last_id = nullptr;
        for (std::size_t p = 0; p < st.paras.size(); ++p) {
            const auto& id = st.paras[p].style;
            if (!last_id || *last_id != id) { last = d.as<core::Style>(id); last_id = &id; }
            tl_bands->span[p] = last && last->span ? 1 : 0;
            tl_bands->split[p] = static_cast<signed char>(last && last->split >= 2 ? std::min(last->split, 100) : 0);
        }
    }
    return tl_bands;
}
bool spans(const core::Doc& d, const core::Story& st, int p) {
    if (p < 0 || p >= static_cast<int>(st.paras.size())) return false;
    if (const auto* b = band_flags(d, st)) return b->span[static_cast<std::size_t>(p)] != 0;
    return style_of(d, st.paras[static_cast<std::size_t>(p)]).span;
}

// s183 (G1): paragraph p's sub-columns when it splits (a one-column
// frame's; 0 = not split).
int splits(const core::Doc& d, const core::Story& st, const core::Frame& fr, int p) {
    if (core::column_count(fr) != 1 || p < 0 || p >= static_cast<int>(st.paras.size())) return 0;
    if (const auto* b = band_flags(d, st)) return b->split[static_cast<std::size_t>(p)];   // s348
    const int k = style_of(d, st.paras[static_cast<std::size_t>(p)]).split;
    return k >= 2 ? k : 0;
}
// s293: the paragraphs a split band at p takes -- p alone, or (split_run) p
// and those after it split alike: the first one past them.
int split_end(const core::Doc& d, const core::Story& st, int p) {
    const int n = static_cast<int>(st.paras.size());
    if (p < 0 || p >= n) return p + 1;
    const auto& a = style_of(d, st.paras[static_cast<std::size_t>(p)]);
    if (!a.split_run || a.split < 2) return p + 1;
    int e = p + 1;
    while (e < n) {
        const auto& b = style_of(d, st.paras[static_cast<std::size_t>(e)]);
        if (b.split != a.split || !b.split_run || std::abs(b.split_gutter - a.split_gutter) > 0.01 || b.span) break;
        ++e;
    }
    return e;
}
// A paragraph that starts a band of its own: spanning (2+ columns) or split (one).
bool own_band(const core::Doc& d, const core::Story& st, const core::Frame& fr, int p) {
    return core::column_count(fr) >= 2 ? spans(d, st, p) : splits(d, st, fr, p) > 0;
}

// s166 (Scott): a frame of columns with paragraphs spanning them -- in
// bands, top down: the columns up to the next spanning paragraph, balanced
// (the shortest height that still holds them); the spanning paragraph
// across all the columns below that; and so on. Each band's columns are
// their own (Line.band); the notes go to the frame's foot (fs) as before.
bool fill_bands(const core::Doc& d, const core::Story& st, const core::Frame& fr, const std::vector<core::WrapRect>& wraps,
                Cursor& c, double hmax, FrameText& ft, NoteCount* nc, bool notes_only, FootShare* fs) {
    const int paras = static_cast<int>(st.paras.size());
    const int n = core::column_count(fr);
    double top = std::max(0.0, fr.inset.top);
    int band = 0;
    for (const auto& l : ft.lines) band = std::max(band, l.band + 1);
    const auto bottom_of = [&](std::size_t from) {
        double b = top;
        for (std::size_t i = from; i < ft.lines.size(); ++i) b = std::max(b, ft.lines[i].y + ft.lines[i].h);
        return b;
    };
    core::Frame whole = fr;   // a spanning paragraph's frame: one column, the width of them all
    whole.columns = 1;
    whole.widths.clear();
    whole.w = fr.w;
    const double x0 = core::column_x(fr, 0), x1 = core::column_x(fr, n - 1) + core::column_width(fr, n - 1);
    whole.inset.left = x0;
    whole.inset.right = fr.w - x1;
    while (true) {
        if (notes_only || c.p >= paras) return fill_cols(d, st, fr, wraps, c, hmax, ft, nc, notes_only, fs, top, -1, band);
        if (const int k = splits(d, st, fr, c.p); k > 0) {   // s183: split -- its lines balanced over k sub-columns
            const auto style = style_of(d, st.paras[static_cast<std::size_t>(c.p)]);
            const double before = c.start == 0 && (top > std::max(0.0, fr.inset.top) + 0.01 || style.top_space) ? style.space_before : 0;
            core::Frame sub = fr;   // the frame's one column cut in k, the split gutter between
            sub.columns = k;
            sub.gutter = std::max(0.0, style.split_gutter);
            sub.widths.clear();
            sub.balance = false;
            const int p0 = c.p;
            const int pe = split_end(d, st, p0);   // s293: one paragraph, or the run split alike
            const auto holds = [&](double h) {
                Cursor t = c;
                FrameText tmp = ft;
                NoteCount tc = nc ? *nc : NoteCount{};
                FootShare tf = fs ? *fs : FootShare{};
                ++g_split_depth;   // s191: its sub-columns don't split it again
                fill_cols(d, st, sub, wraps, t, h, tmp, nc ? &tc : nullptr, false, fs ? &tf : nullptr, top + before, pe, band);
                --g_split_depth;
                return t.p >= pe;
            };
            const std::size_t from = ft.lines.size();
            double h = hmax;
            if (holds(hmax)) {   // the shortest height that still holds it all: balanced
                double lo = top + before, hi = hmax;
                for (int it = 0; it < 20 && hi - lo > 0.5; ++it) {
                    const double mid = (lo + hi) / 2;
                    if (holds(mid)) hi = mid; else lo = mid;
                }
                h = hi;
            }
            ++g_split_depth;
            fill_cols(d, st, sub, wraps, c, h, ft, nc, false, fs, top + before, pe, band);
            --g_split_depth;
            for (std::size_t i = from; i < ft.lines.size(); ++i) {
                ft.lines[i].cw = core::column_width(sub, ft.lines[i].col);
                ft.lines[i].band = band;
            }
            ++band;
            if (c.p >= paras) return true;
            if (c.p < pe) return false;   // it didn't all fit: the frame is full (on in the next) -- s293: the run's rest too
            top = bottom_of(from) + style.space_after;
            continue;
        }
        if (c.start == 0 && spans(d, st, c.p)) {   // across them all
            const auto style = style_of(d, st.paras[static_cast<std::size_t>(c.p)]);
            const double before = (top > std::max(0.0, fr.inset.top) + 0.01 || style.top_space) ? style.space_before : 0;
            const std::size_t from = ft.lines.size();
            const int p0 = c.p;
            const bool ended = fill_cols(d, st, whole, wraps, c, hmax, ft, nc, false, fs, top + before, c.p + 1, band);
            for (std::size_t i = from; i < ft.lines.size(); ++i) { ft.lines[i].cw = x1 - x0; ft.lines[i].band = band; }
            ++band;
            if (ended) return true;
            if (c.p == p0) return false;   // it didn't all fit: the frame is full
            top = bottom_of(from) + style.space_after;
            continue;
        }
        int sp = -1;   // the next spanning (s183: or split) paragraph
        for (int p = c.p + 1; p < paras; ++p) if (own_band(d, st, fr, p)) { sp = p; break; }
        if (sp < 0) return fill_cols(d, st, fr, wraps, c, hmax, ft, nc, false, fs, top, -1, band);
        if (n == 1) {   // s183: one column -- nothing to balance; up to the split paragraph
            const std::size_t from = ft.lines.size();
            fill_cols(d, st, fr, wraps, c, hmax, ft, nc, false, fs, top, sp, band);
            if (c.p < sp) return false;   // the frame is full first
            ++band;
            top = bottom_of(from) + style_of(d, st.paras[static_cast<std::size_t>(sp - 1)]).space_after;
            continue;
        }
        // The columns up to it -- the shortest height that holds them all.
        const auto holds = [&](double h) {
            Cursor t = c;
            FrameText tmp = ft;
            NoteCount tc = nc ? *nc : NoteCount{};
            FootShare tf = fs ? *fs : FootShare{};
            fill_cols(d, st, fr, wraps, t, h, tmp, nc ? &tc : nullptr, false, fs ? &tf : nullptr, top, sp, band);
            return t.p >= sp && t.start == 0;
        };
        const std::size_t from = ft.lines.size();
        if (!holds(hmax)) return fill_cols(d, st, fr, wraps, c, hmax, ft, nc, false, fs, top, sp, band);   // the frame is full first
        double lo = top, hi = hmax;
        for (int k = 0; k < 20 && hi - lo > 0.5; ++k) {
            const double mid = (lo + hi) / 2;
            if (holds(mid)) hi = mid; else lo = mid;
        }
        fill_cols(d, st, fr, wraps, c, hi, ft, nc, false, fs, top, sp, band);
        ++band;
        top = bottom_of(from);
    }
}

// Fill one frame's columns from `c`, each column at most `hmax` tall. True
// when the story ended inside this frame.
// s117: `notes_only` -- the frame takes the notes running on and no text
// (the next paragraph starts on a later page).
// s156: several columns, footnotes at the foot: one foot under them all --
// filled, then again with the room the notes took kept in every column,
// until it holds (a few times at most; the last keeps the most it needed).
// s166: paragraphs spanning the columns -- in bands (fill_bands).
// s167: a narrow frame's notes, away to the page's foot: under the margins
// (x, w, frame coordinates), stacked up from `bottom`.
struct Away { double x = 0, w = 0, bottom = 0; };

bool fill_frame(const core::Doc& d, const core::Story& st, const core::Frame& fr, const std::vector<core::WrapRect>& wraps,
                Cursor& c, double hmax, FrameText& ft, NoteCount* nc = nullptr, bool notes_only = false,
                const Away* away = nullptr) {
    const int n = core::column_count(fr);
    bool banded = false;
    for (int p = std::max(0, c.p); p < static_cast<int>(st.paras.size()) && !banded; ++p) banded = own_band(d, st, fr, p);   // s183: a split too
    const auto fill_h = [&](FootShare* fs, double h) {
        return banded ? fill_bands(d, st, fr, wraps, c, h, ft, nc, notes_only, fs)
                      : fill_cols(d, st, fr, wraps, c, h, ft, nc, notes_only, fs);
    };
    const auto fill = [&](FootShare* fs) { return fill_h(fs, hmax); };
    if (away && d.settings().note_at == core::NoteAt::Foot) {   // s167: its notes at the page's foot
        // Its own text stops above them too, where it reaches that low:
        // filled again to just above them (a few times at most).
        const Cursor c0 = c;
        const FrameText ft0 = ft;
        const NoteCount nc0 = nc ? *nc : NoteCount{};
        const double space = std::max(0.0, d.settings().note_space);
        double h = hmax;
        FootShare fs;
        bool done = false;
        double total = 0;
        for (int pass = 0; pass < 4; ++pass) {
            fs = FootShare{};
            fs.x = away->x;
            fs.w = std::max(1.0, away->w);
            fs.floor = h;
            fs.away = true;
            done = fill_h(&fs, h);
            total = space * static_cast<double>(fs.pending.empty() ? 0 : fs.pending.size() - 1);
            for (const auto& x : fs.pending) total += x.h;
            if (!fs.pending.empty()) total += note_gap(d, st, fs.pending.front().para);
            const double room = away->bottom - total;
            double low = 0;
            for (const auto& l : ft.lines) low = std::max(low, l.y + l.h);
            if (fs.pending.empty() || low <= room + 0.01 || room >= h - 0.01) break;
            h = std::max(std::max(0.0, fr.inset.top), room);
            c = c0;
            ft = ft0;
            if (nc) *nc = nc0;
        }
        if (!fs.pending.empty()) total -= note_gap(d, st, fs.pending.front().para);
        double y = away->bottom - total;
        for (auto& x : fs.pending) {
            x.col = 0;
            x.y = y;
            y += x.h + space;
            ft.notes.push_back(x);
        }
        return done;
    }
    // s183: a one-column frame with a split paragraph too -- its notes at the frame's foot, not the band's.
    if ((n < 2 && !banded) || d.settings().note_at != core::NoteAt::Foot) return fill(nullptr);
    const Cursor c0 = c;
    const FrameText ft0 = ft;
    const NoteCount nc0 = nc ? *nc : NoteCount{};
    const double x0 = core::column_x(fr, 0);
    const double x1 = core::column_x(fr, n - 1) + core::column_width(fr, n - 1);
    double reserve = 0;
    for (int pass = 0;; ++pass) {
        FootShare fs;
        fs.x = x0;
        fs.w = std::max(1.0, x1 - x0);
        fs.reserve = reserve;
        fs.floor = hmax;
        const bool done = fill(&fs);
        if (fs.used <= reserve + 0.01 || pass >= 4) {
            // Stacked up from the foot, in order.
            const double space = std::max(0.0, d.settings().note_space);
            double total = space * static_cast<double>(fs.pending.empty() ? 0 : fs.pending.size() - 1);
            for (const auto& x : fs.pending) total += x.h;
            double y = hmax - total;
            for (auto& x : fs.pending) {
                x.col = 0;   // one foot (one rule over it)
                x.y = y;
                y += x.h + space;
                ft.notes.push_back(x);
            }
            if (!fs.carry_out.empty() && !c.ending) c.carry = fs.carry_out;
            return done && c.carry.empty();
        }
        reserve = std::max(reserve, fs.used);   // again, with that room kept
        c = c0;
        ft = ft0;
        if (nc) *nc = nc0;
    }
}
}  // namespace

namespace {
// s042: a frame's lines moved down its height, column by column: Centre
// and Bottom by the room left below them; Justify shares that room out
// between paragraphs (between lines, with one paragraph). Not where it
// would undo what placed them: text wrap, balanced columns, baseline grid.
void vertical_justify(const core::Doc& d, const core::Story& st, const core::Frame& fr,
                      const std::vector<core::WrapRect>& wraps, FrameText& ft) {
    if (fr.valign == core::VAlign::Top || ft.lines.empty() || fr.kind != core::FrameKind::Text) return;
    if (!ft.notes.empty()) return;   // s109: the notes hold the foot
    if (std::any_of(ft.lines.begin(), ft.lines.end(), [](const Line& l) { return l.band > 0; })) return;   // s166: in bands
    if (!wraps.empty() || (fr.balance && core::column_count(fr) > 1)) return;
    // s350 (Scott: headers / footers): a frame set Centre / Bottom / Justify
    // has its say over the baseline grid -- its lines move off it (was: the
    // grid won, and the frame's Vertical did nothing).
    (void)d;
    (void)st;
    const double bottom = fr.h - std::max(0.0, fr.inset.bottom);
    for (int col = 0; col < core::column_count(fr); ++col) {
        std::vector<Line*> ls;
        double last = 0;
        bool cap = false;
        for (auto& l : ft.lines)
            if (l.col == col) { ls.push_back(&l); last = std::max(last, l.y + l.h); cap = cap || l.cap > 0; }
        const double room = bottom - last;
        if (ls.empty() || room <= 0.01) continue;
        const auto shift = [](Line* l, double dy) { l->y += dy; if (l->cap > 0) l->base += dy; };
        if (fr.valign != core::VAlign::Justify) {
            const double dy = fr.valign == core::VAlign::Center ? room / 2 : room;
            for (auto* l : ls) shift(l, dy);
            continue;
        }
        // Justify: the gaps -- before each paragraph that starts after the
        // column's first line; else (one paragraph) before each line.
        int gaps = 0;
        for (std::size_t i = 1; i < ls.size(); ++i) gaps += ls[i]->para != ls[i - 1]->para;
        if (gaps > 0) {
            int k = 0;
            for (std::size_t i = 0; i < ls.size(); ++i) {
                if (i > 0 && ls[i]->para != ls[i - 1]->para) ++k;
                shift(ls[i], room * k / gaps);
            }
        } else if (!cap && ls.size() > 1) {
            for (std::size_t i = 0; i < ls.size(); ++i) shift(ls[i], room * static_cast<double>(i) / static_cast<double>(ls.size() - 1));
        }
    }
}
}  // namespace

StoryFlow flow_story(const core::Doc& d, const std::string& story) {
    const auto* st = d.as<core::Story>(story);
    if (!st) return {};
    return flow_text(d, story, *st);
}

namespace {
struct Prev {   // s105
    const core::Story*     text;
    const StoryFlow*       flow;
    int                    budget = 0;   // s106: frames to set at most (0: all it takes)
    int                    changed = -1; // s363: only this paragraph can differ (as many as before)
};
// ── s167 (Scott): a narrow frame's footnotes at the PAGE's foot ─────────────
// A text frame on a page narrower than nine tenths of the margins (a
// sidebar): its notes leave it -- set under the margins, at their width, at
// the page's foot. Every other text frame on that page stops above them.
// What a narrow frame's notes take is found from its story's flow made
// PLAIN (no other frame's notes reserved -- no story waits on another's).
namespace {
thread_local bool tl_foot_plain = false;
struct FootCache { std::uint64_t serial = 0; std::uint64_t rev = ~0ull; std::map<std::string, StoryFlow> flows; };   // s348: by the Doc's serial, not its address
thread_local FootCache tl_foot;

bool notes_away(const core::Doc& d, const core::Frame& f) {
    if (f.kind != core::FrameKind::Text || f.story.empty() || !d.as<core::Page>(f.owner)) return false;
    const core::Rect mr = core::margin_rect(d, f.owner);
    return mr.w > 0 && f.w < 0.9 * mr.w;
}

bool story_has_notes(const core::Doc& d, const std::string& story) {
    const auto* st = d.as<core::Story>(story);
    if (!st) return false;
    for (const auto& p : st->paras) if (!p.notes.empty()) return true;
    return false;
}

// The room the notes of narrow frame `fid` take at the page's foot (its plain flow).
double away_height(const core::Doc& d, const std::string& fid) {
    const auto* f = d.as<core::Frame>(fid);
    if (!f) return 0;
    if (tl_foot.serial != d.serial() || tl_foot.rev != d.revision()) { tl_foot = {}; tl_foot.serial = d.serial(); tl_foot.rev = d.revision(); }
    auto it = tl_foot.flows.find(f->story);
    if (it == tl_foot.flows.end()) {
        const bool was = tl_foot_plain;
        tl_foot_plain = true;
        StoryFlow fl = flow_story(d, f->story);
        tl_foot_plain = was;
        it = tl_foot.flows.emplace(f->story, std::move(fl)).first;
    }
    const auto* st = d.as<core::Story>(f->story);
    for (const auto& ft : it->second.frames) {
        if (ft.frame != fid) continue;
        double h = 0;
        int n = 0;
        for (const auto& np : ft.notes) if (!np.end) { h += np.h; ++n; }
        if (n == 0) return 0;
        const double space = std::max(0.0, d.settings().note_space);
        int first = -1;
        for (const auto& np : ft.notes) if (!np.end) { first = np.para; break; }
        return h + space * (n - 1) + (st && first >= 0 && first < static_cast<int>(st->paras.size()) ? note_gap(d, *st, first) : 0);
    }
    return 0;
}

// For frame `fid`: away (its notes to the page's foot -- where) or the
// floor the page's narrow frames' notes leave it (frame coordinates; < 0 none).
struct PageFoot { bool away = false; Away at; double limit = -1; };
PageFoot page_foot(const core::Doc& d, const std::string& fid) {
    PageFoot pf;
    if (d.settings().note_at != core::NoteAt::Foot) return pf;
    const auto* fr = d.as<core::Frame>(fid);
    if (!fr || fr->kind != core::FrameKind::Text || !d.as<core::Page>(fr->owner)) return pf;
    const core::Rect mr = core::margin_rect(d, fr->owner);
    if (mr.w <= 0) return pf;
    std::vector<std::string> narrow;
    for (const auto& g : d.frames_on(fr->owner))
        if (const auto* gf = d.as<core::Frame>(g); gf && notes_away(d, *gf) && story_has_notes(d, gf->story)) narrow.push_back(g);
    const bool me = notes_away(d, *fr) && story_has_notes(d, fr->story);   // (none: nothing to send away)
    if (me) {
        pf.away = true;
        pf.at.x = mr.x - fr->x;
        pf.at.w = mr.w;
        double below = 0;   // the narrow frames after it stack under it
        if (!tl_foot_plain) {
            bool after = false;
            for (const auto& g : narrow) {
                if (after) below += away_height(d, g);
                if (g == fid) after = true;
            }
        }
        pf.at.bottom = mr.b() - below - fr->y;
        return pf;
    }
    if (narrow.empty() || tl_foot_plain) return pf;
    double extra = 0;
    for (const auto& g : narrow) extra += away_height(d, g);
    if (extra > 0) pf.limit = mr.b() - extra - fr->y;
    return pf;
}
}  // namespace

// s167: stories whose flow depends on `story`'s notes at a page's foot --
// the other text frames on the pages where its narrow frames are.
std::vector<std::string> foot_neighbours_of(const core::Doc& d, const std::string& story) {
    std::vector<std::string> out;
    if (d.settings().note_at != core::NoteAt::Foot) return out;
    for (const auto& fid : d.ids_of<core::Frame>()) {
        const auto* f = d.as<core::Frame>(fid);
        if (!f || f->story != story || !notes_away(d, *f)) continue;
        for (const auto& g : d.frames_on(f->owner)) {
            const auto* gf = d.as<core::Frame>(g);
            if (gf && gf->kind == core::FrameKind::Text && !gf->story.empty() && gf->story != story &&
                std::find(out.begin(), out.end(), gf->story) == out.end())
                out.push_back(gf->story);
        }
    }
    return out;
}

StoryFlow flow_impl(const core::Doc& d, const std::string& story, const core::Story& text,
                    const std::map<std::string, double>* heights, const FlowTick* tick = nullptr,
                    const Prev* prev = nullptr);
}

StoryFlow reflow_story(const core::Doc& d, const std::string& story, const core::Story& old_text,
                       const StoryFlow& old_flow, int budget) {   // s105
    const auto* st = d.as<core::Story>(story);
    if (!st) return {};
    const Prev prev{&old_text, &old_flow, budget};
    return flow_impl(d, story, *st, nullptr, nullptr, &prev);
}

StoryFlow reflow_para(const core::Doc& d, const std::string& story, const core::Story& old_text, const StoryFlow& old_flow,
                      int para) {   // s363
    const auto* st = d.as<core::Story>(story);
    if (!st) return {};
    Prev prev{&old_text, &old_flow, 0};
    prev.changed = para;
    return flow_impl(d, story, *st, nullptr, nullptr, &prev);
}

StoryFlow flow_story(const core::Doc& d, const std::string& story, const FlowTick& tick) {   // s102
    const auto* st = d.as<core::Story>(story);
    if (!st) return {};
    return flow_impl(d, story, *st, nullptr, tick ? &tick : nullptr);
}

StoryFlow flow_text(const core::Doc& d, const std::string& story, const core::Story& text) {
    return flow_impl(d, story, text, nullptr);
}

std::vector<core::DocJournal::Settled> fit_frames(const core::Doc& d) {
    std::vector<core::DocJournal::Settled> out;
    for (const auto& id : d.ids_of<core::Frame>()) {
        const auto* f = d.as<core::Frame>(id);
        if (!f->autosize || f->kind != core::FrameKind::Text || !f->next.empty() || core::column_count(*f) != 1) continue;
        const auto* st = d.as<core::Story>(f->story);
        if (!st) continue;
        core::Frame g = *f;
        // s254: the width first -- each paragraph on one line (set left, in a frame wide
        // enough), the widest taken; its first paragraph's alignment holds that edge.
        if (f->autosize_dims >= 1 && !st->paras.empty()) {
            core::Doc wide = d;
            wide.set_door({});
            core::Frame wf = *f;
            wf.w = 1e5;
            wf.rot = 0;
            wide.put(id, wf);
            core::Story left = *st;
            for (auto& p : left.paras) p.over.align = core::Align::Left;
            wide.put(f->story, left);
            const std::map<std::string, double> room{{id, 1e6}};
            const auto flow = flow_impl(wide, f->story, left, &room);
            double right = -1;
            visit_lines(wide, f->story, flow, id, [&](const LineVisit& v) {
                if (v.from == -1) return;   // (a leader fills to its stop: not the words' width)
                PangoRectangle r;
                pango_layout_line_get_extents(v.line, nullptr, &r);
                right = std::max(right, v.x + r.width / static_cast<double>(PANGO_SCALE));
            }, &left);
            if (right > 0) {
                const double w = std::max(1.0, std::ceil((right + std::max(0.0, f->inset.right)) * 100) / 100 + 0.5);
                const auto al = core::doc::para_style(d, st->paras.front()).align;
                const double dx = f->w - w;
                g.x += al == core::Align::Right ? dx : al == core::Align::Center ? dx / 2 : 0;
                g.w = w;
            }
        }
        if (f->autosize_dims != 1) {   // the height (s048), from the edge it keeps (s254)
            std::optional<core::Doc> tall;
            const core::Doc* src = &d;
            if (std::abs(g.w - f->w) > 1e-9) {   // (set at its new width)
                tall.emplace(d);
                tall->set_door({});
                tall->put(id, g);
                src = &*tall;
            }
            const std::map<std::string, double> room{{id, 1e6}};
            const auto flow = flow_impl(*src, f->story, *st, &room);
            double bottom = -1;
            for (const auto& ft : flow.frames)
                if (ft.frame == id)
                    for (const auto& l : ft.lines) bottom = std::max(bottom, l.y + l.h);
            if (bottom >= 0) {   // (no text here: its height as it is)
                const double h = std::max({1.0, f->autosize_min, bottom + std::max(0.0, f->inset.bottom)});
                const double dy = f->h - h;
                g.y += f->autosize_from == 2 ? dy : f->autosize_from == 1 ? dy / 2 : 0;
                g.h = h;
            }
        }
        if (std::abs(g.h - f->h) < 0.01 && std::abs(g.w - f->w) < 0.01) continue;
        out.push_back({id, g});
    }
    return out;
}

bool reflows(const core::Doc& d, const std::string& story) {   // s255
    const auto chain = thread_frames(d, story);
    if (chain.empty()) return false;
    const auto* f = d.as<core::Frame>(chain.back());
    if (!f || f->kind != core::FrameKind::Text || !f->next.empty() || f->rot != 0 || !d.as<core::Page>(f->owner)) return false;
    const core::Rect m = core::margin_rect(d, f->owner);
    return std::abs(f->x - m.x) < 1 && std::abs(f->y - m.y) < 1 && std::abs(f->w - m.w) < 1 && std::abs(f->h - m.h) < 1;
}

namespace {
// s356: `n` pages after the page of frame `last`, each its frame threaded on
// (as the last, at the new page's margins) -- inside a step. The new last frame.
std::string add_after(core::Doc& d, std::string last, int n, std::vector<core::Doc::Id>& made) {
    for (int i = 0; i < n; ++i) {
        const auto* lf = d.as<core::Frame>(last);
        const auto* lp = d.as<core::Page>(lf->owner);
        core::Page pg = *lp;
        pg.pos = d.pos_after<core::Page>(lf->owner);
        const auto pid = d.fresh_id("page");
        d.put(pid, pg);
        core::Frame nf = *lf;
        nf.owner = pid;
        nf.next.clear();
        const core::Rect m = core::margin_rect(d, pid);
        nf.x = m.x;
        nf.y = m.y;
        nf.w = m.w;
        nf.h = m.h;
        const auto fid = d.fresh_id("frame");
        d.put(fid, nf);
        core::Frame link = *lf;
        link.next = fid;
        d.put(last, link);
        made.push_back(pid);
        made.push_back(fid);
        last = fid;
    }
    return last;
}
}  // namespace

int reflow_pages(core::DocJournal& j, core::Doc& d, const std::string& story) {   // s255
    if (!reflows(d, story)) return 0;
    if (!flow_story(d, story).overset) return 0;
    const auto first_last = thread_frames(d, story).back();
    int added = 0;
    j.run("Text reflow", {first_last}, [&] {
        std::vector<core::Doc::Id> made;
        std::string last = first_last;
        const auto* st = d.as<core::Story>(story);
        std::size_t bytes = 0;
        for (const auto& p : st->paras) bytes += p.text.size() + 1;
        for (int round = 0; round < 60 && added < 2000; ++round) {
            const StoryFlow f = flow_story(d, story);
            if (!f.overset) break;
            // how much a frame takes, from what's set: the rest's share of pages
            std::size_t placed = 0;
            int frames_used = 0;
            for (const auto& ft : f.frames) {
                if (ft.lines.empty()) continue;
                ++frames_used;
                for (const auto& l : ft.lines) placed += static_cast<std::size_t>(std::max(0, l.end - l.start));
            }
            const double per = frames_used > 0 ? std::max(1.0, static_cast<double>(placed) / frames_used) : 2000.0;
            const int more = std::clamp(static_cast<int>(std::ceil(static_cast<double>(bytes > placed ? bytes - placed : 1) / per)), 1, 50);
            last = add_after(d, last, more, made);
            added += more;
        }
        return made;
    });
    return added;
}

int reflow_pages_needed(const core::Doc& d, const std::string& story) {   // s356
    core::Doc c;
    {
        core::Doc::Loading load(c);
        for (const auto& [id, r] : d.records()) c.put(id, r);
    }
    core::DocJournal jc{c};
    return reflow_pages(jc, c, story);
}

int add_reflow_pages(core::DocJournal& j, core::Doc& d, const std::string& story, int count) {   // s356
    if (count <= 0 || !reflows(d, story)) return 0;
    const auto chain = thread_frames(d, story);
    if (chain.empty()) return 0;
    const bool did = j.run("Text reflow", {chain.back()}, [&] {
        std::vector<core::Doc::Id> made;
        add_after(d, chain.back(), count, made);
        return made;
    });
    return did ? count : 0;
}

// s256: InDesign's "Delete Empty Pages" -- from the thread's end back, the
// pages whose one frame is the story's empty margin frame.
std::vector<std::string> empty_reflow_pages(const core::Doc& d, const std::string& story, const StoryFlow& f) {
    std::vector<std::string> out;
    const auto chain = thread_frames(d, story);
    if (f.overset || f.provisional || f.frames.size() != chain.size()) return out;
    for (std::size_t i = chain.size(); i-- > 1;) {
        if (f.frames[i].frame != chain[i] || !f.frames[i].lines.empty()) break;
        const auto* fr = d.as<core::Frame>(chain[i]);
        if (!fr || fr->kind != core::FrameKind::Text || fr->rot != 0 || !d.as<core::Page>(fr->owner)) break;
        const core::Rect m = core::margin_rect(d, fr->owner);
        if (std::abs(fr->x - m.x) >= 1 || std::abs(fr->y - m.y) >= 1 || std::abs(fr->w - m.w) >= 1 || std::abs(fr->h - m.h) >= 1) break;
        if (d.frames_on(fr->owner).size() != 1) break;   // something else on the page: kept
        out.push_back(fr->owner);
    }
    return out;
}

int trim_reflow_pages(core::DocJournal& j, core::Doc& d, const std::string& story, const StoryFlow* flow) {   // s256
    // s356: `flow` -- the story's whole flow as it stands (the shell's, fresh), else worked out
    const auto pages = empty_reflow_pages(d, story, flow ? *flow : flow_story(d, story));
    if (pages.empty() || pages.size() >= d.pages().size()) return 0;
    const auto chain = thread_frames(d, story);
    const auto keep_last = chain[chain.size() - 1 - pages.size()];
    auto ids = core::doc::page_removal_ids(d, pages);
    ids.push_back(keep_last);
    const bool did = j.run("Text reflow", ids, [&] {
        core::Frame f = *d.as<core::Frame>(keep_last);
        f.next.clear();
        d.put(keep_last, f);
        core::doc::drop_pages(d, pages);
    });
    return did ? static_cast<int>(pages.size()) : 0;
}

namespace {
StoryFlow flow_impl(const core::Doc& d, const std::string& story, const core::Story& text,
                    const std::map<std::string, double>* heights, const FlowTick* tick, const Prev* prev) {
    StoryFlow out;
    const auto* st = &text;
    const StoryScope scope(d, st);   // s109: notes numbered through this text
    const auto chain = thread_frames(d, story);
    for (const auto& f : chain) out.frames.push_back({f, {}});
    if (chain.empty()) return out;   // not placed: nothing flows, nothing is "over"

    Cursor c;
    bool done = st->paras.empty();
    std::string last_page;   // s043: the page of the last frame that took lines
    std::size_t first = 0;

    // s105: from an earlier flow of this story -- the paragraphs changed are
    // [k0, k1) now (they were [k0, k1 - delta)); the frames before the one
    // where paragraph k0 - 1 starts are kept as they were.
    int k1 = 0, delta = 0, note_delta = 0;
    bool resume = false;
    if (prev && !heights && !done && prev->flow->frames.size() == chain.size()) {
        bool same_chain = true;
        for (std::size_t i = 0; i < chain.size() && same_chain; ++i) same_chain = prev->flow->frames[i].frame == chain[i];
        const auto& op = prev->text->paras;
        const auto& np = st->paras;
        if (same_chain && !op.empty()) {
            const std::size_t lim = std::min(op.size(), np.size());
            std::size_t k0 = 0, suf = 0;
            if (prev->changed >= 0 && op.size() == np.size() && static_cast<std::size_t>(prev->changed) < np.size()) {   // s363
                k0 = static_cast<std::size_t>(prev->changed);
                suf = np.size() - 1 - k0;
            } else {
                while (k0 < lim && op[k0] == np[k0]) ++k0;
                while (suf < lim - k0 && op[op.size() - 1 - suf] == np[np.size() - 1 - suf]) ++suf;
            }
            k1 = static_cast<int>(np.size() - suf);
            delta = static_cast<int>(np.size()) - static_cast<int>(op.size());
            // s109: footnotes added or taken away renumber every note after --
            // the old frames can't be taken as they were (their numbers, and
            // the room a number takes in its line, may differ).
            for (std::size_t i = k0; i < np.size() - suf; ++i) note_delta += static_cast<int>(np[i].notes.size());
            for (std::size_t i = k0; i < op.size() - suf; ++i) note_delta -= static_cast<int>(op[i].notes.size());
            // s124: numbered by chapter -- a chapter start added, taken away or
            // changed renumbers the notes after it: nothing after is taken as it was.
            if (d.settings().note_restart == core::NoteRestart::Chapter) {
                const auto starts = [&](const core::Para& pa) {
                    const auto sa = core::doc::start_of(d, pa);
                    return core::page_start(sa);
                };
                bool brk = false;
                for (std::size_t i = k0; i < np.size() - suf; ++i) brk = brk || starts(np[i]);
                for (std::size_t i = k0; i < op.size() - suf; ++i) brk = brk || starts(op[i]);
                if (brk) note_delta += 1 << 20;
            }
            const int back = k0 > 0 ? static_cast<int>(k0) - 1 : 0;
            // The last frame the old flow came to at or before paragraph `back`'s start.
            std::size_t fi0 = 0;
            bool found = false;
            for (std::size_t i = 0; i < chain.size(); ++i) {
                const auto& ft = prev->flow->frames[i];
                if (ft.from_p < 0) break;
                if (ft.from_p < back || (ft.from_p == back && ft.from_b == 0 && ft.from_row == 0)) { fi0 = i; found = true; }
                else break;
            }
            if (found) {
                for (std::size_t i = 0; i < fi0; ++i) out.frames[i] = prev->flow->frames[i];
                const auto& at = prev->flow->frames[fi0];
                c = Cursor{at.from_p, at.from_b, at.carry_in, at.ending_in, at.end_from_in, at.from_row};   // s117 / s120 / s122: and what ran on into it; s315
                last_page = at.page_before;
                first = fi0;
                resume = true;
            }
        }
    }

    for (std::size_t fi = first; fi < chain.size() && !done; ++fi) {
        const core::Frame fr_box = core::doc::text_box(*d.as<core::Frame>(chain[fi]));   // s216: text on a path -- one line as long as it
        const auto& fr = fr_box;
        out.frames[fi].from_p = c.p;   // s105
        out.frames[fi].from_b = c.start;
        out.frames[fi].from_row = c.row;   // s315
        out.frames[fi].carry_in = c.carry;   // s117
        out.frames[fi].ending_in = c.ending;   // s120
        out.frames[fi].end_from_in = c.end_from;   // s122
        out.frames[fi].page_before = last_page;
        // s111: numbering by page / section -- the notes before this frame on the same one.
        // s120: endnotes count through the story.
        const auto restart = (d.settings().note_at != core::NoteAt::Foot || d.settings().note_restart == core::NoteRestart::Chapter)
                                 ? core::NoteRestart::Story : d.settings().note_restart;   // s124: by chapter -- the text's count
        const auto key_of = [&](const std::string& fid) -> std::string {
            const auto* f = d.as<core::Frame>(fid);
            if (!f) return {};
            if (restart == core::NoteRestart::Page || !d.as<core::Page>(f->owner)) return f->owner;
            return "s:" + d.section_of(f->owner);
        };
        int note_from = 0;
        if (restart != core::NoteRestart::Story) {
            const std::string key = key_of(chain[fi]);
            for (std::size_t i = 0; i < fi; ++i)
                if (!out.frames[i].notes.empty() && key_of(chain[i]) == key)
                    for (const auto& np : out.frames[i].notes) note_from += np.cont ? 0 : 1;   // s117: a run-on piece isn't a new note
        }
        out.frames[fi].note_from = note_from;
        // s105: come to this frame just as before, past what changed: the
        // rest is the old flow, its paragraphs moved by delta.
        if (resume && fi > first && c.p > k1 && note_delta == 0) {
            const auto& old = prev->flow->frames[fi];
            const auto moved = [&](std::vector<NoteRun> v) { for (auto& r : v) r.para += delta; return v; };   // s117
            if (old.from_p >= 0 && old.from_p + delta == c.p && old.from_b == c.start && old.from_row == c.row && old.page_before == last_page &&
                old.note_from == note_from && moved(old.carry_in) == c.carry && old.ending_in == c.ending &&
                (old.end_from_in >= k1 - delta ? old.end_from_in + delta : old.end_from_in) == c.end_from) {
                for (std::size_t i = fi; i < chain.size(); ++i) {
                    FrameText ft = prev->flow->frames[i];
                    for (auto& l : ft.lines) l.para += delta;
                    for (auto& nt : ft.notes) nt.para += delta;   // s109 (numbers: the same notes come before)
                    for (auto& r : ft.carry_in) r.para += delta;   // s117
                    if (ft.end_from_in >= k1 - delta) ft.end_from_in += delta;   // s122
                    if (ft.from_p >= 0) ft.from_p += delta;
                    out.frames[i] = std::move(ft);
                }
                for (const auto& ft : out.frames) out.lines += static_cast<int>(ft.lines.size());
                out.overset = prev->flow->overset;
                return out;
            }
        }
        // s106: the budget spent and not resettled: the old frames from here
        // stand in -- their lines of paragraphs that didn't change, moved.
        if (resume && prev->budget > 0 && out.filled >= prev->budget) {
            const int keep_from = k1 - delta;   // in the old numbering: the paragraphs after the change
            // s358: as many paragraphs as before -- one whose words are as they were
            // (only its look changed: a fit) keeps its old lines too, standing in
            const auto& opp = prev->text->paras;
            const auto gone = [&](int para) {
                if (para >= keep_from) return false;
                if (delta != 0 || para < 0 || para >= static_cast<int>(opp.size()) || para >= static_cast<int>(st->paras.size())) return true;
                const auto& a = opp[static_cast<std::size_t>(para)];
                const auto& b = st->paras[static_cast<std::size_t>(para)];
                return a.text != b.text || a.notes.size() != b.notes.size();
            };
            for (std::size_t i = fi; i < chain.size(); ++i) {
                FrameText ft = prev->flow->frames[i];
                std::erase_if(ft.lines, [&](const Line& l) { return gone(l.para); });
                std::erase_if(ft.notes, [&](const NotePlace& nt) { return gone(nt.para); });
                std::erase_if(ft.carry_in, [&](const NoteRun& r) { return r.para < keep_from; });   // s117
                for (auto& r : ft.carry_in) r.para += delta;
                for (auto& l : ft.lines) l.para += delta;
                for (auto& nt : ft.notes) {
                    nt.para += delta;
                    nt.number += note_delta;   // (the stand-in's numbers, as they will be)
                }
                if (ft.from_p >= 0) ft.from_p += delta;
                out.frames[i] = std::move(ft);
            }
            for (const auto& ft : out.frames) out.lines += static_cast<int>(ft.lines.size());
            out.overset = prev->flow->overset;
            out.provisional = true;
            out.tail_from = static_cast<int>(fi);
            return out;
        }
        // s117: the frame's floor -- its height (or the one it's measured at), less the bottom inset.
        const auto fh_of = [&](const core::Frame& f) {
            const auto h = heights ? heights->find(chain[fi]) : decltype(heights->end()){};
            return ((heights && h != heights->end()) ? h->second : f.h) - std::max(0.0, f.inset.bottom);
        };
        // s043: a paragraph to start on a new (right-hand) page passes the
        // frames on the page it would follow on, and left-hand pages.
        if (c.start == 0 && c.p < static_cast<int>(st->paras.size()) && !last_page.empty()) {
            const auto start = core::doc::start_of(d, st->paras[static_cast<std::size_t>(c.p)]);   // s055: a break too
            if (core::page_start(start) &&
                (fr.owner == last_page || (start == core::ParaStart::NextRightPage && d.side_of(fr.owner) == core::Side::Left) ||
                 (start == core::ParaStart::NextLeftPage && d.side_of(fr.owner) == core::Side::Right))) {   // s252
                // s117: a note running on still takes this frame's foot (no text).
                if (!c.carry.empty()) {
                    ++out.filled;
                    out.frames[fi].lines.clear();
                    out.frames[fi].notes.clear();
                    NoteCount count{note_from};
                    const PageFoot pf = page_foot(d, chain[fi]);   // s167
                    double fl = fh_of(fr);
                    if (pf.limit >= 0) fl = std::min(fl, std::max(0.0, pf.limit));
                    fill_frame(d, *st, fr, core::wrap_rects(d, chain[fi]), c, fl, out.frames[fi],
                               restart != core::NoteRestart::Story ? &count : nullptr, true, pf.away ? &pf.at : nullptr);
                }
                continue;
            }
        }
        ++out.filled;
        const Cursor at = c;
        const auto wraps = core::wrap_rects(d, chain[fi]);
        // s048: a frame being measured for its auto-size gets room to spare (and no vertical justification).
        const auto hit = heights ? heights->find(chain[fi]) : decltype(heights->end()){};
        const bool measuring = heights && hit != heights->end();
        const double fh = measuring ? hit->second : fr.h;
        double floor = fh - std::max(0.0, fr.inset.bottom);   // s040: above the bottom inset
        // s167: a narrow frame's notes go to the page's foot; the other frames stop above them.
        const PageFoot pf = measuring ? PageFoot{} : page_foot(d, chain[fi]);
        if (pf.limit >= 0) floor = std::min(floor, std::max(std::max(0.0, fr.inset.top), pf.limit));
        const Away* away = pf.away ? &pf.at : nullptr;
        out.frames[fi].lines.clear();
        out.frames[fi].notes.clear();
        NoteCount count{note_from};
        NoteCount* nc = restart != core::NoteRestart::Story ? &count : nullptr;
        done = fill_frame(d, *st, fr, wraps, c, floor, out.frames[fi], nc, false, away);
        // s222: text on a path holds ONE line -- what follows goes on to the
        // next frame in the thread, or is overset (was: laid out below and
        // never drawn, so nothing said words were missing).
        if (const auto* pf0 = d.as<core::Frame>(chain[fi]); pf0 && pf0->on_path && pf0->kind == core::FrameKind::Text) {
            auto& ls = out.frames[fi].lines;
            if (ls.size() > 1) {
                const Line l0 = ls.front();
                ls.resize(1);
                const auto& para = st->paras[static_cast<std::size_t>(l0.para)];
                c = Cursor{};
                if (l0.end >= static_cast<int>(para.text.size())) { c.p = l0.para + 1; c.start = 0; }
                else { c.p = l0.para; c.start = l0.end; }
                c.end_from = at.end_from;   // endnotes: as they stood coming in
                std::erase_if(out.frames[fi].notes, [&](const NotePlace& nt) { return nt.para > l0.para; });
                done = c.p >= static_cast<int>(st->paras.size());
            }
        }
        if (done && fr.balance && core::column_count(fr) > 1) {
            // The shortest column height that still holds the rest.
            double lo = std::max(0.0, fr.inset.top), hi = floor;
            for (int k = 0; k < 24 && hi - lo > 0.25; ++k) {
                const double mid = (lo + hi) / 2;
                Cursor t = at;
                FrameText tmp{chain[fi], {}};
                NoteCount tc{note_from};
                if (fill_frame(d, *st, fr, wraps, t, mid, tmp, nc ? &tc : nullptr, false, away)) hi = mid; else lo = mid;
            }
            c = at;
            out.frames[fi].lines.clear();
        out.frames[fi].notes.clear();
            count = NoteCount{note_from};
            fill_frame(d, *st, fr, wraps, c, hi, out.frames[fi], nc, false, away);
        }
        if (!measuring) vertical_justify(d, *st, fr, wraps, out.frames[fi]);   // s042
        if (!out.frames[fi].lines.empty() || !out.frames[fi].notes.empty()) last_page = fr.owner;   // s122: endnotes take the page too
        if (tick) (*tick)(static_cast<int>(fi + 1), static_cast<int>(chain.size()));   // s102
    }
    // Frames the story never came to (it ended before them): as a whole flow leaves them.
    if (resume)
        for (std::size_t i = 0; i < chain.size(); ++i)
            if (i >= first && out.frames[i].from_p < 0) out.frames[i].lines.clear();
    for (const auto& ft : out.frames) out.lines += static_cast<int>(ft.lines.size());
    out.overset = !done;
    return out;
}
}  // namespace

namespace {

// One placed line, as the drawing and the editing geometry both see it.
// s026: a tab's gap to be filled with its stop's leader (frame coords).
struct LeaderGap {
    double      x0 = 0, x1 = 0;
    std::string text;
};

struct Placed {
    const Line*      line;
    PangoLayout*     lay;      // the paragraph's layout in this frame
    PangoLayoutLine* pl;
    int              from;     // the byte the layout starts at in the paragraph
    double           x;        // the line's left (alignment), frame coords
    double           base;     // its baseline, frame coords
    std::vector<LeaderGap> leaders = {};
    const core::Style*     style = nullptr;
    std::string            marker = {};    // s045: a list's bullet / number, before this (first) line
    double                 marker_x = 0;   // its left, frame coords
};

// s026: the tabs on a placed line whose stop has a leader: their gaps.
std::vector<LeaderGap> leader_gaps(PangoLayout* lay, PangoLayoutLine* pl, const core::Style& st, double line_x) {
    std::vector<LeaderGap> out;
    if (st.tabs.empty()) return out;
    bool any = false;
    for (const auto& t : st.tabs) any = any || !t.leader.empty();
    if (!any) return out;
    const char* text = pango_layout_get_text(lay);
    for (int i = pl->start_index; i < pl->start_index + pl->length; ++i) {
        if (text[i] != '\t') continue;
        PangoRectangle pos;
        pango_layout_index_to_pos(lay, i, &pos);
        const double a = pos.x / static_cast<double>(PANGO_SCALE), b = (pos.x + pos.width) / static_cast<double>(PANGO_SCALE);
        // The stop this tab goes to: the first past where it starts.
        const core::TabStop* stop = nullptr;
        for (const auto& t : st.tabs) if (t.pos > a + 0.5 && (!stop || t.pos < stop->pos)) stop = &t;
        if (!stop || stop->leader.empty() || b - a < 1) continue;
        out.push_back({line_x + a, line_x + b, stop->leader});
    }
    return out;
}

// A leader's glyphs: the unit repeated on a grid (so dots line up from
// line to line), clear of the words either side. `f(line, x)` draws it.
template <class F>
void leader_lines(const core::Style& st, const LeaderGap& g, F&& f) {
    auto unit = make_layout(st, g.text.c_str(), static_cast<int>(g.text.size()), 1e6, false);
    PangoRectangle ext;
    pango_layout_get_extents(unit.get(), nullptr, &ext);
    const double w = ext.width / static_cast<double>(PANGO_SCALE);
    if (w <= 0.1) return;
    const double pad = std::max(2.0, w * 0.5);
    const double start = std::ceil((g.x0 + pad) / w) * w;
    const int n = static_cast<int>(std::floor((g.x1 - pad - start) / w));
    if (n <= 0) return;
    std::string rep;
    for (int k = 0; k < n; ++k) rep += g.text;
    auto lay = make_layout(st, rep.c_str(), static_cast<int>(rep.size()), 1e6, false);
    f(pango_layout_get_line_readonly(lay.get(), 0), start);
}

const FrameText* frame_text(const StoryFlow& flow, const std::string& frame) {
    for (const auto& f : flow.frames) if (f.frame == frame) return &f;
    return nullptr;
}

// Walk a frame's lines. Lines of one paragraph in a frame come from ONE
// layout started where this frame's part of the paragraph starts -- the same
// text at the same width breaks exactly as the flow measured it.
template <class F>
void walk_frame(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame, F&& f,
                const core::Story* text = nullptr) {
    const auto* st = text ? text : d.as<core::Story>(story);
    const auto* fr0 = d.as<core::Frame>(frame);
    const FrameText* ft = frame_text(flow, frame);
    if (!st || !fr0 || !ft || ft->lines.empty()) return;
    const core::Frame box = core::doc::text_box(*fr0);   // s216: as it was flowed
    const auto* fr = &box;
    const StoryScope scope(d, st);   // s109
    std::size_t i = 0;
    while (i < ft->lines.size()) {
        if (ft->lines[i].row >= 0) { ++i; continue; }   // s315: a table's row -- drawn by visit_tables
        const int p = ft->lines[i].para;
        const int col = ft->lines[i].col;
        std::size_t j = i + 1;
        // s018: a line set on its own (w > 0) is laid out alone, as the flow set it.
        if (ft->lines[i].w <= 0)
            while (j < ft->lines.size() && ft->lines[j].para == p && ft->lines[j].col == col && ft->lines[j].band == ft->lines[i].band &&
                   ft->lines[j].w <= 0) ++j;
        if (p >= static_cast<int>(st->paras.size())) break;
        const auto& text = st->paras[static_cast<std::size_t>(p)].text;
        const auto style = style_of(d, st->paras[static_cast<std::size_t>(p)]);
        const int from = std::min(ft->lines[i].start, static_cast<int>(text.size()));
        const bool solo = ft->lines[i].w > 0;
        const bool continues = !solo && ft->lines[j - 1].end < static_cast<int>(text.size());
        const Indents ind = indents_of(d, style, *st, p);   // s026: as the flow set it
        const Geo g = geo_of(ind, line_width_of(*fr, ft->lines[i]), from == 0);   // s166: a spanning paragraph's own width
        // s029: a drop cap's line: its characters alone, at its size (the
        // lines beside it start past them: no first indent).
        const double cap = ft->lines[i].cap;
        core::Style cs = style;
        if (cap > 0) { cs.size = cap; cs.leading = 0; cs.tabs.clear(); }
        // s038: a hyphenated line: its words to the break, then the hyphen
        // (justified: it is not the paragraph's last line).
        const std::string hy = ft->lines[i].hyphen ? text.substr(static_cast<std::size_t>(from),
                                                                 static_cast<std::size_t>(ft->lines[i].end - from)) + "-"
                                                   : std::string{};
        auto lay = cap > 0 ? make_layout(cs, text.c_str() + from, ft->lines[i].end - from, 1e6, false)
                 : !hy.empty() ? make_layout(style, hy.c_str(), static_cast<int>(hy.size()), ft->lines[i].w, true,
                                             from == 0 ? std::max(0.0, ind.first) : 0)
                           : make_layout(style, text.c_str() + from, static_cast<int>(text.size()) - from,
                                         solo ? ft->lines[i].w : g.width, continues,
                                         solo ? (from == 0 ? std::max(0.0, ind.first) : 0) : g.indent);
        int first_num = -1;   // s111: the number this frame gave the first mark here (as the flow set its room)
        if (const auto mi = text.find(core::kMarkNote, static_cast<std::size_t>(from)); mi != std::string::npos) {
            const int mk = core::notes_in(text, 0, mi);
            for (const auto& np : ft->notes)
                if (np.para == p && np.k == mk) { first_num = np.number; break; }
        }
        const NoteFirst nf(first_num);
        apply_runs(lay.get(), d, st->paras[static_cast<std::size_t>(p)], from);
        PangoLayoutIter* it = pango_layout_get_iter(lay.get());
        for (std::size_t k = i; k < j; ++k) {
            PangoRectangle logical;
            pango_layout_iter_get_line_extents(it, nullptr, &logical);
            const double x = logical.x / static_cast<double>(PANGO_SCALE);
            const auto& ln = ft->lines[k];
            PangoLayoutLine* pll = pango_layout_iter_get_line_readonly(it);
            const LineBox box = line_box(pll);   // s260: its rise left out
            const double h = box.h;
            // s045: a list paragraph's first line carries its marker, hung left of
            // the text (not past the column's edge).
            std::string mk;
            double mx = 0;
            if (ln.start == 0 && ln.cap <= 0 && style.list.type != core::ListType::None) {
                mk = core::doc::list_marker(d, *st, p);
                mx = std::max(ln.x - std::max(0.0, style.list.hang), ln.x - std::max(0.0, ind.left));
            }
            f(Placed{&ln, lay.get(), pll, from, ln.x + x, ln.cap > 0 ? ln.base : ln.y + (ln.h - h) / 2 + box.asc,
                     leader_gaps(lay.get(), pll, style, ln.x), &style, mk, mx});
            if (!pango_layout_iter_next_line(it)) break;
        }
        pango_layout_iter_free(it);
        i = j;
    }
}

// s109: a placed line's footnote numbers -- each where its mark is, raised.
template <class F>
void each_ref(const core::Doc& d, const core::Story& st, const FrameText* ft, const Placed& pl, F&& f) {
    const Line& ln = *pl.line;
    if (ln.cap > 0 || ln.para < 0 || ln.para >= static_cast<int>(st.paras.size())) return;
    const auto& t = st.paras[static_cast<std::size_t>(ln.para)].text;
    const PangoFontDescription* fd = pango_layout_get_font_description(pl.lay);
    const double size = fd ? pango_font_description_get_size(fd) / static_cast<double>(PANGO_SCALE) : 11;
    for (std::size_t i = t.find(core::kMarkNote, static_cast<std::size_t>(ln.start)); i != std::string::npos &&
         static_cast<int>(i) < ln.end; i = t.find(core::kMarkNote, i + 3)) {
        PangoRectangle r;
        pango_layout_index_to_pos(pl.lay, static_cast<int>(i) - pl.from, &r);
        const int k = core::notes_in(t, 0, i);
        int n = core::note_number(d, st, ln.para, k);
        if (ft)   // s111: as the flow numbered it (by page / section)
            for (const auto& np : ft->notes)
                if (np.para == ln.para && np.k == k) { n = np.number; break; }
        auto rl = ref_layout(fd, core::note_label(n, d.settings().note_style));
        f(rl.get(), ln.x + r.x / static_cast<double>(PANGO_SCALE), pl.base - size * kRefRise);
    }
}

// s109: a frame's notes, line by line: (line, x, baseline, the note).
template <class F>
void each_note_line(const core::Doc& d, const core::Story& st, const FrameText& ft, F&& f) {
    for (const auto& np : ft.notes) {
        if (np.para < 0 || np.para >= static_cast<int>(st.paras.size())) continue;
        auto lay = note_layout(d, st, np.para, np.k, np.number, np.w, np.from, np.to);   // s117: its piece
        PangoLayoutIter* it = pango_layout_get_iter(lay.get());
        do {
            PangoRectangle logical;
            pango_layout_iter_get_line_extents(it, nullptr, &logical);
            const double base = np.y + pango_layout_iter_get_baseline(it) / static_cast<double>(PANGO_SCALE);
            f(pango_layout_iter_get_line_readonly(it), np.x + logical.x / static_cast<double>(PANGO_SCALE), base, np);
        } while (pango_layout_iter_next_line(it));
        pango_layout_iter_free(it);
    }
}

int para_len(const core::Story& s, int p) {
    return p >= 0 && p < static_cast<int>(s.paras.size()) ? static_cast<int>(s.paras[static_cast<std::size_t>(p)].text.size()) : 0;
}

// Is `p` on this line? At a soft wrap the place belongs to the NEXT line
// (where typing there would appear) -- except at the paragraph's very end.
bool on_line(const core::Story& s, const Line& l, core::TextPos p) {
    if (l.para != p.para) return false;
    if (p.byte < l.start) return false;
    if (p.byte < l.end) return true;
    return p.byte == l.end && l.end == para_len(s, l.para);
}

// x of a byte on a placed line, frame coords.
double x_of(const Placed& pl, int byte) {
    PangoRectangle pos;
    pango_layout_index_to_pos(pl.lay, byte - pl.from, &pos);
    return pl.line->x + pos.x / static_cast<double>(PANGO_SCALE);
}

// s061: the right edge of what ends at `byte` on this line -- at a line's
// end, x_of(end) is the NEXT line's first character (back at the left), so
// a selection's middle lines came out as slivers. The trailing edge of the
// character before it instead.
double x_end_of(const Placed& pl, int byte) {
    if (byte <= pl.line->start || byte < pl.line->end) return x_of(pl, byte);
    const char* text = pango_layout_get_text(pl.lay);
    const char* at = text + (byte - pl.from);
    const char* prev = g_utf8_find_prev_char(text, at);
    if (!prev) return x_of(pl, byte);
    PangoRectangle pos;
    pango_layout_index_to_pos(pl.lay, static_cast<int>(prev - text), &pos);
    return pl.line->x + (pos.x + std::max(0, pos.width)) / static_cast<double>(PANGO_SCALE);
}

// The byte nearest x on a placed line.
int byte_at_x(const Placed& pl, double x) {
    int index = 0, trailing = 0;
    pango_layout_line_x_to_index(pl.pl, static_cast<int>(std::lround((x - pl.x) * PANGO_SCALE)), &index, &trailing);
    const char* text = pango_layout_get_text(pl.lay);
    const char* at = text + index;
    for (int t = 0; t < trailing && *at; ++t) at = g_utf8_next_char(at);
    int b = pl.from + static_cast<int>(at - text);
    // Never past the line's own end (a wrapped line's trailing space).
    return std::clamp(b, pl.line->start, pl.line->end);
}

}  // namespace

double line_width_of(const core::Frame& fr, const Line& l) {   // s166
    return l.cw > 0 ? l.cw : core::column_width(fr, l.col);
}

std::vector<RuleMark> column_rules(const core::Frame& f, const FrameText* ft) {
    std::vector<RuleMark> out;
    const int n = core::column_count(f);
    const auto& r = f.col_rule;
    if (f.kind != core::FrameKind::Text || n < 2 || r.weight <= 0) return out;
    const double y0 = std::max(0.0, f.inset.top) + std::max(0.0, r.inset);
    const double y1 = f.h - std::max(0.0, f.inset.bottom) - std::max(0.0, r.inset);
    if (y1 <= y0) return out;
    // s168: the stretches a spanning paragraph takes (its lines, with a
    // rule's inset round them) -- the rules leave them out.
    struct Gap { double a, b; };
    std::vector<Gap> gaps;
    if (ft)
        for (const auto& l : ft->lines) {
            if (l.cw <= 0) continue;
            const double a = l.y - std::max(0.0, r.inset), b = l.y + l.h + std::max(0.0, r.inset);
            if (!gaps.empty() && a <= gaps.back().b + 0.01) gaps.back().b = std::max(gaps.back().b, b);
            else gaps.push_back({a, b});
        }
    for (int c = 1; c < n; ++c) {
        const double x = (core::column_x(f, c - 1) + core::column_width(f, c - 1) + core::column_x(f, c)) / 2;
        double from = y0;
        for (const auto& g : gaps) {
            if (g.b <= from) continue;
            if (g.a > from && g.a < y1) out.push_back({{x - r.weight / 2, from, r.weight, std::min(g.a, y1) - from}, r.color, r.tint});
            from = std::max(from, g.b);
            if (from >= y1) break;
        }
        if (from < y1) out.push_back({{x - r.weight / 2, from, r.weight, y1 - from}, r.color, r.tint});
    }
    return out;
}

const char* break_name(int brk) {   // s098
    switch (brk) {
        case 1: return "Column break";
        case 2: return "Frame break";
        case 3: return "Page break";
        case 4: return "Right-page break";
        case 5: return "Left-page break";   // s252
        default: return "Break";
    }
}

std::vector<HiddenMark> hidden_marks(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                     const std::string& frame, const core::Story* text) {
    std::vector<HiddenMark> out;
    const auto* st = text ? text : d.as<core::Story>(story);
    if (!st) return out;
    const int paras = static_cast<int>(st->paras.size());
    walk_frame(d, story, flow, frame, [&](const Placed& pl) {
        const auto& ln = *pl.line;
        if (ln.para < 0 || ln.para >= paras) return;
        const auto& para = st->paras[static_cast<std::size_t>(ln.para)];
        const auto& t = para.text;
        for (int i = ln.start; i < ln.end && i < static_cast<int>(t.size()); ++i) {
            const char c = t[static_cast<std::size_t>(i)];
            if (static_cast<unsigned char>(c) == 0xC2 && i + 1 < static_cast<int>(t.size()) &&
                static_cast<unsigned char>(t[static_cast<std::size_t>(i + 1)]) == 0xAD) {   // s065
                out.push_back({HiddenMark::Kind::Hyphen, x_of(pl, i), x_of(pl, i), pl.base, ln.h, 0});
                continue;
            }
            if (c != ' ' && c != '\t') continue;
            out.push_back({c == ' ' ? HiddenMark::Kind::Space : HiddenMark::Kind::Tab, x_of(pl, i), x_end_of(pl, i + 1), pl.base, ln.h, 0});
        }
        if (ln.end < static_cast<int>(t.size())) return;   // not the paragraph's last line
        // Its end: the story's end, a break before the next, or a plain paragraph end.
        HiddenMark m{HiddenMark::Kind::Para, x_end_of(pl, static_cast<int>(t.size())), 0, pl.base, ln.h, 0};
        if (ln.para + 1 >= paras) m.kind = HiddenMark::Kind::End;
        else if (const auto b = st->paras[static_cast<std::size_t>(ln.para + 1)].brk; b != core::ParaStart::Anywhere) {
            m.kind = HiddenMark::Kind::Break;
            m.brk = static_cast<int>(b);
            if (const auto* fr = d.as<core::Frame>(frame)) {   // s098: the rule runs to the column's edge
                const int col = core::column_at(*fr, m.x0);
                m.edge = core::column_x(*fr, col) + core::column_width(*fr, col);
            }
        }
        m.x1 = m.x0;
        out.push_back(m);
    }, text);
    return out;
}

std::vector<TextDeco> text_decorations(PangoLayoutLine* line, double x, double baseline) {   // s261
    std::vector<TextDeco> out;
    if (!line) return out;
    constexpr double S = PANGO_SCALE;
    double pen = x;
    for (GSList* l = line->runs; l; l = l->next) {
        auto* gi = static_cast<PangoGlyphItem*>(l->data);
        const double w = pango_glyph_string_get_width(gi->glyphs) / S;
        bool u = false, k = false;
        for (GSList* a = gi->item->analysis.extra_attrs; a; a = a->next) {
            const auto* at = static_cast<PangoAttribute*>(a->data);
            if (at->klass->type == PANGO_ATTR_UNDERLINE) u = reinterpret_cast<const PangoAttrInt*>(at)->value != PANGO_UNDERLINE_NONE;
            if (at->klass->type == PANGO_ATTR_STRIKETHROUGH) k = reinterpret_cast<const PangoAttrInt*>(at)->value != 0;
        }
        if ((u || k) && w > 0) {
            double base = baseline;
#if PANGO_VERSION_CHECK(1, 50, 0)
            base -= gi->y_offset / S;
#endif
            TextDeco t{gi->item->offset, pen, pen + w, u, k};
            PangoFontMetrics* m = pango_font_get_metrics(gi->item->analysis.font, nullptr);
            t.under_t = std::max(0.25, pango_font_metrics_get_underline_thickness(m) / S);
            t.under_y = base - pango_font_metrics_get_underline_position(m) / S;
            t.strike_t = std::max(0.25, pango_font_metrics_get_strikethrough_thickness(m) / S);
            t.strike_y = base - pango_font_metrics_get_strikethrough_position(m) / S;
            pango_font_metrics_unref(m);
            out.push_back(t);
        }
        pen += w;
    }
    return out;
}

// s218: a Pango line's ascent / descent (points, its logical extents).
double line_ascent(PangoLayoutLine* l) {
    PangoRectangle ink, log;
    pango_layout_line_get_extents(l, &ink, &log);
    return -log.y / static_cast<double>(PANGO_SCALE);
}
double line_descent(PangoLayoutLine* l) {
    PangoRectangle ink, log;
    pango_layout_line_get_extents(l, &ink, &log);
    return (log.height + log.y) / static_cast<double>(PANGO_SCALE);
}

PathLine path_line(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame) {   // s218
    PathLine out;
    const auto* f = d.as<core::Frame>(frame);
    if (!f || !f->on_path) return out;
    walk_frame(d, story, flow, frame, [&](const Placed& pl) {
        if (out.ok) return;
        out.ok = true;
        out.base = pl.base;
        out.shift = core::doc::path_shift(*f, line_ascent(pl.pl), line_descent(pl.pl));
    });
    return out;
}

namespace {
// s216: one Pango line set along a path -- each glyph turned to the path at
// its middle, its baseline on it. (dx, dy): from the path's (owner)
// coordinates to the context's; x0: the line's left in the text box.
void show_line_on_path(cairo_t* cr, PangoLayoutLine* line, double x0, const core::doc::PathTrack& tr, double from,
                       double dx, double dy, double shift, const core::Frame& f) {
    double run_x = 0;   // Pango units
    for (GSList* l = line->runs; l; l = l->next) {
        auto* run = static_cast<PangoGlyphItem*>(l->data);
        PangoGlyphString* gs = run->glyphs;
        PangoFont* font = run->item->analysis.font;
        cairo_save(cr);
        for (GSList* a = run->item->analysis.extra_attrs; a; a = a->next) {   // a run's own colour
            const auto* at = static_cast<PangoAttribute*>(a->data);
            if (at->klass->type == PANGO_ATTR_FOREGROUND) {
                const auto& c = reinterpret_cast<const PangoAttrColor*>(at)->color;
                cairo_set_source_rgb(cr, c.red / 65535.0, c.green / 65535.0, c.blue / 65535.0);
            }
        }
        HScaled hsr;   // s364 (K3): a scaled character -- its glyphs, scaled, turned to the path
        const bool scaled = hscaled_item(run->item, hsr);
        for (int i = 0; i < gs->num_glyphs; ++i) {
            const auto& g = gs->glyphs[i];
            const double w = g.geometry.width / static_cast<double>(PANGO_SCALE);
            const double mid = x0 + (run_x + g.geometry.width / 2.0) / PANGO_SCALE;
            run_x += g.geometry.width;
            if (scaled && i == 0) {
                const double s = tr.text_s(from, mid);
                if (s < 0 || s > tr.length()) continue;
                double px, py, ang;
                tr.at(s, px, py, ang);
                cairo_save(cr);
                const auto m = core::doc::path_axes(f, ang, px, py);
                cairo_matrix_t mx;
                cairo_matrix_init(&mx, m.xx, m.yx, m.xy, m.yy, dx + px, dy + py);
                cairo_transform(cr, &mx);
                cairo_translate(cr, -w / 2 + g.geometry.x_offset / static_cast<double>(PANGO_SCALE), shift - run->y_offset / static_cast<double>(PANGO_SCALE));
                cairo_scale(cr, hsr.sx, 1);
                cairo_move_to(cr, 0, 0);
                pango_cairo_show_glyph_string(cr, hsr.font, const_cast<PangoGlyphString*>(hsr.glyphs));
                cairo_restore(cr);
                continue;
            }
            if (g.glyph == PANGO_GLYPH_EMPTY || (g.glyph & PANGO_GLYPH_UNKNOWN_FLAG)) continue;
            const double s = tr.text_s(from, mid);   // s225: corner spacing
            if (s < 0 || s > tr.length()) continue;   // off the path's ends: not set
            double px, py, ang;
            tr.at(s, px, py, ang);
            PangoGlyphString* one = pango_glyph_string_new();
            pango_glyph_string_set_size(one, 1);
            one->glyphs[0] = g;
            one->glyphs[0].geometry.x_offset = 0;
            one->log_clusters[0] = 0;
            cairo_save(cr);
            {   // s223: the effect's axes (Rainbow: turned with the path)
                const auto m = core::doc::path_axes(f, ang, px, py);
                cairo_matrix_t mx;
                cairo_matrix_init(&mx, m.xx, m.yx, m.xy, m.yy, dx + px, dy + py);
                cairo_transform(cr, &mx);
            }
            // s218: below the path by the alignment; s296: a raised run (baseline shift, a superscript) off it by its rise
            cairo_move_to(cr, -w / 2 + g.geometry.x_offset / static_cast<double>(PANGO_SCALE), shift - run->y_offset / static_cast<double>(PANGO_SCALE));
            pango_cairo_show_glyph_string(cr, font, one);
            cairo_restore(cr);
            pango_glyph_string_free(one);
        }
        cairo_restore(cr);
    }
}
}  // namespace

void draw_frame_text(cairo_t* cr, const core::Doc& d, const std::string& story, const StoryFlow& flow,
                     const std::string& frame, double ox, double oy, double ink, const core::Story* text) {
    cairo_save(cr);
    // s216: text on a path -- its first line along it, glyph by glyph.
    if (const auto* pf = d.as<core::Frame>(frame); pf && pf->on_path && pf->kind == core::FrameKind::Text) {
        const auto tr = core::doc::path_track(*pf);
        const auto* st = text ? text : d.as<core::Story>(story);
        double first = -1;
        walk_frame(d, story, flow, frame, [&](const Placed& pl) {
            if (first < 0) first = pl.base;
            if (pl.base > first + 0.01) return;   // one line: the rest is overset
            const core::Swatch* sw = nullptr;
            double tint = 1;
            if (st && pl.line->para < static_cast<int>(st->paras.size()))
                if (const auto* ps = d.as<core::Style>(st->paras[static_cast<std::size_t>(pl.line->para)].style)) {
                    sw = d.as<core::Swatch>(ps->color);
                    tint = ps->color_tint;
                }
            if (sw) {
                const auto c = core::tint_rgb(core::doc::screen_rgb(*sw), tint);
                cairo_set_source_rgb(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0);
            } else {
                cairo_set_source_rgb(cr, ink, ink, ink > 0 ? ink + 0.02 : 0);
            }
            show_line_on_path(cr, pl.pl, pl.x, tr, std::max(0.0, pf->path_from), ox - pf->x, oy - pf->y,
                              core::doc::path_shift(*pf, line_ascent(pl.pl), line_descent(pl.pl)), *pf);
        }, text);
        cairo_restore(cr);
        return;
    }
    const auto* st = text ? text : d.as<core::Story>(story);
    // s044: paragraph rules, under the words; s055: column rules with them.
    auto marks = paragraph_rules(d, story, flow, frame, text);
    if (const auto* fr = d.as<core::Frame>(frame))
        for (auto& m : column_rules(*fr, frame_text(flow, frame))) marks.push_back(std::move(m));   // s168: not through a spanning paragraph
    for (const auto& m : marks) {
        if (const auto* sw = d.as<core::Swatch>(m.color)) {
            const auto c = core::tint_rgb(core::doc::screen_rgb(*sw), m.tint);
            cairo_set_source_rgb(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0);
        } else {
            const double g = 1 - m.tint * (1 - ink);
            cairo_set_source_rgb(cr, g, g, g);
        }
        cairo_rectangle(cr, ox + m.r.x, oy + m.r.y, m.r.w, m.r.h);
        cairo_fill(cr);
    }
    walk_frame(d, story, flow, frame, [&](const Placed& pl) {
        // The paragraph style's colour (s015), else the ink.
        const core::Swatch* sw = nullptr;
        double tint = 1;
        if (st && pl.line->para < static_cast<int>(st->paras.size()))
            if (const auto* ps = d.as<core::Style>(st->paras[static_cast<std::size_t>(pl.line->para)].style)) {
                sw = d.as<core::Swatch>(ps->color);
                tint = ps->color_tint;
            }
        if (sw) {
            const auto c = core::tint_rgb(core::doc::screen_rgb(*sw), tint);   // s021
            cairo_set_source_rgb(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0);
        }
        else if (tint < 1) cairo_set_source_rgb(cr, 1 - tint * (1 - ink), 1 - tint * (1 - ink), 1 - tint * (1 - ink));   // black, tinted: grey
        else cairo_set_source_rgb(cr, ink, ink, ink > 0 ? ink + 0.02 : 0);
        cairo_move_to(cr, ox + pl.x, oy + pl.base);
        pango_cairo_show_layout_line(cr, pl.pl);
        for (const auto& g : pl.leaders)   // s026: dots to the tab stop
            leader_lines(*pl.style, g, [&](PangoLayoutLine* l, double x) {
                cairo_move_to(cr, ox + x, oy + pl.base);
                pango_cairo_show_layout_line(cr, l);
            });
        if (!pl.marker.empty()) {   // s045: the bullet / number, in the paragraph's colour
            auto ml = marker_layout(d, *pl.style, pl.marker);
            cairo_move_to(cr, ox + pl.marker_x, oy + pl.base);
            pango_cairo_show_layout_line(cr, pango_layout_get_line_readonly(ml.get(), 0));
        }
        if (st)   // s109: footnote numbers at their marks
            each_ref(d, *st, frame_text(flow, frame), pl, [&](PangoLayout* rl, double x, double base) {
                cairo_move_to(cr, ox + x, oy + base);
                pango_cairo_show_layout_line(cr, pango_layout_get_line_readonly(rl, 0));
            });
    }, text);
    // s315: the tables' rows -- fills, words, the grid
    visit_tables(d, story, flow, frame, [&](const TablePiece& tp) {
        const core::Swatch* sw = d.as<core::Swatch>(tp.color);
        if (sw) {
            const auto c = core::tint_rgb(core::doc::screen_rgb(*sw), tp.tint);
            cairo_set_source_rgb(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0);
        } else {
            const double g = tp.tint < 1 ? 1 - tp.tint * (1 - ink) : ink;
            cairo_set_source_rgb(cr, g, g, g);
        }
        if (tp.kind == TablePiece::Text) {
            cairo_move_to(cr, ox + tp.x, oy + tp.baseline);
            pango_cairo_show_layout_line(cr, tp.line);
        } else {
            cairo_rectangle(cr, ox + tp.r.x, oy + tp.r.y, tp.r.w, tp.r.h);
            cairo_fill(cr);
        }
    }, text);
    // s109: the footnotes at the columns' feet, in the ink.
    if (const FrameText* ft = frame_text(flow, frame); st && ft && !ft->notes.empty()) {
        cairo_set_source_rgb(cr, ink, ink, ink > 0 ? ink + 0.02 : 0);
        each_note_line(d, *st, *ft, [&](PangoLayoutLine* l, double x, double base, const NotePlace&) {
            cairo_move_to(cr, ox + x, oy + base);
            pango_cairo_show_layout_line(cr, l);
        });
    }
    cairo_restore(cr);
}

std::vector<RuleMark> paragraph_rules(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                      const std::string& frame, const core::Story* text) {
    std::vector<RuleMark> out;
    const auto* st = text ? text : d.as<core::Story>(story);
    const auto* fr = d.as<core::Frame>(frame);
    if (!st || !fr) return out;
    int after_cap = -1;   // a drop cap's paragraph: its first line is the one after the cap's
    walk_frame(d, story, flow, frame, [&](const Placed& pl) {
        const auto& ln = *pl.line;
        if (ln.para >= static_cast<int>(st->paras.size())) return;
        const auto& para = st->paras[static_cast<std::size_t>(ln.para)];
        const auto style = style_of(d, para);
        if (ln.cap > 0) { after_cap = ln.para; return; }
        const bool first = (ln.start == 0) || after_cap == ln.para;
        after_cap = -1;
        const bool last = ln.end >= static_cast<int>(para.text.size());
        struct Span { double x0, x1; };   // (not std::pair: GCC's psabi note)
        const auto span = [&](const core::ParaRule& r) {
            if (r.text_width) {
                PangoRectangle e;
                pango_layout_line_get_extents(pl.pl, nullptr, &e);
                return Span{pl.x, pl.x + std::max(1.0, e.width / static_cast<double>(PANGO_SCALE))};
            }
            const Indents ind = indents_of(d, style, *st, ln.para);
            const double cx = ln.cw > 0 ? ln.x : core::column_x(*fr, ln.col), cw = line_width_of(*fr, ln);   // s166
            return Span{cx + std::max(0.0, ind.left), cx + cw - std::max(0.0, ind.right)};
        };
        if (first && style.rule_above.weight > 0) {
            const auto [x0, x1] = span(style.rule_above);
            const double b = pl.base - style.rule_above.offset;
            out.push_back({{x0, b - style.rule_above.weight, x1 - x0, style.rule_above.weight}, style.rule_above.color, style.rule_above.tint});
        }
        if (last && style.rule_below.weight > 0) {
            const auto [x0, x1] = span(style.rule_below);
            const double t = pl.base + style.rule_below.offset;
            out.push_back({{x0, t, x1 - x0, style.rule_below.weight}, style.rule_below.color, style.rule_below.tint});
        }
    }, text);
    // s109: a short rule above each column's footnotes.
    if (const FrameText* ft = frame_text(flow, frame); st && ft) {
        std::map<int, const NotePlace*> first;
        for (const auto& np : ft->notes)
            if (!np.end && (!first.count(np.col) || np.y < first[np.col]->y)) first[np.col] = &np;   // s120: not over endnotes
        for (const auto& [col, np] : first) {
            if (np->para < 0 || np->para >= static_cast<int>(st->paras.size())) continue;
            const double gap = note_gap(d, *st, np->para);
            // s117: a note run on from before: the rule across the column.
            // s118: else the document's length (none at 0); its weight.
            const auto& ds = d.settings();
            const double len = np->cont ? np->w : np->w * std::clamp(ds.note_rule, 0, 100) / 100.0;
            const double rw = std::clamp(ds.note_rule_w, 0.1, 6.0);
            if (len > 0) out.push_back({{np->x, np->y - gap / 2 - rw / 2, len, rw}, std::string{}, 1});
        }
    }
    return out;
}

void visit_lines(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                 const std::function<void(const LineVisit&)>& f, const core::Story* text) {
    const auto* st = text ? text : d.as<core::Story>(story);
    walk_frame(d, story, flow, frame, [&](const Placed& pl) {
        f(LineVisit{pl.pl, pl.x, pl.base, pl.line->para, pl.from});
        for (const auto& g : pl.leaders)   // s026: each leader as a line of its own (from = -1)
            leader_lines(*pl.style, g, [&](PangoLayoutLine* l, double x) {
                f(LineVisit{l, x, pl.base, pl.line->para, -1});
            });
        if (!pl.marker.empty()) {   // s045: a list's marker (from = -2)
            auto ml = marker_layout(d, *pl.style, pl.marker);
            f(LineVisit{pango_layout_get_line_readonly(ml.get(), 0), pl.marker_x, pl.base, pl.line->para, -2});
        }
        if (st)   // s109: a footnote's number at its mark (from = -3)
            each_ref(d, *st, frame_text(flow, frame), pl, [&](PangoLayout* rl, double x, double base) {
                f(LineVisit{pango_layout_get_line_readonly(rl, 0), x, base, pl.line->para, -3});
            });
    }, text);
    // s109: the footnotes' lines (from = -4).
    if (const FrameText* ft = frame_text(flow, frame); st && ft)
        each_note_line(d, *st, *ft, [&](PangoLayoutLine* l, double x, double base, const NotePlace& np) {
            f(LineVisit{l, x, base, np.para, -4});
        });
}

// s315: a frame's table rows as pieces to draw -- fills, words, grid lines.
void visit_tables(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                  const std::function<void(const TablePiece&)>& f, const core::Story* text) {
    const auto* st = text ? text : d.as<core::Story>(story);
    const FrameText* ft = frame_text(flow, frame);
    if (!st || !ft) return;
    const StoryScope scope(d, st);
    std::map<int, TableGeo> geos;
    for (const auto& ln : ft->lines) {
        if (ln.row < 0 || ln.para >= static_cast<int>(st->paras.size())) continue;
        const auto& tp = st->paras[static_cast<std::size_t>(ln.para)];
        if (tp.tables.empty()) continue;
        const auto& t = tp.tables.front();
        auto gi = geos.find(ln.para);
        if (gi == geos.end()) gi = geos.emplace(ln.para, table_geo(d, tp, ln.w)).first;
        const auto& g = gi->second;
        if (ln.row >= static_cast<int>(t.rows.size())) continue;
        const int r = ln.row;
        const auto& row = t.rows[static_cast<std::size_t>(r)];
        const int n = static_cast<int>(g.col_w.size());
        const int R = static_cast<int>(t.rows.size());
        const double in = std::max(0.0, t.inset);
        const auto own = [&](int rr, int cc) { return core::doc::owner_of(t, rr, cc); };
        const auto span_w = [&](int c, int sc) {
            double w = 0;
            for (int k = c; k < std::min(n, c + sc); ++k) w += g.col_w[static_cast<std::size_t>(k)];
            return w;
        };
        const auto span_h = [&](int sr) {
            double h = 0;
            for (int k = r; k < std::min(R, r + sr); ++k) h += g.row_h[static_cast<std::size_t>(k)];
            return h;
        };
        // fills
        for (int c = 0; c < n && c < static_cast<int>(row.cells.size()); ++c) {
            if (own(r, c) != std::pair<int, int>{r, c}) continue;   // s319: covered by a merge
            const auto& cell = row.cells[static_cast<std::size_t>(c)];
            double tint = 1;
            const std::string fill = core::doc::table_cell_fill(t, r, c, &tint);   // s325: its own, the header's, the bands'
            if (fill.empty() || !d.as<core::Swatch>(fill)) continue;
            TablePiece p;
            p.kind = TablePiece::Fill;
            p.r = {ln.x + g.col_x[static_cast<std::size_t>(c)], ln.y, span_w(c, cell.span_cols), span_h(cell.span_rows)};
            p.color = fill;
            p.tint = tint;
            p.row = r;
            p.col = c;
            f(p);
        }
        // words
        for (int c = 0; c < n && c < static_cast<int>(row.cells.size()); ++c) {
            if (own(r, c) != std::pair<int, int>{r, c}) continue;
            const auto& cell = row.cells[static_cast<std::size_t>(c)];
            const double cw = span_w(c, cell.span_cols);
            const auto lines = cell_lines(d, t, tp, cell, cw - 2 * in);
            const double room = span_h(cell.span_rows) - 2 * in;
            const double drop = std::max(0.0, room - cell_height(lines)) * std::clamp(cell.valign, 0, 2) / 2.0;   // s321
            for (const auto& cl : lines) {
                if (cl.para->text.empty()) continue;
                const LineBox box = line_box(cl.line);
                const auto st2 = cell_style(d, t, tp, *cl.para);
                // the line's own place in its layout (its alignment)
                PangoLayoutIter* it = pango_layout_get_iter(cl.lay.get());
                double lx = 0;
                do {
                    if (pango_layout_iter_get_line_readonly(it) == cl.line) {
                        PangoRectangle le;
                        pango_layout_iter_get_line_extents(it, nullptr, &le);
                        lx = le.x / static_cast<double>(PANGO_SCALE);
                        break;
                    }
                } while (pango_layout_iter_next_line(it));
                pango_layout_iter_free(it);
                TablePiece p;
                p.kind = TablePiece::Text;
                p.line = cl.line;
                p.x = ln.x + g.col_x[static_cast<std::size_t>(c)] + in + lx;
                p.baseline = ln.y + in + drop + cl.top + (cl.h - box.h) / 2 + box.asc;
                p.para = cl.para;
                p.color = st2.color;
                p.tint = st2.color_tint;
                p.row = r;
                p.col = c;
                p.para_index = cl.pi;
                f(p);
            }
        }
        // the grid: each column edge, the row's top and bottom -- not inside a merge;
        // s334: each edge the line its two cells call for (their own borders, else the grid's)
        {
            const auto rule = [&](core::Rect rr, const core::doc::EdgeLook& e) {
                TablePiece p;
                p.kind = TablePiece::Rule;
                p.r = rr;
                p.color = e.color;
                p.tint = e.tint;
                p.row = r;
                f(p);
            };
            const std::pair<int, int> none{-1, -1};
            for (int c = 0; c <= n; ++c) {
                if (c > 0 && c < n && own(r, c - 1) == own(r, c)) continue;   // s319: inside a merge across
                const auto e = core::doc::table_edge_look(t, c > 0 ? own(r, c - 1) : none, core::kRight, c < n ? own(r, c) : none, core::kLeft);
                if (e.w <= 0) continue;
                const double x = ln.x + (c < n ? g.col_x[static_cast<std::size_t>(c)] : g.width);
                rule({x - e.w / 2, ln.y - e.w / 2, e.w, ln.h + e.w}, e);
            }
            for (int c = 0; c < n; ++c) {
                const double x0 = ln.x + g.col_x[static_cast<std::size_t>(c)], w = g.col_w[static_cast<std::size_t>(c)];
                if (!(r > 0 && own(r - 1, c) == own(r, c))) {
                    const auto e = core::doc::table_edge_look(t, own(r, c), core::kTop, r > 0 ? own(r - 1, c) : none, core::kBottom);
                    if (e.w > 0) rule({x0 - e.w / 2, ln.y - e.w / 2, w + e.w, e.w}, e);
                }
                if (!(r + 1 < R && own(r + 1, c) == own(r, c))) {
                    const auto e = core::doc::table_edge_look(t, own(r, c), core::kBottom, r + 1 < R ? own(r + 1, c) : none, core::kTop);
                    if (e.w > 0) rule({x0 - e.w / 2, ln.y + ln.h - e.w / 2, w + e.w, e.w}, e);
                }
            }
        }
    }
}

RowEdge table_row_edge(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame, double x, double y,
                       double tol) {   // s331
    RowEdge e;
    const auto* st = d.as<core::Story>(story);
    const FrameText* ft = frame_text(flow, frame);
    if (!st || !ft) return e;
    for (const auto& ln : ft->lines) {
        if (ln.row < 0 || ln.para >= static_cast<int>(st->paras.size())) continue;
        if (x < ln.x - tol || x > ln.x + ln.w + tol) continue;
        if (std::abs(y - (ln.y + ln.h)) > tol) continue;
        e.para = ln.para;
        e.row = ln.row;
        e.height = ln.h;
        e.top = ln.y;
        return e;
    }
    return e;
}

TableHit table_hit(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame, double x, double y,
                   double tol) {   // s320
    TableHit h;
    const auto* st = d.as<core::Story>(story);
    const FrameText* ft = frame_text(flow, frame);
    if (!st || !ft) return h;
    for (const auto& ln : ft->lines) {
        if (ln.row < 0 || ln.para >= static_cast<int>(st->paras.size())) continue;
        if (y < ln.y || y > ln.y + ln.h || x < ln.x - tol || x > ln.x + ln.w + tol) continue;
        const auto& tp = st->paras[static_cast<std::size_t>(ln.para)];
        if (tp.tables.empty()) continue;
        const auto& t = tp.tables.front();
        const TableGeo g = table_geo(d, tp, ln.w);
        const int n = static_cast<int>(g.col_w.size());
        h.para = ln.para;
        int c = n - 1;
        for (int k = 0; k < n; ++k)
            if (x < ln.x + g.col_x[static_cast<std::size_t>(k)] + g.col_w[static_cast<std::size_t>(k)]) { c = k; break; }
        for (int k = 1; k <= n; ++k) {   // an edge near
            const double ex = ln.x + (k < n ? g.col_x[static_cast<std::size_t>(k)] : g.width);
            if (std::abs(x - ex) <= tol) { h.edge = k; break; }
        }
        const auto o = core::doc::owner_of(t, ln.row, std::clamp(c, 0, n - 1));
        h.row = o.first;
        h.col = o.second;
        double w = 0;
        if (h.row >= 0) {
            const auto& cell = t.rows[static_cast<std::size_t>(h.row)].cells[static_cast<std::size_t>(h.col)];
            for (int k = h.col; k < std::min(n, h.col + cell.span_cols); ++k) w += g.col_w[static_cast<std::size_t>(k)];
            h.cell = {ln.x + g.col_x[static_cast<std::size_t>(h.col)], ln.y, w, ln.h};
        }
        return h;
    }
    return h;
}

// ── s329: a cell's words -- the caret, hits, line moves, a selection ─────────
namespace {
// Where a cell's words are set in a frame: their origin (the inset in, the
// valign's drop down) and their lines, as visit_tables draws them.
struct CellBox {
    bool ok = false;
    double x0 = 0, y0 = 0;
    std::vector<CellLine> lines;
    std::vector<int> first;   // [para]: its first line's index in `lines`
};
CellBox cell_box(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame, const CellRef& cr) {
    CellBox b;
    const auto* st = d.as<core::Story>(story);
    if (!st || cr.para < 0 || cr.para >= static_cast<int>(st->paras.size())) return b;
    const auto& tp = st->paras[static_cast<std::size_t>(cr.para)];
    if (tp.tables.empty()) return b;
    const auto& t = tp.tables.front();
    if (core::doc::owner_of(t, cr.row, cr.col) != std::pair<int, int>{cr.row, cr.col}) return b;
    const std::string fid = frame.empty() ? cell_frame(flow, cr) : frame;
    const FrameText* ft = frame_text(flow, fid);
    if (!ft) return b;
    const StoryScope scope(d, st);
    for (const auto& ln : ft->lines) {
        if (ln.para != cr.para || ln.row != cr.row) continue;
        const TableGeo g = table_geo(d, tp, ln.w);
        const int n = static_cast<int>(g.col_w.size()), R = static_cast<int>(t.rows.size());
        if (cr.col >= n) return b;
        const auto& cell = t.rows[static_cast<std::size_t>(cr.row)].cells[static_cast<std::size_t>(cr.col)];
        double cw = 0, ch = 0;
        for (int k = cr.col; k < std::min(n, cr.col + cell.span_cols); ++k) cw += g.col_w[static_cast<std::size_t>(k)];
        for (int k = cr.row; k < std::min(R, cr.row + cell.span_rows); ++k) ch += g.row_h[static_cast<std::size_t>(k)];
        const double in = std::max(0.0, t.inset);
        b.lines = cell_lines(d, t, tp, cell, cw - 2 * in);
        const double drop = std::max(0.0, ch - 2 * in - cell_height(b.lines)) * std::clamp(cell.valign, 0, 2) / 2.0;
        b.x0 = ln.x + g.col_x[static_cast<std::size_t>(cr.col)] + in;
        b.y0 = ln.y + in + drop;
        for (int i = 0; i < static_cast<int>(b.lines.size()); ++i)
            if (b.lines[static_cast<std::size_t>(i)].pi >= static_cast<int>(b.first.size())) b.first.push_back(i);
        b.ok = !b.lines.empty();
        return b;
    }
    return b;
}
core::TextPos clamp_in(const CellBox& b, core::TextPos p) {
    const int np = static_cast<int>(b.first.size());
    p.para = std::clamp(p.para, 0, std::max(0, np - 1));
    const auto& cl = b.lines[static_cast<std::size_t>(b.first[static_cast<std::size_t>(p.para)])];
    p.byte = std::clamp(p.byte, 0, static_cast<int>(cl.para->text.size()));
    return p;
}
// the line (index into b.lines) the place is on
int line_of(const CellBox& b, core::TextPos p) {
    const auto& c0 = b.lines[static_cast<std::size_t>(b.first[static_cast<std::size_t>(p.para)])];
    int line_no = 0, xpos = 0;
    pango_layout_index_to_line_x(c0.lay.get(), p.byte, 0, &line_no, &xpos);
    const int i = b.first[static_cast<std::size_t>(p.para)] + std::max(0, line_no);
    const int last = p.para + 1 < static_cast<int>(b.first.size()) ? b.first[static_cast<std::size_t>(p.para) + 1] - 1 : static_cast<int>(b.lines.size()) - 1;
    return std::min(i, last);
}
double x_at(const CellBox& b, const CellLine& cl, int byte) {
    PangoRectangle r;
    pango_layout_index_to_pos(cl.lay.get(), byte, &r);
    return b.x0 + r.x / static_cast<double>(PANGO_SCALE);
}
double line_left(const CellLine& cl) {
    PangoLayoutIter* it = pango_layout_get_iter(cl.lay.get());
    double lx = 0;
    do {
        if (pango_layout_iter_get_line_readonly(it) == cl.line) {
            PangoRectangle le;
            pango_layout_iter_get_line_extents(it, nullptr, &le);
            lx = le.x / static_cast<double>(PANGO_SCALE);
            break;
        }
    } while (pango_layout_iter_next_line(it));
    pango_layout_iter_free(it);
    return lx;
}
core::TextPos hit_line(const CellBox& b, int li, double x) {
    const auto& cl = b.lines[static_cast<std::size_t>(li)];
    int idx = 0, trailing = 0;
    pango_layout_line_x_to_index(cl.line, static_cast<int>((x - b.x0 - line_left(cl)) * PANGO_SCALE), &idx, &trailing);
    const std::string& s = cl.para->text;
    for (int k = 0; k < trailing && idx < static_cast<int>(s.size()); ++k) idx = static_cast<int>(g_utf8_next_char(s.c_str() + idx) - s.c_str());
    return {cl.pi, std::clamp(idx, 0, static_cast<int>(s.size()))};
}
}  // namespace

std::string cell_frame(const StoryFlow& flow, const CellRef& c) {
    for (const auto& ft : flow.frames)
        for (const auto& ln : ft.lines)
            if (ln.para == c.para && ln.row == c.row) return ft.frame;
    return {};
}

Caret cell_caret(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                 const CellRef& c, core::TextPos p) {
    Caret out;
    const CellBox b = cell_box(d, story, flow, frame, c);
    if (!b.ok) return out;
    p = clamp_in(b, p);
    const auto& cl = b.lines[static_cast<std::size_t>(line_of(b, p))];
    const LineBox box = line_box(cl.line);
    const double base = b.y0 + cl.top + (cl.h - box.h) / 2 + box.asc;
    out.ok = true;
    out.frame = frame.empty() ? cell_frame(flow, c) : frame;
    out.x = x_at(b, cl, p.byte);
    out.y = base - box.asc;
    out.h = box.h > 0 ? box.h : cl.h;
    return out;
}

core::TextPos cell_hit(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                       const CellRef& c, double x, double y) {
    const CellBox b = cell_box(d, story, flow, frame, c);
    if (!b.ok) return {0, 0};
    int best = 0;
    double bd = 1e18;
    for (int i = 0; i < static_cast<int>(b.lines.size()); ++i) {
        const auto& cl = b.lines[static_cast<std::size_t>(i)];
        const double top = b.y0 + cl.top, bot = top + cl.h;
        const double dd = y < top ? top - y : y > bot ? y - bot : 0;
        if (dd < bd) { bd = dd; best = i; }
    }
    return hit_line(b, best, x);
}

core::TextPos cell_line_move(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                             const CellRef& c, core::TextPos p, int dir, double goal_x) {
    const CellBox b = cell_box(d, story, flow, frame, c);
    if (!b.ok) return {-1, -1};
    const int li = line_of(b, clamp_in(b, p)) + (dir < 0 ? -1 : 1);
    if (li < 0 || li >= static_cast<int>(b.lines.size())) return {-1, -1};
    return hit_line(b, li, goal_x);
}

core::TextPos cell_line_edge(const core::Doc& d, const std::string& story, const StoryFlow& flow, const std::string& frame,
                             const CellRef& c, core::TextPos p, bool end) {
    const CellBox b = cell_box(d, story, flow, frame, c);
    if (!b.ok) return p;
    p = clamp_in(b, p);
    const int li = line_of(b, p);
    const auto& cl = b.lines[static_cast<std::size_t>(li)];
    const int s0 = cl.line->start_index, e0 = s0 + cl.line->length;
    if (!end) return {p.para, s0};
    // a wrapped line's end: before the space it broke at (the next line's start otherwise)
    const bool wrapped = li + 1 < static_cast<int>(b.lines.size()) && b.lines[static_cast<std::size_t>(li) + 1].pi == cl.pi;
    int e = e0;
    if (wrapped && e > s0 && (cl.para->text[static_cast<std::size_t>(e - 1)] == ' ')) --e;
    return {p.para, e};
}

std::vector<core::Rect> cell_selection_rects(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                             const std::string& frame, const CellRef& c, core::TextPos a, core::TextPos bb) {
    std::vector<core::Rect> out;
    const CellBox b = cell_box(d, story, flow, frame, c);
    if (!b.ok) return out;
    a = clamp_in(b, a);
    bb = clamp_in(b, bb);
    if (bb < a) std::swap(a, bb);
    if (a == bb) return out;
    for (const auto& cl : b.lines) {
        if (cl.pi < a.para || cl.pi > bb.para) continue;
        const int s0 = cl.line->start_index, e0 = s0 + cl.line->length;
        const int lo = cl.pi == a.para ? std::max(s0, a.byte) : s0;
        const int hi = cl.pi == bb.para ? std::min(e0, bb.byte) : e0;
        const bool to_end = cl.pi < bb.para && hi == e0;   // a paragraph break selected: a little past the words
        if (hi < lo || (hi == lo && !to_end)) continue;
        const double x0 = x_at(b, cl, lo), x1 = x_at(b, cl, hi) + (to_end ? 3 : 0);
        out.push_back({std::min(x0, x1), b.y0 + cl.top, std::abs(x1 - x0), cl.h});
    }
    return out;
}

// ── s023: markers filled in ─────────────────────────────────────────────────
std::string marker_value(const core::Doc& d, int k, const std::string& page, const std::string& frame) {
    if (!d.as<core::Page>(page)) return {};
    switch (k) {
    case 0: return d.folio(page);
    case 8: return d.settings().title;    // s239: the document's metadata
    case 9: return d.settings().author;
    case 1: {
        const auto* sec = d.as<core::Section>(d.section_of(page));
        return sec ? sec->name : std::string{};
    }
    case 2: case 3: {
        // A page frame: the page of the next / previous frame in its thread.
        // A master's (or none): the next / previous page of the document.
        const auto* f = d.as<core::Frame>(frame);
        if (f && d.as<core::Page>(f->owner) && !f->story.empty()) {
            const auto chain = thread_frames(d, f->story);
            const auto it = std::find(chain.begin(), chain.end(), frame);
            if (it == chain.end()) return {};
            if (k == 2 && it + 1 != chain.end()) return marker_value(d, 0, d.as<core::Frame>(*(it + 1))->owner, {});
            if (k == 3 && it != chain.begin()) return marker_value(d, 0, d.as<core::Frame>(*(it - 1))->owner, {});
            return {};
        }
        const auto pages = d.pages();
        const auto it = std::find(pages.begin(), pages.end(), page);
        if (it == pages.end()) return {};
        if (k == 2 && it + 1 != pages.end()) return d.folio(*(it + 1));
        if (k == 3 && it != pages.begin()) return d.folio(*(it - 1));
        return {};
    }
    }
    return {};
}

// s128: what a cross-reference shows -- where its anchor is set (the target
// story's flow, from `flows` -- one each, made as needed): the page's number,
// its paragraph's words (to the first tab, 60 bytes), or both. "??" when the
// anchor is gone or not set.
namespace {
std::string ref_value_by(const core::Doc& d, const core::XRef& r, const std::function<const StoryFlow&(const std::string&)>& flow_of) {
    const auto at = core::doc::find_anchor(d, r.target);
    if (at.story.empty()) return "??";
    const auto& st = *d.as<core::Story>(at.story);
    const auto& text = st.paras[static_cast<std::size_t>(at.at.para)].text;
    const auto flow = [&]() -> const StoryFlow& { return flow_of(at.story); };
    // s129: the pattern's pieces, each worked out only when asked for.
    const auto words = [&] {
        std::string w;
        for (std::size_t i = 0; i < text.size() && w.size() < 60 && text[i] != '\t';) {
            if (static_cast<unsigned char>(text[i]) == 0xEE && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x80) { i += 3; continue; }
            w += text[i++];
        }
        while (!w.empty() && (static_cast<unsigned char>(w.back()) & 0xC0) == 0x80) w.pop_back();
        while (!w.empty() && w.back() == ' ') w.pop_back();
        return w.empty() ? std::string("??") : w;
    };
    const auto page = [&] {
        for (const auto& ft : flow().frames)
            for (const auto& l : ft.lines)
                if (l.para == at.at.para && at.at.byte >= l.start && at.at.byte <= std::max(l.end, l.start + 1))
                    if (const auto* f = d.as<core::Frame>(ft.frame); f && d.as<core::Page>(f->owner)) return d.folio(f->owner);
        return std::string("??");
    };
    const auto note = [&] {   // the note whose mark follows the anchor
        const auto b = static_cast<std::size_t>(at.at.byte) + 3;
        if (!core::note_at(text, b)) return std::string("??");
        const int k = core::notes_in(text, 0, b);
        int n = laid_note_number(flow(), at.at.para, k);
        if (n <= 0) n = core::note_number(d, st, at.at.para, k);
        return core::note_label(n, d.settings().note_style);
    };
    const auto pat = core::ref_pattern(r);
    std::string out;
    for (const char c : pat) {
        if (c == '#') out += page();
        else if (c == '%') out += words();
        else if (c == '*') out += note();
        else if (c == '^') {   // s141: the source's number; s143: every source's, in order, runs of 3+ joined
            std::vector<int> ns;
            bool gone = false;
            const auto add = [&](const std::string& id) {
                const auto a = core::doc::find_anchor(d, id);
                const int n = a.story.empty() ? 0 : core::source_number(d, *d.as<core::Story>(a.story), a.at.para);
                if (n > 0) ns.push_back(n); else gone = true;
            };
            add(r.target);
            for (const auto& id : r.more) add(id);
            std::sort(ns.begin(), ns.end());
            ns.erase(std::unique(ns.begin(), ns.end()), ns.end());
            std::string t;
            for (std::size_t a = 0; a < ns.size();) {
                std::size_t b = a;
                while (b + 1 < ns.size() && ns[b + 1] == ns[b] + 1) ++b;
                if (!t.empty()) t += ", ";
                if (b - a >= 2) t += std::to_string(ns[a]) + "\u2013" + std::to_string(ns[b]);
                else for (std::size_t q = a; q <= b; ++q) t += (q > a ? ", " : "") + std::to_string(ns[q]);
                a = b + 1;
            }
            if (gone) t += t.empty() ? "??" : ", ??";
            out += t;
        }
        else out += c;
    }
    return out;
}
}  // namespace

std::string ref_value(const core::Doc& d, const core::XRef& r, std::map<std::string, StoryFlow>& flows) {   // s128
    return ref_value_by(d, r, [&](const std::string& story) -> const StoryFlow& {
        auto it = flows.find(story);
        if (it == flows.end()) it = flows.emplace(story, flow_story(d, story)).first;
        return it->second;
    });
}

std::string ref_value(const core::Doc& d, const core::XRef& r, FlowCache& flows) {   // s130
    return ref_value_by(d, r, [&](const std::string& story) -> const StoryFlow& { return flows.get(d, story); });
}

std::vector<SourceRow> source_list(const core::Doc& d, FlowCache& flows) {   // s144
    std::vector<SourceRow> out;
    // Where each anchor is cited: (page index, folio) per citation.
    std::map<std::string, std::vector<std::pair<int, std::string>>> cited;
    for (const auto& sid : d.ids_of<core::Story>()) {
        const auto& st = *d.as<core::Story>(sid);
        if (std::none_of(st.paras.begin(), st.paras.end(), [](const core::Para& p) { return !p.refs.empty(); })) continue;
        const auto& flow = flows.get(d, sid);
        for (int p = 0; p < static_cast<int>(st.paras.size()); ++p) {
            const auto& para = st.paras[static_cast<std::size_t>(p)];
            int k = 0;
            for (auto i = para.text.find(core::kMarkRef); i != std::string::npos && k < static_cast<int>(para.refs.size());
                 i = para.text.find(core::kMarkRef, i + 3), ++k) {
                const auto& r = para.refs[static_cast<std::size_t>(k)];
                if (r.show != core::RefShow::Cite) continue;
                int pi = -1;
                std::string folio;
                const auto c = caret_at(d, sid, flow, {p, static_cast<int>(i)});
                if (const auto* f = c.ok ? d.as<core::Frame>(c.frame) : nullptr; f && d.as<core::Page>(f->owner)) {
                    pi = d.page_index(f->owner);
                    folio = d.folio(f->owner);
                }
                std::vector<std::string> ids{r.target};
                ids.insert(ids.end(), r.more.begin(), r.more.end());
                for (const auto& id : ids) if (!id.empty()) cited[id].push_back({pi, folio});
            }
        }
    }
    for (const auto& sid : d.ids_of<core::Story>()) {
        const auto& st = *d.as<core::Story>(sid);
        for (int p = 0; p < static_cast<int>(st.paras.size()); ++p) {
            const int n = core::source_number(d, st, p);
            if (n == 0) continue;
            const auto& para = st.paras[static_cast<std::size_t>(p)];
            SourceRow row{sid, p, n};
            for (std::size_t i = 0; i < para.text.size();) {
                if (static_cast<unsigned char>(para.text[i]) == 0xEE && i + 2 < para.text.size() &&
                    static_cast<unsigned char>(para.text[i + 1]) == 0x80) { i += 3; continue; }
                row.words += para.text[i] == '\t' ? ' ' : para.text[i];
                ++i;
            }
            std::vector<std::pair<int, std::string>> at;
            for (const auto& id : para.anchors)
                if (const auto it = cited.find(id); !id.empty() && it != cited.end()) at.insert(at.end(), it->second.begin(), it->second.end());
            row.cites = static_cast<int>(at.size());
            std::sort(at.begin(), at.end());
            for (const auto& [pi, folio] : at)
                if (pi >= 0 && std::find(row.pages.begin(), row.pages.end(), folio) == row.pages.end()) row.pages.push_back(folio);
            out.push_back(std::move(row));
        }
    }
    return out;
}

std::vector<XRefRow> xref_list(const core::Doc& d, FlowCache& flows) {   // s133
    std::vector<XRefRow> out;
    // UTF-8: back / on to a character's start.
    const auto lead = [](const std::string& t, std::size_t i) {
        while (i > 0 && i < t.size() && (static_cast<unsigned char>(t[i]) & 0xC0) == 0x80) --i;
        return i;
    };
    for (const auto& sid : d.ids_of<core::Story>()) {
        const auto& st = *d.as<core::Story>(sid);
        if (std::none_of(st.paras.begin(), st.paras.end(), [](const core::Para& p) { return !p.refs.empty(); })) continue;
        const auto& rs = flows.resolved(d, sid, {});
        const auto& flow = flows.get(d, sid);
        for (int p = 0; p < static_cast<int>(st.paras.size()); ++p) {
            const auto& para = st.paras[static_cast<std::size_t>(p)];
            int k = 0;
            for (std::size_t i = para.text.find(core::kMarkRef); i != std::string::npos; i = para.text.find(core::kMarkRef, i + 3), ++k) {
                if (k >= static_cast<int>(para.refs.size())) break;
                const auto& r = para.refs[static_cast<std::size_t>(k)];
                XRefRow row{sid, p, k, static_cast<int>(i)};
                for (const auto& sp : rs.refs) {
                    if (sp.para != p || sp.k != k) continue;
                    const auto& t = rs.text.paras[static_cast<std::size_t>(p)].text;
                    row.shows = t.substr(static_cast<std::size_t>(sp.from), static_cast<std::size_t>(sp.to - sp.from));
                    const auto a = lead(t, sp.from > 40 ? static_cast<std::size_t>(sp.from - 40) : 0);
                    const auto b = lead(t, std::min(t.size(), static_cast<std::size_t>(sp.to) + 16));
                    row.context = (a > 0 ? "\u2026" : "") + t.substr(a, b - a) + (b < t.size() ? "\u2026" : "");
                    std::string clean;   // marks out (a note's number shows as itself on the page, not here)
                    for (std::size_t q = 0; q < row.context.size();) {
                        if (static_cast<unsigned char>(row.context[q]) == 0xEE && q + 2 < row.context.size() &&
                            static_cast<unsigned char>(row.context[q + 1]) == 0x80) { q += 3; continue; }
                        clean += row.context[q] == '\t' ? ' ' : row.context[q];
                        ++q;
                    }
                    row.context = std::move(clean);
                }
                const auto c = caret_at(d, sid, flow, {p, static_cast<int>(i)});
                if (const auto* f = c.ok ? d.as<core::Frame>(c.frame) : nullptr; f && d.as<core::Page>(f->owner)) {
                    row.page = d.folio(f->owner);
                    row.page_id = f->owner;
                }
                row.where = ref_where(d, r, flows, sid);
                row.broken = core::doc::find_anchor(d, r.target).story.empty() || row.shows.find("??") != std::string::npos;
                out.push_back(std::move(row));
            }
        }
    }
    return out;
}

std::string ref_where(const core::Doc& d, const core::XRef& r, FlowCache& flows, const std::string& from_story) {   // s130
    const auto at = core::doc::find_anchor(d, r.target);
    if (at.story.empty()) return "Cross-reference: its place is gone \u2014 it shows question marks";
    const auto& text = d.as<core::Story>(at.story)->paras[static_cast<std::size_t>(at.at.para)].text;
    const bool note = core::note_at(text, static_cast<std::size_t>(at.at.byte) + 3);
    std::string w = ref_value(d, core::XRef{r.target, core::RefShow::Custom, note ? "note *, page #" : "\u201c%\u201d, page #"}, flows);
    if (const auto* st = d.as<core::Story>(at.story); st && at.story != from_story) w += " (" + st->name + ")";
    return "Cross-reference: points at " + w;
}

RunningHeads running_heads(const core::Doc& d, FlowCache& flows) {   // s240
    RunningHeads out;
    const std::array<std::string, 2> styles{core::running_style(d, 0), core::running_style(d, 1)};
    const auto pages = d.pages();
    if (pages.empty() || (styles[0].empty() && styles[1].empty())) return out;
    std::map<std::string, std::size_t> at;
    for (std::size_t i = 0; i < pages.size(); ++i) at[pages[i]] = i;
    struct Hit { double y; std::string words; };
    std::vector<std::array<std::vector<Hit>, 2>> hits(pages.size());
    const auto words_of = [](const std::string& t) {   // its words: markers and notes out, to a tab, 120 bytes
        std::string w;
        for (std::size_t i = 0; i < t.size();) {
            if (core::marker_at(t, i) >= 0 || core::note_at(t, i)) { i += 3; continue; }
            if (t[i] == '\t' || t[i] == '\n') break;
            w += t[i++];
        }
        if (w.size() > 120) { w.resize(120); while (!w.empty() && (static_cast<unsigned char>(w.back()) & 0xC0) == 0x80) w.pop_back(); if (!w.empty()) w.pop_back(); w += "\u2026"; }
        return w;
    };
    for (const auto& sid : d.ids_of<core::Story>()) {
        const auto* st = d.as<core::Story>(sid);
        bool uses = false;
        for (const auto& p : st->paras) uses = uses || p.style == styles[0] || p.style == styles[1];
        if (!uses) continue;
        const auto& fl = flows.get(d, sid);
        for (const auto& ft : fl.frames) {
            const auto* f = d.as<core::Frame>(ft.frame);
            if (!f) continue;
            const auto it = at.find(f->owner);
            if (it == at.end()) continue;   // on a master: not a chapter
            for (const auto& l : ft.lines) {
                if (l.start != 0 || l.para < 0 || l.para >= static_cast<int>(st->paras.size())) continue;
                const auto& p = st->paras[static_cast<std::size_t>(l.para)];
                for (int k = 0; k < 2; ++k)
                    if (!styles[static_cast<std::size_t>(k)].empty() && p.style == styles[static_cast<std::size_t>(k)])
                        hits[it->second][static_cast<std::size_t>(k)].push_back({f->y + l.y, words_of(p.text)});
            }
        }
    }
    std::array<std::string, 2> carry;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        for (auto& h : hits[i]) std::sort(h.begin(), h.end(), [](const Hit& a, const Hit& b) { return a.y < b.y; });
        std::array<std::string, 2> shown = carry;
        if (!hits[i][0].empty()) {   // a chapter starts here: its name; the old subtitle goes
            shown[0] = hits[i][0].front().words;   // the first on the page
            carry[0] = hits[i][0].back().words;    // the last goes on
            shown[1].clear();
            carry[1].clear();
        }
        if (!hits[i][1].empty()) {
            shown[1] = hits[i][1].front().words;
            carry[1] = hits[i][1].back().words;
        }
        out.by_page[pages[i]] = shown;
    }
    return out;
}

Resolved resolve_story(const core::Doc& d, const std::string& story, const std::string& on_page, const RunningHeads* heads,
                       const StoryFlow* plain_in, const Resolved* before) {
    Resolved r;
    const auto* st = d.as<core::Story>(story);
    if (!st || !core::has_markers(*st)) return r;
    r.any = true;
    r.text = *st;
    // Where each marker is set (page frames): from the plain flow -- the
    // caller's (s348), else made at the first marker that asks.
    std::optional<StoryFlow> made;
    const auto plain_flow = [&]() -> const StoryFlow& {
        if (plain_in) return *plain_in;
        if (!made) made = on_page.empty() ? flow_story(d, story) : StoryFlow{};
        return *made;
    };
    std::map<std::string, StoryFlow> targets;   // s128: the stories references point into
    bool targets_set = false;
    const auto frame_of = [&](int para, int byte) -> std::string {
        const StoryFlow& plain = plain_flow();
        for (const auto& ft : plain.frames)
            for (const auto& l : ft.lines)
                if (l.para == para && byte >= l.start && byte < std::max(l.end, l.start + 1)) return ft.frame;
        return {};
    };
    for (int p = 0; p < static_cast<int>(r.text.paras.size()); ++p) {
        auto& para = r.text.paras[static_cast<std::size_t>(p)];
        const std::string src = st->paras[static_cast<std::size_t>(p)].text;   // positions as the plain flow knows them
        std::string out;
        std::vector<std::pair<int, int>> shifts;   // (at byte in src, delta)
        for (std::size_t i = 0; i < src.size();) {
            const int k = core::marker_at(src, i);
            if (k < 0) { out += src[i++]; continue; }
            std::string page = on_page, frame;
            if (page.empty()) {
                frame = frame_of(p, static_cast<int>(i));
                if (const auto* f = d.as<core::Frame>(frame)) page = f->owner;
            }
            std::string v;
            if (k == 5) {   // s128: a cross-reference -- where its anchor is
                const auto& refs = st->paras[static_cast<std::size_t>(p)].refs;
                const int idx = core::marks_in(src, core::kMarkRef, 0, i);
                if (!targets_set && on_page.empty()) { targets.emplace(story, plain_flow()); targets_set = true; }
                v = idx < static_cast<int>(refs.size()) ? ref_value(d, refs[static_cast<std::size_t>(idx)], targets) : std::string("??");
                r.refs.push_back({p, idx, static_cast<int>(out.size()), static_cast<int>(out.size() + v.size())});   // s131
            } else if (k == 6 || k == 7) {   // s134: an index entry -- nothing to see either
                v.clear();   // an anchor: nothing to see
            } else if (k == 10 || k == 11) {   // s240: a running head
                if (heads && d.as<core::Page>(page))
                    if (const auto it = heads->by_page.find(page); it != heads->by_page.end()) v = it->second[static_cast<std::size_t>(k - 10)];
                if (!d.as<core::Page>(page)) v = src.substr(i, 3);
            } else {
                v = d.as<core::Page>(page) ? marker_value(d, k, page, frame) : src.substr(i, 3);
            }
            shifts.emplace_back(static_cast<int>(i), static_cast<int>(v.size()) - 3);
            out += v;
            i += 3;
        }
        if (shifts.empty()) continue;
        // Character styles keep covering the same characters.
        const auto moved = [&](int b) {
            int delta = 0;
            for (const auto& [at, dl] : shifts) if (at < b) delta += dl;
            return b + delta;
        };
        for (auto& run : para.runs) { run.start = moved(run.start); run.end = moved(run.end); }
        std::erase_if(para.runs, [](const core::Run& x) { return x.end <= x.start; });
        para.text = std::move(out);
    }
    if (before && before->any) {   // s348: from the last resolve -- only what changed set again
        const Prev prev{&before->text, &before->flow, 0};
        r.flow = flow_impl(d, story, r.text, nullptr, nullptr, &prev);
    } else {
        r.flow = flow_text(d, story, r.text);
    }
    return r;
}

Caret caret_at(const core::Doc& d, const std::string& story, const StoryFlow& flow, core::TextPos p) {
    Caret c;
    const auto* st = d.as<core::Story>(story);
    if (!st) return c;
    for (const auto& ft : flow.frames) {
        // s101: lay out only the frame that holds the place -- walking every
        // frame before it cost ~0.6 s a call in a 440-page story.
        if (std::none_of(ft.lines.begin(), ft.lines.end(), [&](const Line& l) { return on_line(*st, l, p); })) continue;
        walk_frame(d, story, flow, ft.frame, [&](const Placed& pl) {
            if (c.ok || !on_line(*st, *pl.line, p)) return;
            c = {true, ft.frame, x_of(pl, p.byte), pl.line->y, pl.line->h};
        });
        if (c.ok) break;
    }
    return c;
}

Caret caret_line(const core::Doc& d, const std::string& story, const StoryFlow& flow, core::TextPos p) {   // s105
    Caret c;
    const auto* st = d.as<core::Story>(story);
    if (!st) return c;
    for (const auto& ft : flow.frames)
        for (const auto& l : ft.lines)
            if (on_line(*st, l, p)) return {true, ft.frame, 0, l.y, l.h};
    return c;
}

int laid_note_number(const StoryFlow& flow, int p, int k) {   // s119
    for (const auto& ft : flow.frames)
        for (const auto& n : ft.notes)
            if (n.para == p && n.k == k && !n.cont) return n.number;
    return 0;
}

const NotePlace* note_hit(const StoryFlow& flow, const std::string& frame, double x, double y) {   // s114
    const FrameText* ft = frame_text(flow, frame);
    if (!ft) return nullptr;
    for (const auto& n : ft->notes)
        if (x >= n.x && x <= n.x + n.w && y >= n.y && y <= n.y + n.h) return &n;
    return nullptr;
}

core::TextPos hit_text(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                       const std::string& frame, double x, double y) {
    const FrameText* ft = frame_text(flow, frame);
    if (!ft || ft->lines.empty()) {
        // An empty frame of the story: the end of the text before it, else the start.
        const auto* st = d.as<core::Story>(story);
        if (!st) return {};
        for (auto it = flow.frames.rbegin(); it != flow.frames.rend(); ++it)
            if (!it->lines.empty()) return {it->lines.back().para, it->lines.back().end};
        return {};
    }
    // The column under x (s012: the nearest that holds text), then the line
    // under y in it (above the first: the first; below the last: the last).
    const auto* fr = d.as<core::Frame>(frame);
    int col = fr ? core::column_at(*fr, x) : 0;
    while (col > 0 && std::none_of(ft->lines.begin(), ft->lines.end(), [&](const Line& l) { return l.col == col; })) --col;
    const Line* want = nullptr;
    // s166: in bands (s191: column-first) -- the lines whose column (a
    // spanning paragraph's: all of them; a split one's: its sub-column) holds
    // x, nearest across when none does; among them the line under y.
    int band = 0;
    if (fr && std::any_of(ft->lines.begin(), ft->lines.end(), [](const Line& l) { return l.band > 0; })) {
        struct Span2 { double x0, x1; };   // (no std::pair of doubles by value: GCC's psabi note -- RULES)
        const auto extent = [&](const Line& l) {
            const double x0 = l.cw > 0 ? l.x : core::column_x(*fr, l.col);
            return Span2{x0, x0 + line_width_of(*fr, l)};
        };
        double best = 1e18;
        for (const auto& l : ft->lines) {   // how far x is from the nearest line's column
            const auto [x0, x1] = extent(l);
            best = std::min(best, x < x0 ? x0 - x : x > x1 ? x - x1 : 0.0);
        }
        const Line* top = nullptr;
        for (const auto& l : ft->lines) {
            const auto [x0, x1] = extent(l);
            if ((x < x0 ? x0 - x : x > x1 ? x - x1 : 0.0) > best + 0.01) continue;
            if (y >= l.y && (!want || l.y >= want->y)) want = &l;
            if (!top || l.y < top->y) top = &l;
        }
        if (!want) want = top;
        if (want) { band = want->band; col = want->col; }
    }
    if (!want)
        for (const auto& l : ft->lines)
            if (l.band == band && l.col == col && (!want || y >= l.y)) want = &l;
    if (!want) want = &ft->lines.front();
    // s018: lines side by side (a wrap between them): the rightmost that
    // starts left of x, else the leftmost.
    if (want->w > 0) {
        const double row = want->y;
        const Line* left = nullptr;
        const Line* best = nullptr;
        for (const auto& l : ft->lines) {
            if (l.col != col || l.band != band || l.y != row || l.w <= 0) continue;
            if (!left || l.x < left->x) left = &l;
            if (l.x <= x && (!best || l.x > best->x)) best = &l;
        }
        want = best ? best : left ? left : want;
    }
    core::TextPos out{want->para, want->start};
    walk_frame(d, story, flow, frame, [&](const Placed& pl) {
        if (pl.line == want) out = {want->para, byte_at_x(pl, x)};
    });
    return out;
}

core::TextPos line_move(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                        core::TextPos p, int dir, double goal_x) {
    const auto* st = d.as<core::Story>(story);
    if (!st) return p;
    // Every line of the thread, in order.
    std::vector<std::pair<const FrameText*, const Line*>> all;
    for (const auto& ft : flow.frames) for (const auto& l : ft.lines) all.push_back({&ft, &l});
    int cur = -1;
    for (int i = 0; i < static_cast<int>(all.size()); ++i)
        if (on_line(*st, *all[static_cast<std::size_t>(i)].second, p)) { cur = i; break; }
    if (cur < 0) return p;
    // s018: a ROW is the lines side by side (same frame, column and y); move
    // to the next row, then to the line in it under goal_x.
    const auto same_row = [&](int a, int b) {
        const auto& [fa, la] = all[static_cast<std::size_t>(a)];
        const auto& [fb, lb] = all[static_cast<std::size_t>(b)];
        return fa == fb && la->col == lb->col && la->band == lb->band && la->y == lb->y;   // s191: and band
    };
    int to = cur;
    while (to >= 0 && to < static_cast<int>(all.size()) && same_row(to, cur)) to += dir;
    if (to < 0) return {0, 0};                                                  // above the first line: the start
    if (to >= static_cast<int>(all.size())) return {all.back().second->para, all.back().second->end};   // the end
    {
        int a = to, b = to;
        while (a > 0 && same_row(a - 1, to)) --a;
        while (b + 1 < static_cast<int>(all.size()) && same_row(b + 1, to)) ++b;
        int pick = a;
        for (int k = a; k <= b; ++k)
            if (all[static_cast<std::size_t>(k)].second->x <= goal_x) pick = k;
        to = pick;
    }
    const auto [ft, line] = all[static_cast<std::size_t>(to)];
    core::TextPos out{line->para, line->start};
    walk_frame(d, story, flow, ft->frame, [&](const Placed& pl) {
        if (pl.line == line) out = {line->para, byte_at_x(pl, goal_x)};
    });
    return out;
}

core::TextPos line_edge(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                        core::TextPos p, bool end) {
    const auto* st = d.as<core::Story>(story);
    if (!st) return p;
    for (const auto& ft : flow.frames)
        for (const auto& l : ft.lines)
            if (on_line(*st, l, p)) {
                if (!end) return {l.para, l.start};
                // The end of a wrapped line is before its trailing space.
                int e = l.end;
                const auto& t = st->paras[static_cast<std::size_t>(l.para)].text;
                if (e < static_cast<int>(t.size()))
                    while (e > l.start && t[static_cast<std::size_t>(e - 1)] == ' ') --e;
                return {l.para, e};
            }
    return p;
}

std::vector<core::Rect> selection_rects(const core::Doc& d, const std::string& story, const StoryFlow& flow,
                                        const std::string& frame, core::TextPos a, core::TextPos b, const core::Story* text) {
    std::vector<core::Rect> out;
    if (b < a) std::swap(a, b);
    if (a == b) return out;
    const auto* st = text ? text : d.as<core::Story>(story);
    if (!st) return out;
    walk_frame(d, story, flow, frame, [&](const Placed& pl) {
        const Line& l = *pl.line;
        if (l.para < a.para || l.para > b.para) return;
        const int s = l.para == a.para ? std::max(a.byte, l.start) : l.start;
        const int e = l.para == b.para ? std::min(b.byte, l.end) : l.end;
        const bool para_end_selected = l.end == para_len(*st, l.para) && l.para < b.para;
        if (s > e || (s == e && !para_end_selected)) return;
        if (l.para == a.para && a.byte > l.end) return;
        double x0 = x_of(pl, s), x1 = x_end_of(pl, e);
        if (x1 < x0) std::swap(x0, x1);
        if (para_end_selected) x1 += 4;   // the paragraph break, shown as a sliver
        out.push_back({x0, l.y, x1 - x0, l.h});
    }, text);
    return out;
}

const std::vector<std::string>& font_families() {
    static const std::vector<std::string> list = [] {
        std::vector<std::string> out{"Serif", "Sans", "Monospace"};   // fontconfig's generics first
        PangoFontFamily** fams = nullptr;
        int n = 0;
        pango_font_map_list_families(pango_cairo_font_map_get_default(), &fams, &n);
        std::vector<std::string> named;
        for (int i = 0; i < n; ++i) named.emplace_back(pango_font_family_get_name(fams[i]));
        g_free(fams);
        std::sort(named.begin(), named.end(), [](const std::string& a, const std::string& b) {
            return g_ascii_strcasecmp(a.c_str(), b.c_str()) < 0;
        });
        named.erase(std::unique(named.begin(), named.end()), named.end());
        for (auto& f : named)
            if (std::find(out.begin(), out.end(), f) == out.end()) out.push_back(std::move(f));
        return out;
    }();
    return list;
}

// s348: the key -- copies of the records it reads, and what it works out
// from the rest (wraps, grids, margins), compared as values.
StoryEnv story_env(const core::Doc& d, const std::string& story) {
    StoryEnv k;
    k.known = true;
    const auto& recs = d.records();
    const auto rec = [&](const std::string& id) {
        if (const auto it = recs.find(id); it != recs.end()) k.records.emplace_back(id, it->second);
        else k.records.emplace_back(id, core::Record{});
    };
    std::vector<std::string> owners;
    for (const auto& fid : thread_frames(d, story)) {
        const auto* f = d.as<core::Frame>(fid);
        if (!f) continue;
        rec(fid);
        for (const auto& w : core::wrap_rects(d, fid)) k.numbers.insert(k.numbers.end(), {w.x0, w.y0, w.x1, w.y1, w.jump ? 1.0 : 0.0});
        k.numbers.push_back(-1e300);   // (a frame's end)
        if (std::find(owners.begin(), owners.end(), f->owner) == owners.end()) owners.push_back(f->owner);
    }
    for (const auto& o : owners) {   // (the page / master record itself: only what's worked out from it below)
        const auto g = core::baseline_grid(d, o);
        k.numbers.insert(k.numbers.end(), {g.start, g.step, static_cast<double>(d.side_of(o))});   // its side: a right-hand start (s252)
        bool notes = false;
        for (const auto& other : d.frames_on(o)) {
            if (other != o) rec(other);   // its neighbours (a sidebar's foot)
            if (const auto* of = d.as<core::Frame>(other); of && !notes)
                if (const auto* os = d.as<core::Story>(of->story))
                    for (const auto& p : os->paras) if (!p.notes.empty()) { notes = true; break; }
        }
        if (notes) {   // the margins decide a note's foot
            const auto m = core::margin_rect(d, o);
            k.numbers.insert(k.numbers.end(), {m.x, m.y, m.w, m.h});
        }
        k.numbers.push_back(-1e300);
    }
    return k;
}

// s348 (Scott: "very sluggish with 305 pages" setting margins and headers):
// any change but text used to lay every story out again. Now a change to
// frames, pages, masters, guides, swatches, table / cell styles keeps each
// story whose surroundings (story_env) came out the same; a style's or the
// settings' change (or a record of a kind not listed) still lays all out.
bool FlowCache::check_by_env(const core::Doc& d, const std::vector<core::Doc::Id>& ids) {
    static const std::set<std::string> local{"frame", "page", "master", "guide", "swatch", "story", "cellstyle", "tablestyle", "list"};
    for (const auto& id : ids) {
        const auto dot = id.find('.');
        if (dot == std::string::npos || !local.count(id.substr(0, dot))) return false;   // a style, the settings, a layer ...: all
    }
    std::set<core::Doc::Id> edited;   // stories whose text changed
    for (const auto& id : ids) if (id.rfind("story.", 0) == 0) edited.insert(id);
    for (auto it = m_prev.begin(); it != m_prev.end();)   // a pending re-flow's basis: only among the same surroundings
        if (!it->second.env.known || !(story_env(d, it->first) == it->second.env)) it = m_prev.erase(it); else ++it;
    for (auto it = m_flows.begin(); it != m_flows.end();) {
        const bool same_env = it->second.env.known && story_env(d, it->first) == it->second.env;
        if (!same_env || !d.as<core::Story>(it->first)) {
            if (d.as<core::Story>(it->first)) m_stale[it->first] = std::move(it->second);   // s356: it stands in
            else m_stale.erase(it->first);
            it = m_flows.erase(it);
            continue;
        }
        if (edited.count(it->first)) {   // its own text: re-flowed from this flow (s105)
            if (it->second.flow.provisional && it->second.basis && it->second.basis_text)
                m_prev[it->first] = Entry{*it->second.basis, *it->second.basis_text, nullptr, nullptr, it->second.env};
            else if (!it->second.whole)   // s356: a stand-in is no basis (flowed whole next)
                m_prev[it->first] = std::move(it->second);
            it = m_flows.erase(it);
            continue;
        }
        ++it;
    }
    // s167: a story whose notes sit at a page's foot -- its neighbours there, whole
    for (const auto& id : edited)
        for (const auto& nb : foot_neighbours(d, id)) { m_flows.erase(nb); m_prev.erase(nb); }
    // resolves: kept to re-flow from, for the stories still standing
    for (auto& [key, v] : m_resolved) {
        const auto story = key.substr(0, key.find('|'));
        if (m_flows.count(story) || m_prev.count(story)) m_resolved_prev[key] = std::move(v);
    }
    return true;
}

void FlowCache::check(const core::Doc& d) {
    if (d.revision() == m_rev) return;
    // s105: when only stories' text changed since, the other stories' flows
    // still hold, and an edited one is re-flowed from its last flow.
    std::vector<core::Doc::Id> ids;
    const bool known = m_rev != ~0ull && d.changes_since(m_rev, ids);
    bool text_only = known;
    for (std::size_t i = 0; text_only && i < ids.size(); ++i) text_only = d.as<core::Story>(ids[i]) != nullptr;
    if (!text_only && known && check_by_env(d, ids)) {   // s348
        m_resolved.clear();
        m_heads.reset();
        m_rev = d.revision();
        return;
    }
    if (!text_only) {
        for (auto& [id, e] : m_flows) m_stale[id] = std::move(e);   // s356: each stands in till flowed whole
        m_flows.clear();
        m_prev.clear();
        m_resolved_prev.clear();   // s348
    } else {
        // s167: a story whose notes sit at a page's foot -- the other stories on
        // those pages stop above them: flowed again, whole.
        std::vector<core::Doc::Id> neighbours;
        for (const auto& id : ids)
            for (const auto& nb : foot_neighbours(d, id))
                if (std::find(ids.begin(), ids.end(), nb) == ids.end()) neighbours.push_back(nb);
        for (const auto& nb : neighbours) { m_flows.erase(nb); m_prev.erase(nb); }
        // s348: every resolve kept to re-flow from (its text may change with
        // any story's: references, running heads -- so all of them)
        for (auto& [k, v] : m_resolved) m_resolved_prev[k] = std::move(v);
        for (const auto& id : ids)
            if (auto it = m_flows.find(id); it != m_flows.end()) {
                // (an older prev of it is as good: either is a whole flow of its text.)
                // s106: a provisional flow isn't -- its basis is.
                if (it->second.flow.provisional && it->second.basis && it->second.basis_text)
                    m_prev[id] = Entry{*it->second.basis, *it->second.basis_text, nullptr, nullptr};
                else if (!it->second.whole)   // s356: a stand-in is no basis (flowed whole next)
                    m_prev[id] = std::move(it->second);
                m_flows.erase(it);
            }
    }
    m_resolved.clear();
    m_heads.reset();   // s240
    m_rev = d.revision();
}

const Resolved& FlowCache::resolved(const core::Doc& d, const std::string& story, const std::string& on_page) {
    check(d);
    const std::string key = story + "|" + on_page;
    auto it = m_resolved.find(key);
    if (it == m_resolved.end()) {
        const RunningHeads* heads = nullptr;
        if (const auto* st = d.as<core::Story>(story))   // s240: worked out once a revision, only when a story asks
            for (const auto& p : st->paras)
                if (p.text.find(core::kMarkChapter) != std::string::npos || p.text.find(core::kMarkSubhead) != std::string::npos) {
                    if (!m_heads) m_heads = std::make_shared<RunningHeads>(running_heads(d, *this));
                    heads = m_heads.get();
                    break;
                }
        // s348: the story's own flow from here (kept, re-flowed from edits) -- not made again;
        // and an earlier resolve to re-flow from
        const StoryFlow* plain = on_page.empty() && d.as<core::Story>(story) ? &get(d, story) : nullptr;
        const Resolved* before = nullptr;
        if (auto pv = m_resolved_prev.find(key); pv != m_resolved_prev.end()) before = &pv->second;
        Resolved r = resolve_story(d, story, on_page, heads, plain, before);
        if (before) m_resolved_prev.erase(key);
        it = m_resolved.emplace(key, std::move(r)).first;
    }
    return it->second;
}

void FlowCache::put(const core::Doc& d, const std::string& story, StoryFlow f) {   // s102
    check(d);
    const auto* st = d.as<core::Story>(story);
    m_flows[story] = Entry{std::move(f), st ? *st : core::Story{}, nullptr, nullptr, story_env(d, story)};   // s348: its key
    m_prev.erase(story);
    m_stale.erase(story);
    ++m_gen;   // s358
}

std::vector<FlowCache::Unfinished> FlowCache::unfinished() const {   // s106
    std::vector<Unfinished> out;
    for (const auto& [id, e] : m_flows)
        if (e.flow.provisional && e.basis && e.basis_text) out.push_back({id, *e.basis, *e.basis_text});
        else if (e.flow.provisional && e.whole) out.push_back({id, {}, {}, true});   // s356
    return out;
}

bool FlowCache::any_unfinished() const {
    for (const auto& [id, e] : m_flows)
        if (e.flow.provisional) return true;
    return false;
}

void FlowCache::complete(const core::Doc& d, const std::string& story, std::uint64_t rev, StoryFlow flow,
                         core::Story text) {   // s106
    if (flow.provisional) return;
    if (rev == d.revision() && m_rev == rev) {
        m_flows[story] = Entry{std::move(flow), std::move(text), nullptr, nullptr, story_env(d, story)};   // s348: its key
        m_prev.erase(story);
        m_stale.erase(story);   // s356
        ++m_gen;                // s358: the pictures drawn from the stand-in are stale
        m_resolved.clear();
        m_heads.reset();   // s240
        return;
    }
    // The document moved on: if only text changed since `rev`, the whole
    // flow of `text` is a better basis than the one the next re-flow has.
    std::vector<core::Doc::Id> ids;
    if (!d.changes_since(rev, ids)) return;
    for (const auto& id : ids)
        if (!d.as<core::Story>(id)) return;
    check(d);
    auto basis = std::make_shared<const StoryFlow>(std::move(flow));
    auto btext = std::make_shared<const core::Story>(std::move(text));
    if (auto it = m_flows.find(story); it != m_flows.end()) {
        if (it->second.flow.provisional) {   // re-flow the current text from it now, next get()
            m_prev[story] = Entry{*basis, *btext, nullptr, nullptr};
            m_flows.erase(it);
        }
        return;   // a whole flow already: nothing better to do
    }
    m_prev[story] = Entry{*basis, *btext, nullptr, nullptr};
}

void FlowCache::finish_now(const core::Doc& d) {   // s106
    check(d);
    for (auto& u : unfinished()) {
        const auto* st = d.as<core::Story>(u.story);
        if (!st) continue;
        complete(d, u.story, d.revision(), u.whole ? flow_story(d, u.story) : reflow_story(d, u.story, u.basis_text, u.basis), *st);
    }
}

void flow_all(const core::Doc& d, FlowCache& cache, const std::function<void(int, int)>& tick) {   // s102
    const auto stories = d.ids_of<core::Story>();
    std::vector<std::size_t> sizes;
    int total = 0;
    for (const auto& s : stories) {
        sizes.push_back(thread_frames(d, s).size());
        total += static_cast<int>(sizes.back());
    }
    int before = 0;
    for (std::size_t i = 0; i < stories.size(); ++i) {
        const FlowTick t = [&](int done, int) { if (tick) tick(before + done, total); };
        cache.put(d, stories[i], flow_story(d, stories[i], t));
        before += static_cast<int>(sizes[i]);
    }
}

const StoryFlow& FlowCache::get(const core::Doc& d, const std::string& story) {
    check(d);
    auto it = m_flows.find(story);
    if (it != m_flows.end()) {
        m_how = How::Kept;
        return it->second.flow;
    }
    const auto* st = d.as<core::Story>(story);
    Entry e{{}, st ? *st : core::Story{}};
    if (auto pv = m_prev.find(story); pv != m_prev.end() && st) {
        e.flow = reflow_story(d, story, pv->second.text, pv->second.flow, m_budget);
        e.env = pv->second.env;   // s348: the same surroundings (only its text changed)
        if (e.flow.provisional) {   // s106: keep what the whole is worked out from
            e.basis = std::make_shared<const StoryFlow>(std::move(pv->second.flow));
            e.basis_text = std::make_shared<const core::Story>(std::move(pv->second.text));
        }
        m_prev.erase(pv);
        m_how = How::Reflowed;
    } else if (stand_in(d, story, e)) {   // s356: the whole follows on a worker
        m_how = How::Reflowed;
    } else {
        e.flow = flow_story(d, story);
        m_how = How::Whole;
        m_stale.erase(story);
    }
    if (!e.env.known) e.env = story_env(d, story);   // s348
    return m_flows.emplace(story, std::move(e)).first->second.flow;
}

// s356: a long story's last flow standing in for its whole flow -- its lines
// on the frames the thread still has (a frame's lines are in its own
// coordinates, so they move with it), new frames empty; only when its text
// is as it was (the lines' paragraphs and bytes still point at it).
bool FlowCache::stand_in(const core::Doc& d, const std::string& story, Entry& e) {
    if (m_budget <= 0) return false;
    const auto sv = m_stale.find(story);
    const auto* st = d.as<core::Story>(story);
    if (sv == m_stale.end() || !st) return false;
    if (sv->second.text.paras.size() != st->paras.size()) return false;
    for (std::size_t i = 0; i < st->paras.size(); ++i)
        if (sv->second.text.paras[i].text != st->paras[i].text) return false;
    const auto chain = thread_frames(d, story);
    if (static_cast<int>(chain.size()) <= m_budget) return false;   // short: flowed whole here
    std::map<std::string, const FrameText*> had;
    for (const auto& ft : sv->second.flow.frames) had[ft.frame] = &ft;
    StoryFlow f;
    for (const auto& fid : chain) {
        const auto h = had.find(fid);
        if (h != had.end()) f.frames.push_back(*h->second);
        else { FrameText ft; ft.frame = fid; f.frames.push_back(std::move(ft)); }
    }
    for (const auto& ft : f.frames) f.lines += static_cast<int>(ft.lines.size());
    f.overset = sv->second.flow.overset;
    f.provisional = true;
    f.tail_from = 0;
    e.flow = std::move(f);
    e.whole = true;
    return true;
}

void set_line_slicing(bool on) { slicing() = on; }   // s348

std::vector<std::string> foot_neighbours(const core::Doc& d, const std::string& story) {   // s167
    return foot_neighbours_of(d, story);
}

}  // namespace composix::layout
