#include "core/Doc.hpp"
#include "core/Swatches.hpp"
#include "core/Spell.hpp"

#include <cstring>
#include <map>
#include <tuple>
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <atomic>
#include <mutex>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <filesystem>
#include <set>

namespace composix::core {

// ─────────────────────────────────────────────────────────────────────────────
// The store
// ─────────────────────────────────────────────────────────────────────────────
std::optional<Record> Doc::get(const Id& id) const {
    const auto it = m_recs.find(id);
    if (it == m_recs.end()) return std::nullopt;
    return it->second;
}

namespace {
// s363: a story written over a story leaves the shape as it was.
bool story_over_story(const std::map<Doc::Id, Record>& recs, const Doc::Id& id, const Record* v) {
    if (!v || !std::holds_alternative<Story>(*v)) return false;
    const auto it = recs.find(id);
    return it != recs.end() && std::holds_alternative<Story>(it->second);
}
}  // namespace

void Doc::put_moved(const Id& id, Record&& v) {   // s358
    if (m_loading == 0 && m_door && !m_door()) ++m_strays;
    const bool shape = !story_over_story(m_recs, id, &v);
    m_recs[id] = std::move(v);
    noted(id, shape);
}

void Doc::put(const Id& id, const std::optional<Record>& v) {
    // The gate: a write with the door shut, outside a load, is a stray.
    if (m_loading == 0 && m_door && !m_door()) ++m_strays;
    const bool shape = !story_over_story(m_recs, id, v ? &*v : nullptr);
    if (v) m_recs[id] = *v;
    else   m_recs.erase(id);
    noted(id, shape);
}

void Doc::noted(const Id& id, bool shape) {   // s358: what every write does after it
    ++m_rev;
    if (shape) m_shape_rev = m_rev;   // s363
    m_log.emplace_back(m_rev, id);   // s105
    if (m_log.size() > 4096) {
        m_log_floor = m_log.front().first;
        m_log.pop_front();
    }
    // Keep fresh ids ahead of anything that comes back (undo of a delete).
    const auto dot = id.rfind('.');
    if (dot != std::string::npos) {
        try {
            const int n = std::stoi(id.substr(dot + 1));
            int& next = m_next[id.substr(0, dot)];
            next = std::max(next, n + 1);
        } catch (...) {}
    }
    if (m_changed) m_changed();
}

bool Doc::changes_since(std::uint64_t rev, std::vector<Id>& ids) const {   // s105
    ids.clear();
    if (rev > m_rev || rev < m_log_floor) return false;
    if (rev == m_rev) return true;
    // The first write after `rev` must still be in the log.
    if (m_log.empty() || m_log.front().first > rev + 1) return false;
    for (auto it = m_log.rbegin(); it != m_log.rend() && it->first > rev; ++it) ids.push_back(it->second);
    std::reverse(ids.begin(), ids.end());
    return true;
}

void Doc::reset() {
    m_recs.clear();
    m_active_layer.clear();   // s305
    m_next.clear();
    ++m_rev;
    m_shape_rev = m_rev;   // s363
    m_log.clear();
    m_log_floor = m_rev;
    if (m_changed) m_changed();
}

const Settings& Doc::settings() const {
    static const Settings kDefault{};
    const auto* s = as<Settings>("doc");
    return s ? *s : kDefault;
}

Doc::Id Doc::fresh_id(const std::string& prefix) {
    int& n = m_next[prefix];
    if (n == 0) n = 1;
    Id id;
    do { id = prefix + "." + std::to_string(n++); } while (m_recs.count(id));
    return id;
}

namespace {
template <class T> double pos_of(const T& r) {
    if constexpr (requires { r.pos; }) return r.pos;
    else return 0;
}
}  // namespace

template <class T> std::vector<Doc::Id> Doc::ids_of() const {
    // s105: kept until the revision moves.
    static const std::size_t k = Record(std::in_place_type<T>).index();
    if (m_ids_rev[k] == m_shape_rev) return m_ids[k];   // s363: the shape's
    std::vector<Id> out;
    for (const auto& [id, r] : m_recs)
        if (std::holds_alternative<T>(r)) out.push_back(id);
    if constexpr (std::is_same_v<T, Section>) {
        std::stable_sort(out.begin(), out.end(), [this](const Id& a, const Id& b) {
            return page_index(as<Section>(a)->start_page) < page_index(as<Section>(b)->start_page);
        });
    } else if constexpr (requires(const T& r) { r.pos; }) {
        std::stable_sort(out.begin(), out.end(), [this](const Id& a, const Id& b) {
            return pos_of(*as<T>(a)) < pos_of(*as<T>(b));
        });
    }
    // s101: no pos (frames, guides): id order as it stands -- the stable sort
    // on an all-equal key changed nothing and cost two lookups a comparison.
    m_ids[k] = out;
    m_ids_rev[k] = m_shape_rev;
    return out;
}

template <class T> double Doc::pos_after(const Id& after) const {
    const auto order = ids_of<T>();
    if (order.empty()) return 1.0;
    const auto it = std::find(order.begin(), order.end(), after);
    if (after.empty() || it == order.end()) return pos_of(*as<T>(order.back())) + 1.0;
    const double here = pos_of(*as<T>(*it));
    if (it + 1 == order.end()) return here + 1.0;
    return (here + pos_of(*as<T>(*(it + 1)))) / 2.0;
}

// Explicit instantiations for every kind (the header declares the templates).
template std::vector<Doc::Id> Doc::ids_of<Settings>() const;
template std::vector<Doc::Id> Doc::ids_of<Section>() const;
template std::vector<Doc::Id> Doc::ids_of<Page>() const;
template std::vector<Doc::Id> Doc::ids_of<Master>() const;
template std::vector<Doc::Id> Doc::ids_of<Frame>() const;
template std::vector<Doc::Id> Doc::ids_of<Story>() const;
template std::vector<Doc::Id> Doc::ids_of<Style>() const;
template std::vector<Doc::Id> Doc::ids_of<Swatch>() const;
template std::vector<Doc::Id> Doc::ids_of<Asset>() const;
template std::vector<Doc::Id> Doc::ids_of<GenList>() const;
template std::vector<Doc::Id> Doc::ids_of<Guide>() const;
template std::vector<Doc::Id> Doc::ids_of<Layer>() const;   // s305
template std::vector<Doc::Id> Doc::ids_of<CellStyle>() const;   // s342
template std::vector<Doc::Id> Doc::ids_of<TableStyle>() const;
template double Doc::pos_after<Layer>(const Id&) const;
template double Doc::pos_after<CellStyle>(const Id&) const;   // s342
template double Doc::pos_after<TableStyle>(const Id&) const;
template double Doc::pos_after<Page>(const Id&) const;
template double Doc::pos_after<Master>(const Id&) const;
template double Doc::pos_after<Style>(const Id&) const;
template double Doc::pos_after<Swatch>(const Id&) const;
template double Doc::pos_after<Asset>(const Id&) const;
template double Doc::pos_after<GenList>(const Id&) const;

int Doc::page_index(const Id& page) const {
    if (m_page_at_rev != m_shape_rev) {   // s101: (pos, id) order, as pages() gives it
        m_page_at.clear();
        int n = 0;
        for (const auto& id : pages()) m_page_at[id] = n++;
        m_page_at_rev = m_shape_rev;
    }
    const auto it = m_page_at.find(page);
    return it == m_page_at.end() ? -1 : it->second;
}

Doc::Id Doc::section_of(const Id& page) const {
    if (m_section_at_rev != m_shape_rev) {   // s105: every page's, in one pass
        m_section_at.clear();
        const auto ps = pages();
        std::vector<int> starts(ps.size(), -1);   // page index -> the section starting there (index in secs)
        const auto secs = ids_of<Section>();
        for (std::size_t i = 0; i < secs.size(); ++i) {
            const int s = page_index(as<Section>(secs[i])->start_page);
            if (s >= 0 && starts[static_cast<std::size_t>(s)] < 0) starts[static_cast<std::size_t>(s)] = static_cast<int>(i);
        }
        Id cur;
        for (std::size_t i = 0; i < ps.size(); ++i) {
            if (starts[i] >= 0) cur = secs[static_cast<std::size_t>(starts[i])];
            m_section_at[ps[i]] = cur;
        }
        m_section_at_rev = m_shape_rev;
    }
    const auto it = m_section_at.find(page);
    return it == m_section_at.end() ? Id{} : it->second;
}

std::string Doc::folio(const Id& page) const {
    const int at = page_index(page);
    if (at < 0) return {};
    const Id sec = section_of(page);
    if (sec.empty()) return format_folio(at + 1, Numbering::Arabic);
    const auto* s = as<Section>(sec);
    return format_folio(s->start_at + (at - page_index(s->start_page)), s->numbering);
}

Side Doc::side_of(const Id& page) const {
    // s147: whether it faces is its master's (no master: the document's).
    const auto* pg = as<Page>(page);
    const auto* m = pg ? as<Master>(pg->master) : nullptr;
    if (m ? !m->facing : !settings().facing) return Side::Any;
    const int at = page_index(page);
    return at % 2 == 0 ? Side::Right : Side::Left;   // the first page is a right-hand page
}

std::vector<Doc::Id> Doc::pages_of(const Id& section) const {
    std::vector<Id> out;
    for (const auto& p : pages())
        if (section_of(p) == section) out.push_back(p);
    return out;
}

std::vector<Doc::Id> Doc::frames_on(const Id& owner) const {
    if (m_frames_on_rev != m_shape_rev) {   // s105: every owner's, in one pass
        m_frames_on.clear();
        for (const auto& [id, r] : m_recs)   // s101: straight from the store (ids_of's order)
            if (const auto* f = std::get_if<Frame>(&r)) m_frames_on[f->owner].push_back(id);
        // s305: by layer (bottom first; a frame on no layer, or one gone, the bottom), then z
        std::map<Id, int> rank;
        int k = 0;
        for (const auto& l : ids_of<Layer>()) rank[l] = k++;
        const auto rank_of = [&rank](const Frame& f) { const auto it = rank.find(f.layer); return it == rank.end() ? 0 : it->second; };
        for (auto& [o, ids] : m_frames_on)
            std::stable_sort(ids.begin(), ids.end(), [this, &rank_of](const Id& a, const Id& b) {
                const auto& fa = *as<Frame>(a);
                const auto& fb = *as<Frame>(b);
                const int ra = rank_of(fa), rb = rank_of(fb);
                return ra != rb ? ra < rb : fa.z < fb.z;
            });
        m_frames_on_rev = m_shape_rev;
    }
    const auto it = m_frames_on.find(owner);
    return it == m_frames_on.end() ? std::vector<Id>{} : it->second;
}

Doc::Id Doc::active_layer() const {   // s305
    const auto ls = ids_of<Layer>();
    if (ls.empty()) return {};
    return as<Layer>(m_active_layer) ? m_active_layer : ls.back();
}

// ─────────────────────────────────────────────────────────────────────────────
// Display helpers
// ─────────────────────────────────────────────────────────────────────────────
std::string note_label(int n, NoteStyle how) {   // s111
    if (n <= 0) return std::to_string(n);
    switch (how) {
    case NoteStyle::Arabic:     return std::to_string(n);
    case NoteStyle::RomanLower: return format_folio(n, Numbering::RomanLower);
    case NoteStyle::AlphaLower: return format_folio(n, Numbering::AlphaLower);
    case NoteStyle::Symbols: {
        static const char* sym[] = {"*", "\u2020", "\u2021", "\u00a7", "\u2016", "\u00b6"};
        std::string out;
        const int times = (n - 1) / 6 + 1;
        for (int i = 0; i < times; ++i) out += sym[(n - 1) % 6];
        return out;
    }
    }
    return std::to_string(n);
}

std::string format_folio(int n, Numbering how) {
    if (n <= 0) return std::to_string(n);
    switch (how) {
    case Numbering::Arabic: return std::to_string(n);
    case Numbering::RomanLower:
    case Numbering::RomanUpper: {
        static const std::pair<int, const char*> k[] = {
            {1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"},
            {50, "l"},   {40, "xl"},  {10, "x"},  {9, "ix"},   {5, "v"},   {4, "iv"}, {1, "i"}};
        std::string out;
        for (const auto& [v, s] : k)
            while (n >= v) { out += s; n -= v; }
        if (how == Numbering::RomanUpper)
            for (auto& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return out;
    }
    case Numbering::AlphaLower:
    case Numbering::AlphaUpper: {   // a..z, aa..zz (as InDesign)
        const char base = how == Numbering::AlphaLower ? 'a' : 'A';
        const int reps = (n - 1) / 26 + 1;
        return std::string(static_cast<std::size_t>(reps), static_cast<char>(base + (n - 1) % 26));
    }
    }
    return std::to_string(n);
}

std::vector<ByteSpan> no_break_spans(const Doc& d, const Para& p) {   // s075
    std::vector<ByteSpan> out;
    for (const auto& r : p.runs) {
        const auto* st = d.as<Style>(r.style);   // (a based-on style's settings are written through)
        // s159: set on the words themselves -- over the character style's.
        const bool nb = r.local.no_break >= 0 ? r.local.no_break == 1 : (st && st->no_break);
        if (!nb || r.end <= r.start) continue;
        if (!out.empty() && r.start <= out.back().b) out.back().b = std::max(out.back().b, r.end);
        else out.push_back({r.start, r.end});
    }
    return out;
}

OtFeatures ot_over(const OtFeatures& under, const OtFeatures& over) {   // s264
    OtFeatures f = under;
    if (over.liga) f.liga = over.liga;
    if (over.kern) f.kern = over.kern;
    if (over.figures) f.figures = over.figures;
    if (over.fig_space) f.fig_space = over.fig_space;
    if (over.sset) f.sset = over.sset;
    f.dlig = f.dlig || over.dlig;
    f.frac = f.frac || over.frac;
    f.ordn = f.ordn || over.ordn;
    f.swsh = f.swsh || over.swsh;
    return f;
}

std::string ot_settings(const OtFeatures& f, const OtFeatures& base) {   // s264
    std::string out;
    const auto put = [&](const std::string& tag, int v) { out += (out.empty() ? "" : ",") + tag + "=" + std::to_string(v); };
    if (f.liga || base.liga) { put("liga", f.liga ? 0 : 1); put("clig", f.liga ? 0 : 1); }
    if (f.kern || base.kern) put("kern", f.kern ? 0 : 1);
    if (f.figures || base.figures) { put("lnum", f.figures == 1); put("onum", f.figures == 2); }
    if (f.fig_space || base.fig_space) { put("pnum", f.fig_space == 1); put("tnum", f.fig_space == 2); }
    if (f.dlig || base.dlig) put("dlig", f.dlig);
    if (f.frac || base.frac) put("frac", f.frac);
    if (f.ordn || base.ordn) put("ordn", f.ordn);
    if (f.swsh || base.swsh) put("swsh", f.swsh);
    if (base.sset && base.sset != f.sset) {
        char t[8];
        std::snprintf(t, sizeof t, "ss%02d", std::clamp(base.sset, 1, 20));
        put(t, 0);
    }
    if (f.sset) {
        char t[8];
        std::snprintf(t, sizeof t, "ss%02d", std::clamp(f.sset, 1, 20));
        put(t, 1);
    }
    return out;
}

void ot_edit(OtFeatures& f, const std::string& key, const std::string& choice) {   // s264
    const int v = std::stoi(choice);
    if (key == "ot_liga") f.liga = std::clamp(v, 0, 1);
    else if (key == "ot_kern") f.kern = std::clamp(v, 0, 1);
    else if (key == "ot_fig") f.figures = std::clamp(v, 0, 2);
    else if (key == "ot_figsp") f.fig_space = std::clamp(v, 0, 2);
    else if (key == "ot_sset") f.sset = std::clamp(v, 0, 20);
    else if (key == "ot_dlig") f.dlig = v != 0;
    else if (key == "ot_frac") f.frac = v != 0;
    else if (key == "ot_ordn") f.ordn = v != 0;
    else if (key == "ot_swsh") f.swsh = v != 0;
}

CharLook char_look(const Style& para, const Style* cs, const Local* own) {   // s260
    CharLook k{para.tracking, para.shift, para.position, para.caps, para.underline, para.strike, para.ot, para.hscale};
    if (cs && cs->kind == StyleKind::Character) {
        if (cs->tracking != 0) k.tracking = cs->tracking;
        if (cs->shift != 0) k.shift = cs->shift;
        if (cs->position != 0) k.position = cs->position;
        if (cs->caps != 0) k.caps = cs->caps;
        k.underline = k.underline || cs->underline;
        k.strike = k.strike || cs->strike;
        k.ot = ot_over(k.ot, cs->ot);   // s264
        if (cs->hscale != 100) k.hscale = cs->hscale;   // s364
    }
    if (own) {
        if (own->tracking) k.tracking = *own->tracking;
        if (own->shift) k.shift = *own->shift;
        if (own->position >= 0) k.position = std::clamp(own->position, 0, 2);
        if (own->caps >= 0) k.caps = std::clamp(own->caps, 0, 2);
        if (own->underline >= 0) k.underline = own->underline == 1;
        if (own->strike >= 0) k.strike = own->strike == 1;
        if (own->ot) k.ot = *own->ot;   // s264
        if (own->hscale) k.hscale = std::clamp(*own->hscale, kMinHScale, kMaxHScale);   // s364
    }
    return k;
}

int keep_together(const std::string& text, const std::vector<ByteSpan>& spans, int pos, int took) {
    const int end = pos + took;
    for (const auto& s : spans) {
        if (!(s.a < end && end < s.b)) continue;   // the break isn't inside this one
        if (s.a <= pos) return took;                // it starts the line: too long for any -- as usual
        int at = s.a;
        while (at > pos && text[static_cast<std::size_t>(at - 1)] != ' ') --at;   // back to a word's start
        return at > pos ? at - pos : s.a - pos;
    }
    return took;
}

std::optional<double> parse_percent(std::string_view text) {   // s071; s349: arithmetic too
    return parse_percent(text, std::nullopt);
}

std::optional<double> parse_length(std::string_view text, double unit) {   // s349: arithmetic too
    return parse_length(text, unit, std::nullopt);
}

namespace {
// s349: a sum of lengths. Each value knows whether it is a length (a unit
// was written) or a plain number.
struct Qty { double v = 0; bool len = false; };
struct SumParser {
    std::string t;
    std::size_t i = 0;
    double unit = 1;
    bool percent = false;   // no units: plain numbers (and a trailing %)
    bool bad = false;
    bool more() const { return i < t.size(); }
    char peek() const { return more() ? t[i] : '\0'; }
    std::optional<double> digits() {
        const std::size_t a = i;
        bool any = false;
        while (more() && std::isdigit(static_cast<unsigned char>(t[i]))) { ++i; any = true; }
        if (more() && t[i] == '.') {
            ++i;
            while (more() && std::isdigit(static_cast<unsigned char>(t[i]))) { ++i; any = true; }
        }
        if (!any) { i = a; return std::nullopt; }
        return std::stod(t.substr(a, i - a));
    }
    // A number and its unit: "12", "12pt", "1in", "1\"", "10mm", "3p6", "p6", "6p".
    std::optional<Qty> atom() {
        auto v = digits();
        if (percent) {
            if (!v) return std::nullopt;
            if (peek() == '%') ++i;
            return Qty{*v, false};
        }
        // picas: "3p6", "3p", "p6" -- a 'p' not starting pt / pc / pica / points
        const auto starts = [&](const char* w) { return t.compare(i, std::strlen(w), w) == 0; };
        if (peek() == 'p' && !starts("pt") && !starts("pc") && !starts("pica") && !starts("point")) {
            ++i;
            const auto tail = digits();
            if (!v && !tail) return std::nullopt;
            return Qty{(v ? *v : 0) * 12 + (tail ? *tail : 0), true};
        }
        if (!v) return std::nullopt;
        static const std::pair<const char*, double> units[] = {
            {"points", 1}, {"point", 1}, {"pts", 1}, {"pt", 1}, {"inches", 72}, {"inch", 72}, {"in", 72}, {"\"", 72},
            {"mm", 72 / 25.4}, {"cm", 72 / 2.54}, {"picas", 12}, {"pica", 12}, {"pc", 12}};
        for (const auto& [name, k] : units)
            if (starts(name)) { i += std::strlen(name); return Qty{*v * k, true}; }
        return Qty{*v, false};
    }
    std::optional<Qty> factor() {
        if (peek() == '-' || peek() == '+') {
            const bool neg = t[i++] == '-';
            auto q = factor();
            if (q && neg) q->v = -q->v;
            return q;
        }
        if (peek() == '(') {
            ++i;
            auto q = sum();
            if (!q || peek() != ')') return std::nullopt;
            ++i;
            return q;
        }
        return atom();
    }
    std::optional<Qty> product() {
        auto a = factor();
        while (a && (peek() == '*' || peek() == 'x' || peek() == '/')) {
            const char op = t[i++];
            auto b = factor();
            if (!b) return std::nullopt;
            if (op == '/') {
                if (std::abs(b->v) < 1e-12) return std::nullopt;   // nothing divides by zero
                if (b->len && !a->len) return std::nullopt;        // a number over a length: not a length
                a = Qty{a->v / b->v, a->len && !b->len};
            } else {
                if (a->len && b->len) return std::nullopt;         // a length times a length: an area
                a = Qty{a->v * b->v, a->len || b->len};
            }
        }
        return a;
    }
    // In a sum, a bare number beside a length is a length in `unit`.
    std::optional<Qty> sum() {
        auto a = product();
        while (a && (peek() == '+' || peek() == '-')) {
            const char op = t[i++];
            auto b = product();
            if (!b) return std::nullopt;
            const double x = a->len || percent ? a->v : a->v * unit, y = b->len || percent ? b->v : b->v * unit;
            a = Qty{op == '+' ? x + y : x - y, !percent};
        }
        return a;
    }
};

std::optional<double> parse_sum(std::string_view text, double unit, std::optional<double> now, bool percent) {
    SumParser p;
    for (char c : text) if (!std::isspace(static_cast<unsigned char>(c))) p.t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (p.t.empty()) return std::nullopt;
    p.unit = unit;
    p.percent = percent;
    // "+6", "*2", "/3": on the value the field has ("-6" is minus six)
    if (now && (p.t[0] == '+' || p.t[0] == '*' || p.t[0] == 'x' || p.t[0] == '/')) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.6f%s", percent ? *now : *now, percent ? "" : "pt");
        p.t = std::string(buf) + p.t;
    }
    auto q = p.sum();
    if (!q || p.more()) return std::nullopt;
    return q->len || percent ? q->v : q->v * unit;
}
}  // namespace

std::optional<double> parse_length(std::string_view text, double unit, std::optional<double> now) {   // s349
    return parse_sum(text, unit, now, false);
}

std::optional<double> parse_percent(std::string_view text, std::optional<double> now) {   // s349
    const auto v = parse_sum(text, 1, now, true);
    if (v && *v < 0) return std::nullopt;   // a percentage is never below nothing
    return v;
}

std::string num_text(double v) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.3f", std::round(v * 1000) / 1000);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

std::string inches(double pt) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.3f", pt / kPt);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

double unit_pt(Units u) {   // s073
    switch (u) {
    case Units::Millimetres: return 72.0 / 25.4;
    case Units::Picas:       return 12;
    case Units::Points:      return 1;
    default:                 return kPt;
    }
}
std::string unit_name(Units u) {
    switch (u) {
    case Units::Millimetres: return "mm";
    case Units::Picas:       return "picas";
    case Units::Points:      return "pt";
    default:                 return "in";
    }
}
namespace {
std::string trimmed(double v, int places) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.*f", places, v);
    std::string s = buf;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s == "-0") s = "0";
    return s;
}
}  // namespace
std::string length_in(double pt, Units u) {
    switch (u) {
    case Units::Millimetres: return trimmed(pt / unit_pt(u), 2);
    case Units::Points:      return trimmed(pt, 2);
    case Units::Picas: {   // "4p6": picas and points
        const bool neg = pt < 0;
        const double a = std::abs(pt);
        double p = std::floor(a / 12 + 1e-9);
        double rest = a - p * 12;
        if (rest > 12 - 0.005) { p += 1; rest = 0; }
        std::string s = (neg ? "-" : "") + trimmed(p, 0) + "p";
        if (rest > 0.005) s += trimmed(rest, 2);
        return s;
    }
    default:                 return inches(pt);
    }
}
std::string length_text(double pt, Units u) {
    const auto n = length_in(pt, u);
    return u == Units::Picas ? n : n + " " + unit_name(u);
}

std::string size_text(double w, double h, std::size_t folds, Units u) {
    std::string s = u == Units::Picas ? length_in(w, u) + " × " + length_in(h, u)
                                      : length_in(w, u) + " × " + length_in(h, u) + " " + unit_name(u);
    if (folds > 0) s += " (" + std::to_string(folds + 1) + "-panel)";
    return s;
}

std::string numbering_text(Numbering n) {
    switch (n) {
    case Numbering::Arabic:     return "Arabic (1, 2, 3)";
    case Numbering::RomanLower: return "Roman (i, ii, iii)";
    case Numbering::RomanUpper: return "Roman (I, II, III)";
    case Numbering::AlphaLower: return "Letters (a, b, c)";
    case Numbering::AlphaUpper: return "Letters (A, B, C)";
    }
    return "?";
}

std::string side_text(Side s) {
    switch (s) {
    case Side::Any:   return "Any";
    case Side::Right: return "Right";
    case Side::Left:  return "Left";
    }
    return "?";
}

std::string master_label(const Doc& d, const Doc::Id& master) {
    const auto* m = d.as<Master>(master);
    if (!m) return "None";
    return m->prefix + "-" + m->name;
}

Doc::Id go_to_target(const Doc& d, const std::string& typed) {
    std::string t;
    for (char ch : typed)
        if (!std::isspace(static_cast<unsigned char>(ch))) t += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (t.empty()) return {};
    const auto lower = [](std::string s) {
        for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    };
    const auto pages = d.pages();
    for (const auto& p : pages)
        if (lower(d.folio(p)) == t) return p;
    if (t.size() > 1 && t[0] == '+' && std::all_of(t.begin() + 1, t.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) {
        const long n = std::strtol(t.c_str() + 1, nullptr, 10);
        if (n >= 1 && n <= static_cast<long>(pages.size())) return pages[static_cast<std::size_t>(n - 1)];
        return {};
    }
    for (const auto& m : d.ids_of<Master>()) {
        const auto* ms = d.as<Master>(m);
        std::string lab;
        for (char ch : master_label(d, m)) if (!std::isspace(static_cast<unsigned char>(ch))) lab += ch;
        if (lower(ms->prefix) == t || lower(lab) == t) return m;
    }
    return {};
}

// ─────────────────────────────────────────────────────────────────────────────
// The verbs
// ─────────────────────────────────────────────────────────────────────────────
// ── columns (s012) ──────────────────────────────────────────────────────────
int column_count(const Frame& f) { return std::clamp(f.columns, 1, 24); }
std::vector<double> column_weights(const Frame& f, int n) {
    std::vector<double> w(static_cast<std::size_t>(n), 1.0);
    if (static_cast<int>(f.widths.size()) == n &&
        std::all_of(f.widths.begin(), f.widths.end(), [](double v) { return v > 0; }))
        w = f.widths;
    return w;
}
double column_width(const Frame& f, int col) {
    const int n = column_count(f);
    const double g = n > 1 ? std::max(0.0, f.gutter) : 0;
    const auto w = column_weights(f, n);
    double sum = 0;
    for (double v : w) sum += v;
    // s040: inside the frame's left / right insets.
    const double room = std::max(1.0 * n, f.w - std::max(0.0, f.inset.left) - std::max(0.0, f.inset.right) - g * (n - 1));
    return std::max(1.0, room * w[static_cast<std::size_t>(std::clamp(col, 0, n - 1))] / sum);
}
double column_x(const Frame& f, int col) {
    const int n = column_count(f);
    const double g = n > 1 ? std::max(0.0, f.gutter) : 0;
    double x = std::max(0.0, f.inset.left);   // s040
    for (int c = 0; c < std::clamp(col, 0, n - 1); ++c) x += column_width(f, c) + g;
    return x;
}
int column_at(const Frame& f, double x) {
    const int n = column_count(f);
    int best = 0;
    double dist = 1e300;
    for (int c = 0; c < n; ++c) {
        const double a = column_x(f, c), b = a + column_width(f, c);
        const double dd = x < a ? a - x : x > b ? x - b : 0;
        if (dd < dist) { dist = dd; best = c; }
    }
    return best;
}

// ── text positions (s010) ───────────────────────────────────────────────────
namespace {
bool cont(unsigned char c) { return (c & 0xC0) == 0x80; }   // a UTF-8 continuation byte
// A "word" character: letters, digits, anything non-ASCII; not space / punctuation.
bool wordy(unsigned char c) { return c >= 0x80 || std::isalnum(c) || c == '_' || c == '\''; }
}  // namespace

TextPos clamp_pos(const Story& s, TextPos p) {
    if (s.paras.empty()) return {0, 0};
    p.para = std::clamp(p.para, 0, static_cast<int>(s.paras.size()) - 1);
    const auto& t = s.paras[static_cast<std::size_t>(p.para)].text;
    p.byte = std::clamp(p.byte, 0, static_cast<int>(t.size()));
    while (p.byte > 0 && p.byte < static_cast<int>(t.size()) && cont(static_cast<unsigned char>(t[static_cast<std::size_t>(p.byte)])))
        --p.byte;
    return p;
}

TextPos story_end(const Story& s) {
    if (s.paras.empty()) return {0, 0};
    return {static_cast<int>(s.paras.size()) - 1, static_cast<int>(s.paras.back().text.size())};
}

TextPos next_char(const Story& s, TextPos p) {
    p = clamp_pos(s, p);
    if (s.paras.empty()) return p;
    const auto& t = s.paras[static_cast<std::size_t>(p.para)].text;
    if (p.byte >= static_cast<int>(t.size())) {
        if (p.para + 1 < static_cast<int>(s.paras.size())) return {p.para + 1, 0};
        return p;
    }
    ++p.byte;
    while (p.byte < static_cast<int>(t.size()) && cont(static_cast<unsigned char>(t[static_cast<std::size_t>(p.byte)]))) ++p.byte;
    return p;
}

TextPos prev_char(const Story& s, TextPos p) {
    p = clamp_pos(s, p);
    if (s.paras.empty()) return p;
    if (p.byte == 0) {
        if (p.para > 0) return {p.para - 1, static_cast<int>(s.paras[static_cast<std::size_t>(p.para - 1)].text.size())};
        return p;
    }
    const auto& t = s.paras[static_cast<std::size_t>(p.para)].text;
    --p.byte;
    while (p.byte > 0 && cont(static_cast<unsigned char>(t[static_cast<std::size_t>(p.byte)]))) --p.byte;
    return p;
}

namespace {
unsigned char byte_at(const Story& s, TextPos p) {   // '\n' at a paragraph's end
    const auto& t = s.paras[static_cast<std::size_t>(p.para)].text;
    return p.byte < static_cast<int>(t.size()) ? static_cast<unsigned char>(t[static_cast<std::size_t>(p.byte)]) : '\n';
}
}  // namespace

TextPos next_word(const Story& s, TextPos p) {
    p = clamp_pos(s, p);
    if (s.paras.empty()) return p;
    const TextPos end = story_end(s);
    while (p < end && wordy(byte_at(s, p))) p = next_char(s, p);    // the rest of this word
    while (p < end && !wordy(byte_at(s, p))) p = next_char(s, p);   // the gap after it
    return p;
}

TextPos prev_word(const Story& s, TextPos p) {
    p = clamp_pos(s, p);
    if (s.paras.empty()) return p;
    const auto before = [&](TextPos q) { return byte_at(s, prev_char(s, q)); };
    while (p > TextPos{} && !wordy(before(p))) p = prev_char(s, p);
    while (p > TextPos{} && wordy(before(p))) p = prev_char(s, p);
    return p;
}

std::pair<TextPos, TextPos> word_at(const Story& s, TextPos p) {
    p = clamp_pos(s, p);
    if (s.paras.empty()) return {p, p};
    const auto& t = s.paras[static_cast<std::size_t>(p.para)].text;
    int a = p.byte, b = p.byte;
    const auto w = [&](int i) { return wordy(static_cast<unsigned char>(t[static_cast<std::size_t>(i)])); };
    if (b < static_cast<int>(t.size()) && w(b)) {
        while (a > 0 && w(a - 1)) --a;
        while (b < static_cast<int>(t.size()) && w(b)) ++b;
    } else if (a > 0 && w(a - 1)) {
        while (a > 0 && w(a - 1)) --a;
    } else if (b < static_cast<int>(t.size())) {   // on a space / punctuation: just that character
        b = next_char(s, p).byte;
    }
    return {{p.para, a}, {p.para, b}};
}

std::string text_between(const Story& s, TextPos a, TextPos b) {
    if (s.paras.empty()) return {};
    a = clamp_pos(s, a);
    b = clamp_pos(s, b);
    if (b < a) std::swap(a, b);
    std::string out;
    for (int p = a.para; p <= b.para; ++p) {
        const auto& t = s.paras[static_cast<std::size_t>(p)].text;
        const int from = p == a.para ? a.byte : 0;
        const int to = p == b.para ? b.byte : static_cast<int>(t.size());
        out += t.substr(static_cast<std::size_t>(from), static_cast<std::size_t>(to - from));
        if (p < b.para) out += '\n';
    }
    return out;
}

TextPos changed_end(const Story& before, const Story& after) {
    const auto flat = [](const Story& s) {
        std::string t;
        for (std::size_t i = 0; i < s.paras.size(); ++i) { if (i) t += '\n'; t += s.paras[i].text; }
        return t;
    };
    const std::string a = flat(before), b = flat(after);
    std::size_t pre = 0;
    while (pre < a.size() && pre < b.size() && a[pre] == b[pre]) ++pre;
    std::size_t suf = 0;
    while (suf < a.size() - pre && suf < b.size() - pre && a[a.size() - 1 - suf] == b[b.size() - 1 - suf]) ++suf;
    std::size_t at = b.size() - suf;   // the end of what differs, in `after`
    if (a == b) at = 0;
    while (at > 0 && at < b.size() && (static_cast<unsigned char>(b[at]) & 0xC0) == 0x80) --at;   // not inside a character
    TextPos p{0, 0};
    for (std::size_t i = 0; i < at; ++i) {
        if (b[i] == '\n') { ++p.para; p.byte = 0; }
        else ++p.byte;
    }
    return p;
}

std::string char_style_at(const Para& p, int byte) {
    const int at = byte > 0 ? byte - 1 : 0;
    for (const auto& r : p.runs)
        if (at >= r.start && at < r.end) return r.style;
    return {};
}

Local local_at(const Para& p, int byte) {
    const int at = byte > 0 ? byte - 1 : 0;
    for (const auto& r : p.runs)
        if (at >= r.start && at < r.end) return r.local;
    return {};
}

namespace {
template <class F> bool all_chars(const Doc& d, const Story& s, TextPos a, TextPos b, F&& on) {
    if (b < a) std::swap(a, b);
    bool any = false;
    for (TextPos q = a; q < b; q = next_char(s, q)) {
        const auto& para = s.paras[static_cast<std::size_t>(q.para)];
        if (q.byte >= static_cast<int>(para.text.size())) continue;
        any = true;
        const Local l = local_at(para, q.byte + 1);
        const auto* cs = d.as<Style>(char_style_at(para, q.byte + 1));
        const auto* ps = d.as<Style>(para.style);
        if (!on(l, cs, ps)) return false;
    }
    return any;
}
}  // namespace

std::vector<WordLook> word_looks(const Doc& d, const Para& p) {
    std::vector<WordLook> out;
    for (const auto& r : p.runs) {
        const auto* cs = d.as<Style>(r.style);
        WordLook w{r.start, r.end, false, false, cs ? r.style : std::string{}};
        w.bold = r.local.bold >= 0 ? r.local.bold == 1 : (cs && cs->bold);
        w.italic = r.local.italic >= 0 ? r.local.italic == 1 : (cs && cs->italic);
        if (w.bold || w.italic || !w.cstyle.empty()) out.push_back(w);
    }
    return out;
}

bool all_bold(const Doc& d, const Story& s, TextPos a, TextPos b) {
    return all_chars(d, s, a, b, [](const Local& l, const Style* cs, const Style* ps) {
        if (l.bold >= 0) return l.bold == 1;
        if (cs && cs->bold) return true;
        return ps && ps->bold;
    });
}

bool all_look(const Doc& d, const Story& s, TextPos a, TextPos b, const std::function<bool(const CharLook&)>& f) {   // s263
    return all_chars(d, s, a, b, [&](const Local& l, const Style* cs, const Style* ps) {
        return f(char_look(ps ? *ps : Style{}, cs, &l));
    });
}

bool all_italic(const Doc& d, const Story& s, TextPos a, TextPos b) {
    return all_chars(d, s, a, b, [](const Local& l, const Style* cs, const Style* ps) {
        if (l.italic >= 0) return l.italic == 1;
        if (cs && cs->italic) return true;
        return ps && ps->italic;
    });
}

namespace {
// Text with its character style, piece by piece (s011): how edits keep runs.
// s030: and its local formatting.
struct Span { std::string text, style; Local local = {}; };
std::vector<Span> spans_of(const Para& p, int from, int to) {
    std::vector<Span> out;
    int at = from;
    for (const auto& r : p.runs) {
        if (r.end <= from || r.start >= to) continue;
        const int a = std::max(r.start, from), b = std::min(r.end, to);
        if (a > at) out.push_back({p.text.substr(static_cast<std::size_t>(at), static_cast<std::size_t>(a - at)), {}});
        out.push_back({p.text.substr(static_cast<std::size_t>(a), static_cast<std::size_t>(b - a)), r.style, r.local});
        at = b;
    }
    if (to > at) out.push_back({p.text.substr(static_cast<std::size_t>(at), static_cast<std::size_t>(to - at)), {}});
    return out;
}
Para para_of(const std::string& style, const std::vector<Span>& spans) {
    Para p{style, {}, {}};
    for (const auto& sp : spans) {
        if (sp.text.empty()) continue;
        const int a = static_cast<int>(p.text.size());
        p.text += sp.text;
        const int b = static_cast<int>(p.text.size());
        if (sp.style.empty() && sp.local.empty()) continue;
        if (!p.runs.empty() && p.runs.back().end == a && p.runs.back().style == sp.style && p.runs.back().local == sp.local)
            p.runs.back().end = b;
        else p.runs.push_back({a, b, sp.style, sp.local});
    }
    return p;
}
}  // namespace

// ── images (s009) ───────────────────────────────────────────────────────────
std::string resolve_asset(const Asset& a, const std::string& dir) {
    namespace fs = std::filesystem;
    if (a.path.empty()) return {};
    const fs::path p(a.path);
    if (p.is_absolute()) return p.string();
    if (dir.empty()) return {};
    return (fs::path(dir) / p).string();
}

std::int64_t file_stamp(const std::string& path) {
    namespace fs = std::filesystem;
    if (path.empty()) return 0;
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    if (ec) return 0;
    const auto n = std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
    return n == 0 ? 1 : static_cast<std::int64_t>(n);
}

LinkStatus link_status(const Asset& a, const std::string& dir) {
    const std::string at = resolve_asset(a, dir);
    const std::int64_t now = file_stamp(at);
    if (a.embedded) {
        // Unsaved, an embedded file has no folder to be in yet: say embedded.
        if (dir.empty() && !std::filesystem::path(a.path).is_absolute()) return LinkStatus::Embedded;
        return now ? LinkStatus::Embedded : LinkStatus::EmbeddedMissing;
    }
    if (!now) return LinkStatus::Missing;
    if (a.stamp && now != a.stamp) return LinkStatus::Modified;
    return LinkStatus::OK;
}

std::vector<Doc::Id> linked_assets(const Doc& d, const std::string& dir) {   // s247
    std::vector<Doc::Id> out;
    for (const auto& id : d.ids_of<Asset>()) {
        const auto& a = *d.as<Asset>(id);
        if (a.embedded) continue;
        const auto st = link_status(a, dir);
        if (st == LinkStatus::Missing || st == LinkStatus::EmbeddedMissing) continue;
        out.push_back(id);
    }
    std::stable_sort(out.begin(), out.end(), [&](const Doc::Id& x, const Doc::Id& y) { return d.as<Asset>(x)->pos < d.as<Asset>(y)->pos; });
    return out;
}

std::string link_status_text(LinkStatus s) {
    switch (s) {
    case LinkStatus::OK:              return "OK";
    case LinkStatus::Modified:        return "Modified";
    case LinkStatus::Missing:         return "Missing";
    case LinkStatus::Embedded:        return "Embedded";
    case LinkStatus::EmbeddedMissing: return "Missing from project";
    }
    return {};
}

Rect fit_rect(const Rect& fr, double iw, double ih, ImageFit fit) {
    if (iw <= 0 || ih <= 0 || fr.w <= 0 || fr.h <= 0) return fr;
    const double sx = fr.w / iw, sy = fr.h / ih;
    const double s = fit == ImageFit::Fill ? std::max(sx, sy) : std::min(sx, sy);
    const double w = iw * s, h = ih * s;
    return {fr.x + (fr.w - w) / 2, fr.y + (fr.h - h) / 2, w, h};
}

Rect picture_rect(const Rect& fr, const Frame& f, double iw, double ih, double s) {
    if (f.fit != ImageFit::Custom || f.pic_w <= 0 || iw <= 0 || ih <= 0) return fit_rect(fr, iw, ih, f.fit == ImageFit::Fit ? ImageFit::Fit : ImageFit::Fill);
    return {fr.x + f.pic_x * s, fr.y + f.pic_y * s, f.pic_w * s, f.pic_w * ih / iw * s};
}

Size2 picture_natural(const Asset& a) {
    if ((a.px_w <= 0 || a.px_h <= 0) && a.vec_w > 0 && a.vec_h > 0) return {a.vec_w, a.vec_h};   // s188: a vector, its own size
    if (a.px_w <= 0 || a.px_h <= 0) return {2 * kPt, 2 * kPt};
    const double per = kPt / 300.0;
    return {a.px_w * per, a.px_h * per};
}

Aspect picture_aspect(const Asset& a) {   // s188
    if (a.px_w > 0 && a.px_h > 0) return {static_cast<double>(a.px_w), static_cast<double>(a.px_h)};
    if (a.vec_w > 0 && a.vec_h > 0) return {a.vec_w, a.vec_h};
    return {};
}

double picture_scale(const Frame& f, const Asset& a) {
    const auto asp = picture_aspect(a);   // s188
    const double iw = asp.w, ih = asp.h;
    const Rect r = picture_rect({0, 0, f.w, f.h}, f, iw, ih);
    const auto nat = picture_natural(a);
    return nat.w > 0 ? r.w / nat.w * 100 : 0;
}

double effective_ppi(const Frame& f, const Asset& a) {
    if (a.px_w <= 0 || a.px_h <= 0) return 0;
    const Rect r = picture_rect({0, 0, f.w, f.h}, f, a.px_w, a.px_h);
    if (r.w <= 0) return 0;
    return a.px_w / (r.w / kPt);
}

Size2 natural_size(const ImageFile& f, double max_w, double max_h) {
    double w = 0, h = 0;
    if (f.px_w > 0 && f.px_h > 0) {
        const double per = f.vector ? 72.0 / 96.0 : kPt / 300.0;   // s188: a vector's size is CSS pixels, 96 to the inch (was taken as points)
        w = f.px_w * per;
        h = f.px_h * per;
    } else {
        w = h = 2 * kPt;
    }
    const double s = std::min({1.0, max_w > 0 ? max_w / w : 1.0, max_h > 0 ? max_h / h : 1.0});
    return {w * s, h * s};
}

namespace doc {

namespace {
std::string plural(std::size_t n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

// Only the ids that are pages, in page order, without repeats.
std::vector<Doc::Id> only_pages(const Doc& d, const std::vector<Doc::Id>& ids) {
    std::vector<Doc::Id> out;
    for (const auto& p : d.pages())
        if (std::find(ids.begin(), ids.end(), p) != ids.end()) out.push_back(p);
    return out;
}

std::vector<Doc::Id> only_sections(const Doc& d, const std::vector<Doc::Id>& ids) {
    std::vector<Doc::Id> out;
    for (const auto& id : ids)
        if (d.as<Section>(id) && std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
    return out;
}

// Apply `f` to each page record; a step only if something changes.
template <class F>
bool edit_pages(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::string& label, F f) {
    const auto pages = only_pages(d, ids);
    if (pages.empty()) return false;
    return j.run(label, pages, [&] {
        for (const auto& p : pages) {
            Page pg = *d.as<Page>(p);
            f(pg);
            d.put(p, pg);
        }
    });
}

template <class F>
bool edit_sections(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::string& label, F f) {
    const auto secs = only_sections(d, ids);
    if (secs.empty()) return false;
    return j.run(label, secs, [&] {
        for (const auto& s : secs) {
            Section sec = *d.as<Section>(s);
            f(sec);
            d.put(s, sec);
        }
    });
}
}  // namespace

std::vector<SizePreset> size_presets(const Settings& s) {
    const double tuck = 0.125 * kPt;   // a fold-in panel is narrower so it clears the spine
    return {
        {"Trim (" + size_text(s.trim_w, s.trim_h, 0, s.units) + ")", s.trim_w, s.trim_h, {}},
        {"2-panel foldout (" + size_text(2 * s.trim_w - tuck, s.trim_h, 1, s.units) + ")",
         2 * s.trim_w - tuck, s.trim_h, {s.trim_w}},
        {"3-panel foldout (" + size_text(3 * s.trim_w - 2 * tuck, s.trim_h, 2, s.units) + ")",
         3 * s.trim_w - 2 * tuck, s.trim_h, {s.trim_w, 2 * s.trim_w}},
    };
}

std::vector<SizePreset> size_presets(const Doc& d, const Doc::Id& page) {   // s148
    Settings s = d.settings();
    if (const auto* p = d.as<Page>(page))
        if (const auto* m = d.as<Master>(p->master)) { s.trim_w = m->w; s.trim_h = m->h; }
    return size_presets(s);
}

std::vector<Doc::Id> add_pages(DocJournal& j, Doc& d, const Doc::Id& after, int count,
                               const Doc::Id& master) {
    std::vector<Doc::Id> made;
    if (count <= 0) return made;
    const Doc::Id first_prev = after.empty() && !d.pages().empty() ? d.pages().back() : after;
    std::vector<Doc::Id> touched;   // s354: the frame the body's thread runs on from
    if (const auto f = body_thread_from(d, first_prev); !f.empty()) touched.push_back(f);
    j.run("Add " + plural(static_cast<std::size_t>(count), "page", "pages"), touched, [&] {
        const auto& s = d.settings();
        Doc::Id prev = first_prev;
        for (int i = 0; i < count; ++i) {
            const Doc::Id id = d.fresh_id("page");
            Page pg;
            pg.pos = d.pos_after<Page>(prev);
            pg.w = s.trim_w;
            pg.h = s.trim_h;
            if (const auto* m = d.as<Master>(master)) { pg.w = m->w; pg.h = m->h; }   // s148: its master's size
            pg.master = master;
            d.put(id, pg);
            made.push_back(id);
            prev = id;
        }
        auto out = made;   // s354: the body's frames threaded on through them
        for (auto& f : thread_new_pages(d, made)) out.push_back(f);
        return out;
    });
    return made;
}

std::vector<Doc::Id> insert_pages(DocJournal& j, Doc& d, const Doc::Id& before, int count, const Doc::Id& master) {
    const auto order = d.pages();
    const auto it = std::find(order.begin(), order.end(), before);
    if (before.empty() || it == order.end()) return add_pages(j, d, "", count, master);
    std::vector<Doc::Id> made;
    if (count <= 0) return made;
    std::vector<Doc::Id> touched;   // s354: the frame the body's thread runs on from
    if (it != order.begin())
        if (const auto f = body_thread_from(d, *(it - 1)); !f.empty()) touched.push_back(f);
    j.run("Insert " + plural(static_cast<std::size_t>(count), "page", "pages"), touched, [&] {
        const auto& s = d.settings();
        const double hi = d.as<Page>(*it)->pos;
        const double lo = it == order.begin() ? hi - 1.0 : d.as<Page>(*(it - 1))->pos;
        for (int i = 0; i < count; ++i) {
            const Doc::Id id = d.fresh_id("page");
            Page pg;
            pg.pos = lo + (hi - lo) * (i + 1) / (count + 1);
            pg.w = s.trim_w;
            pg.h = s.trim_h;
            if (const auto* m = d.as<Master>(master)) { pg.w = m->w; pg.h = m->h; }
            pg.master = master;
            d.put(id, pg);
            made.push_back(id);
        }
        auto out = made;   // s354: the body's frames threaded on through them
        for (auto& f : thread_new_pages(d, made)) out.push_back(f);
        return out;
    });
    return made;
}

std::vector<Doc::Id> duplicate_pages(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const Doc::Id& after, bool at_front) {
    const auto order = d.pages();
    std::vector<Doc::Id> pages;   // in the book's order
    for (const auto& p : order)
        if (std::find(ids.begin(), ids.end(), p) != ids.end()) pages.push_back(p);
    if (pages.empty()) return {};
    const Doc::Id at = after.empty() ? pages.back() : after;
    if (!d.as<Page>(at)) return {};
    std::vector<Doc::Id> made_pages;
    j.run(pages.size() == 1 ? std::string("Duplicate page") : "Duplicate " + std::to_string(pages.size()) + " pages", {}, [&] {
        std::vector<Doc::Id> made;
        // Places between `at` and the page after it.
        const auto it = std::find(order.begin(), order.end(), at);
        double lo = d.as<Page>(at)->pos;
        double hi = it + 1 == order.end() ? lo + static_cast<double>(pages.size()) + 1.0 : d.as<Page>(*(it + 1))->pos;
        if (at_front) { hi = d.as<Page>(order.front())->pos; lo = hi - static_cast<double>(pages.size()) - 1.0; }
        std::map<Doc::Id, Doc::Id> owners;
        for (std::size_t k = 0; k < pages.size(); ++k) {
            Page pg = *d.as<Page>(pages[k]);
            pg.pos = lo + (hi - lo) * static_cast<double>(k + 1) / static_cast<double>(pages.size() + 1);
            const Doc::Id id = d.fresh_id("page");
            d.put(id, pg);
            made.push_back(id);
            made_pages.push_back(id);
            owners[pages[k]] = id;
        }
        for (const auto& p : pages)   // the guides
            for (const auto& g : guides_on(d, p)) {
                Guide c = *d.as<Guide>(g);
                c.owner = owners[p];
                const Doc::Id gid = d.fresh_id("guide");
                d.put(gid, c);
                made.push_back(gid);
            }
        std::vector<Doc::Id> frames;
        for (const auto& p : pages)
            for (const auto& f : d.frames_on(p)) frames.push_back(f);
        paste_clip_into(d, clip_frames(d, frames), 0, 0, owners, {}, made);
        return made;
    });
    return made_pages;
}

// Everything removing `pages` touches: the pages, their frames and guides
// (s256), and any section (one starting on a page that goes moves to the
// next survivor, or goes if its whole run goes).
std::vector<Doc::Id> page_removal_ids(const Doc& d, const std::vector<Doc::Id>& pages) {
    std::vector<Doc::Id> touched = pages;
    for (const auto& p : pages)
        for (const auto& f : d.frames_on(p)) touched.push_back(f);
    for (const auto& g : d.ids_of<Guide>())
        if (std::find(pages.begin(), pages.end(), d.as<Guide>(g)->owner) != pages.end()) touched.push_back(g);
    for (const auto& s : d.ids_of<Section>()) touched.push_back(s);
    return touched;
}

void drop_pages(Doc& d, const std::vector<Doc::Id>& pages) {
    const auto secs = d.ids_of<Section>();
    {
        const auto order = d.pages();
        const auto gone = [&](const Doc::Id& p) {
            return std::find(pages.begin(), pages.end(), p) != pages.end();
        };
        for (const auto& sid : secs) {
            Section s = *d.as<Section>(sid);
            if (!gone(s.start_page)) continue;
            auto it = std::find(order.begin(), order.end(), s.start_page);
            Doc::Id next;
            for (++it; it != order.end(); ++it) {
                if (gone(*it)) continue;
                // A survivor still in this section's run (before the next section starts)?
                bool other = false;
                for (const auto& o : secs)
                    if (o != sid && d.as<Section>(o)->start_page == *it) other = true;
                if (!other) next = *it;
                break;
            }
            if (next.empty()) d.put(sid, std::nullopt);
            else { s.start_page = next; d.put(sid, s); }
        }
        for (const auto& g : d.ids_of<Guide>())   // s256: a page's guides go with it
            if (gone(d.as<Guide>(g)->owner)) d.put(g, std::nullopt);
        for (const auto& p : pages) {
            for (const auto& f : d.frames_on(p)) d.put(f, std::nullopt);
            d.put(p, std::nullopt);
        }
    }
}

bool remove_pages(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids) {
    const auto pages = only_pages(d, ids);
    if (pages.empty() || pages.size() >= d.pages().size()) return false;   // a document keeps one page
    return j.run("Delete " + plural(pages.size(), "page", "pages"), page_removal_ids(d, pages), [&] { drop_pages(d, pages); });
}

bool move_pages(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const Doc::Id& after) {
    const auto pages = only_pages(d, ids);
    if (pages.empty() || std::find(pages.begin(), pages.end(), after) != pages.end()) return false;
    return j.run("Move " + plural(pages.size(), "page", "pages"), pages, [&] {
        // Lay them out, in order, into the gap after `after` (or at the front).
        const auto rest = [&] {
            std::vector<Doc::Id> r;
            for (const auto& p : d.pages())
                if (std::find(pages.begin(), pages.end(), p) == pages.end()) r.push_back(p);
            return r;
        }();
        double lo = 0, hi = 0;
        if (after.empty()) {
            hi = rest.empty() ? 1.0 : d.as<Page>(rest.front())->pos;
            lo = hi - 1.0;
        } else {
            const auto it = std::find(rest.begin(), rest.end(), after);
            lo = d.as<Page>(after)->pos;
            hi = (it + 1 == rest.end()) ? lo + 1.0 : d.as<Page>(*(it + 1))->pos;
        }
        const double step = (hi - lo) / static_cast<double>(pages.size() + 1);
        double at = lo;
        for (const auto& p : pages) {
            Page pg = *d.as<Page>(p);
            at += step;
            pg.pos = at;
            d.put(p, pg);
        }
    });
}

bool edit_page_margins(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::string& label,
                       const std::function<void(Margins&)>& f) {
    return edit_pages(j, d, ids, label, [&](Page& p) {
        if (!p.margins) {   // from what it uses now
            const Master* m = nullptr;
            for (const auto& mid : d.ids_of<Master>()) if (mid == p.master) m = d.as<Master>(mid);
            p.margins = m ? m->margins : Margins{};
        }
        f(*p.margins);
    });
}

bool reset_page_margins(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids) {
    return edit_pages(j, d, ids, "Margins from the master", [](Page& p) { p.margins.reset(); });
}

bool set_master(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const Doc::Id& master) {
    if (!master.empty() && !d.as<Master>(master)) return false;
    return edit_pages(j, d, ids, "Apply master " + master_label(d, master),
                      [&](Page& p) { p.master = master; });
}

bool set_page_size(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const SizePreset& sz) {
    return edit_pages(j, d, ids, "Page size " + size_text(sz.w, sz.h, sz.folds.size()), [&](Page& p) {
        p.w = sz.w;
        p.h = sz.h;
        p.folds = sz.folds;
    });
}

Doc::Id add_section(DocJournal& j, Doc& d, const Doc::Id& start_page, const std::string& name,
                    Numbering n, int start_at) {
    if (!d.as<Page>(start_page)) return {};
    for (const auto& s : d.ids_of<Section>())
        if (d.as<Section>(s)->start_page == start_page) return {};   // one section per start
    Doc::Id made;
    j.run("New section “" + name + "”", {}, [&] {
        made = d.fresh_id("section");
        Section s;
        s.name = name;
        s.start_page = start_page;
        s.numbering = n;
        s.start_at = start_at;
        s.master = d.as<Page>(start_page)->master;
        d.put(made, s);
        return std::vector<Doc::Id>{made};
    });
    return made;
}

bool set_numbering(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, Numbering n) {
    return edit_sections(j, d, ids, "Numbering " + numbering_text(n), [&](Section& s) { s.numbering = n; });
}

bool set_starts(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, Side side) {
    return edit_sections(j, d, ids, "Section starts " + side_text(side), [&](Section& s) { s.starts = side; });
}

bool remove_section(DocJournal& j, Doc& d, const Doc::Id& section) {
    const auto* s = d.as<Section>(section);
    if (!s) return false;
    return j.run("Delete section “" + s->name + "”", {section},
                 [&] { d.put(section, std::nullopt); });
}

bool rename_section(DocJournal& j, Doc& d, const Doc::Id& section, const std::string& name) {
    std::string n = name;
    while (!n.empty() && (n.back() == ' ' || n.back() == '\t')) n.pop_back();
    while (!n.empty() && (n.front() == ' ' || n.front() == '\t')) n.erase(n.begin());
    if (n.empty() || !d.as<Section>(section)) return false;
    return edit_sections(j, d, {section}, "Rename section \u201c" + n + "\u201d", [&](Section& s) { s.name = n; });
}

bool set_section_start_at(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, int start_at) {
    if (start_at < 1) return false;
    return edit_sections(j, d, ids, "Start numbering at " + std::to_string(start_at), [&](Section& s) { s.start_at = start_at; });
}

bool set_section_master(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const Doc::Id& master) {
    if (!master.empty() && !d.as<Master>(master)) return false;
    return edit_sections(j, d, ids, "Section master", [&](Section& s) { s.master = master; });
}

Doc::Id neighbour_page(const Doc& d, const std::vector<Doc::Id>& gone) {
    const auto order = d.pages();
    const auto is_gone = [&](const Doc::Id& p) { return std::find(gone.begin(), gone.end(), p) != gone.end(); };
    int last = -1;
    for (int i = 0; i < static_cast<int>(order.size()); ++i)
        if (is_gone(order[static_cast<std::size_t>(i)])) last = i;
    if (last < 0) return {};
    for (int i = last + 1; i < static_cast<int>(order.size()); ++i)
        if (!is_gone(order[static_cast<std::size_t>(i)])) return order[static_cast<std::size_t>(i)];
    for (int i = last - 1; i >= 0; --i)
        if (!is_gone(order[static_cast<std::size_t>(i)])) return order[static_cast<std::size_t>(i)];
    return {};
}

bool move_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, double dx, double dy,
                 const std::string& merge_key) {
    std::vector<Doc::Id> frames;
    for (const auto& id : ids) if (d.as<Frame>(id)) frames.push_back(id);
    if (frames.empty() || (dx == 0 && dy == 0)) return false;
    return j.run("Move " + plural(frames.size(), "frame", "frames"), frames, [&] {
        for (const auto& id : frames) {
            Frame f = *d.as<Frame>(id);
            f.x += dx;
            f.y += dy;
            d.put(id, f);
        }
    }, merge_key);
}

void frames_begin(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::string& label) {
    std::vector<Doc::Id> frames;
    for (const auto& id : ids) if (d.as<Frame>(id)) frames.push_back(id);
    if (!frames.empty()) j.begin(label, frames);
}

void frames_set(DocJournal& j, Doc& d, const Doc::Id& id, const Rect& r) {
    const auto* f0 = d.as<Frame>(id);
    if (!f0) return;
    Frame f = *f0;
    if (f.x == r.x && f.y == r.y && f.w == r.w && f.h == r.h) return;
    // Through the door even mid-drag: inside the open gesture this just writes.
    j.run("Frame bounds", {id}, [&] {
        f.x = r.x; f.y = r.y; f.w = r.w; f.h = r.h;
        d.put(id, f);
    });
}

bool frames_end(DocJournal& j) { return j.commit(); }

int frames_rehome(DocJournal& j, Doc& d, const std::vector<Placed>& pl, const std::vector<Doc::Id>& ids) {
    int n = 0;
    for (const auto& id : ids) {
        const auto* f = d.as<Frame>(id);
        if (!f || !d.as<Page>(f->owner)) continue;
        const auto from = std::find_if(pl.begin(), pl.end(), [&](const Placed& p) { return p.id == f->owner; });
        if (from == pl.end()) continue;
        const double cx = from->r.x + f->x + f->w / 2, cy = from->r.y + f->y + f->h / 2;
        const auto to = std::find_if(pl.begin(), pl.end(), [&](const Placed& p) {
            return !p.master && d.as<Page>(p.id) && p.id != f->owner && p.r.contains(cx, cy);
        });
        if (to == pl.end()) continue;
        Frame g = *f;
        g.owner = to->id;
        g.x = from->r.x + f->x - to->r.x;
        g.y = from->r.y + f->y - to->r.y;
        g.overrides.clear();   // a page's override moved off its page is just a frame
        j.run("Move to page", {id}, [&] { d.put(id, g); });
        ++n;
    }
    return n;
}

Doc::Id add_frame(DocJournal& j, Doc& d, const Doc::Id& owner, FrameKind kind, const Rect& r,
                  int columns, double gutter, bool across, ShapeKind shape) {
    if (!d.as<Page>(owner) && !d.as<Master>(owner)) return {};
    if (r.w < 1 || r.h < 1) return {};
    static const char* what[] = {"text frame", "image frame", "shape"};
    const bool oval = kind == FrameKind::Shape && shape == ShapeKind::Oval;   // s197
    Doc::Id made;
    j.run(oval ? std::string("Draw oval") : std::string("Draw ") + what[static_cast<int>(kind)], {}, [&] {
        std::vector<Doc::Id> ids;
        Frame f;
        f.owner = owner;
        f.kind = kind;
        f.x = r.x; f.y = r.y; f.w = r.w; f.h = r.h;
        if (const auto* m = d.as<Master>(owner)) f.across = across && m->facing && m->folds.empty();   // s155
        if (kind == FrameKind::Text) { f.columns = std::max(1, columns); f.gutter = gutter; }
        if (kind == FrameKind::Shape)   // s016: a new shape is outlined in black, so it prints
            for (const auto& sw : d.ids_of<Swatch>())
                if (d.as<Swatch>(sw)->name == "Black") { f.stroke = sw; break; }
        if (oval) f.shape = ShapeKind::Oval;
        double z = 0;   // on top of the owner's frames
        for (const auto& o : d.frames_on(owner)) z = std::max(z, d.as<Frame>(o)->z);
        f.z = z + 1;
        f.layer = d.active_layer();   // s305: on the layer being worked on
        if (kind == FrameKind::Text) {
            Doc::Id style;
            for (const auto& s : d.ids_of<Style>())
                if (d.as<Style>(s)->kind == StyleKind::Paragraph) { style = s; break; }
            const Doc::Id story = d.fresh_id("story");
            d.put(story, Story{"Story " + story.substr(story.find('.') + 1), {{style, ""}}});
            ids.push_back(story);
            f.story = story;
        }
        made = d.fresh_id("frame");
        d.put(made, f);
        ids.push_back(made);
        return ids;
    });
    return made;
}

// ── s281: duplicates (X1) ───────────────────────────────────────────────────
namespace {
// Frames of `story` in thread order (the head: no frame's next is it).
std::vector<Doc::Id> thread_of(const Doc& d, const Doc::Id& story) {
    std::vector<Doc::Id> all;
    std::set<Doc::Id> pointed;
    for (const auto& id : d.ids_of<Frame>()) {
        const auto* f = d.as<Frame>(id);
        if (f->kind != FrameKind::Text || f->story != story) continue;
        all.push_back(id);
        if (!f->next.empty()) pointed.insert(f->next);
    }
    std::vector<Doc::Id> out;
    for (const auto& id : all) {
        if (pointed.count(id)) continue;
        std::set<Doc::Id> seen;
        for (Doc::Id at = id; !at.empty() && !seen.count(at); at = d.as<Frame>(at) ? d.as<Frame>(at)->next : Doc::Id{}) {
            seen.insert(at);
            out.push_back(at);
        }
    }
    for (const auto& id : all)   // a loop or a stray: at the end, as found
        if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
    return out;
}
}  // namespace

FrameClip clip_frames(const Doc& d, const std::vector<Doc::Id>& frames) {
    FrameClip c;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (!f || c.frames.count(id)) continue;
        c.order.push_back(id);
        c.frames[id] = *f;
        if (f->kind == FrameKind::Text && !f->story.empty() && !c.stories.count(f->story))
            if (const auto* st = d.as<Story>(f->story)) c.stories[f->story] = *st;
    }
    if (c.order.empty()) return c;
    c.owner = c.frames[c.order.front()].owner;
    for (const auto& [sid, st] : c.stories) {
        (void)st;
        for (const auto& f : thread_of(d, sid)) if (c.frames.count(f)) c.threads[sid].push_back(f);
    }
    bool first = true;
    for (const auto& id : c.order) {
        const auto& f = c.frames[id];
        if (f.owner != c.owner) continue;
        const Rect r{f.x, f.y, f.w, f.h};
        if (first) { c.bounds = r; first = false; continue; }
        const double x1 = std::max(c.bounds.x + c.bounds.w, r.x + r.w), y1 = std::max(c.bounds.y + c.bounds.h, r.y + r.h);
        c.bounds.x = std::min(c.bounds.x, r.x);
        c.bounds.y = std::min(c.bounds.y, r.y);
        c.bounds.w = x1 - c.bounds.x;
        c.bounds.h = y1 - c.bounds.y;
    }
    return c;
}

std::vector<Doc::Id> paste_clip_into(Doc& d, const FrameClip& clip, double dx, double dy,
                                     const std::map<Doc::Id, Doc::Id>& owners, const Doc::Id& onto, std::vector<Doc::Id>& made) {
    if (clip.order.empty()) return {};
    // The anchors there are (new ones mustn't take an id in use).
    std::set<std::string> anchors;
    for (const auto& sid : d.ids_of<Story>())
        for (const auto& p : d.as<Story>(sid)->paras)
            for (const auto& a : p.anchors) anchors.insert(a);
    int next_anchor = 1;
    const auto new_anchor = [&] {
        std::string id;
        do { id = "anchor." + std::to_string(next_anchor++); } while (anchors.count(id));
        anchors.insert(id);
        return id;
    };
    // Each story once: its copy, its anchors renamed, references inside it following.
    std::map<Doc::Id, Doc::Id> story_copy;
    for (const auto& [sid, st] : clip.stories) {
        Story c = st;
        c.name = st.name + " copy";
        std::map<std::string, std::string> renamed;
        for (auto& p : c.paras)
            for (auto& a : p.anchors) if (!a.empty()) { const auto n = new_anchor(); renamed[a] = n; a = n; }
        for (auto& p : c.paras)
            for (auto& r : p.refs) {
                if (auto it = renamed.find(r.target); it != renamed.end()) r.target = it->second;
                for (auto& m : r.more) if (auto it = renamed.find(m); it != renamed.end()) m = it->second;
            }
        const Doc::Id cid = d.fresh_id("story");
        d.put(cid, c);
        story_copy[sid] = cid;
    }
    // The frames: on top of their (new) owner's, in their own stacking order.
    std::vector<Doc::Id> by_z = clip.order;
    std::stable_sort(by_z.begin(), by_z.end(), [&](const Doc::Id& a, const Doc::Id& b) { return clip.frames.at(a).z < clip.frames.at(b).z; });
    std::map<Doc::Id, double> top;
    std::map<Doc::Id, Doc::Id> frame_copy;
    for (const auto& id : by_z) {
        Frame c = clip.frames.at(id);
        if (!onto.empty()) c.owner = onto;
        else if (auto it = owners.find(c.owner); it != owners.end()) c.owner = it->second;
        if (!d.as<Page>(c.owner) && !d.as<Master>(c.owner)) continue;   // its page is gone
        if (!top.count(c.owner)) {
            double z = 0;
            for (const auto& o : d.frames_on(c.owner)) z = std::max(z, d.as<Frame>(o)->z);
            top[c.owner] = z;
        }
        c.z = (top[c.owner] += 1);
        c.x += dx;
        c.y += dy;
        c.overrides.clear();
        c.next.clear();
        if (c.kind == FrameKind::Text)
            if (auto it = story_copy.find(c.story); it != story_copy.end()) c.story = it->second;
        const Doc::Id nid = d.fresh_id("frame");
        d.put(nid, c);
        frame_copy[id] = nid;
    }
    // Threads: the copies of each story's frames, in the story's order.
    for (const auto& [old_story, new_story] : story_copy) {
        Doc::Id prev;
        if (auto t = clip.threads.find(old_story); t != clip.threads.end())
            for (const auto& f : t->second) {
                const auto it = frame_copy.find(f);
                if (it == frame_copy.end()) continue;
                if (!prev.empty()) {
                    Frame pf = *d.as<Frame>(prev);
                    pf.next = it->second;
                    d.put(prev, pf);
                }
                prev = it->second;
            }
        made.push_back(new_story);
    }
    std::vector<Doc::Id> out;
    for (const auto& id : clip.order) if (auto it = frame_copy.find(id); it != frame_copy.end()) out.push_back(it->second);
    made.insert(made.begin(), out.begin(), out.end());
    return out;
}

std::vector<Doc::Id> copy_frames_into(Doc& d, const std::vector<Doc::Id>& frames, double dx, double dy,
                                      const std::map<Doc::Id, Doc::Id>& owners, std::vector<Doc::Id>& made) {
    return paste_clip_into(d, clip_frames(d, frames), dx, dy, owners, {}, made);
}

std::vector<Doc::Id> paste_frames(DocJournal& j, Doc& d, const FrameClip& clip, const Doc::Id& onto, double dx, double dy) {
    if (clip.order.empty() || (!d.as<Page>(onto) && !d.as<Master>(onto))) return {};
    std::vector<Doc::Id> out;
    const std::size_t n = clip.order.size();
    j.run(n == 1 ? std::string("Paste frame") : "Paste " + std::to_string(n) + " frames", {}, [&] {
        std::vector<Doc::Id> made;
        out = paste_clip_into(d, clip, dx, dy, {}, onto, made);
        return made;
    });
    return out;
}

// ── s299 - s301: align, distribute, group, lock ──────────────────────────────
namespace {
struct Unit { std::vector<Doc::Id> ids; Rect r; };   // a group's frames together, or one frame -- layout coordinates
std::vector<Unit> units_of(const Doc& d, const std::vector<Placed>& pl, const std::vector<Doc::Id>& frames) {
    std::vector<Unit> out;
    std::map<std::string, std::size_t> by_group;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (!f || frame_held(d, *f)) continue;
        const Rect r = frame_in_layout(d, pl, id);
        if (r.w <= 0 && r.h <= 0) continue;
        if (!f->group.empty()) {
            if (auto it = by_group.find(f->group); it != by_group.end()) {
                auto& u = out[it->second];
                u.ids.push_back(id);
                u.r = u.r.unite(r);
                continue;
            }
            by_group[f->group] = out.size();
        }
        out.push_back({{id}, r});
    }
    return out;
}
double edge_of(const Rect& r, int e) {
    switch (e) {
    case 0: return r.x;
    case 1: return r.cx();
    case 2: return r.r();
    case 3: return r.y;
    case 4: return r.cy();
    default: return r.b();
    }
}
std::string fresh_group(const Doc& d) {
    int n = 0;
    for (const auto& id : d.ids_of<Frame>()) {
        const auto& g = d.as<Frame>(id)->group;
        if (g.rfind("group.", 0) == 0) n = std::max(n, std::atoi(g.c_str() + 6));
    }
    return "group." + std::to_string(n + 1);
}
// Every frame of each unit moved by its own (dx, dy) -- one step.
bool move_units(DocJournal& j, Doc& d, const std::vector<Unit>& us, const std::vector<std::pair<double, double>>& by, const std::string& label) {
    std::vector<Doc::Id> ids;
    bool any = false;
    for (std::size_t k = 0; k < us.size(); ++k) {
        if (std::abs(by[k].first) < 1e-6 && std::abs(by[k].second) < 1e-6) continue;
        any = true;
        ids.insert(ids.end(), us[k].ids.begin(), us[k].ids.end());
    }
    if (!any) return false;
    return j.run(label, ids, [&] {
        for (std::size_t k = 0; k < us.size(); ++k)
            for (const auto& id : us[k].ids) {
                Frame f = *d.as<Frame>(id);
                f.x += by[k].first;
                f.y += by[k].second;
                d.put(id, f);
            }
    });
}
}  // namespace

bool align_frames(DocJournal& j, Doc& d, const std::vector<Placed>& pl, const std::vector<Doc::Id>& frames, int edge, AlignTo to) {
    const auto us = units_of(d, pl, frames);
    if (us.empty() || edge < 0 || edge > 5) return false;
    Rect target;
    if (to == AlignTo::Selection) {
        if (us.size() < 2) return false;
        target = us.front().r;
        for (const auto& u : us) target = target.unite(u.r);
    } else {
        const auto* f = d.as<Frame>(us.front().ids.front());
        const Placed* p = nullptr;
        for (const auto& q : pl) if (q.id == f->owner) { p = &q; break; }
        if (!p) return false;
        if (to == AlignTo::Page) target = p->r;
        else {
            const Rect m = margin_rect(d, f->owner, p->side == Side::Any ? Side::Right : p->side);
            target = {p->r.x + m.x, p->r.y + m.y, m.w, m.h};
        }
    }
    const bool across = edge <= 2;
    std::vector<std::pair<double, double>> by;
    for (const auto& u : us) {
        const double delta = edge_of(target, edge) - edge_of(u.r, edge);
        by.push_back(across ? std::pair{delta, 0.0} : std::pair{0.0, delta});
    }
    static const char* names[] = {"Align left", "Align centres", "Align right", "Align tops", "Align middles", "Align bottoms"};
    return move_units(j, d, us, by, names[edge]);
}

bool distribute_frames(DocJournal& j, Doc& d, const std::vector<Placed>& pl, const std::vector<Doc::Id>& frames, int how) {
    auto us = units_of(d, pl, frames);
    if (us.size() < 3 || how < 0 || how > 3) return false;
    const bool across = how == 0 || how == 2;
    std::vector<std::size_t> order(us.size());
    for (std::size_t k = 0; k < order.size(); ++k) order[k] = k;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return across ? us[a].r.cx() < us[b].r.cx() : us[a].r.cy() < us[b].r.cy();
    });
    std::vector<std::pair<double, double>> by(us.size(), {0.0, 0.0});
    const auto& first = us[order.front()].r;
    const auto& last = us[order.back()].r;
    const std::size_t n = order.size();
    if (how <= 1) {   // centres evenly
        const double a = across ? first.cx() : first.cy(), b = across ? last.cx() : last.cy();
        for (std::size_t k = 1; k + 1 < n; ++k) {
            const auto& r = us[order[k]].r;
            const double want = a + (b - a) * static_cast<double>(k) / static_cast<double>(n - 1);
            const double delta = want - (across ? r.cx() : r.cy());
            by[order[k]] = across ? std::pair{delta, 0.0} : std::pair{0.0, delta};
        }
    } else {   // even gaps between them
        double total = 0;
        for (const auto i : order) total += across ? us[i].r.w : us[i].r.h;
        const double span = across ? last.r() - first.x : last.b() - first.y;
        const double gap = (span - total) / static_cast<double>(n - 1);
        double at = (across ? first.r() : first.b()) + gap;
        for (std::size_t k = 1; k + 1 < n; ++k) {
            const auto& r = us[order[k]].r;
            const double delta = at - (across ? r.x : r.y);
            by[order[k]] = across ? std::pair{delta, 0.0} : std::pair{0.0, delta};
            at += (across ? r.w : r.h) + gap;
        }
    }
    static const char* names[] = {"Distribute centres across", "Distribute centres down", "Distribute spacing across", "Distribute spacing down"};
    return move_units(j, d, us, by, names[how]);
}

bool group_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames) {
    std::vector<Doc::Id> ids;
    for (const auto& id : frames) if (d.as<Frame>(id) && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    if (ids.size() < 2) return false;
    const auto g = fresh_group(d);
    return j.run("Group", ids, [&] {
        for (const auto& id : ids) {
            Frame f = *d.as<Frame>(id);
            f.group = g;
            d.put(id, f);
        }
    });
}

bool ungroup_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames) {
    std::set<std::string> gs;
    for (const auto& id : frames) if (const auto* f = d.as<Frame>(id); f && !f->group.empty()) gs.insert(f->group);
    if (gs.empty()) return false;
    std::vector<Doc::Id> ids;
    for (const auto& id : d.ids_of<Frame>()) if (gs.count(d.as<Frame>(id)->group)) ids.push_back(id);
    return j.run("Ungroup", ids, [&] {
        for (const auto& id : ids) {
            Frame f = *d.as<Frame>(id);
            f.group.clear();
            d.put(id, f);
        }
    });
}

bool lock_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, bool lock) {
    std::vector<Doc::Id> ids;
    for (const auto& id : frames) if (const auto* f = d.as<Frame>(id); f && f->locked != lock) ids.push_back(id);
    if (ids.empty()) return false;
    return j.run(lock ? "Lock" : "Unlock", ids, [&] {
        for (const auto& id : ids) {
            Frame f = *d.as<Frame>(id);
            f.locked = lock;
            d.put(id, f);
        }
    });
}

int unlock_all(DocJournal& j, Doc& d, const std::vector<Doc::Id>& owners) {
    std::vector<Doc::Id> ids;
    for (const auto& o : owners)
        for (const auto& f : d.frames_on(o)) if (d.as<Frame>(f)->locked) ids.push_back(f);
    if (ids.empty() || !lock_frames(j, d, ids, false)) return 0;
    return static_cast<int>(ids.size());
}

// ── s305: layers ─────────────────────────────────────────────────────────────
std::vector<Doc::Id> layers(const Doc& d) { return d.ids_of<Layer>(); }

int layer_rank(const Doc& d, const Doc::Id& layer) {
    const auto ls = d.ids_of<Layer>();
    const auto it = std::find(ls.begin(), ls.end(), layer);
    return it == ls.end() ? 0 : static_cast<int>(it - ls.begin());
}

const Layer* layer_of(const Doc& d, const Frame& f) {
    if (const auto* l = d.as<Layer>(f.layer)) return l;
    const auto ls = d.ids_of<Layer>();
    return ls.empty() ? nullptr : d.as<Layer>(ls.front());
}
bool frame_shown(const Doc& d, const Frame& f) { const auto* l = layer_of(d, f); return !l || l->visible; }
bool frame_held(const Doc& d, const Frame& f) {
    if (f.locked) return true;
    const auto* l = layer_of(d, f);
    return l && (l->locked || !l->visible);
}
bool frame_prints(const Doc& d, const Frame& f) { const auto* l = layer_of(d, f); return !l || (l->visible && l->print); }

int frames_on_layer(const Doc& d, const Doc::Id& layer) {
    const auto ls = d.ids_of<Layer>();
    if (ls.empty() || !d.as<Layer>(layer)) return 0;
    int n = 0;
    for (const auto& id : d.ids_of<Frame>()) {
        const auto& f = *d.as<Frame>(id);
        const Doc::Id on = d.as<Layer>(f.layer) ? f.layer : ls.front();
        if (on == layer) ++n;
    }
    return n;
}

const std::vector<LayerColor>& layer_colors() {   // s338
    static const std::vector<LayerColor> v{
        {"#4f8fe6", "Light Blue"}, {"#e63c3c", "Red"},      {"#2fae4f", "Green"},     {"#2f4fe6", "Blue"},
        {"#e0b520", "Yellow"},     {"#d63cd6", "Magenta"},  {"#22b8cc", "Cyan"},      {"#8c8c8c", "Gray"},
        {"#2b2b2b", "Black"},      {"#f08a24", "Orange"},   {"#1f7a3a", "Dark Green"}, {"#2f8f8f", "Teal"},
        {"#b48c5a", "Tan"},        {"#8a5a2b", "Brown"},    {"#8a4fd6", "Violet"},    {"#c9a227", "Gold"},
        {"#1f3a8a", "Dark Blue"},  {"#f07aa8", "Pink"},     {"#a88ff0", "Lavender"},  {"#a83a2a", "Brick Red"},
        {"#7a8a2a", "Olive Green"}};
    return v;
}

std::string layer_color_name(const std::string& hex) {   // s338
    if (hex.empty()) return "Usual";
    for (const auto& c : layer_colors()) if (hex == c.hex) return c.name;
    return "Custom";
}

bool layer_rgb(const Doc& d, const Frame& f, double rgb[3]) {   // s338
    const auto* l = layer_of(d, f);
    if (!l || l->color.size() != 7 || l->color[0] != '#') return false;
    unsigned v = 0;
    for (std::size_t i = 1; i < 7; ++i) {
        const char c = l->color[i];
        const int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (x < 0) return false;
        v = v * 16 + static_cast<unsigned>(x);
    }
    rgb[0] = ((v >> 16) & 0xff) / 255.0;
    rgb[1] = ((v >> 8) & 0xff) / 255.0;
    rgb[2] = (v & 0xff) / 255.0;
    return true;
}

Doc::Id add_layer(DocJournal& j, Doc& d, const std::string& name) {
    const auto ls = d.ids_of<Layer>();
    Doc::Id made, first;
    const auto fresh_name = [&](int extra) {
        std::set<std::string> taken;
        for (const auto& l : ls) taken.insert(d.as<Layer>(l)->name);
        for (int n = static_cast<int>(ls.size()) + 1 + extra;; ++n)
            if (!taken.count("Layer " + std::to_string(n))) return "Layer " + std::to_string(n);
    };
    std::vector<Doc::Id> ids;
    j.run("New Layer", ids, [&] {
        if (ls.empty()) {   // the document's frames were on a layer all along -- it gets a name
            first = d.fresh_id("layer");
            d.put(first, Layer{"Layer 1", 1.0, true, false, true, layer_colors()[0].hex});
        }
        made = d.fresh_id("layer");
        Layer l;
        l.name = name.empty() ? (ls.empty() ? std::string("Layer 2") : fresh_name(0)) : name;
        l.pos = d.pos_after<Layer>({});
        // s338: the next colour (one not yet taken, in order; all taken: by count)
        {
            std::set<std::string> used;
            for (const auto& x : d.ids_of<Layer>()) used.insert(d.as<Layer>(x)->color);
            const auto& cs = layer_colors();
            l.color = cs[d.ids_of<Layer>().size() % cs.size()].hex;
            for (const auto& c : cs)
                if (!used.count(c.hex)) { l.color = c.hex; break; }
        }
        d.put(made, l);
        return first.empty() ? std::vector<Doc::Id>{made} : std::vector<Doc::Id>{first, made};
    });
    d.set_active_layer(made);
    return made;
}

bool edit_layer(DocJournal& j, Doc& d, const Doc::Id& layer, const std::string& label, const std::function<void(Layer&)>& f) {
    const auto* l = d.as<Layer>(layer);
    if (!l) return false;
    Layer n = *l;
    f(n);
    n.pos = l->pos;
    if (n == *l) return false;
    return j.run(label, {layer}, [&] { d.put(layer, n); });
}

bool move_layer(DocJournal& j, Doc& d, const Doc::Id& layer, int index) {
    auto ls = d.ids_of<Layer>();
    const auto it = std::find(ls.begin(), ls.end(), layer);
    if (it == ls.end()) return false;
    const int from = static_cast<int>(it - ls.begin());
    index = std::clamp(index, 0, static_cast<int>(ls.size()) - 1);
    if (index == from) return false;
    ls.erase(it);
    ls.insert(ls.begin() + index, layer);
    return j.run("Move Layer", ls, [&] {
        for (std::size_t k = 0; k < ls.size(); ++k) {
            Layer l = *d.as<Layer>(ls[k]);
            l.pos = static_cast<double>(k + 1);
            d.put(ls[k], l);
        }
    });
}

bool move_layer_by(DocJournal& j, Doc& d, const Doc::Id& layer, const Doc::Id& onto, bool above) {   // s341
    if (layer == onto) return false;
    auto ls = d.ids_of<Layer>();
    if (std::find(ls.begin(), ls.end(), layer) == ls.end()) return false;
    ls.erase(std::remove(ls.begin(), ls.end(), layer), ls.end());
    const auto at = std::find(ls.begin(), ls.end(), onto);
    if (at == ls.end()) return false;
    const int idx = static_cast<int>(at - ls.begin());
    return move_layer(j, d, layer, above ? idx + 1 : idx);
}

bool delete_layer(DocJournal& j, Doc& d, const Doc::Id& layer, bool keep) {
    const auto ls = d.ids_of<Layer>();
    const auto it = std::find(ls.begin(), ls.end(), layer);
    if (it == ls.end() || ls.size() < 2) return false;
    const Doc::Id to = it == ls.begin() ? *(it + 1) : *(it - 1);
    std::vector<Doc::Id> on;
    for (const auto& id : d.ids_of<Frame>()) {
        const auto& f = *d.as<Frame>(id);
        const Doc::Id at = d.as<Layer>(f.layer) ? f.layer : ls.front();
        if (at == layer) on.push_back(id);
    }
    if (!keep && !on.empty()) {   // its frames go with it -- as Delete Frames does them (threads mended, stories with no frame gone)
        std::vector<Doc::Id> ids = d.ids_of<Frame>();   // (all a delete can touch: the frames, their stories and pictures)
        for (const auto& s2 : d.ids_of<Story>()) ids.push_back(s2);
        for (const auto& a : d.ids_of<Asset>()) ids.push_back(a);
        ids.push_back(layer);
        const bool done = j.run("Delete Layer", ids, [&] {
            delete_frames(j, d, on);
            d.put(layer, std::nullopt);
        });
        if (done && !d.as<Layer>(d.active_layer())) d.set_active_layer(to);
        return done;
    }
    std::vector<Doc::Id> ids = on;
    ids.push_back(layer);
    const bool done = j.run("Delete Layer", ids, [&] {
        for (const auto& id : on) {
            Frame f = *d.as<Frame>(id);
            f.layer = to;
            d.put(id, f);
        }
        d.put(layer, std::nullopt);
    });
    return done;
}

int move_to_layer(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, const Doc::Id& layer) {
    if (!d.as<Layer>(layer)) return 0;
    std::vector<Doc::Id> ids;
    for (const auto& id : with_groups(d, frames))
        if (const auto* f = d.as<Frame>(id); f && f->layer != layer) ids.push_back(id);
    if (ids.empty()) return 0;
    j.run("Move to Layer", ids, [&] {
        for (const auto& id : ids) {
            Frame f = *d.as<Frame>(id);
            f.layer = layer;
            d.put(id, f);
        }
    });
    return static_cast<int>(ids.size());
}

Doc::Id paste_text_frame(DocJournal& j, Doc& d, const Doc::Id& page, const Rect& r, const std::string& text) {
    if ((!d.as<Page>(page) && !d.as<Master>(page)) || r.w < 1) return {};
    std::string t = text;
    t.erase(std::remove(t.begin(), t.end(), '\r'), t.end());
    while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
    if (t.empty()) return {};
    Doc::Id made;
    j.run("Paste text", {}, [&] {
        std::vector<Doc::Id> ids;
        Doc::Id style;
        for (const auto& s : d.ids_of<Style>())
            if (d.as<Style>(s)->kind == StyleKind::Paragraph) { style = s; break; }
        Story st{"Pasted text", {}};
        std::size_t a = 0;
        for (;;) {
            const auto e = t.find('\n', a);
            std::string line = t.substr(a, e == std::string::npos ? std::string::npos : e - a);
            // the private marks this app's text uses never come from outside
            std::string clean;
            for (std::size_t i = 0; i < line.size();) {
                if (static_cast<unsigned char>(line[i]) == 0xEE && i + 2 < line.size() && static_cast<unsigned char>(line[i + 1]) == 0x80) { i += 3; continue; }
                clean += line[i++];
            }
            st.paras.push_back({style, clean});
            if (e == std::string::npos) break;
            a = e + 1;
        }
        const Doc::Id sid = d.fresh_id("story");
        d.put(sid, st);
        ids.push_back(sid);
        Frame f;
        f.owner = page;
        f.kind = FrameKind::Text;
        f.x = r.x; f.y = r.y; f.w = r.w; f.h = std::max(12.0, r.h);
        f.story = sid;
        f.autosize = true;   // its height follows the words
        double z = 0;
        for (const auto& o : d.frames_on(page)) z = std::max(z, d.as<Frame>(o)->z);
        f.z = z + 1;
        f.layer = d.active_layer();   // s305
        made = d.fresh_id("frame");
        d.put(made, f);
        ids.push_back(made);
        return ids;
    });
    return made;
}

std::string frames_text(const Doc& d, const std::vector<Doc::Id>& frames) {
    std::string out;
    std::set<Doc::Id> done;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (!f || f->kind != FrameKind::Text || f->story.empty() || !done.insert(f->story).second) continue;
        const auto* st = d.as<Story>(f->story);
        if (!st) continue;
        if (!out.empty()) out += "\n\n";
        for (std::size_t k = 0; k < st->paras.size(); ++k) {
            if (k) out += '\n';
            const auto& t = st->paras[k].text;
            for (std::size_t i = 0; i < t.size();) {
                if (static_cast<unsigned char>(t[i]) == 0xEE && i + 2 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0x80) { i += 3; continue; }
                out += t[i++];
            }
        }
    }
    return out;
}

std::vector<Doc::Id> step_repeat(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, int count, double dx, double dy) {
    const auto clip = clip_frames(d, frames);
    if (clip.empty() || count < 1) return {};
    count = std::min(count, 500);
    std::vector<Doc::Id> out;
    j.run("Step and repeat " + std::to_string(count) + "\u00d7", {}, [&] {
        std::vector<Doc::Id> made;
        for (int k = 1; k <= count; ++k) {
            const auto one = paste_clip_into(d, clip, k * dx, k * dy, {}, {}, made);
            out.insert(out.end(), one.begin(), one.end());
        }
        return made;
    });
    return out;
}

std::vector<Doc::Id> duplicate_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, double dx, double dy,
                                      const std::map<Doc::Id, Doc::Id>& owners) {
    std::size_t n = 0;
    for (const auto& id : frames) n += d.as<Frame>(id) ? 1 : 0;
    if (n == 0) return {};
    std::vector<Doc::Id> out;
    j.run(n == 1 ? std::string("Duplicate frame") : "Duplicate " + std::to_string(n) + " frames", {}, [&] {
        std::vector<Doc::Id> made;
        out = copy_frames_into(d, frames, dx, dy, owners, made);
        return made;
    });
    return out;
}

// ── s197: shapes ────────────────────────────────────────────────────────────
namespace {
constexpr double kKappa = 0.5522847498307936;   // a quarter circle's handles, as a fraction of its radius
// A path point's coordinates in the box (and back).
PathPoint to_abs(const PathPoint& p, const Frame& f, double dx, double dy) {
    PathPoint q = p;
    const double X = f.x + dx, Y = f.y + dy;
    q.x = X + p.x * f.w;   q.y = Y + p.y * f.h;
    q.ix = X + p.ix * f.w; q.iy = Y + p.iy * f.h;
    q.ox = X + p.ox * f.w; q.oy = Y + p.oy * f.h;
    return q;
}
bool straight(const PathPoint& a, const PathPoint& b) {
    return a.ox == a.x && a.oy == a.y && b.ix == b.x && b.iy == b.y;
}
XY bez(XY p0, XY p1, XY p2, XY p3, double t) {
    const double u = 1 - t;
    const double a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, e = t * t * t;
    return {a * p0.x + b * p1.x + c * p2.x + e * p3.x, a * p0.y + b * p1.y + c * p2.y + e * p3.y};
}
// The ops for absolute points (a path or an oval's four).
std::vector<OutlineOp> ops_of(const std::vector<PathPoint>& P, bool open, const std::vector<int>& subs = {}) {
    std::vector<OutlineOp> out;
    if (P.empty()) return out;
    for (const auto r : sub_ranges(static_cast<int>(P.size()), subs)) {   // s211: each subpath
        const int n = r.b - r.a;
        if (n < 1) continue;
        out.push_back({'M', {P[static_cast<std::size_t>(r.a)].x, P[static_cast<std::size_t>(r.a)].y}});
        const int segs = open ? n - 1 : n;
        for (int i = 0; i < segs; ++i) {
            const auto& a = P[static_cast<std::size_t>(r.a + i)];
            const auto& b = P[static_cast<std::size_t>(r.a + (i + 1) % n)];
            if (straight(a, b)) out.push_back({'L', {b.x, b.y}});
            else                out.push_back({'C', {a.ox, a.oy, b.ix, b.iy, b.x, b.y}});
        }
        if (!open) out.push_back({'Z', {}});
    }
    return out;
}
std::vector<PathPoint> oval_points(const Frame& f, double dx, double dy) {
    const double cx = f.x + dx + f.w / 2, cy = f.y + dy + f.h / 2, rx = f.w / 2, ry = f.h / 2;
    const double kx = rx * kKappa, ky = ry * kKappa;
    // top, right, bottom, left -- clockwise on the page (y down)
    return {
        {cx, cy - ry, cx - kx, cy - ry, cx + kx, cy - ry, true},
        {cx + rx, cy, cx + rx, cy - ky, cx + rx, cy + ky, true},
        {cx, cy + ry, cx + kx, cy + ry, cx - kx, cy + ry, true},
        {cx - rx, cy, cx - rx, cy + ky, cx - rx, cy - ky, true},
    };
}
}  // namespace

bool has_outline(const Frame& f) {   // s209: any frame -- a picture cut to an oval, text flowing in a star
    return f.shape == ShapeKind::Oval || (f.shape == ShapeKind::Path && f.path.size() >= 2);
}

std::vector<PathPoint> path_points(const Frame& f) {
    std::vector<PathPoint> out;
    out.reserve(f.path.size());
    for (const auto& p : f.path) out.push_back(to_abs(p, f, 0, 0));
    return out;
}

std::vector<OutlineOp> outline_ops(const Frame& f, double dx, double dy) {
    if (has_outline(f)) {
        if (f.shape == ShapeKind::Oval) return ops_of(oval_points(f, dx, dy), false);
        std::vector<PathPoint> P;
        for (const auto& p : f.path) P.push_back(to_abs(p, f, dx, dy));
        return ops_of(P, f.open, f.subs);
    }
    const double x = f.x + dx, y = f.y + dy;
    if (const double r = std::min({f.radius, f.w / 2, f.h / 2}); r > 0) {   // s205: rounded corners
        const double k = r * (1 - kKappa), X = x + f.w, Y = y + f.h;
        return {{'M', {x + r, y}}, {'L', {X - r, y}}, {'C', {X - k, y, X, y + k, X, y + r}},
                {'L', {X, Y - r}}, {'C', {X, Y - k, X - k, Y, X - r, Y}},
                {'L', {x + r, Y}}, {'C', {x + k, Y, x, Y - k, x, Y - r}},
                {'L', {x, y + r}}, {'C', {x, y + k, x + k, y, x + r, y}}, {'Z', {}}};
    }
    return {{'M', {x, y}}, {'L', {x + f.w, y}}, {'L', {x + f.w, y + f.h}}, {'L', {x, y + f.h}}, {'Z', {}}};
}

std::vector<std::vector<XY>> outline_polys(const Frame& f, double tol) {
    std::vector<std::vector<XY>> out;
    XY cur{};
    for (const auto& o : outline_ops(f)) {
        switch (o.op) {
        case 'M': out.push_back({XY{o.v[0], o.v[1]}}); cur = {o.v[0], o.v[1]}; break;
        case 'L': if (!out.empty()) out.back().push_back({o.v[0], o.v[1]}); cur = {o.v[0], o.v[1]}; break;
        case 'C': {
            if (out.empty()) break;
            const XY p1{o.v[0], o.v[1]}, p2{o.v[2], o.v[3]}, p3{o.v[4], o.v[5]};
            // Steps from the control polygon's length: each chord within tol.
            const double len = std::hypot(p1.x - cur.x, p1.y - cur.y) + std::hypot(p2.x - p1.x, p2.y - p1.y) +
                               std::hypot(p3.x - p2.x, p3.y - p2.y);
            const int n = std::clamp(static_cast<int>(std::ceil(std::sqrt(len / std::max(0.01, tol)) * 1.5)), 2, 200);
            for (int k = 1; k <= n; ++k) out.back().push_back(bez(cur, p1, p2, p3, static_cast<double>(k) / n));
            cur = p3;
            break;
        }
        default: break;   // 'Z': a polygon closes itself
        }
    }
    return out;
}

Rect path_bounds(const std::vector<PathPoint>& abs, bool open) {
    if (abs.empty()) return {};
    Frame f;
    f.kind = FrameKind::Shape;
    f.shape = ShapeKind::Path;
    f.w = f.h = 1;   // the identity box: the points stay as they are
    f.path = abs;
    f.open = open;
    double x0 = abs[0].x, y0 = abs[0].y, x1 = x0, y1 = y0;
    for (const auto& poly : outline_polys(f, 0.05))
        for (const auto& q : poly) { x0 = std::min(x0, q.x); y0 = std::min(y0, q.y); x1 = std::max(x1, q.x); y1 = std::max(y1, q.y); }
    return Rect::from_corners(x0, y0, x1, y1);
}

void set_path(Frame& f, const std::vector<PathPoint>& abs, bool open) {   // s209: its kind kept (a shaped picture stays one)
    const Rect b = path_bounds(abs, open);
    f.shape = ShapeKind::Path;
    f.open = open;
    f.x = b.x; f.y = b.y; f.w = b.w; f.h = b.h;
    // A side with no size (a level line): the points sit at 0 across it.
    const auto nx = [&](double v) { return b.w > 1e-9 ? (v - b.x) / b.w : 0.0; };
    const auto ny = [&](double v) { return b.h > 1e-9 ? (v - b.y) / b.h : 0.0; };
    f.path.clear();
    for (const auto& p : abs)
        f.path.push_back({nx(p.x), ny(p.y), nx(p.ix), ny(p.iy), nx(p.ox), ny(p.oy), p.smooth});
}

PathPoint corner_point(double x, double y) { return {x, y, x, y, x, y, false}; }

Doc::Id add_path(DocJournal& j, Doc& d, const Doc::Id& owner, const std::vector<PathPoint>& abs, bool open, bool across,
                 const std::string& label) {
    if (!d.as<Page>(owner) && !d.as<Master>(owner)) return {};
    if (abs.size() < 2) return {};
    const Rect b = path_bounds(abs, open);
    if (b.w < 1 && b.h < 1) return {};
    bool line = open && abs.size() == 2;
    for (const auto& p : abs) if (!(p.ix == p.x && p.iy == p.y && p.ox == p.x && p.oy == p.y)) line = false;
    Doc::Id made;
    j.run(!label.empty() ? label : line ? "Draw line" : "Draw path", {}, [&] {
        Frame f;
        f.owner = owner;
        f.kind = FrameKind::Shape;
        set_path(f, abs, open);
        if (const auto* m = d.as<Master>(owner)) f.across = across && m->facing && m->folds.empty();
        for (const auto& sw : d.ids_of<Swatch>())
            if (d.as<Swatch>(sw)->name == "Black") { f.stroke = sw; break; }
        double z = 0;
        for (const auto& o : d.frames_on(owner)) z = std::max(z, d.as<Frame>(o)->z);
        f.z = z + 1;
        f.layer = d.active_layer();   // s305
        made = d.fresh_id("frame");
        d.put(made, f);
        return std::vector<Doc::Id>{made};
    });
    return made;
}

// ── s204: the stroke's style ────────────────────────────────────────────────
namespace {
// An open path's end k (0 its first point, 1 its last): the point, and the
// way the line leaves it (a unit vector pointing back along the path).
bool path_end(const Frame& f, int k, XY& at, XY& back, double dx, double dy) {
    if (f.shape != ShapeKind::Path || !f.open || f.path.size() < 2) return false;
    std::vector<PathPoint> P;
    for (const auto& p : f.path) P.push_back(to_abs(p, f, dx, dy));
    const auto& e = k == 0 ? P.front() : P.back();
    const auto& n = k == 0 ? P[1] : P[P.size() - 2];
    // The handle on this side if it has one, else the neighbour.
    XY toward = k == 0 ? XY{e.ox, e.oy} : XY{e.ix, e.iy};
    if (std::hypot(toward.x - e.x, toward.y - e.y) < 1e-9) toward = k == 0 ? XY{n.ix, n.iy} : XY{n.ox, n.oy};
    if (std::hypot(toward.x - e.x, toward.y - e.y) < 1e-9) toward = {n.x, n.y};
    const double len = std::hypot(toward.x - e.x, toward.y - e.y);
    if (len < 1e-9) return false;
    at = {e.x, e.y};
    back = {(toward.x - e.x) / len, (toward.y - e.y) / len};
    return true;
}
double end_len(const Frame& f) { return std::max(f.stroke_w, 0.25) * 4.5 + 2; }
double end_wid(const Frame& f) { return std::max(f.stroke_w, 0.25) * 4 + 2; }
}  // namespace

std::vector<OutlineOp> stroke_ops(const Frame& f, double dx, double dy) {
    auto ops = outline_ops(f, dx, dy);
    if (ops.size() < 2 || !(f.shape == ShapeKind::Path && f.open)) return ops;
    // Under an arrow: the line stops short of the tip (the arrow covers the rest).
    for (int k = 0; k < 2; ++k) {
        const int kind = k == 0 ? f.end_a : f.end_b;
        if (kind != 1) continue;
        XY at, back;
        if (!path_end(f, k, at, back, dx, dy)) continue;
        const double cut = end_len(f) * 0.6;
        const double mx = back.x * cut, my = back.y * cut;
        if (k == 0) {
            ops[0].v[0] += mx; ops[0].v[1] += my;
            if (ops[1].op == 'C') { ops[1].v[0] += mx; ops[1].v[1] += my; }
        } else {
            auto& o = ops.back();
            if (o.op == 'L') { o.v[0] += mx; o.v[1] += my; }
            else if (o.op == 'C') { o.v[2] += mx; o.v[3] += my; o.v[4] += mx; o.v[5] += my; }
        }
    }
    return ops;
}

std::vector<double> dash_pattern(const Frame& f) {
    const double w = std::max(f.stroke_w, 0.25);
    if (f.dash == 1) return {w * 3, w * 2};
    if (f.dash == 2) return {0, w * 2};   // dots: round ends on nothing
    return {};
}

std::vector<std::vector<XY>> end_shapes(const Frame& f, double dx, double dy) {
    std::vector<std::vector<XY>> out;
    for (int k = 0; k < 2; ++k) {
        const int kind = k == 0 ? f.end_a : f.end_b;
        XY at, back;
        if (kind <= 0 || !path_end(f, k, at, back, dx, dy)) continue;
        const XY side{-back.y, back.x};
        const double L = end_len(f), W = end_wid(f) / 2, w = std::max(f.stroke_w, 0.25);
        if (kind == 1) {   // an arrow, its tip on the end
            out.push_back({at, {at.x + back.x * L + side.x * W, at.y + back.y * L + side.y * W},
                           {at.x + back.x * L - side.x * W, at.y + back.y * L - side.y * W}});
        } else if (kind == 2) {   // a circle on the end
            std::vector<XY> c;
            const double r = W * 0.8;
            for (int i = 0; i < 32; ++i) {
                const double a = i * 2 * M_PI / 32;
                c.push_back({at.x + r * std::cos(a), at.y + r * std::sin(a)});
            }
            out.push_back(c);
        } else if (kind == 3) {   // a bar across the end
            const double h = w * 0.75;
            out.push_back({{at.x + side.x * W - back.x * h, at.y + side.y * W - back.y * h},
                           {at.x + side.x * W + back.x * h, at.y + side.y * W + back.y * h},
                           {at.x - side.x * W + back.x * h, at.y - side.y * W + back.y * h},
                           {at.x - side.x * W - back.x * h, at.y - side.y * W - back.y * h}});
        }
    }
    return out;
}

// ── s216: text on a path ───────────────────────────────────────────────────
PathTrack path_track(const Frame& f) {
    PathTrack t;
    if (!has_outline(f) && f.radius <= 0) {   // a box: round its edge, from the top left
        t.pts = {{f.x, f.y}, {f.x + f.w, f.y}, {f.x + f.w, f.y + f.h}, {f.x, f.y + f.h}, {f.x, f.y}};
    } else {
        const auto polys = outline_polys(f, 0.1);
        if (!polys.empty()) t.pts = polys.front();
        const bool closed = !(f.shape == ShapeKind::Path && f.open);
        if (closed && !t.pts.empty()) t.pts.push_back(t.pts.front());
    }
    if (f.path_flip) std::reverse(t.pts.begin(), t.pts.end());   // s218: run the other way -- the words on its other side
    double run = 0;
    for (std::size_t i = 0; i < t.pts.size(); ++i) {
        if (i) run += std::hypot(t.pts[i].x - t.pts[i - 1].x, t.pts[i].y - t.pts[i - 1].y);
        t.cum.push_back(run);
    }
    if (f.path_spacing > 0 && t.pts.size() > 2) {   // s225: the text's own measure, round inside turns
        const double h = f.path_spacing;
        t.wa.assign(t.pts.size(), 0);
        double prev = NAN;   // the heading arriving at point i
        double w = 0;
        for (std::size_t i = 0; i + 1 < t.pts.size(); ++i) {
            const double len = t.cum[i + 1] - t.cum[i];
            if (len < 1e-9) { t.wa[i] = w; continue; }
            const double a = std::atan2(t.pts[i + 1].y - t.pts[i].y, t.pts[i + 1].x - t.pts[i].x);
            if (!std::isnan(prev)) {
                double turn = a - prev;
                while (turn > M_PI) turn -= 2 * M_PI;
                while (turn <= -M_PI) turn += 2 * M_PI;
                // the words are on the left of travel (y down: up is (sin, -cos));
                // a negative turn bends toward them
                if (turn < 0) w -= h * -turn;
            }
            t.wa[i] = w;
            w += len;
            prev = a;
        }
        t.wa.back() = w;
    }
    return t;
}

double PathTrack::to_w(double s) const {   // s225
    if (wa.empty() || cum.size() < 2) return s;
    if (s <= 0) return wa[0] + s;
    std::size_t i = static_cast<std::size_t>(std::upper_bound(cum.begin(), cum.end(), s) - cum.begin());
    if (i >= cum.size()) return wa.back() + (s - cum.back());
    return wa[i - 1] + (s - cum[i - 1]);
}

double PathTrack::to_s(double t) const {
    if (wa.empty() || cum.size() < 2) return t;
    if (t <= wa[0]) return t - wa[0];
    for (std::size_t j = 1; j < cum.size(); ++j)   // the first stretch that reaches it
        if (t <= wa[j - 1] + (cum[j] - cum[j - 1])) return cum[j - 1] + std::max(0.0, t - wa[j - 1]);
    return cum.back() + (t - wa.back());
}

void PathTrack::at(double s, double& x, double& y, double& angle) const {
    x = y = angle = 0;
    if (pts.size() < 2) { if (!pts.empty()) { x = pts[0].x; y = pts[0].y; } return; }
    // Past either end: on along the end's direction.
    std::size_t i = static_cast<std::size_t>(std::upper_bound(cum.begin(), cum.end(), s) - cum.begin());
    i = std::clamp<std::size_t>(i, 1, pts.size() - 1);
    while (i + 1 < pts.size() && cum[i] - cum[i - 1] < 1e-9) ++i;   // skip a zero-length step
    const XY a = pts[i - 1], b = pts[i];
    const double seg = std::max(1e-9, cum[i] - cum[i - 1]);
    const double t = (s - cum[i - 1]) / seg;
    x = a.x + (b.x - a.x) * t;
    y = a.y + (b.y - a.y) * t;
    angle = std::atan2(b.y - a.y, b.x - a.x);
}

double PathTrack::nearest(double x, double y, double* dist) const {
    double best = 1e300, at_s = 0;
    for (std::size_t i = 1; i < pts.size(); ++i) {
        const XY a = pts[i - 1], b = pts[i];
        const double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
        const double t = l2 > 0 ? std::clamp(((x - a.x) * dx + (y - a.y) * dy) / l2, 0.0, 1.0) : 0.0;
        const double dd = std::hypot(x - (a.x + dx * t), y - (a.y + dy * t));
        if (dd < best) { best = dd; at_s = cum[i - 1] + t * std::sqrt(l2); }
    }
    if (dist) *dist = best;
    return at_s;
}

PathAxes path_axes(const Frame& f, double a, double x, double y) {   // s223
    const double c = std::cos(a), s = std::sin(a);
    const double turn = c < 0 ? -1 : 1;   // running leftward: over, not mirrored
    if (f.path_effect == 4) {   // s224: Gravity -- up away from the centre, on the side Rainbow's up is
        double ux = x - (f.x + f.w / 2), uy = y - (f.y + f.h / 2);
        const double n = std::hypot(ux, uy);
        if (n > 1e-6) {
            ux /= n;
            uy /= n;
            if (ux * s - uy * c < 0) { ux = -ux; uy = -uy; }   // Rainbow's up is (sin, -cos)
            return {-uy, ux, -ux, -uy};
        }
        return {c, s, -s, c};   // at the centre itself: as Rainbow
    }
    switch (f.path_effect) {
    case 1: return {c, s, 0, turn};       // Skew: its verticals stay vertical
    case 2: return {turn, 0, -s, c};      // 3D Ribbon: its horizontals stay level
    case 3: return {1, 0, 0, 1};          // Stair Step: as set, on its place
    default: return {c, s, -s, c};        // Rainbow: turned with the path
    }
}

void path_point(const PathTrack& tr, const Frame& f, double bx, double by, double base, double shift, double& x, double& y) {   // s218
    double px, py, a;
    tr.at(tr.text_s(std::max(0.0, f.path_from), bx), px, py, a);   // s225: along the text's measure
    const double v = by - base + shift;   // below the path, along the glyph's down (s223: the effect's)
    const PathAxes m = path_axes(f, a, px, py);
    x = px + m.xy * v;
    y = py + m.yy * v;
}

void path_unpoint(const PathTrack& tr, const Frame& f, double x, double y, double base, double shift, double& bx, double& by) {
    // s223: from the nearest place, then along the path until the point is
    // straight down the glyph's down from it (off the normal for Skew / Stair
    // Step): (x, y) - P(s) = da * along + v * down, solved, s += da.
    double s = tr.nearest(x, y), v = 0;
    for (int it = 0; it < 6; ++it) {
        double px, py, a;
        tr.at(s, px, py, a);
        const PathAxes m = path_axes(f, a, px, py);
        const double tx = std::cos(a), ty = std::sin(a);
        const double det = tx * m.yy - ty * m.xy;
        const double rx = x - px, ry = y - py;
        if (std::abs(det) < 1e-6) {   // down runs along the path here: as far down the normal
            v = rx * m.xy + ry * m.yy;
            break;
        }
        const double da = (rx * m.yy - ry * m.xy) / det;
        v = (tx * ry - ty * rx) / det;
        if (std::abs(da) < 1e-7) break;
        s = std::clamp(s + da, 0.0, tr.length());
    }
    bx = tr.to_w(s) - tr.to_w(std::max(0.0, f.path_from));   // s225
    by = base + v - shift;
}

double path_shift(const Frame& f, double ascent, double descent) {
    switch (f.path_align) {
    case 1: return (ascent - descent) / 2;   // its middle on the path
    case 2: return ascent;                   // its top: the words hang below
    case 3: return -descent;                 // its bottom
    default: return 0;                       // its baseline
    }
}

double path_end(const Frame& f, const PathTrack& tr) {   // s221
    const double len = tr.length();
    const double to = f.path_to > 0 ? std::min(f.path_to, len) : len;
    return std::max(to, std::max(0.0, f.path_from));
}

double path_to_for(const Frame& f, const PathTrack& tr, double s) {   // s221
    const double len = tr.length();
    const double lo = std::min(len, std::max(0.0, f.path_from) + 1);
    s = std::clamp(s, lo, len);
    if (len - s < 0.5) return 0;
    return std::round(s * 10) / 10;
}

Frame text_box(const Frame& f) {
    if (!f.on_path || f.kind != FrameKind::Text) return f;
    Frame g = f;
    const PathTrack tr = path_track(f);   // s225: the room in the text's measure
    g.w = std::max(1.0, tr.to_w(path_end(f, tr)) - tr.to_w(std::max(0.0, f.path_from)));   // s221: to its end mark
    g.h = 1e5;   // one line is drawn; the rest would be overset
    g.columns = 1;
    g.widths.clear();
    g.inset = {};
    g.valign = VAlign::Top;
    g.autosize = false;
    g.shape = ShapeKind::Rect;
    g.path.clear();
    g.subs.clear();
    g.radius = 0;
    return g;
}

bool shape_hit(const Frame& f, double x, double y, double tol) {   // s203
    const double m = tol + f.stroke_w + (f.on_path ? 16 : 0);   // s217: text on a path sits above it
    if (!Rect{f.x - m, f.y - m, f.w + 2 * m, f.h + 2 * m}.contains(x, y))
        return false;
    if (!has_outline(f)) return true;
    double near = std::max(tol, 1.0) + (f.stroke.empty() ? 0.0 : f.stroke_w / 2);
    if (f.on_path) near += 16;   // s217: its words sit above the path
    const bool open = f.shape == ShapeKind::Path && f.open;
    bool inside = false;
    for (const auto& poly : outline_polys(f, 0.5)) {
        const std::size_t n = poly.size();
        for (std::size_t i = 0; i + 1 < n || (!open && i < n && n > 2); ++i) {
            const XY a = poly[i], b = poly[(i + 1) % n];
            // near this edge?
            const double dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
            const double t = len2 > 0 ? std::clamp(((x - a.x) * dx + (y - a.y) * dy) / len2, 0.0, 1.0) : 0.0;
            if (std::hypot(x - (a.x + dx * t), y - (a.y + dy * t)) <= near) return true;
            // crossing count (even-odd), for a closed shape's inside
            if (!open && ((a.y > y) != (b.y > y)) && x < a.x + (y - a.y) * dx / dy) inside = !inside;
            if (open && i + 2 > n) break;
        }
    }
    return inside;
}

std::vector<PathPoint> polygon_points(double cx, double cy, double r, int sides, double inner, double angle) {   // s206
    sides = std::clamp(sides, 3, 100);
    inner = std::clamp(inner, 0.01, 1.0);
    const bool star = inner < 0.9999;
    const int n = star ? sides * 2 : sides;
    std::vector<PathPoint> out;
    for (int i = 0; i < n; ++i) {
        const double a = angle + i * (star ? M_PI / sides : 2 * M_PI / sides);
        const double rr = star && (i % 2) ? r * inner : r;
        out.push_back(corner_point(cx + rr * std::cos(a), cy + rr * std::sin(a)));
    }
    return out;
}

double perfect_star(int sides) { return sides >= 5 ? std::cos(2 * M_PI / sides) / std::cos(M_PI / sides) : -1.0; }

Doc::Id add_polygon(DocJournal& j, Doc& d, const Doc::Id& owner, double cx, double cy, double r, int sides, double inner,
                    double angle) {
    if (r < 1) return {};
    return add_path(j, d, owner, polygon_points(cx, cy, r, sides, inner, angle), false, false,
                    inner < 0.9999 ? "Draw star" : "Draw polygon");
}

std::vector<SubRange> sub_ranges(int n, const std::vector<int>& subs) {   // s211
    std::vector<SubRange> out;
    int a = 0;
    for (const int k : subs)
        if (k > a && k < n) { out.push_back({a, k}); a = k; }
    if (n > a) out.push_back({a, n});
    return out;
}

Doc::Id make_compound(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames) {   // s211
    std::vector<Doc::Id> use;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (!f || f->kind == FrameKind::Text || (f->shape == ShapeKind::Path && f->open) || f->rot != 0) continue;
        if (!use.empty() && f->owner != d.as<Frame>(use.front())->owner) continue;   // one page's
        use.push_back(id);
    }
    if (use.size() < 2) return {};
    std::vector<PathPoint> all;
    std::vector<int> subs;
    for (const auto& id : use) {
        const auto* f = d.as<Frame>(id);
        bool open = false;
        auto P = shape_points(*f, open);
        if (f->shape == ShapeKind::Path)   // its own subpaths come along
            for (const int k : f->subs) subs.push_back(static_cast<int>(all.size()) + k);
        if (!all.empty()) subs.push_back(static_cast<int>(all.size()));
        all.insert(all.end(), P.begin(), P.end());
    }
    std::sort(subs.begin(), subs.end());
    subs.erase(std::unique(subs.begin(), subs.end()), subs.end());
    const Doc::Id keep = use.front();
    j.run("Make compound path", use, [&] {
        Frame g = *d.as<Frame>(keep);
        g.radius = 0;
        set_path(g, all, false);
        g.subs = subs;
        d.put(keep, g);
        for (std::size_t i = 1; i < use.size(); ++i) d.put(use[i], std::nullopt);
    });
    return keep;
}

std::vector<Doc::Id> release_compound(DocJournal& j, Doc& d, const Doc::Id& id) {   // s211
    const auto* f = d.as<Frame>(id);
    if (!f || f->shape != ShapeKind::Path || f->subs.empty()) return {};
    const auto P = path_points(*f);
    const auto ranges = sub_ranges(static_cast<int>(P.size()), f->subs);
    std::vector<Doc::Id> out{id};
    j.run("Release compound path", {id}, [&]() -> std::vector<Doc::Id> {
        std::vector<Doc::Id> made;
        const Frame base = *d.as<Frame>(id);
        for (std::size_t r = 0; r < ranges.size(); ++r) {
            std::vector<PathPoint> part(P.begin() + ranges[r].a, P.begin() + ranges[r].b);
            Frame g = base;
            g.subs.clear();
            set_path(g, part, base.open);
            if (r == 0) { d.put(id, g); continue; }
            g.z = base.z + 0.001 * static_cast<double>(r);
            const Doc::Id nid = d.fresh_id("frame");
            d.put(nid, g);
            made.push_back(nid);
            out.push_back(nid);
        }
        return made;
    });
    return out;
}

namespace { bool used_by_other(const Doc& d, const Doc::Id& rec, const std::vector<Doc::Id>& but); }   // below

bool set_frame_content(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, FrameKind k) {   // s210
    std::vector<Doc::Id> touch;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (!f || f->kind == k) continue;
        if (f->kind == FrameKind::Text) {   // only an empty, unthreaded one
            const auto* st = d.as<Story>(f->story);
            bool empty = !st || std::all_of(st->paras.begin(), st->paras.end(), [](const Para& p) { return p.text.empty(); });
            for (const auto& o : d.ids_of<Frame>()) if (o != id && d.as<Frame>(o)->story == f->story && !f->story.empty()) empty = false;
            if (!empty) continue;
            if (!f->story.empty()) touch.push_back(f->story);
        }
        if (f->kind == FrameKind::Image && !f->asset.empty() && !used_by_other(d, f->asset, {id})) touch.push_back(f->asset);
        touch.push_back(id);
    }
    if (touch.empty()) return false;
    static const char* names[] = {"Text", "Picture", "None"};
    return j.run(std::string("Content: ") + names[static_cast<int>(k)], touch, [&]() -> std::vector<Doc::Id> {
        std::vector<Doc::Id> made;
        Doc::Id style;
        for (const auto& s : d.ids_of<Style>())
            if (d.as<Style>(s)->kind == StyleKind::Paragraph) { style = s; break; }
        for (const auto& id : frames) {
            const auto* cur = d.as<Frame>(id);
            if (!cur || cur->kind == k || std::find(touch.begin(), touch.end(), id) == touch.end()) continue;
            Frame f = *cur;
            if (f.kind == FrameKind::Text && !f.story.empty()) d.put(f.story, std::nullopt);
            if (f.kind == FrameKind::Image && !f.asset.empty() && !used_by_other(d, f.asset, {id})) d.put(f.asset, std::nullopt);
            f.story.clear();
            f.next.clear();
            f.asset.clear();
            f.kind = k;
            if (k == FrameKind::Text) {
                const Doc::Id story = d.fresh_id("story");
                d.put(story, Story{"Story " + story.substr(story.find('.') + 1), {{style, ""}}});
                made.push_back(story);
                f.story = story;
            }
            d.put(id, f);
        }
        return made;
    });
}

bool set_text_on_path(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, bool on, double from) {   // s217
    std::vector<Doc::Id> touch;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (!f || f->kind == FrameKind::Image) continue;
        if (on ? (f->on_path && f->kind == FrameKind::Text && (from < 0 || f->path_from == from)) : !f->on_path) continue;
        touch.push_back(id);
    }
    if (touch.empty()) return false;
    return j.run(on ? "Text on path" : "Text in frame", touch, [&]() -> std::vector<Doc::Id> {
        std::vector<Doc::Id> made;
        Doc::Id style;
        for (const auto& s : d.ids_of<Style>())
            if (d.as<Style>(s)->kind == StyleKind::Paragraph) { style = s; break; }
        for (const auto& id : touch) {
            Frame f = *d.as<Frame>(id);
            if (on && f.kind != FrameKind::Text) {
                f.kind = FrameKind::Text;
                const Doc::Id story = d.fresh_id("story");
                d.put(story, Story{"Story " + story.substr(story.find('.') + 1), {{style, ""}}});
                made.push_back(story);
                f.story = story;
            }
            f.on_path = on;
            if (on && from >= 0) f.path_from = from;
            d.put(id, f);
        }
        return made;
    });
}

bool set_shape_kind(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, ShapeKind k) {
    if (k == ShapeKind::Path) return false;   // a path is drawn, not chosen
    std::vector<std::pair<Doc::Id, Frame>> plan;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (!f || f->shape == ShapeKind::Path || f->shape == k) continue;   // s210: any frame -- a text frame made an oval
        Frame g = *f;
        g.shape = k;
        plan.emplace_back(id, g);
    }
    if (plan.empty()) return false;
    std::vector<Doc::Id> ids;
    for (const auto& [id, g] : plan) ids.push_back(id);
    j.run(k == ShapeKind::Oval ? "Make oval" : "Make rectangle", ids, [&] {
        for (const auto& [id, g] : plan) d.put(id, g);
        return std::vector<Doc::Id>{};
    });
    return true;
}

// ── s200: Direct on a shape's points ───────────────────────────────────────
std::vector<PathPoint> shape_points(const Frame& f, bool& open) {
    open = false;
    // s210: any frame -- a text frame's box, a shaped picture's outline
    if (f.shape == ShapeKind::Path) { open = f.open; return path_points(f); }
    if (f.shape == ShapeKind::Oval) return oval_points(f, 0, 0);
    return {corner_point(f.x, f.y), corner_point(f.x + f.w, f.y), corner_point(f.x + f.w, f.y + f.h), corner_point(f.x, f.y + f.h)};
}

OutlineHit outline_nearest(const Frame& f, double x, double y) {
    OutlineHit best;
    bool open = false;
    const auto P = shape_points(f, open);
    if (P.size() < 2) return best;
    for (const auto r : sub_ranges(static_cast<int>(P.size()), f.shape == ShapeKind::Path ? f.subs : std::vector<int>{})) {   // s211
        const int n = r.b - r.a;
        for (int k = 0; k < (open ? n - 1 : n); ++k) {
            const auto& a = P[static_cast<std::size_t>(r.a + k)];
            const auto& b = P[static_cast<std::size_t>(r.a + (k + 1) % n)];
            constexpr int kSteps = 64;
            for (int i = 0; i <= kSteps; ++i) {
                const double t = static_cast<double>(i) / kSteps;
                const XY q = bez({a.x, a.y}, {a.ox, a.oy}, {b.ix, b.iy}, {b.x, b.y}, t);
                const double dd = std::hypot(q.x - x, q.y - y);
                if (dd < best.dist) best = {r.a + k, t, dd};
            }
        }
    }
    return best;
}

namespace {
// Write a shape's points back as a path (one step).
bool put_path(DocJournal& j, Doc& d, const Doc::Id& id, const std::vector<PathPoint>& P, bool open, const std::string& label,
              const std::vector<int>* subs = nullptr) {
    const auto* f = d.as<Frame>(id);
    if (!f) return false;
    Frame g = *f;
    set_path(g, P, open);
    if (subs) g.subs = *subs;   // s211: the subpaths as they now are
    else if (f->shape != ShapeKind::Path) g.subs.clear();
    if (g == *f) return false;
    return j.run(label, {id}, [&] { d.put(id, g); });
}
}  // namespace

bool path_add_point(DocJournal& j, Doc& d, const Doc::Id& id, int k, double t) {
    const auto* f = d.as<Frame>(id);
    if (!f || t <= 0 || t >= 1) return false;
    bool open = false;
    auto P = shape_points(*f, open);
    const int n = static_cast<int>(P.size());
    std::vector<int> subs = f->shape == ShapeKind::Path ? f->subs : std::vector<int>{};
    SubRange in{-1, -1};   // s211: the subpath k is in -- its segment ends within it
    for (const auto r : sub_ranges(n, subs)) if (k >= r.a && k < r.b) in = r;
    if (in.a < 0 || (open && k == in.b - 1)) return false;
    const int next = k + 1 < in.b ? k + 1 : in.a;
    auto& a = P[static_cast<std::size_t>(k)];
    auto& b = P[static_cast<std::size_t>(next)];
    const auto lerp = [](XY p, XY q, double u) { return XY{p.x + (q.x - p.x) * u, p.y + (q.y - p.y) * u}; };
    const XY p0{a.x, a.y}, p1{a.ox, a.oy}, p2{b.ix, b.iy}, p3{b.x, b.y};
    const XY q0 = lerp(p0, p1, t), q1 = lerp(p1, p2, t), q2 = lerp(p2, p3, t);
    const XY r0 = lerp(q0, q1, t), r1 = lerp(q1, q2, t);
    const XY m = lerp(r0, r1, t);
    const bool curved = !straight(a, b);
    PathPoint mid = corner_point(m.x, m.y);
    if (curved) {
        a.ox = q0.x; a.oy = q0.y;
        b.ix = q2.x; b.iy = q2.y;
        mid.ix = r0.x; mid.iy = r0.y;
        mid.ox = r1.x; mid.oy = r1.y;
        mid.smooth = true;
    }
    P.insert(P.begin() + k + 1, mid);
    for (auto& sidx : subs) if (sidx > k) ++sidx;
    return put_path(j, d, id, P, open, "Add point", &subs);
}

bool path_delete_point(DocJournal& j, Doc& d, const Doc::Id& id, int k) {
    return path_delete_points(j, d, id, {k});
}

bool set_path_points(DocJournal& j, Doc& d, const Doc::Id& id, const std::vector<PathPoint>& abs, bool open,
                     const std::string& label) {   // s208
    const auto* f = d.as<Frame>(id);
    if (!f || abs.size() < 2) return false;
    return put_path(j, d, id, abs, open, label);
}

std::vector<PathPoint> reversed_path(std::vector<PathPoint> P) {   // s208
    std::reverse(P.begin(), P.end());
    for (auto& p : P) { std::swap(p.ix, p.ox); std::swap(p.iy, p.oy); }
    return P;
}

bool path_delete_points(DocJournal& j, Doc& d, const Doc::Id& id, const std::set<int>& ks) {   // s207 (s211: by subpath)
    const auto* f = d.as<Frame>(id);
    if (!f || ks.empty()) return false;
    bool open = false;
    auto P = shape_points(*f, open);
    const int least = open ? 2 : 3;
    std::vector<PathPoint> keep;
    std::vector<int> subs;
    bool any = false;
    for (const auto r : sub_ranges(static_cast<int>(P.size()), f->shape == ShapeKind::Path ? f->subs : std::vector<int>{})) {
        std::vector<PathPoint> part;
        for (int i = r.a; i < r.b; ++i)
            if (!ks.count(i)) part.push_back(P[static_cast<std::size_t>(i)]);
            else any = true;
        if (static_cast<int>(part.size()) < least) continue;   // too few left: that subpath goes (a hole taken out)
        if (!keep.empty()) subs.push_back(static_cast<int>(keep.size()));
        keep.insert(keep.end(), part.begin(), part.end());
    }
    if (!any || static_cast<int>(keep.size()) < least) return false;
    const int gone = static_cast<int>(P.size() - keep.size());
    return put_path(j, d, id, keep, open, gone == 1 ? "Delete point" : "Delete points", &subs);
}

bool path_move_points(DocJournal& j, Doc& d, const Doc::Id& id, const std::set<int>& ks, double dx, double dy,
                      const std::string& merge_key, std::chrono::steady_clock::time_point now) {   // s207
    const auto* f = d.as<Frame>(id);
    if (!f || ks.empty() || (dx == 0 && dy == 0)) return false;
    bool open = false;
    auto P = shape_points(*f, open);
    bool any = false;
    for (const int k : ks)
        if (k >= 0 && k < static_cast<int>(P.size())) {
            auto& p = P[static_cast<std::size_t>(k)];
            p.x += dx; p.ix += dx; p.ox += dx;
            p.y += dy; p.iy += dy; p.oy += dy;
            any = true;
        }
    if (!any) return false;
    Frame g = *f;
    set_path(g, P, open);
    return j.run(ks.size() == 1 ? "Move point" : "Move points", {id}, [&] { d.put(id, g); }, merge_key, now);
}

bool path_toggle_point(DocJournal& j, Doc& d, const Doc::Id& id, int k) {
    const auto* f = d.as<Frame>(id);
    if (!f) return false;
    bool open = false;
    auto P = shape_points(*f, open);
    const int n = static_cast<int>(P.size());
    if (k < 0 || k >= n) return false;
    auto& p = P[static_cast<std::size_t>(k)];
    const bool has = !(p.ix == p.x && p.iy == p.y && p.ox == p.x && p.oy == p.y);
    if (has) {
        p.ix = p.ox = p.x;
        p.iy = p.oy = p.y;
        p.smooth = false;
    } else {
        // Neighbours (an open path's end: itself on that side).
        SubRange in{0, n};   // s211: its neighbours within its own subpath
        for (const auto r : sub_ranges(n, f->shape == ShapeKind::Path ? f->subs : std::vector<int>{})) if (k >= r.a && k < r.b) in = r;
        const int m = in.b - in.a, kk = k - in.a;
        const auto& prev = (kk > 0 || !open) ? P[static_cast<std::size_t>(in.a + (kk - 1 + m) % m)] : p;
        const auto& next = (kk < m - 1 || !open) ? P[static_cast<std::size_t>(in.a + (kk + 1) % m)] : p;
        double dx = next.x - prev.x, dy = next.y - prev.y;
        const double len = std::hypot(dx, dy);
        if (len < 1e-9) return false;
        dx /= len; dy /= len;
        const double din = std::hypot(p.x - prev.x, p.y - prev.y) / 3, dout = std::hypot(next.x - p.x, next.y - p.y) / 3;
        const double wi = din > 0 ? din : dout, wo = dout > 0 ? dout : din;
        p.ix = p.x - dx * wi; p.iy = p.y - dy * wi;
        p.ox = p.x + dx * wo; p.oy = p.y + dy * wo;
        p.smooth = true;
    }
    return put_path(j, d, id, P, open, has ? "Corner point" : "Smooth point");
}

bool set_shows_on(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, int choice) {   // s155
    if (choice < 0 || choice > 3) return false;
    std::vector<std::pair<Doc::Id, Frame>> plan;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        const auto* m = f ? d.as<Master>(f->owner) : nullptr;
        if (!m) continue;
        const bool spread = m->facing && m->folds.empty();
        Frame g = *f;
        const bool to_across = choice == 3 && spread;
        if (choice == 3 && !spread) continue;   // no spine to cross
        if (to_across && !g.across && g.side == Side::Right) g.x += m->w;
        if (!to_across && g.across && choice == 1) g.x -= m->w;
        g.across = to_across;
        g.side = to_across ? Side::Any : static_cast<Side>(choice);
        if (!(g == *f)) plan.emplace_back(id, g);
    }
    if (plan.empty()) return false;
    std::vector<Doc::Id> ids;
    for (const auto& pr : plan) ids.push_back(pr.first);
    return j.run("Shows on", ids, [&] {
        for (const auto& [id, g] : plan) d.put(id, g);
    });
}

namespace {
// The frame whose `next` is `id` ("" if none).
Doc::Id prev_of(const Doc& d, const Doc::Id& id) {
    for (const auto& o : d.ids_of<Frame>())
        if (d.as<Frame>(o)->next == id) return o;
    return {};
}
}  // namespace

namespace {
// Is `rec` (a story or an asset) shown by any frame other than `but`?
bool used_by_other(const Doc& d, const Doc::Id& rec, const std::vector<Doc::Id>& but) {
    for (const auto& o : d.ids_of<Frame>()) {
        if (std::find(but.begin(), but.end(), o) != but.end()) continue;
        const auto* f = d.as<Frame>(o);
        if (f->story == rec || f->asset == rec) return true;
    }
    return false;
}
}  // namespace

bool delete_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids) {
    std::vector<Doc::Id> frames;
    for (const auto& id : ids) if (d.as<Frame>(id)) frames.push_back(id);
    if (frames.empty()) return false;
    const auto add = [](std::vector<Doc::Id>& v, const Doc::Id& id) {
        if (!id.empty() && std::find(v.begin(), v.end(), id) == v.end()) v.push_back(id);
    };
    // In the step: the frames, every frame that points at one of them (its
    // `next` is re-spliced), and the stories / images left with no frame.
    std::vector<Doc::Id> touched = frames;
    std::vector<Doc::Id> orphans;
    for (const auto& id : frames) {
        add(touched, prev_of(d, id));
        const auto* f = d.as<Frame>(id);
        for (const auto& rec : {f->story, f->asset})
            if (!rec.empty() && !used_by_other(d, rec, frames)) { add(touched, rec); add(orphans, rec); }
    }
    return j.run("Delete " + plural(frames.size(), "frame", "frames"), touched, [&] {
        for (const auto& id : frames) {
            const auto* f = d.as<Frame>(id);
            if (!f) continue;
            const Doc::Id after = f->next;
            const Doc::Id before = prev_of(d, id);
            if (!before.empty()) {
                Frame b = *d.as<Frame>(before);
                b.next = after;
                d.put(before, b);
            }
            d.put(id, std::nullopt);
        }
        for (const auto& o : orphans) d.put(o, std::nullopt);
    });
}

bool set_running(DocJournal& j, Doc& d, int slot, const std::string& style) {   // s240
    if (!style.empty() && !d.as<Style>(style)) return false;
    const auto& cur = slot == 0 ? d.settings().run_head : d.settings().run_sub;
    if (cur == style) return false;
    return j.run(slot == 0 ? "Running head" : "Running subhead", {"doc"}, [&] {
        Settings s = d.settings();
        (slot == 0 ? s.run_head : s.run_sub) = style;
        d.put("doc", s);
    });
}

bool set_reflow(DocJournal& j, Doc& d, bool on) {   // s255
    if (d.settings().reflow == on) return false;
    return j.run(on ? "Text reflow on" : "Text reflow off", {"doc"}, [&] {
        Settings s = d.settings();
        s.reflow = on;
        d.put("doc", s);
    });
}

bool set_reflow_mode(DocJournal& j, Doc& d, int mode) {   // s256
    const bool on = mode >= 1, trim = mode >= 2;
    if (d.settings().reflow == on && d.settings().reflow_trim == trim) return false;
    return j.run(!on ? "Text reflow off" : trim ? "Text reflow: adds and removes pages" : "Text reflow: adds pages", {"doc"}, [&] {
        Settings s = d.settings();
        s.reflow = on;
        s.reflow_trim = trim;
        d.put("doc", s);
    });
}

// ── s314: tables ─────────────────────────────────────────────────────────────
Table make_table(int rows, int cols, double width) {
    Table t;
    rows = std::clamp(rows, 1, 500);
    cols = std::clamp(cols, 1, 50);
    t.widths.assign(static_cast<std::size_t>(cols), std::max(12.0, width) / cols);
    t.rows.assign(static_cast<std::size_t>(rows), TableRow{std::vector<TableCell>(static_cast<std::size_t>(cols)), 0});
    return t;
}

int table_cols(const Table& t) { return static_cast<int>(t.widths.size()); }

namespace {
// s319: after rows / columns change -- every merge kept inside the table
void clamp_spans(Table& t) {
    const int R = static_cast<int>(t.rows.size()), C = table_cols(t);
    for (int r = 0; r < R; ++r)
        for (int c = 0; c < static_cast<int>(t.rows[static_cast<std::size_t>(r)].cells.size()); ++c) {
            auto& x = t.rows[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
            x.span_cols = std::clamp(x.span_cols, 1, std::max(1, C - c));
            x.span_rows = std::clamp(x.span_rows, 1, std::max(1, R - r));
        }
}
}  // namespace

const Table* table_at(const Doc& d, const Doc::Id& story, int para) {
    const auto* st = d.as<Story>(story);
    if (!st || para < 0 || para >= static_cast<int>(st->paras.size())) return nullptr;
    const auto& p = st->paras[static_cast<std::size_t>(para)];
    return p.tables.empty() ? nullptr : &p.tables.front();
}

int insert_table(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const Table& t) {
    const auto* st = d.as<Story>(story);
    if (!st) return -1;
    at = st->paras.empty() ? TextPos{0, 0} : clamp_pos(*st, at);
    const int len = st->paras.empty() ? 0 : static_cast<int>(st->paras[static_cast<std::size_t>(at.para)].text.size());
    std::string text = kMarkTable;
    int para = at.para;
    if (at.byte > 0) { text = "\n" + text; ++para; }   // after the words before it
    if (at.byte < len || len == 0) text += "\n";        // the words after it, a paragraph of their own
    Carried c;
    c.tables = {t};
    edit_text(j, d, story, at, at, text, "Insert Table", {}, &c);
    return para;
}

bool edit_table(DocJournal& j, Doc& d, const Doc::Id& story, int para, const std::string& label, const std::function<void(Table&)>& f,
                const std::string& merge_key) {
    if (!table_at(d, story, para)) return false;
    Story s = *d.as<Story>(story);
    Table& t = s.paras[static_cast<std::size_t>(para)].tables.front();
    const Table was = t;
    f(t);
    if (t == was) return false;
    return j.run(label, {story}, [&] { d.put(story, s); }, merge_key);
}

std::string cell_text(const TableCell& c) {
    std::string out;
    for (std::size_t i = 0; i < c.paras.size(); ++i) out += (i ? "\n" : "") + c.paras[i].text;
    return out;
}

void set_cell_words(TableCell& c, const std::string& text) {
    c.paras.clear();
    std::size_t a = 0;
    for (;;) {
        const auto e = text.find('\n', a);
        std::string line = text.substr(a, e == std::string::npos ? std::string::npos : e - a);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Para p;
        p.text = line;
        c.paras.push_back(std::move(p));
        if (e == std::string::npos) break;
        a = e + 1;
    }
    if (c.paras.size() == 1 && c.paras[0].text.empty()) c.paras.clear();
}

bool set_cell_text(DocJournal& j, Doc& d, const Doc::Id& story, int para, int row, int col, const std::string& text) {
    const auto* t = table_at(d, story, para);
    if (!t || row < 0 || row >= static_cast<int>(t->rows.size()) || col < 0 || col >= static_cast<int>(t->rows[static_cast<std::size_t>(row)].cells.size()))
        return false;
    return edit_table(j, d, story, para, "Cell Text", [&](Table& x) {
        set_cell_words(x.rows[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(col)], text);
    });
}

std::pair<int, int> owner_of(const Table& t, int r, int c) {   // s319
    if (r < 0 || c < 0 || r >= static_cast<int>(t.rows.size()) || c >= table_cols(t)) return {-1, -1};
    for (int r0 = r; r0 >= 0; --r0)
        for (int c0 = c; c0 >= 0; --c0) {
            const auto& row = t.rows[static_cast<std::size_t>(r0)];
            if (c0 >= static_cast<int>(row.cells.size())) continue;
            const auto& x = row.cells[static_cast<std::size_t>(c0)];
            if ((r0 != r || c0 != c) && r0 + x.span_rows > r && c0 + x.span_cols > c) return {r0, c0};
        }
    return {r, c};
}

bool table_set_width(Table& t, int c, double w) {   // s320
    const int n = table_cols(t);
    if (c < 0 || c >= n) return false;
    auto& W = t.widths;
    const auto ci = static_cast<std::size_t>(c);
    w = std::max(12.0, w);
    if (c + 1 < n) {
        const double pair = W[ci] + W[ci + 1];
        w = std::min(w, pair - 12);
        if (std::abs(w - W[ci]) < 1e-6) return false;
        W[ci + 1] = pair - w;
    } else if (std::abs(w - W[ci]) < 1e-6) {
        return false;
    }
    W[ci] = w;
    return true;
}

bool table_set_row_height(Table& t, int r, double h) {   // s331
    if (r < 0 || r >= static_cast<int>(t.rows.size())) return false;
    h = std::clamp(std::round(h * 2) / 2, 0.0, 2000.0);
    auto& row = t.rows[static_cast<std::size_t>(r)];
    if (std::abs(row.min_h - h) < 1e-9) return false;
    row.min_h = h;
    return true;
}

std::string table_cell_fill(const Table& t, int r, int c, double* tint) {   // s325
    if (r < 0 || r >= static_cast<int>(t.rows.size())) return {};
    const auto& row = t.rows[static_cast<std::size_t>(r)];
    if (c >= 0 && c < static_cast<int>(row.cells.size()) && !row.cells[static_cast<std::size_t>(c)].fill.empty()) {
        if (tint) *tint = row.cells[static_cast<std::size_t>(c)].fill_tint;
        return row.cells[static_cast<std::size_t>(c)].fill;
    }
    if (r < t.header_rows) {
        if (tint && !t.header_fill.empty()) *tint = t.header_tint;
        return t.header_fill;
    }
    if (t.band_fill.empty() || r >= static_cast<int>(t.rows.size()) - std::max(0, t.footer_rows)) return {};   // s326: not the footer
    const int k = (r - t.header_rows) / std::max(1, t.band_every);
    if (k % 2 == 0) return {};
    if (tint) *tint = t.band_tint;
    return t.band_fill;
}

EdgeLook table_edge_look(const Table& t, std::pair<int, int> a, int sa, std::pair<int, int> b, int sb) {   // s334
    const auto own = [&](std::pair<int, int> o, int side) -> const CellBorder* {
        if (o.first < 0 || o.first >= static_cast<int>(t.rows.size()) || side < 0 || side > 3) return nullptr;
        const auto& row = t.rows[static_cast<std::size_t>(o.first)];
        if (o.second < 0 || o.second >= static_cast<int>(row.cells.size())) return nullptr;
        const auto& x = row.cells[static_cast<std::size_t>(o.second)].borders[static_cast<std::size_t>(side)];
        return x.w >= 0 ? &x : nullptr;
    };
    const CellBorder* x = own(a, sa);
    const CellBorder* y = own(b, sb);
    if (x && y && y->w > x->w) x = y;
    if (!x) x = y;
    if (!x) return {t.rule_w, t.rule_color, 1};
    return {x->w, x->color.empty() ? t.rule_color : x->color, x->tint};
}

bool table_set_border(Table& t, int r, int c, int sides, const CellBorder& b) {   // s334
    const auto o = owner_of(t, r, c);
    if (o.first < 0) return false;
    CellBorder v = b;
    if (v.w < 0) v = CellBorder{};
    else v.w = std::clamp(std::round(v.w * 4) / 4, 0.0, 72.0);
    v.tint = std::clamp(v.tint, 0.0, 1.0);
    const auto& me = t.rows[static_cast<std::size_t>(o.first)].cells[static_cast<std::size_t>(o.second)];
    const int r0 = o.first, c0 = o.second, r1 = r0 + me.span_rows - 1, c1 = c0 + me.span_cols - 1;
    const int R = static_cast<int>(t.rows.size()), C = table_cols(t);
    bool changed = false;
    const auto put = [&](std::pair<int, int> at, int side) {
        if (at.first < 0) return;
        auto& row = t.rows[static_cast<std::size_t>(at.first)];
        if (at.second >= static_cast<int>(row.cells.size())) return;
        auto& x = row.cells[static_cast<std::size_t>(at.second)].borders[static_cast<std::size_t>(side)];
        if (x == v) return;
        x = v;
        changed = true;
    };
    for (int side = 0; side < 4; ++side) {
        if (!(sides & (1 << side))) continue;
        put(o, side);
        // the cells across that edge
        if (side == kTop && r0 > 0)
            for (int k = c0; k <= c1; ++k) put(owner_of(t, r0 - 1, k), kBottom);
        if (side == kBottom && r1 + 1 < R)
            for (int k = c0; k <= c1; ++k) put(owner_of(t, r1 + 1, k), kTop);
        if (side == kLeft && c0 > 0)
            for (int k = r0; k <= r1; ++k) put(owner_of(t, k, c0 - 1), kRight);
        if (side == kRight && c1 + 1 < C)
            for (int k = r0; k <= r1; ++k) put(owner_of(t, k, c1 + 1), kLeft);
    }
    return changed;
}

bool table_unmerge(Table& t, int r, int c) {   // s319
    if (r < 0 || c < 0 || r >= static_cast<int>(t.rows.size()) || c >= static_cast<int>(t.rows[static_cast<std::size_t>(r)].cells.size())) return false;
    auto& x = t.rows[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
    if (x.span_cols == 1 && x.span_rows == 1) return false;
    x.span_cols = x.span_rows = 1;
    return true;
}

bool table_merge(Table& t, int r, int c, int cols, int rows) {   // s319
    const auto o = owner_of(t, r, c);
    if (o.first < 0) return false;
    r = o.first;
    c = o.second;
    cols = std::clamp(cols, 1, table_cols(t) - c);
    rows = std::clamp(rows, 1, static_cast<int>(t.rows.size()) - r);
    // merges cut into: undone; the covered cells' words joined into this one
    for (int rr = r; rr < r + rows; ++rr)
        for (int cc = c; cc < c + cols; ++cc) {
            const auto oo = owner_of(t, rr, cc);
            if (oo.first >= 0 && oo != std::pair<int, int>{r, c}) table_unmerge(t, oo.first, oo.second);
        }
    table_unmerge(t, r, c);
    auto& x = t.rows[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
    for (int rr = r; rr < r + rows; ++rr)
        for (int cc = c; cc < c + cols; ++cc) {
            if (rr == r && cc == c) continue;
            auto& y = t.rows[static_cast<std::size_t>(rr)].cells[static_cast<std::size_t>(cc)];
            for (auto& p : y.paras) if (!p.text.empty()) x.paras.push_back(std::move(p));
            y.paras.clear();
        }
    x.span_cols = cols;
    x.span_rows = rows;
    return cols > 1 || rows > 1;
}

void table_insert_row(Table& t, int at) {
    at = std::clamp(at, 0, static_cast<int>(t.rows.size()));
    TableRow r;
    r.cells.resize(t.widths.size());
    const int R0 = static_cast<int>(t.rows.size());
    t.rows.insert(t.rows.begin() + at, r);
    if (at < t.header_rows) ++t.header_rows;
    else if (t.footer_rows > 0 && at > R0 - t.footer_rows) ++t.footer_rows;   // s326: inside the footer
    clamp_spans(t);   // s319
}
void table_delete_row(Table& t, int at) {
    if (t.rows.size() <= 1 || at < 0 || at >= static_cast<int>(t.rows.size())) return;
    const int R0 = static_cast<int>(t.rows.size());
    t.rows.erase(t.rows.begin() + at);
    if (at < t.header_rows) --t.header_rows;
    else if (t.footer_rows > 0 && at >= R0 - t.footer_rows) --t.footer_rows;   // s326: a footer row
    clamp_spans(t);   // s319
}
void table_insert_col(Table& t, int at) {
    const int n = table_cols(t);
    at = std::clamp(at, 0, n);
    double total = 0;
    for (double w : t.widths) total += w;
    const double w = n == 0 ? 72 : t.widths[static_cast<std::size_t>(std::min(at, n - 1))];
    t.widths.insert(t.widths.begin() + at, w);
    if (n > 0 && total > 0) {   // as wide as before
        const double k = total / (total + w);
        for (auto& x : t.widths) x *= k;
    }
    for (auto& r : t.rows) r.cells.insert(r.cells.begin() + std::min(at, static_cast<int>(r.cells.size())), TableCell{});
    clamp_spans(t);   // s319
}
void table_delete_col(Table& t, int at) {
    const int n = table_cols(t);
    if (n <= 1 || at < 0 || at >= n) return;
    const double gone = t.widths[static_cast<std::size_t>(at)];
    t.widths.erase(t.widths.begin() + at);
    double total = 0;
    for (double w : t.widths) total += w;
    if (total > 0) for (auto& x : t.widths) x *= (total + gone) / total;   // as wide as before
    for (auto& r : t.rows) if (at < static_cast<int>(r.cells.size())) r.cells.erase(r.cells.begin() + at);
    clamp_spans(t);   // s319
}

// ── s324: text to a table, a table to text ──────────────────────────────────
namespace {
// [a, b) of `p`'s runs, from 0
std::vector<Run> runs_between(const std::vector<Run>& runs, int a, int b) {
    std::vector<Run> out;
    for (const auto& r : runs) {
        const int s = std::max(r.start, a), e = std::min(r.end, b);
        if (e <= s) continue;
        Run x = r;
        x.start = s - a;
        x.end = e - a;
        out.push_back(std::move(x));
    }
    return out;
}
}  // namespace

int text_to_table(DocJournal& j, Doc& d, const Doc::Id& story, int p0, int p1, double width, int header_rows, const std::string& header_fill) {
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return -1;
    const int n = static_cast<int>(st->paras.size());
    p0 = std::clamp(p0, 0, n - 1);
    p1 = std::clamp(p1, p0, n - 1);
    for (int p = p0; p <= p1; ++p) {
        const auto& q = st->paras[static_cast<std::size_t>(p)];
        if (!q.notes.empty() || !q.refs.empty() || !q.anchors.empty() || !q.index.empty() || !q.tables.empty()) return -2;
    }
    Story s = *st;
    const auto& first = s.paras[static_cast<std::size_t>(p0)];
    Table t;
    for (int p = p0; p <= p1; ++p) {
        const auto& q = s.paras[static_cast<std::size_t>(p)];
        TableRow row;
        int a = 0;
        for (;;) {
            const auto e = q.text.find('\t', static_cast<std::size_t>(a));
            const int b = e == std::string::npos ? static_cast<int>(q.text.size()) : static_cast<int>(e);
            TableCell c;
            if (b > a) {
                Para cp;
                cp.style = q.style == first.style ? std::string() : q.style;
                cp.text = q.text.substr(static_cast<std::size_t>(a), static_cast<std::size_t>(b - a));
                cp.runs = runs_between(q.runs, a, b);
                cp.over = q.over;
                c.paras.push_back(std::move(cp));
            }
            row.cells.push_back(std::move(c));
            if (e == std::string::npos) break;
            a = b + 1;
        }
        t.rows.push_back(std::move(row));
    }
    std::size_t cols = 1;
    for (const auto& r : t.rows) cols = std::max(cols, r.cells.size());
    for (auto& r : t.rows) r.cells.resize(cols);
    t.widths.assign(cols, std::max(12.0 * static_cast<double>(cols), width) / static_cast<double>(cols));
    t.header_rows = std::clamp(header_rows, 0, static_cast<int>(t.rows.size()) - 1);
    if (t.header_rows > 0 && !header_fill.empty()) { t.header_fill = header_fill; t.header_tint = 0.12; }
    Para tp;
    tp.style = first.style;
    tp.brk = first.brk;
    tp.text = kMarkTable;
    tp.tables = {std::move(t)};
    s.paras.erase(s.paras.begin() + p0, s.paras.begin() + p1 + 1);
    s.paras.insert(s.paras.begin() + p0, std::move(tp));
    if (!j.run("Convert Text to Table", {story}, [&] { d.put(story, s); })) return -1;
    return p0;
}

int table_to_text(DocJournal& j, Doc& d, const Doc::Id& story, int para) {
    const auto* t = table_at(d, story, para);
    if (!t) return 0;
    Story s = *d.as<Story>(story);
    const Para tp = s.paras[static_cast<std::size_t>(para)];
    const std::string style = t->cell_style.empty() ? tp.style : t->cell_style;
    std::vector<Para> out;
    const int R = static_cast<int>(t->rows.size()), C = table_cols(*t);
    for (int r = 0; r < R; ++r) {
        Para p;
        p.style = style;
        const auto& row = t->rows[static_cast<std::size_t>(r)];
        for (int c = 0; c < C; ++c) {
            if (c > 0) p.text += '\t';
            if (c >= static_cast<int>(row.cells.size()) || owner_of(*t, r, c) != std::pair<int, int>{r, c}) continue;
            const auto& cell = row.cells[static_cast<std::size_t>(c)];
            for (std::size_t k = 0; k < cell.paras.size(); ++k) {
                if (k > 0) p.text += ' ';
                const int at = static_cast<int>(p.text.size());
                for (auto run : cell.paras[k].runs) {
                    run.start += at;
                    run.end += at;
                    p.runs.push_back(std::move(run));
                }
                p.text += cell.paras[k].text;
            }
        }
        out.push_back(std::move(p));
    }
    if (out.empty()) return 0;
    out.front().brk = tp.brk;
    s.paras.erase(s.paras.begin() + para);
    s.paras.insert(s.paras.begin() + para, out.begin(), out.end());
    if (!j.run("Convert Table to Text", {story}, [&] { d.put(story, s); })) return 0;
    return static_cast<int>(out.size());
}

// ── s328: typing in a cell ──────────────────────────────────────────────────
TextPos cell_end(const TableCell& c) {
    if (c.paras.empty()) return {0, 0};
    return {static_cast<int>(c.paras.size()) - 1, static_cast<int>(c.paras.back().text.size())};
}

TextPos edit_cell(DocJournal& j, Doc& d, const Doc::Id& story, int para, int row, int col, TextPos a, TextPos b,
                  const std::string& text, const std::string& label, const std::string& merge_key) {
    const auto* t = table_at(d, story, para);
    if (!t || owner_of(*t, row, col) != std::pair<int, int>{row, col}) return {-1, -1};
    const auto& cell = t->rows[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(col)];
    // the cell's paragraphs as a story of their own, edited as a story's are
    Doc e;
    DocJournal je{e};
    e.set_door([&je] { return je.open(); });
    Story s;
    s.paras = cell.paras;
    if (s.paras.empty()) s.paras.emplace_back();   // style "": the table's
    je.run("cell", {"story.cell"}, [&] { e.put("story.cell", s); });
    const TextPos at = edit_text(je, e, "story.cell", a, b, text, label);
    auto out = e.as<Story>("story.cell")->paras;
    if (out.size() == 1 && out[0] == Para{}) out.clear();   // one empty paragraph: an empty cell
    edit_table(j, d, story, para, label, [&](Table& x) { x.rows[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(col)].paras = out; },
               merge_key);
    return at;
}

std::pair<int, int> next_cell(const Table& t, int r, int c, int dir) {
    const int R = static_cast<int>(t.rows.size()), C = table_cols(t);
    const auto o = owner_of(t, r, c);
    if (o.first < 0 || C == 0) return {-1, -1};
    for (int k = o.first * C + o.second + (dir < 0 ? -1 : 1); k >= 0 && k < R * C; k += dir < 0 ? -1 : 1) {
        const int rr = k / C, cc = k % C;
        if (owner_of(t, rr, cc) == std::pair<int, int>{rr, cc}) return {rr, cc};
    }
    return {-1, -1};
}

int table_tab_row(DocJournal& j, Doc& d, const Doc::Id& story, int para) {
    const auto* t = table_at(d, story, para);
    if (!t) return -1;
    const int at = static_cast<int>(t->rows.size()) - std::clamp(t->footer_rows, 0, static_cast<int>(t->rows.size()));
    if (!edit_table(j, d, story, para, "Insert Row", [&](Table& x) { table_insert_row(x, at); })) return -1;
    return at;
}

bool set_language(DocJournal& j, Doc& d, const std::string& lang) {   // s307
    if (lang == d.settings().language) return false;
    return j.run(lang.empty() ? std::string("Language: the app's") : "Language " + lang, {"doc"}, [&] {
        Settings s = d.settings();
        s.language = lang;
        d.put("doc", s);
    });
}

bool set_grid_view(DocJournal& j, Doc& d, int percent) {   // s353
    percent = std::clamp(percent, 0, 1000);
    if (percent == d.settings().grid_view) return false;
    return j.run("Grid view threshold", {"doc"}, [&] {
        Settings s = d.settings();
        s.grid_view = percent;
        d.put("doc", s);
    });
}

bool set_fit_limit(DocJournal& j, Doc& d, double limit) {   // s358
    limit = std::clamp(limit, 1.0, 50.0);
    if (limit == d.settings().fit_limit) return false;
    return j.run("Fit limit", {"doc"}, [&] {
        Settings s = d.settings();
        s.fit_limit = limit;
        d.put("doc", s);
    });
}

bool set_fit_live(DocJournal& j, Doc& d, bool on) {   // s362
    if (on == d.settings().fit_live) return false;
    return j.run(on ? "Fit as You Work On" : "Fit as You Work Off", {"doc"}, [&] {
        Settings s = d.settings();
        s.fit_live = on;
        d.put("doc", s);
    });
}

bool settle_fits(DocJournal& j, Doc& d, const Doc::Id& story, const std::vector<int>& paras, bool accept) {   // s359
    const auto* st = d.as<Story>(story);
    if (!st) return false;
    Story s = *st;
    int n = 0;
    for (std::size_t i = 0; i < s.paras.size(); ++i) {
        auto& p = s.paras[i];
        if (p.fit_state != FitState::Fitted) continue;
        if (!paras.empty() && std::find(paras.begin(), paras.end(), static_cast<int>(i)) == paras.end()) continue;
        p.fit_state = accept ? FitState::Accepted : FitState::Rejected;
        if (!accept) p.fit = 0;
        ++n;
    }
    if (n == 0) return false;
    const std::string label = std::string(accept ? "Accept " : "Reject ") + (n == 1 ? "Fit" : "Fits");
    return j.run(label, {story}, [&] { d.put(story, s); });
}

bool replace_word(DocJournal& j, Doc& d, const Doc::Id& story, int para, int from, int to, const std::string& was,
                  const std::string& with) {   // s307
    const auto* st = d.as<Story>(story);
    if (!st || para < 0 || para >= static_cast<int>(st->paras.size()) || with.empty() || with == was) return false;
    const auto& t = st->paras[static_cast<std::size_t>(para)].text;
    if (from < 0 || to > static_cast<int>(t.size()) || to <= from || t.compare(static_cast<std::size_t>(from), static_cast<std::size_t>(to - from), was) != 0)
        return false;
    edit_text(j, d, story, {para, from}, {para, to}, with, "Spelling");
    return true;
}

int change_all_words(DocJournal& j, Doc& d, const std::string& was, const std::string& with) {   // s307
    if (was.empty() || with.empty() || was == with) return 0;
    int n = 0;
    std::vector<Doc::Id> ids;
    for (const auto& sid : d.ids_of<Story>())
        for (const auto& p : d.as<Story>(sid)->paras)
            if (p.text.find(was) != std::string::npos) { ids.push_back(sid); break; }
    for (const auto& sid : d.ids_of<Story>())   // s322: or in a table's cells
        if (std::find(ids.begin(), ids.end(), sid) == ids.end())
            for (const auto& p : d.as<Story>(sid)->paras)
                if (!p.tables.empty()) { ids.push_back(sid); break; }
    if (ids.empty()) return 0;
    j.run("Change All \u201c" + was + "\u201d", ids, [&] {
        for (const auto& sid : ids)
            for (int p = 0; p < static_cast<int>(d.as<Story>(sid)->paras.size()); ++p) {
                const auto ws = spell::words_of(d.as<Story>(sid)->paras[static_cast<std::size_t>(p)].text, p);
                for (auto it = ws.rbegin(); it != ws.rend(); ++it)   // from the end: the earlier places stay put
                    if (it->text == was) {
                        edit_text(j, d, sid, {p, it->from}, {p, it->to}, with, "Spelling");
                        ++n;
                    }
                if (d.as<Story>(sid)->paras[static_cast<std::size_t>(p)].tables.empty()) continue;
                Story s2 = *d.as<Story>(sid);   // s322: its table's cells
                bool any = false;
                for (auto& t : s2.paras[static_cast<std::size_t>(p)].tables)
                    for (auto& row : t.rows)
                        for (auto& cell : row.cells)
                            for (auto& q : cell.paras) {
                                const auto cw = spell::words_of(q.text);
                                for (auto it = cw.rbegin(); it != cw.rend(); ++it)
                                    if (it->text == was) {
                                        q.text.replace(static_cast<std::size_t>(it->from), static_cast<std::size_t>(it->to - it->from), with);
                                        const int delta = static_cast<int>(with.size()) - (it->to - it->from);
                                        for (auto& r : q.runs) { if (r.start >= it->to) r.start += delta; if (r.end >= it->to) r.end += delta; }
                                        ++n;
                                        any = true;
                                    }
                            }
                if (any) d.put(sid, s2);
            }
    });
    return n;
}

bool set_author(DocJournal& j, Doc& d, const std::string& author) {   // s239
    std::string t = author;
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(t.begin());
    if (t == d.settings().author) return false;
    return j.run(t.empty() ? std::string("No author") : "Author \u201c" + t + "\u201d", {"doc"}, [&] {
        Settings s = d.settings();
        s.author = t;
        d.put("doc", s);
    });
}

bool set_title(DocJournal& j, Doc& d, const std::string& title) {
    std::string t = title;
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(t.begin());
    if (t.empty() || t == d.settings().title) return false;
    return j.run("Title \u201c" + t + "\u201d", {"doc"}, [&] {
        Settings s = d.settings();
        s.title = t;
        d.put("doc", s);
    });
}

bool set_trim(DocJournal& j, Doc& d, double w, double h) {
    const Settings old = d.settings();
    if (w < 36 || h < 36 || w > 5000 || h > 5000) return false;
    if (std::abs(w - old.trim_w) < 1e-9 && std::abs(h - old.trim_h) < 1e-9) return false;
    std::vector<Doc::Id> ids{"doc"};
    const auto at_trim = [&](double ph) { return std::abs(ph - old.trim_h) < 0.01; };
    for (const auto& p : d.pages()) if (at_trim(d.as<Page>(p)->h)) ids.push_back(p);
    for (const auto& m : d.ids_of<Master>()) if (at_trim(d.as<Master>(m)->h)) ids.push_back(m);
    const double kx = w / old.trim_w;
    return j.run("Trim size " + inches(w) + " \u00d7 " + inches(h) + " in", ids, [&] {
        Settings s = old;
        s.trim_w = w;
        s.trim_h = h;
        d.put("doc", s);
        for (const auto& id : ids) {
            if (auto* p = d.as<Page>(id)) {
                Page pg = *p;
                pg.w *= kx;
                pg.h = h;
                for (auto& f : pg.folds) f *= kx;
                d.put(id, pg);
            } else if (auto* m = d.as<Master>(id)) {
                Master ms = *m;
                ms.w *= kx;
                ms.h = h;
                for (auto& f : ms.folds) f *= kx;
                d.put(id, ms);
            }
        }
    });
}

bool set_master_size(DocJournal& j, Doc& d, const Doc::Id& master, double w, double h) {   // s147
    const auto* m = d.as<Master>(master);
    if (!m || w < 36 || h < 36 || w > 5000 || h > 5000) return false;
    if (std::abs(w - m->w) < 1e-9 && std::abs(h - m->h) < 1e-9) return false;
    const Master old = *m;
    std::vector<Doc::Id> ids{master};
    for (const auto& p : d.pages())
        if (const auto* pg = d.as<Page>(p); pg->master == master && std::abs(pg->w - old.w) < 0.01 && std::abs(pg->h - old.h) < 0.01)
            ids.push_back(p);
    const double kx = w / old.w;
    return j.run(master_label(d, master) + ": size " + inches(w) + " \u00d7 " + inches(h) + " in", ids, [&] {
        Master ms = old;
        ms.w = w;
        ms.h = h;
        for (auto& f : ms.folds) f *= kx;
        d.put(master, ms);
        for (std::size_t i = 1; i < ids.size(); ++i) {
            Page pg = *d.as<Page>(ids[i]);
            pg.w = w;
            pg.h = h;
            for (auto& f : pg.folds) f *= kx;
            d.put(ids[i], pg);
        }
    });
}

Size2 book_page_size(const Doc& d) {   // s354; s359b: Size2 (a pair by value -- the psABI note)
    std::map<std::pair<long, long>, std::size_t> by;   // hundredths of a point
    const auto key = [](double w, double h) { return std::pair<long, long>{std::lround(w * 100), std::lround(h * 100)}; };
    for (const auto& p : d.pages())
        if (const auto* m = d.as<Master>(d.as<Page>(p)->master)) ++by[key(m->w, m->h)];
    if (by.empty())
        for (const auto& mid : d.ids_of<Master>()) ++by[key(d.as<Master>(mid)->w, d.as<Master>(mid)->h)];
    if (by.empty()) return {d.settings().trim_w, d.settings().trim_h};
    auto best = by.begin();
    for (auto it = by.begin(); it != by.end(); ++it) if (it->second > best->second) best = it;
    return {best->first.first / 100.0, best->first.second / 100.0};
}

bool set_book_page_size(DocJournal& j, Doc& d, double w, double h) {   // s354
    if (w < 36 || h < 36 || w > 5000 || h > 5000) return false;
    const auto [ow, oh] = book_page_size(d);
    if (std::abs(w - ow) < 1e-9 && std::abs(h - oh) < 1e-9) return false;
    const auto at = [&](double x, double y) { return std::abs(x - ow) < 0.01 && std::abs(y - oh) < 0.01; };
    std::vector<Doc::Id> ids{"doc"};
    std::set<Doc::Id> masters;
    for (const auto& mid : d.ids_of<Master>())
        if (at(d.as<Master>(mid)->w, d.as<Master>(mid)->h)) { ids.push_back(mid); masters.insert(mid); }
    for (const auto& p : d.pages())
        if (const auto* pg = d.as<Page>(p); masters.count(pg->master) && at(pg->w, pg->h)) ids.push_back(p);
    const double kx = w / ow;
    return j.run("Page size " + inches(w) + " \u00d7 " + inches(h) + " in", ids, [&] {
        Settings st = d.settings();
        st.trim_w = w;
        st.trim_h = h;
        d.put("doc", st);
        for (const auto& id : ids) {
            if (const auto* m = d.as<Master>(id)) {
                Master ms = *m;
                ms.w = w;
                ms.h = h;
                for (auto& f : ms.folds) f *= kx;
                d.put(id, ms);
            } else if (const auto* p = d.as<Page>(id)) {
                Page pg = *p;
                pg.w = w;
                pg.h = h;
                for (auto& f : pg.folds) f *= kx;
                d.put(id, pg);
            }
        }
    });
}

const std::vector<SizePreset>& book_trims() {   // s354: the usual book sizes (points)
    static const std::vector<SizePreset> t{
        {"5 \u00d7 8 in", 360, 576, {}},      {"5.25 \u00d7 8 in", 378, 576, {}}, {"5.5 \u00d7 8.5 in", 396, 612, {}},
        {"6 \u00d7 9 in", 432, 648, {}},      {"7 \u00d7 10 in", 504, 720, {}},   {"8.5 \u00d7 11 in (Letter)", 612, 792, {}},
        {"A5 (148 \u00d7 210 mm)", 419.53, 595.28, {}}, {"A4 (210 \u00d7 297 mm)", 595.28, 841.89, {}}};
    return t;
}

bool set_master_bleed(DocJournal& j, Doc& d, const Doc::Id& master, double bleed) {   // s147
    const auto* m = d.as<Master>(master);
    if (!m || bleed < 0 || bleed > 72 || std::abs(bleed - m->bleed) < 1e-9) return false;
    return j.run(master_label(d, master) + ": bleed " + inches(bleed) + " in", {master}, [&] {
        Master ms = *d.as<Master>(master);
        ms.bleed = bleed;
        d.put(master, ms);
    });
}

bool set_master_facing(DocJournal& j, Doc& d, const Doc::Id& master, bool facing) {   // s147
    const auto* m = d.as<Master>(master);
    if (!m || m->facing == facing) return false;
    return j.run(master_label(d, master) + (facing ? ": facing pages" : ": single pages"), {master}, [&] {
        Master ms = *d.as<Master>(master);
        ms.facing = facing;
        d.put(master, ms);
    });
}

bool set_bleed(DocJournal& j, Doc& d, double bleed) {
    if (bleed < 0 || bleed > 72 || std::abs(bleed - d.settings().bleed) < 1e-9) return false;
    std::vector<Doc::Id> ids{"doc"};   // s147: the document's default, and every master's
    for (const auto& m : d.ids_of<Master>()) ids.push_back(m);
    return j.run("Bleed " + inches(bleed) + " in", ids, [&] {
        Settings s = d.settings();
        s.bleed = bleed;
        d.put("doc", s);
        for (std::size_t i = 1; i < ids.size(); ++i) {
            Master m = *d.as<Master>(ids[i]);
            m.bleed = bleed;
            d.put(ids[i], m);
        }
    });
}

bool set_facing(DocJournal& j, Doc& d, bool facing) {
    if (facing == d.settings().facing) return false;
    std::vector<Doc::Id> ids{"doc"};   // s147: the document's default, and every master's
    for (const auto& m : d.ids_of<Master>()) ids.push_back(m);
    return j.run(facing ? "Facing pages" : "Single pages", ids, [&] {
        Settings s = d.settings();
        s.facing = facing;
        d.put("doc", s);
        for (std::size_t i = 1; i < ids.size(); ++i) {
            Master m = *d.as<Master>(ids[i]);
            m.facing = facing;
            d.put(ids[i], m);
        }
    });
}

bool set_wrap_beneath(DocJournal& j, Doc& d, bool on) {   // s069
    if (on == d.settings().wrap_beneath) return false;
    return j.run("Text wrap affects", {"doc"}, [&] {
        Settings s = d.settings();
        s.wrap_beneath = on;
        d.put("doc", s);
    });
}

bool set_note_numbering(DocJournal& j, Doc& d, NoteRestart restart, NoteStyle style) {   // s111
    if (restart == d.settings().note_restart && style == d.settings().note_style) return false;
    return j.run("Footnote numbering", {"doc"}, [&] {
        Settings s = d.settings();
        s.note_restart = restart;
        s.note_style = style;
        d.put("doc", s);
    });
}

bool set_note_area(DocJournal& j, Doc& d, int percent) {   // s117
    percent = std::clamp(percent, 10, 100);
    if (percent == d.settings().note_area) return false;
    return j.run("Footnote area", {"doc"}, [&] {
        Settings s = d.settings();
        s.note_area = percent;
        d.put("doc", s);
    });
}

bool set_note_look(DocJournal& j, Doc& d, int rule, double rule_w, double space, const std::string& cont) {   // s118
    rule = std::clamp(rule, 0, 100);
    rule_w = std::clamp(rule_w, 0.1, 6.0);
    space = std::clamp(space, 0.0, 36.0);
    std::string c = cont;
    std::replace(c.begin(), c.end(), '\n', ' ');
    const auto& o = d.settings();
    if (rule == o.note_rule && rule_w == o.note_rule_w && space == o.note_space && c == o.note_cont) return false;
    return j.run("Footnote look", {"doc"}, [&] {
        Settings s = d.settings();
        s.note_rule = rule;
        s.note_rule_w = rule_w;
        s.note_space = space;
        s.note_cont = c;
        d.put("doc", s);
    });
}

bool set_note_place(DocJournal& j, Doc& d, NoteAt at, const std::string& title) {   // s120
    std::string t = title;
    std::replace(t.begin(), t.end(), '\n', ' ');
    if (at == d.settings().note_at && t == d.settings().note_title) return false;
    return j.run(at == NoteAt::StoryEnd ? "Endnotes" : "Footnotes", {"doc"}, [&] {
        Settings s = d.settings();
        s.note_at = at;
        s.note_title = t;
        d.put("doc", s);
    });
}

bool set_note_num(DocJournal& j, Doc& d, Settings::NoteNum how) {   // s126
    if (how == d.settings().note_num) return false;
    return j.run("Footnote numbers", {"doc"}, [&] {
        Settings s = d.settings();
        s.note_num = how;
        d.put("doc", s);
    });
}

bool save_query(DocJournal& j, Doc& d, SavedQuery q) {   // s078
    const auto a = q.name.find_first_not_of(" \t"), b = q.name.find_last_not_of(" \t");
    if (a == std::string::npos) return false;
    q.name = q.name.substr(a, b - a + 1);
    Settings s = d.settings();
    auto it = std::find_if(s.queries.begin(), s.queries.end(), [&](const SavedQuery& x) { return x.name == q.name; });
    if (it != s.queries.end()) {
        if (*it == q) return false;
        *it = q;
    } else {
        s.queries.push_back(q);
        std::sort(s.queries.begin(), s.queries.end(), [](const SavedQuery& x, const SavedQuery& y) { return x.name < y.name; });
    }
    return j.run("Save query", {"doc"}, [&] { d.put("doc", s); });
}

bool delete_query(DocJournal& j, Doc& d, const std::string& name) {   // s078
    Settings s = d.settings();
    const auto n = s.queries.size();
    std::erase_if(s.queries, [&](const SavedQuery& x) { return x.name == name; });
    if (s.queries.size() == n) return false;
    return j.run("Delete query", {"doc"}, [&] { d.put("doc", s); });
}

bool set_units(DocJournal& j, Doc& d, Units u) {   // s073
    if (u == d.settings().units) return false;
    return j.run("Units", {"doc"}, [&] {
        Settings s = d.settings();
        s.units = u;
        d.put("doc", s);
    });
}

bool set_ruler_origin(DocJournal& j, Doc& d, RulerOrigin o) {   // s154
    const auto& st = d.settings();
    if (st.ruler_origin == o && st.zero_x == 0 && st.zero_y == 0) return false;
    return j.run("Ruler origin", {"doc"}, [&] {
        Settings s = d.settings();
        s.ruler_origin = o;
        s.zero_x = s.zero_y = 0;   // the zero point back to the origin
        d.put("doc", s);
    });
}

bool set_ruler_zero(DocJournal& j, Doc& d, double x, double y) {   // s154
    const auto& st = d.settings();
    if (st.ruler_origin == RulerOrigin::Spine) return false;
    if (std::abs(st.zero_x - x) < 1e-9 && std::abs(st.zero_y - y) < 1e-9) return false;
    return j.run("Zero point", {"doc"}, [&] {
        Settings s = d.settings();
        s.zero_x = x;
        s.zero_y = y;
        d.put("doc", s);
    });
}

bool set_export(DocJournal& j, Doc& d, const ExportPrefs& e) {
    if (d.settings().exp == e) return false;
    return j.run("Export settings", {"doc"}, [&] {
        Settings s = d.settings();
        s.exp = e;
        d.put("doc", s);
    });
}

bool set_list_styles(DocJournal& j, Doc& d, const Doc::Id& list, const std::vector<Doc::Id>& styles) {   // s088
    const auto* l = d.as<GenList>(list);
    if (!l) return false;
    std::vector<Doc::Id> v;
    for (const auto& s : styles)
        if (const auto* st = d.as<Style>(s); st && st->kind == StyleKind::Paragraph && std::find(v.begin(), v.end(), s) == v.end())
            v.push_back(s);
    if (v == l->from_styles) return false;
    return j.run("List styles", {list}, [&] {
        GenList nl = *d.as<GenList>(list);
        nl.from_styles = v;
        d.put(list, nl);
    });
}

int list_title_paras(const Story& st) {   // s090
    if (st.paras.empty()) return 0;
    const auto& p0 = st.paras.front();
    if (p0.text.empty() || p0.text.find('\t') != std::string::npos) return 0;
    if (st.paras.size() == 1) return 1;
    for (std::size_t k = 1; k < st.paras.size(); ++k)
        if (st.paras[k].style != p0.style) return 1;
    return 0;
}

bool set_list_entry_style(DocJournal& j, Doc& d, const Doc::Id& list, int level, const Doc::Id& style) {   // s090
    const auto* l = d.as<GenList>(list);
    if (!l || level < 1 || level > 9) return false;
    if (!style.empty()) {
        const auto* s = d.as<Style>(style);
        if (!s || s->kind != StyleKind::Paragraph) return false;
    }
    const auto at = static_cast<std::size_t>(level - 1);
    const std::string now = at < l->entry_styles.size() ? l->entry_styles[at] : std::string{};
    if (now == style) return false;
    return j.run("Entry style", {list}, [&] {
        GenList nl = *d.as<GenList>(list);
        if (nl.entry_styles.size() <= at) nl.entry_styles.resize(at + 1);
        nl.entry_styles[at] = style;
        while (!nl.entry_styles.empty() && nl.entry_styles.back().empty()) nl.entry_styles.pop_back();
        d.put(list, nl);
    });
}

bool set_list_numbers(DocJournal& j, Doc& d, const Doc::Id& list, bool on) {   // s090
    const auto* l = d.as<GenList>(list);
    if (!l || l->numbers == on) return false;
    return j.run(on ? "Page numbers" : "No page numbers", {list}, [&] {
        GenList nl = *d.as<GenList>(list);
        nl.numbers = on;
        d.put(list, nl);
    });
}

Doc::Id add_list(DocJournal& j, Doc& d, ListKind kind, const std::string& name, const Doc::Id& on) {   // s135
    if (!on.empty() && !d.as<Page>(on)) return {};
    double pos = 0;
    for (const auto& id : d.ids_of<GenList>()) pos = std::max(pos, d.as<GenList>(id)->pos);
    const Doc::Id id = d.fresh_id("list");
    GenList l;
    l.name = name;
    l.kind = kind;
    l.pos = pos + 1;
    l.placed_on = on;
    l.built_entries = -1;
    j.run("New " + name, {}, [&]() -> std::vector<Doc::Id> { d.put(id, l); return {id}; });
    return id;
}

namespace {
bool letter_head(const std::string& w) {   // s135: one character -- an index's letter heading
    if (w.empty()) return false;
    const auto c = static_cast<unsigned char>(w[0]);
    const std::size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
    return w.size() == n;
}
}  // namespace

int list_title_paras(const Story& st, ListKind kind) {   // s135
    const int t = list_title_paras(st);
    if (kind != ListKind::Index || t == 0) return t;
    return letter_head(st.paras.front().text) ? 0 : t;
}

Doc::Id list_story(const Doc& d, const Doc::Id& list) {   // s141 (s140's adoption, shared)
    const auto* l = d.as<GenList>(list);
    if (!l) return {};
    if (d.as<Story>(l->story)) return l->story;
    if (l->kind != ListKind::Bibliography || !d.as<Page>(l->placed_on)) return {};
    for (const auto& fid : d.frames_on(l->placed_on)) {
        const auto* f = d.as<Frame>(fid);
        const auto* fs = f && !f->story.empty() ? d.as<Story>(f->story) : nullptr;
        if (!fs || fs->paras.empty()) continue;
        if (std::all_of(fs->paras.begin(), fs->paras.end(), [&](const Para& p) {
                return std::find(l->from_styles.begin(), l->from_styles.end(), p.style) != l->from_styles.end();
            }))
            return f->story;
    }
    return {};
}

bool set_list_cite_order(DocJournal& j, Doc& d, const Doc::Id& list, bool on) {   // s142
    const auto* l = d.as<GenList>(list);
    if (!l || l->kind != ListKind::Bibliography || l->cite_order == on) return false;
    return j.run(on ? "Order: First Cited" : "Order: Alphabetical", {list}, [&] {
        GenList nl = *d.as<GenList>(list);
        nl.cite_order = on;
        d.put(list, nl);
    });
}

bool build_list(DocJournal& j, Doc& d, const Doc::Id& list, const std::vector<ListEntry>& entries) {   // s087
    const auto* l = d.as<GenList>(list);
    if (!l) return false;
    const auto* st = l->story.empty() ? nullptr : d.as<Story>(l->story);
    // s140: a bibliography with no story yet, its page already holding a story all of
    // sources (typed there by hand): that one is it -- sorted where it is, no frame on top.
    Doc::Id adopt;
    if (!st && l->kind == ListKind::Bibliography) {
        adopt = list_story(d, list);
        st = adopt.empty() ? nullptr : d.as<Story>(adopt);
    }
    const auto* pg = l->placed_on.empty() ? nullptr : d.as<Page>(l->placed_on);
    if (!st && !pg) return false;
    // Level 1's style, and the title.
    Doc::Id entry_style;
    std::vector<Para> paras;
    if (st) {   // s090: the title by style (entries may have no tab)
        const auto t = static_cast<std::size_t>(list_title_paras(*st, l->kind));   // s135: an index's letter isn't a title
        if (t < st->paras.size()) {
            entry_style = st->paras[t].style;
        } else if (!st->paras.empty()) {
            entry_style = st->paras.front().style;
        }
        // s135: an index's level 1 -- the first entry that isn't a letter heading.
        // (s140: braces -- the else above had bound to this loop's if since s135.)
        if (l->kind == ListKind::Index)
            for (auto k = t; k < st->paras.size(); ++k)
                if (!letter_head(st->paras[k].text)) {
                    entry_style = st->paras[k].style;
                    break;
                }
        if (t == 1) paras.push_back(st->paras.front());   // the title
    } else {
        for (const auto& s : d.ids_of<Style>())
            if (d.as<Style>(s)->kind == StyleKind::Paragraph) { entry_style = s; break; }
    }
    const auto set_style = [&](int lv) -> std::string {   // the list's own pick for a level, if it's a paragraph style
        if (lv < 1 || lv > static_cast<int>(l->entry_styles.size())) return {};
        const auto& id = l->entry_styles[static_cast<std::size_t>(lv - 1)];
        const auto* s = d.as<Style>(id);
        return s && s->kind == StyleKind::Paragraph ? id : std::string{};
    };
    // s140: a bibliography's entries, unless picked, in the style it gathers -- its own story is
    // one of its sources (built again, the same), so they keep it.
    if (l->kind == ListKind::Bibliography && !l->from_styles.empty())
        if (const auto* g = d.as<Style>(l->from_styles.front()); g && g->kind == StyleKind::Paragraph) entry_style = l->from_styles.front();
    if (const auto own = set_style(1); !own.empty()) entry_style = own;
    // s088: each deeper level's style -- the list's, else by name, else to be made.
    int deepest = 1;
    for (const auto& e : entries) deepest = std::max(deepest, e.level);
    const auto* base = d.as<Style>(entry_style);
    std::vector<Doc::Id> lv_style(static_cast<std::size_t>(deepest + 1));
    std::vector<int> to_make;
    lv_style[1] = entry_style;
    for (int lv = 2; lv <= deepest; ++lv) {
        auto id = set_style(lv);
        if (id.empty() && base) {
            const std::string want = base->name + " " + std::to_string(lv);
            for (const auto& s : d.ids_of<Style>())
                if (const auto* x = d.as<Style>(s); x->kind == StyleKind::Paragraph && x->name == want) { id = s; break; }
        }
        if (id.empty() && base) to_make.push_back(lv);
        if (id.empty()) id = entry_style;   // no base to make one from: level 1's (made ones replace it below)
        lv_style[static_cast<std::size_t>(lv)] = id;
    }
    // s135: an index's letter headings -- their style found by name, else made below.
    Doc::Id head_style;
    bool make_head = false;
    if (std::any_of(entries.begin(), entries.end(), [](const ListEntry& e) { return e.level == 0; })) {
        if (base) {
            const std::string want = base->name + " Letter";
            for (const auto& s : d.ids_of<Style>())
                if (const auto* x = d.as<Style>(s); x->kind == StyleKind::Paragraph && x->name == want) { head_style = s; break; }
            make_head = head_style.empty();
        }
        if (head_style.empty()) head_style = entry_style;
    }
    const std::string sep = l->kind == ListKind::Index ? ", " : "\t";   // s135: an index: "harbor, 1, 3"
    const std::size_t title = paras.size();
    for (const auto& e : entries) {
        if (e.level == 0) { paras.push_back({head_style, e.text}); continue; }
        if (e.para) {   // s140: the source itself, in the entry style
            Para p = *e.para;
            p.style = lv_style[static_cast<std::size_t>(std::clamp(e.level, 1, deepest))];
            paras.push_back(std::move(p));
            continue;
        }
        paras.push_back({lv_style[static_cast<std::size_t>(std::clamp(e.level, 1, deepest))],
                         l->numbers && !e.folio.empty() ? e.text + sep + e.folio
                                                        : e.text});   // s090: or the words alone; s140: none to write, the words alone
    }
    if (paras.empty()) paras.push_back({entry_style, ""});
    const int n = static_cast<int>(entries.size());
    if (st && adopt.empty() && to_make.empty() && !make_head && st->paras == paras && l->built_entries == n) return false;   // s142: an adoption is a change
    std::vector<Doc::Id> ids{list};
    if (st) ids.push_back(adopt.empty() ? l->story : adopt);
    return j.run("Build " + l->name, ids, [&]() -> std::vector<Doc::Id> {
        std::vector<Doc::Id> made;
        GenList nl = *d.as<GenList>(list);
        if (!adopt.empty()) nl.story = adopt;   // s140
        if (make_head) {   // s135: the letter headings' style
            double pos = 0;
            for (const auto& s : d.ids_of<Style>()) pos = std::max(pos, d.as<Style>(s)->pos);
            Style ns = *d.as<Style>(entry_style);
            ns.name = ns.name + " Letter";
            ns.pos = pos + 1;
            ns.based_on = entry_style;
            ns.next.clear();
            ns.bold = true;
            ns.space_before += 6;
            ns.own = {"bold", "space_before"};
            const Doc::Id sid = d.fresh_id("style");
            d.put(sid, ns);
            made.push_back(sid);
            for (std::size_t k = 0; k < entries.size(); ++k)
                if (entries[k].level == 0) paras[title + k].style = sid;
        }
        // s088: the deeper levels' styles, made on first need.
        if (!to_make.empty()) {
            double pos = 0;
            for (const auto& s : d.ids_of<Style>()) pos = std::max(pos, d.as<Style>(s)->pos);
            for (int lv : to_make) {
                Style ns = *d.as<Style>(entry_style);
                ns.name = ns.name + " " + std::to_string(lv);
                ns.pos = ++pos;
                ns.based_on = entry_style;
                ns.next.clear();
                ns.left_indent += 12.0 * (lv - 1);
                for (auto& t : ns.tabs) t.pos = std::max(0.0, t.pos - 12.0 * (lv - 1));   // stops count from the indent: same place on the page
                ns.own = {"left_indent", "tabs"};
                const Doc::Id sid = d.fresh_id("style");
                d.put(sid, ns);
                made.push_back(sid);
                for (std::size_t k = 0; k < entries.size(); ++k)
                    if (entries[k].level > 0 && std::clamp(entries[k].level, 1, deepest) == lv) paras[title + k].style = sid;
                if (nl.entry_styles.size() < static_cast<std::size_t>(lv)) nl.entry_styles.resize(static_cast<std::size_t>(lv));
                nl.entry_styles[static_cast<std::size_t>(lv - 1)] = sid;
            }
        }
        if (d.as<Story>(nl.story)) {
            Story s = *d.as<Story>(nl.story);
            s.paras = paras;
            d.put(nl.story, s);
        } else {
            const Doc::Id sid = d.fresh_id("story");
            d.put(sid, Story{nl.name, paras});
            made.push_back(sid);
            Rect r = margin_rect(d, nl.placed_on);
            if (r.w < 1 || r.h < 1) { const auto* p = d.as<Page>(nl.placed_on); r = {36, 36, p->w - 72, p->h - 72}; }
            Frame f;
            f.owner = nl.placed_on;
            f.kind = FrameKind::Text;
        f.layer = d.active_layer();   // s305
            f.x = r.x; f.y = r.y; f.w = r.w; f.h = r.h;
            double z = 0;
            for (const auto& o : d.frames_on(nl.placed_on)) z = std::max(z, d.as<Frame>(o)->z);
            f.z = z + 1;
            f.story = sid;
            const Doc::Id fid = d.fresh_id("frame");
            d.put(fid, f);
            made.push_back(fid);
            nl.story = sid;
        }
        nl.built_entries = n;
        d.put(list, nl);
        return made;
    });
}

namespace {
// s025 / s072: the page's own copy of master item `mf`, made inside a step;
// its records (the frame, a text frame's story) go on `ids`.
// s182 (W2): an item across the spine, overridden on one page, keeps only
// the part on that page -- cut at the spine, so it no longer hangs over
// the facing page (where the master's other part still shows). A picture
// stays exactly where it was (placed by hand from its old place); a shape
// keeps its fill (a stroke gains an edge at the spine). Kept whole, as
// before: a text frame (cutting it would reflow its words -- Scott's
// call), a turned one, and a vector picture set to Fill / Fit (its aspect
// isn't known here). `c` is already shifted for the page (across_dx).
void cut_at_spine(const Doc& d, Frame& c, Side side) {
    if (!c.across || (side != Side::Left && side != Side::Right) || c.rot != 0) return;
    if (c.kind == FrameKind::Text) return;
    const auto* m = d.as<Master>(c.owner);
    if (!m) return;
    const double x0 = side == Side::Right ? std::max(c.x, 0.0) : c.x;
    const double x1 = side == Side::Left ? std::min(c.x + c.w, m->w) : c.x + c.w;
    if (x1 - x0 <= 0 || (x0 == c.x && x1 == c.x + c.w)) return;   // nothing over the spine
    if (c.kind == FrameKind::Image && !c.asset.empty()) {
        const auto* a = d.as<Asset>(c.asset);
        const bool known = a && a->px_w > 0 && a->px_h > 0;
        if (c.fit != ImageFit::Custom && !known) return;
        const Rect pr = picture_rect({0, 0, c.w, c.h}, c, known ? a->px_w : 1, known ? a->px_h : 1);
        c.fit = ImageFit::Custom;
        c.pic_x = pr.x - (x0 - c.x);
        c.pic_y = pr.y;
        c.pic_w = pr.w;
    }
    c.x = x0;
    c.w = x1 - x0;
}

Doc::Id copy_master_item(Doc& d, const Doc::Id& page, const Doc::Id& mf, std::vector<Doc::Id>& ids) {
    Frame c = *d.as<Frame>(mf);
    const Side side = d.side_of(page);
    c.x += across_dx(d, c, side);   // s155: across the spine -- where it sits on this page
    cut_at_spine(d, c, side);       // s182 (W2): and only the part on this page
    c.across = false;
    c.owner = page;
    c.overrides = mf;
    c.side = Side::Any;
    c.next.clear();
    c.z = 0;
    for (const auto& o : d.frames_on(page)) c.z = std::max(c.z, d.as<Frame>(o)->z + 1);
    if (const auto* st = d.as<Story>(c.story)) {   // its own words from here on
        Story s = *st;
        s.name += " (page " + d.folio(page) + ")";
        c.story = d.fresh_id("story");
        d.put(c.story, s);
        ids.push_back(c.story);
    }
    const auto made = d.fresh_id("frame");
    d.put(made, c);
    ids.push_back(made);
    return made;
}
}  // namespace

std::vector<Doc::Id> overridable_items(const Doc& d, const Doc::Id& page) {
    std::vector<Doc::Id> out;
    if (!d.as<Page>(page)) return out;
    for (const auto& m : master_chain(d, page))
        for (const auto& fid : d.frames_on(m))
            if (master_item_on(d, fid, page)) out.push_back(fid);
    return out;
}

Doc::Id override_master_item(DocJournal& j, Doc& d, const Doc::Id& page, const Doc::Id& mf) {
    const auto* f = d.as<Frame>(mf);
    if (!f || !d.as<Page>(page) || !d.as<Master>(f->owner)) return {};
    const auto chain = master_chain(d, page);
    if (std::find(chain.begin(), chain.end(), f->owner) == chain.end() || !master_item_on(d, mf, page)) return {};
    Doc::Id made;
    j.run("Override master item", {}, [&] {
        std::vector<Doc::Id> ids;   // what's made: the step's records
        made = copy_master_item(d, page, mf, ids);
        return ids;
    });
    return made;
}

std::vector<Doc::Id> override_all(DocJournal& j, Doc& d, const std::vector<Doc::Id>& pages) {
    std::vector<std::pair<Doc::Id, Doc::Id>> plan;   // page, master item
    for (const auto& p : pages)
        for (const auto& mf : overridable_items(d, p)) plan.push_back({p, mf});
    std::vector<Doc::Id> made;
    if (plan.empty()) return made;
    j.run(plan.size() == 1 ? "Override master item" : "Override all master items", {}, [&] {
        std::vector<Doc::Id> ids;
        for (const auto& [p, mf] : plan) made.push_back(copy_master_item(d, p, mf, ids));
        return ids;
    });
    return made;
}

std::vector<Doc::Id> override_master_items(DocJournal& j, Doc& d, const std::vector<MasterItemOn>& items) {   // s169
    std::vector<MasterItemOn> plan;
    for (const auto& it : items) {
        const auto* f = d.as<Frame>(it.item);
        if (!f || !d.as<Page>(it.page) || !d.as<Master>(f->owner)) continue;
        const auto chain = master_chain(d, it.page);
        if (std::find(chain.begin(), chain.end(), f->owner) == chain.end() || !master_item_on(d, it.item, it.page)) continue;
        if (std::any_of(plan.begin(), plan.end(), [&](const MasterItemOn& p) { return p.page == it.page && p.item == it.item; })) continue;
        plan.push_back(it);
    }
    std::vector<Doc::Id> made;
    if (plan.empty()) return made;
    j.run(plan.size() == 1 ? "Override master item" : "Override " + std::to_string(plan.size()) + " master items", {}, [&] {
        std::vector<Doc::Id> ids;
        for (const auto& p : plan) made.push_back(copy_master_item(d, p.page, p.item, ids));
        return ids;
    });
    return made;
}

bool remove_all_overrides(DocJournal& j, Doc& d, const std::vector<Doc::Id>& pages) {
    std::vector<Doc::Id> copies;
    for (const auto& p : pages)
        if (d.as<Page>(p))
            for (const auto& f : d.frames_on(p))
                if (!d.as<Frame>(f)->overrides.empty()) copies.push_back(f);
    return remove_overrides(j, d, copies);
}

bool remove_overrides(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids) {
    std::vector<Doc::Id> frames, stories;
    for (const auto& id : ids)
        if (const auto* f = d.as<Frame>(id); f && !f->overrides.empty()) {
            frames.push_back(id);
            if (!f->story.empty() && !used_by_other(d, f->story, {id})) stories.push_back(f->story);
        }
    if (frames.empty()) return false;
    auto touched = frames;
    touched.insert(touched.end(), stories.begin(), stories.end());
    return j.run(frames.size() == 1 ? "Remove override" : "Remove overrides", touched, [&] {
        for (const auto& id : frames) d.put(id, std::nullopt);
        for (const auto& s : stories) d.put(s, std::nullopt);
    });
}

bool edit_masters(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::string& label,
                  const std::function<void(Master&)>& f) {
    std::vector<Doc::Id> ms;
    for (const auto& id : ids) {
        const auto* m = d.as<Master>(id);
        if (!m) continue;
        Master t = *m;
        f(t);
        if (!(t == *m)) ms.push_back(id);
    }
    if (ms.empty()) return false;
    return j.run(label, ms, [&] {
        for (const auto& id : ms) {
            Master t = *d.as<Master>(id);
            f(t);
            d.put(id, t);
        }
    });
}

bool edit_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::string& label,
                 const std::function<void(Frame&)>& f) {
    std::vector<Doc::Id> frames;
    for (const auto& id : ids) {
        const auto* fr = d.as<Frame>(id);
        if (!fr) continue;
        Frame t = *fr;
        f(t);
        if (!(t == *fr)) frames.push_back(id);
    }
    if (frames.empty()) return false;
    return j.run(label, frames, [&] {
        for (const auto& id : frames) {
            Frame t = *d.as<Frame>(id);
            f(t);
            d.put(id, t);
        }
    });
}

// ── s228: turning frames ─────────────────────────────────────────────────────
double norm_deg(double a) {
    a = std::fmod(a, 360.0);
    if (a <= -180) a += 360;
    if (a > 180) a -= 360;
    a = std::round(a * 100) / 100;
    return a == -0.0 ? 0.0 : a;
}

XY ref_point(const Frame& f, int ref) {
    ref = std::clamp(ref, 0, 8);
    double x = f.x + f.w * (ref % 3) / 2.0, y = f.y + f.h * (ref / 3) / 2.0;
    from_box(f, x, y);
    return {x, y};
}

Rect frames_bounds(const Doc& d, const std::vector<Doc::Id>& ids) {
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    for (const auto& id : ids)
        if (const auto* f = d.as<Frame>(id)) {
            const Rect b = frame_bounds(*f);
            x0 = std::min(x0, b.x); y0 = std::min(y0, b.y); x1 = std::max(x1, b.r()); y1 = std::max(y1, b.b());
        }
    if (x1 < x0) return {};
    return {x0, y0, x1 - x0, y1 - y0};
}

namespace {
// The frame's centre moved to (cx, cy), its box with it.
void centre_at(Frame& f, double cx, double cy) {
    const double dx = cx - (f.x + f.w / 2), dy = cy - (f.y + f.h / 2);
    f.x += dx;
    f.y += dy;   // (a path's points are its box's: they come along)
}
}  // namespace

Frame rotated(const Frame& f0, double deg, double px, double py) {   // s231
    Frame f = f0;
    const double a = -deg * M_PI / 180, c = std::cos(a), s = std::sin(a);
    const double cx = f.x + f.w / 2 - px, cy = f.y + f.h / 2 - py;
    f.rot = norm_deg(f.rot + deg);
    centre_at(f, px + c * cx - s * cy, py + s * cx + c * cy);
    return f;
}

bool rotate_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, double deg, double px, double py,
                   const std::string& label) {
    if (std::abs(norm_deg(deg)) < 1e-9) return false;
    return edit_frames(j, d, ids, label, [&](Frame& f) { f = rotated(f, deg, px, py); });
}

bool flip_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, bool vertical, double px, double py) {
    // Mirror left-right about x = px: rot and shear negate, flip toggles (D . R . Sh . F = R' . Sh' . D . F).
    // Top-bottom: the same after a half turn about the pivot.
    return edit_frames(j, d, ids, vertical ? "Flip Vertical" : "Flip Horizontal", [&](Frame& f) {
        double cx = f.x + f.w / 2, cy = f.y + f.h / 2;
        double r = f.rot;
        if (vertical) {   // a half turn first: the centre to the pivot's other side
            r += 180;
            cx = 2 * px - cx;
            cy = 2 * py - cy;
        }
        f.rot = norm_deg(-r);
        f.shear = -f.shear;
        if (f.shear == -0.0) f.shear = 0;
        f.flip = !f.flip;
        centre_at(f, 2 * px - cx, cy);
    });
}

bool scale_frames(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, double kx, double ky, double px, double py,
                  const std::string& label) {   // s232
    if (kx <= 0 || ky <= 0 || (kx == 1 && ky == 1)) return false;
    const Xf a = about(px, py, kx, 0, 0, ky);
    return edit_frames(j, d, ids, label, [&](Frame& f) { f = transformed(f, a); });
}

bool set_scale(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, double sx, double sy, int ref, const std::string& label) {
    return edit_frames(j, d, ids, label, [&](Frame& f) {
        const XY before = ref_point(f, ref);
        if (!std::isnan(sx) && sx > 0) f.sx = std::round(std::clamp(sx, 0.01, 100.0) * 1e6) / 1e6;
        if (!std::isnan(sy) && sy > 0) f.sy = std::round(std::clamp(sy, 0.01, 100.0) * 1e6) / 1e6;
        const XY after = ref_point(f, ref);
        if (std::abs(after.x - before.x) > 1e-9 || std::abs(after.y - before.y) > 1e-9)
            centre_at(f, f.x + f.w / 2 + before.x - after.x, f.y + f.h / 2 + before.y - after.y);
    });
}

bool set_turn(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, double rot, double shear, int ref,
              const std::string& label) {
    return edit_frames(j, d, ids, label, [&](Frame& f) {
        const XY before = ref_point(f, ref);
        if (!std::isnan(rot)) f.rot = norm_deg(rot);
        if (!std::isnan(shear)) f.shear = std::clamp(std::round(shear * 100) / 100, -85.0, 85.0);
        const XY after = ref_point(f, ref);
        if (std::abs(after.x - before.x) > 1e-9 || std::abs(after.y - before.y) > 1e-9)
            centre_at(f, f.x + f.w / 2 + before.x - after.x, f.y + f.h / 2 + before.y - after.y);
    });
}

bool set_wrap_shape(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids,
                    const std::map<Doc::Id, std::vector<float>>& traced) {
    std::vector<Doc::Id> frames, assets;
    for (const auto& id : ids) {
        const auto* fr = d.as<Frame>(id);
        if (!fr || fr->kind != FrameKind::Image) continue;
        if (fr->wrap != Wrap::Shape) frames.push_back(id);
        const auto t = traced.find(fr->asset);
        if (const auto* a = d.as<Asset>(fr->asset); a && t != traced.end() && a->shape != t->second &&
                                                   std::find(assets.begin(), assets.end(), fr->asset) == assets.end())
            assets.push_back(fr->asset);
    }
    if (frames.empty() && assets.empty()) return false;
    std::vector<Doc::Id> touched = frames;
    touched.insert(touched.end(), assets.begin(), assets.end());
    return j.run("Text wrap", touched, [&] {
        for (const auto& id : frames) {
            Frame t = *d.as<Frame>(id);
            if (t.wrap == Wrap::None && t.wrap_off == Sides{}) t.wrap_off = {9, 9, 9, 9};
            t.wrap = Wrap::Shape;
            d.put(id, t);
        }
        for (const auto& id : assets) {
            Asset a = *d.as<Asset>(id);
            a.shape = traced.at(id);
            d.put(id, a);
        }
    });
}

// ── stacking order (s070) ───────────────────────────────────────────────────
namespace {
// The owner's frames bottom up, rearranged.
std::vector<Doc::Id> arranged(std::vector<Doc::Id> order, const std::set<Doc::Id>& picked, Arrange how) {
    const auto is = [&](const Doc::Id& id) { return picked.count(id) > 0; };
    if (how == Arrange::Front || how == Arrange::Back) {
        std::vector<Doc::Id> in, out;
        for (const auto& id : order) (is(id) ? in : out).push_back(id);
        if (how == Arrange::Front) { out.insert(out.end(), in.begin(), in.end()); return out; }
        in.insert(in.end(), out.begin(), out.end());
        return in;
    }
    // Forward: from the top down, a picked frame swaps with the unpicked one above it.
    const int n = static_cast<int>(order.size());
    if (how == Arrange::Forward) {
        for (int i = n - 2; i >= 0; --i)
            if (is(order[static_cast<std::size_t>(i)]) && !is(order[static_cast<std::size_t>(i + 1)]))
                std::swap(order[static_cast<std::size_t>(i)], order[static_cast<std::size_t>(i + 1)]);
    } else {
        for (int i = 1; i < n; ++i)
            if (is(order[static_cast<std::size_t>(i)]) && !is(order[static_cast<std::size_t>(i - 1)]))
                std::swap(order[static_cast<std::size_t>(i)], order[static_cast<std::size_t>(i - 1)]);
    }
    return order;
}
}  // namespace

bool arrange(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, Arrange how) {
    std::map<Doc::Id, std::vector<Doc::Id>> plan;   // owner -> new order, bottom up
    std::set<Doc::Id> picked;
    for (const auto& id : frames) if (d.as<Frame>(id)) picked.insert(id);
    std::vector<Doc::Id> touched;
    for (const auto& id : picked) {
        const auto& owner = d.as<Frame>(id)->owner;
        if (plan.count(owner)) continue;
        const auto now = d.frames_on(owner);
        auto next = arranged(now, picked, how);
        bool changed = next != now;
        // Renumbered z must differ somewhere too (ties read as an order already).
        for (std::size_t k = 0; !changed && k < next.size(); ++k) changed = d.as<Frame>(next[k])->z != static_cast<double>(k);
        if (!changed) continue;
        for (const auto& f : next) touched.push_back(f);
        plan[owner] = std::move(next);
    }
    if (plan.empty()) return false;
    // Only a real reorder counts as a change (a renumber alone is not the user's).
    bool moved = false;
    for (const auto& [owner, next] : plan) moved = moved || next != d.frames_on(owner);
    if (!moved) return false;
    static const char* labels[] = {"Bring to Front", "Bring Forward", "Send Backward", "Send to Back"};
    return j.run(labels[static_cast<int>(how)], touched, [&] {
        for (const auto& [owner, next] : plan)
            for (std::size_t k = 0; k < next.size(); ++k) {
                Frame f = *d.as<Frame>(next[k]);
                f.z = static_cast<double>(k);
                d.put(next[k], f);
            }
    });
}

// ── per-side values (s067) ──────────────────────────────────────────────────
bool set_side(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, SideOf which, int side, double pts) {
    if (side < -1 || side > 3) return false;
    const double v = std::clamp(pts, 0.0, 500.0);
    return edit_frames(j, d, frames, which == SideOf::Inset ? "Text inset" : "Wrap offset", [&](Frame& f) {
        if (which == SideOf::Inset && f.kind != FrameKind::Text) return;
        Sides& s = which == SideOf::Inset ? f.inset : f.wrap_off;
        if (side == -1 || side == 0) s.top = v;
        if (side == -1 || side == 1) s.right = v;
        if (side == -1 || side == 2) s.bottom = v;
        if (side == -1 || side == 3) s.left = v;
    });
}
bool set_column_width(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, int col, double pts) {
    return edit_frames(j, d, frames, "Column width", [&](Frame& f) {
        const int n = column_count(f);
        if (f.kind != FrameKind::Text || n < 2 || col < 0 || col >= n) return;
        std::vector<double> w(static_cast<std::size_t>(n));
        double room = 0;
        for (int c = 0; c < n; ++c) room += (w[static_cast<std::size_t>(c)] = column_width(f, c));
        const double v = std::clamp(pts, 1.0, std::max(1.0, room - (n - 1)));
        double others = room - w[static_cast<std::size_t>(col)];
        const double left = room - v;
        for (int c = 0; c < n; ++c) {
            auto& x = w[static_cast<std::size_t>(c)];
            if (c == col) x = v;
            else x = std::max(1.0, others > 0 ? x * left / others : left / (n - 1));
        }
        // Kept as weights, rounded to a hundredth of a point (stable in a file).
        for (auto& x : w) x = std::round(x * 100) / 100;
        f.widths = w;
    });
}

// ── text (s010) ─────────────────────────────────────────────────────────────
Carried carried_between(const Story& s, TextPos a, TextPos b) {   // s132
    Carried c;
    if (s.paras.empty()) return c;
    a = clamp_pos(s, a);
    b = clamp_pos(s, b);
    if (b < a) std::swap(a, b);
    for (int p = a.para; p <= b.para; ++p) {
        Para para = s.paras[static_cast<std::size_t>(p)];
        fit_notes(para);
        fit_marks(para);
        const auto from = static_cast<std::size_t>(p == a.para ? a.byte : 0);
        const auto to = p == b.para ? static_cast<std::size_t>(b.byte) : para.text.size();
        const auto take = [&](const char* mark, const auto& all, auto& out) {
            const int h = marks_in(para.text, mark, 0, from), n = marks_in(para.text, mark, from, to);
            out.insert(out.end(), all.begin() + h, all.begin() + h + n);
        };
        take(kMarkNote, para.notes, c.notes);
        take(kMarkRef, para.refs, c.refs);
        take(kMarkAnchor, para.anchors, c.anchors);
        take(kMarkIndex, para.index, c.index);   // s134
        take(kMarkTable, para.tables, c.tables);   // s314
    }
    return c;
}

TextPos edit_text(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const std::string& text,
                  const std::string& label, const std::string& merge_key, const Carried* with) {
    const auto* st = d.as<Story>(story);
    if (!st) return a;
    Story s = *st;
    if (s.paras.empty()) {   // a story with no paragraph yet: one, in the first paragraph style
        Doc::Id style;
        for (const auto& id : d.ids_of<Style>())
            if (d.as<Style>(id)->kind == StyleKind::Paragraph) { style = id; break; }
        s.paras.push_back({style, ""});
    }
    a = clamp_pos(s, a);
    b = clamp_pos(s, b);
    if (b < a) std::swap(a, b);

    // The inserted text as lines (\r\n and \r count as \n).
    std::vector<std::string> pieces(1);
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r') { if (i + 1 < text.size() && text[i + 1] == '\n') ++i; pieces.emplace_back(); }
        else if (c == '\n') pieces.emplace_back();
        else pieces.back() += c;
    }
    const auto& pa = s.paras[static_cast<std::size_t>(a.para)];
    const auto& pb = s.paras[static_cast<std::size_t>(b.para)];
    // Runs ride along (s011): the text before / after keeps its character
    // styles; what is typed or pasted takes the style it lands in.
    const auto head = spans_of(pa, 0, a.byte);
    const auto tail = spans_of(pb, b.byte, static_cast<int>(pb.text.size()));
    // Replacing a selection: the new text takes the first replaced
    // character's style (as InDesign); typing at a caret, the one before it.
    const std::string cstyle = (b != a && a.byte < static_cast<int>(pa.text.size())) ? char_style_at(pa, a.byte + 1)
                                                                                     : char_style_at(pa, a.byte);
    Local local = (b != a && a.byte < static_cast<int>(pa.text.size())) ? local_at(pa, a.byte + 1)
                                                                        : local_at(pa, a.byte);   // s030
    local.kern.reset();   // s265: a kern belongs to its pair -- what's typed doesn't take it
    // s303: typed at a link's end (or start) the words stay out of it -- only inside it do they join it
    // (a selection replaced: the new words take its first character's link)
    if (!local.link.empty() && b == a && !(a.byte > 0 && a.byte < static_cast<int>(pa.text.size()) &&
                                 local_at(pa, a.byte).link == local.link && local_at(pa, a.byte + 1).link == local.link))
        local.link.clear();
    const std::string style = pa.style;
    const int restart = pa.restart;   // s047: the first paragraph keeps its restart
    const ParaStart brk = pa.brk;     // s055: and its break
    const ParaLocal over = pa.over;   // s093: and its own settings
    std::size_t head_len = 0;
    for (const auto& sp : head) head_len += sp.text.size();
    // s109: the notes ride along with their marks -- those before a and after
    // b kept, in order; a mark typed or pasted gets an empty note.
    std::vector<Note> notes;
    {
        Para fa = pa, fb = pb;
        fit_notes(fa);
        fit_notes(fb);
        const int nh = notes_in(fa.text, 0, static_cast<std::size_t>(a.byte));
        notes.assign(fa.notes.begin(), fa.notes.begin() + nh);
        for (int i = 0; i < notes_in(text); ++i)   // s132: a paste's, their words
            notes.push_back(with && i < static_cast<int>(with->notes.size()) ? with->notes[static_cast<std::size_t>(i)] : Note{});
        const int nt = notes_in(fb.text, static_cast<std::size_t>(b.byte));
        notes.insert(notes.end(), fb.notes.end() - nt, fb.notes.end());
    }

    // s128: refs and anchors ride with their marks, as notes do; a pasted
    // reference keeps its target, a pasted anchor gets no id (one place, one id).
    std::vector<XRef> refs;
    std::vector<std::string> anchors;
    std::vector<IndexMark> index;   // s134
    std::vector<Table> tables;      // s314
    std::size_t pasted_from = 0, pasted_to = 0;   // s132: anchors[from, to) came with the paste
    {
        Para fa = pa, fb = pb;
        fit_marks(fa);
        fit_marks(fb);
        const auto carry = [&](const auto& ha, const auto& tb, const char* mark, auto& out, auto blank, const auto* given) {
            const int nh = marks_in(fa.text, mark, 0, static_cast<std::size_t>(a.byte));
            out.assign(ha.begin(), ha.begin() + nh);
            for (int i = 0; i < marks_in(text, mark); ++i)
                out.push_back(given && i < static_cast<int>(given->size()) ? (*given)[static_cast<std::size_t>(i)] : blank);
            const int nt = marks_in(fb.text, mark, static_cast<std::size_t>(b.byte));
            out.insert(out.end(), tb.end() - nt, tb.end());
        };
        carry(fa.refs, fb.refs, kMarkRef, refs, XRef{}, with ? &with->refs : nullptr);
        pasted_from = static_cast<std::size_t>(marks_in(fa.text, kMarkAnchor, 0, static_cast<std::size_t>(a.byte)));
        pasted_to = pasted_from + static_cast<std::size_t>(marks_in(text, kMarkAnchor));
        carry(fa.anchors, fb.anchors, kMarkAnchor, anchors, std::string{}, with ? &with->anchors : nullptr);
        carry(fa.index, fb.index, kMarkIndex, index, IndexMark{}, with ? &with->index : nullptr);   // s134
        carry(fa.tables, fb.tables, kMarkTable, tables, Table{}, with ? &with->tables : nullptr);   // s314
    }

    std::vector<Para> made;
    std::string prev = style;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        std::vector<Span> sp;
        if (i == 0) sp = head;
        sp.push_back({pieces[i], cstyle, local});
        const bool last = i + 1 == pieces.size();
        if (last) sp.insert(sp.end(), tail.begin(), tail.end());
        // s037: Enter at a paragraph's end starts its Next style. s081: so
        // does every new paragraph of a paste -- each the Next style of the
        // one before (a heading, its body, ...) -- except a last one that
        // carries the rest of the paragraph pasted into (it keeps its style).
        const bool next = i > 0 && (!last || tail.empty());
        const std::string ps = next ? next_style_of(d, prev) : style;
        made.push_back(para_of(ps, sp));
        prev = ps;
        if (i == 0) { made.back().restart = restart; made.back().brk = brk; }
        if (i == 0 || (last && !tail.empty())) made.back().over = over;   // s093: the paragraph's own pieces keep its settings
    }
    {   // s109: each new paragraph its notes, in mark order
        std::size_t at = 0;
        for (auto& m : made) {
            const auto n = static_cast<std::size_t>(notes_in(m.text));
            for (std::size_t k = 0; k < n; ++k) m.notes.push_back(at < notes.size() ? notes[at++] : Note{});
        }
    }
    std::vector<std::pair<int, int>> pasted;   // s132: (paragraph in made, anchor index) of each pasted anchor
    {   // s128: and its refs and anchors
        std::size_t ar = 0, aa = 0, ai = 0, at_ = 0;
        for (int mi = 0; mi < static_cast<int>(made.size()); ++mi) {
            auto& m = made[static_cast<std::size_t>(mi)];
            for (int k = 0; k < marks_in(m.text, kMarkRef); ++k) m.refs.push_back(ar < refs.size() ? refs[ar++] : XRef{});
            for (int k = 0; k < marks_in(m.text, kMarkIndex); ++k) m.index.push_back(ai < index.size() ? index[ai++] : IndexMark{});   // s134
            for (int k = 0; k < marks_in(m.text, kMarkTable); ++k) m.tables.push_back(at_ < tables.size() ? tables[at_++] : Table{});   // s314
            for (int k = 0; k < marks_in(m.text, kMarkAnchor); ++k) {
                if (aa >= pasted_from && aa < pasted_to) pasted.emplace_back(mi, k);
                m.anchors.push_back(aa < anchors.size() ? anchors[aa++] : std::string{});
            }
        }
    }
    s.paras.erase(s.paras.begin() + a.para, s.paras.begin() + b.para + 1);
    s.paras.insert(s.paras.begin() + a.para, made.begin(), made.end());
    // s132: a pasted anchor whose id is had elsewhere (this story, another): a fresh one.
    if (with && !pasted.empty()) {
        const auto uses = [&](const std::string& id) {
            int n = 0;
            for (const auto& para : s.paras) n += static_cast<int>(std::count(para.anchors.begin(), para.anchors.end(), id));
            for (const auto& sid : d.ids_of<Story>())
                if (sid != story)
                    for (const auto& para : d.as<Story>(sid)->paras) n += static_cast<int>(std::count(para.anchors.begin(), para.anchors.end(), id));
            return n;
        };
        int fresh = 1;
        for (const auto& [mi, k] : pasted) {
            auto& id = s.paras[static_cast<std::size_t>(a.para + mi)].anchors[static_cast<std::size_t>(k)];
            if (id.empty() || uses(id) <= 1) continue;
            while (uses("anchor." + std::to_string(fresh)) > 0) ++fresh;
            id = "anchor." + std::to_string(fresh);
        }
    }

    TextPos caret{a.para + static_cast<int>(pieces.size()) - 1,
                  static_cast<int>((pieces.size() == 1 ? head_len : 0) + pieces.back().size())};
    if (s == *st) return a;
    j.run(label, {story}, [&] { d.put(story, s); }, merge_key);
    return caret;
}

// ── styles (s011) ───────────────────────────────────────────────────────────
bool set_para_style(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const Doc::Id& style) {
    const auto* st = d.as<Story>(story);
    const auto* sty = d.as<Style>(style);
    if (!st || !sty || sty->kind != StyleKind::Paragraph || st->paras.empty()) return false;
    a = clamp_pos(*st, a);
    b = clamp_pos(*st, b);
    if (b < a) std::swap(a, b);
    Story s = *st;
    for (int p = a.para; p <= b.para; ++p) s.paras[static_cast<std::size_t>(p)].style = style;
    if (s == *st) return false;
    return j.run("Paragraph style: " + sty->name, {story}, [&] { d.put(story, s); });
}

namespace {
// s333: [a, b) of `s` (clamped) -- each piece changed by `f` (s336: its
// Local, its character style), the paragraphs' own settings and attachments
// kept. What set_local, set_char_style and their cell twins share. False
// when [a, b) is empty.
bool spans_over(Story& s, TextPos a, TextPos b, const std::function<void(Span&)>& f) {
    if (s.paras.empty()) return false;
    a = clamp_pos(s, a);
    b = clamp_pos(s, b);
    if (b < a) std::swap(a, b);
    if (a == b) return false;
    for (int p = a.para; p <= b.para; ++p) {
        auto& para = s.paras[static_cast<std::size_t>(p)];
        const int n = static_cast<int>(para.text.size());
        const int from = p == a.para ? a.byte : 0, to = p == b.para ? b.byte : n;
        auto sp = spans_of(para, 0, from);
        for (auto x : spans_of(para, from, to)) { f(x); sp.push_back(x); }
        const auto rest = spans_of(para, to, n);
        sp.insert(sp.end(), rest.begin(), rest.end());
        Para was = std::move(para);
        para = para_of(was.style, sp);
        para.restart = was.restart;            // s047
        para.brk = was.brk;                    // s055
        para.over = was.over;                  // s113: its own settings (were dropped)
        para.notes = std::move(was.notes);     // s113: and its footnotes (were dropped)
        para.refs = std::move(was.refs);       // s128
        para.anchors = std::move(was.anchors);
        para.index = std::move(was.index);     // s134
        para.tables = std::move(was.tables);   // s314
    }
    return true;
}
bool local_over(Story& s, TextPos a, TextPos b, const std::function<void(Local&)>& f) {
    return spans_over(s, a, b, [&](Span& x) { f(x.local); });
}
}  // namespace

bool set_char_style(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const Doc::Id& style) {
    const auto* st = d.as<Story>(story);
    const auto* sty = style.empty() ? nullptr : d.as<Style>(style);
    if (!st || st->paras.empty() || (!style.empty() && (!sty || sty->kind != StyleKind::Character))) return false;
    Story s = *st;
    if (!spans_over(s, a, b, [&](Span& x) { x.style = style; })) return false;
    if (s == *st) return false;
    return j.run(sty ? "Character style: " + sty->name : std::string("No character style"), {story},
                 [&] { d.put(story, s); });
}


bool set_local(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const std::string& label,
               const std::function<void(Local&)>& f, const std::string& merge_key) {
    const auto* st = d.as<Story>(story);
    if (!st) return false;
    Story s = *st;
    if (!local_over(s, a, b, f) || s == *st) return false;
    return j.run(label, {story}, [&] { d.put(story, s); }, merge_key);
}

bool set_cell_local(DocJournal& j, Doc& d, const Doc::Id& story, int para, int row, int col, TextPos a, TextPos b,
                    const std::string& label, const std::function<void(Local&)>& f, const std::string& merge_key) {   // s333
    const auto* t = table_at(d, story, para);
    if (!t || owner_of(*t, row, col) != std::pair<int, int>{row, col}) return false;
    return edit_table(j, d, story, para, label, [&](Table& x) {
        auto& cell = x.rows[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(col)];
        Story s;
        s.paras = cell.paras;
        if (local_over(s, a, b, f)) cell.paras = std::move(s.paras);
    }, merge_key);
}

bool set_cell_char_style(DocJournal& j, Doc& d, const Doc::Id& story, int para, int row, int col, TextPos a, TextPos b,
                         const Doc::Id& style) {   // s336
    const auto* sty = style.empty() ? nullptr : d.as<Style>(style);
    if (!style.empty() && (!sty || sty->kind != StyleKind::Character)) return false;
    const auto* t = table_at(d, story, para);
    if (!t || owner_of(*t, row, col) != std::pair<int, int>{row, col}) return false;
    return edit_table(j, d, story, para, sty ? "Character style: " + sty->name : std::string("No character style"), [&](Table& x) {
        auto& cell = x.rows[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(col)];
        Story s;
        s.paras = cell.paras;
        if (spans_over(s, a, b, [&](Span& y) { y.style = style; })) cell.paras = std::move(s.paras);
    });
}

std::string normal_link(const std::string& typed) {   // s303
    std::size_t a = 0, b = typed.size();
    while (a < b && std::isspace(static_cast<unsigned char>(typed[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(typed[b - 1]))) --b;
    std::string t = typed.substr(a, b - a);
    if (t.empty() || t[0] == '#') return t;
    const auto colon = t.find(':');
    const bool scheme = colon != std::string::npos && colon > 0 &&
                        std::all_of(t.begin(), t.begin() + static_cast<long>(colon), [](char c) {
                            return std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '-' || c == '.';
                        });
    if (scheme) return t;
    if (t.find('@') != std::string::npos && t.find('/') == std::string::npos) return "mailto:" + t;
    return "https://" + t;
}

bool set_link(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const std::string& target) {   // s303
    const std::string to = normal_link(target);
    return set_local(j, d, story, a, b, to.empty() ? "Remove hyperlink" : "Hyperlink", [&](Local& l) { l.link = to; });
}

std::vector<LinkSpan> links_in(const Doc& d, const Doc::Id& story) {   // s303
    std::vector<LinkSpan> out;
    const auto* st = d.as<Story>(story);
    if (!st) return out;
    for (std::size_t p = 0; p < st->paras.size(); ++p) {
        const auto& para = st->paras[p];
        for (const auto& r : para.runs) {
            if (r.local.link.empty() || r.end <= r.start) continue;
            if (!out.empty() && out.back().para == static_cast<int>(p) && out.back().to == r.start && out.back().target == r.local.link)
                out.back().to = r.end;
            else
                out.push_back({story, static_cast<int>(p), r.start, r.end, r.local.link, {}, false});
        }
    }
    // s339: a table's cells -- after the text's (sorted into place below)
    for (std::size_t p = 0; p < st->paras.size(); ++p)
        for (const auto& t : st->paras[p].tables)
            for (int r = 0; r < static_cast<int>(t.rows.size()); ++r)
                for (int c = 0; c < static_cast<int>(t.rows[static_cast<std::size_t>(r)].cells.size()); ++c) {
                    if (owner_of(t, r, c) != std::pair<int, int>{r, c}) continue;
                    const auto& cell = t.rows[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
                    for (int q = 0; q < static_cast<int>(cell.paras.size()); ++q) {
                        const auto& cp = cell.paras[static_cast<std::size_t>(q)];
                        bool run_on = false;
                        for (const auto& rn : cp.runs) {
                            if (rn.local.link.empty() || rn.end <= rn.start) { run_on = false; continue; }
                            if (run_on && out.back().to == rn.start && out.back().target == rn.local.link) { out.back().to = rn.end; continue; }
                            LinkSpan l{story, static_cast<int>(p), rn.start, rn.end, rn.local.link, {}, false};
                            l.row = r;
                            l.col = c;
                            l.cpara = q;
                            l.words = cp.text.substr(static_cast<std::size_t>(rn.start), static_cast<std::size_t>(rn.end - rn.start));
                            out.push_back(l);
                            run_on = true;
                        }
                    }
                }
    for (auto& l : out) if (l.row >= 0) {   // the words grown by runs joined
        const auto& cp = table_at(d, story, l.para)->rows[static_cast<std::size_t>(l.row)].cells[static_cast<std::size_t>(l.col)].paras[static_cast<std::size_t>(l.cpara)];
        l.words = cp.text.substr(static_cast<std::size_t>(l.from), static_cast<std::size_t>(l.to - l.from));
    }
    std::stable_sort(out.begin(), out.end(), [](const LinkSpan& x, const LinkSpan& y) {
        return std::tie(x.para, x.row, x.col, x.cpara, x.from) < std::tie(y.para, y.row, y.col, y.cpara, y.from);
    });
    for (auto& l : out) {
        if (l.row >= 0) {
            l.broken = (l.target.size() > 1 && l.target[0] == '#' && find_anchor(d, l.target.substr(1)).story.empty()) || l.target == "#" ||
                       (l.target.rfind("page:", 0) == 0 && !d.as<Page>(l.target.substr(5)));
            continue;
        }
        const auto& text = st->paras[static_cast<std::size_t>(l.para)].text;
        l.words = text.substr(static_cast<std::size_t>(l.from), static_cast<std::size_t>(l.to - l.from));
        l.broken = l.target.size() > 1 && l.target[0] == '#' && find_anchor(d, l.target.substr(1)).story.empty();
        if (l.target.rfind("page:", 0) == 0) l.broken = !d.as<Page>(l.target.substr(5));   // s311
        if (l.target == "#") l.broken = true;
    }
    return out;
}

std::vector<LinkSpan> hyperlinks(const Doc& d) {   // s303
    std::vector<LinkSpan> out;
    for (const auto& sid : stories_in_order(d)) {   // s339: reading order (was by id)
        auto v = links_in(d, sid);
        out.insert(out.end(), v.begin(), v.end());
    }
    return out;
}

std::vector<LinkUse> link_uses(const Doc& d) {   // s339
    std::vector<LinkUse> out;
    std::map<std::string, std::size_t> at;
    for (auto& l : hyperlinks(d)) {
        auto it = at.find(l.target);
        if (it == at.end()) {
            it = at.emplace(l.target, out.size()).first;
            out.push_back({l.target, {}, false});
        }
        auto& u = out[it->second];
        u.broken = u.broken || l.broken;
        u.uses.push_back(std::move(l));
    }
    return out;
}

int retarget_links(DocJournal& j, Doc& d, const std::string& from, const std::string& to_typed) {   // s339
    if (from.empty()) return 0;
    const std::string to = normal_link(to_typed);
    if (to == from) return 0;
    int n = 0;
    std::vector<std::pair<Doc::Id, Story>> changed;
    const auto fix = [&](std::vector<Run>& runs) {
        for (auto& r : runs)
            if (r.local.link == from) { r.local.link = to; ++n; }
    };
    for (const auto& sid : d.ids_of<Story>()) {
        Story s = *d.as<Story>(sid);
        const int n0 = n;
        for (auto& p : s.paras) {
            fix(p.runs);
            for (auto& note : p.notes) fix(note.runs);
            for (auto& t : p.tables)
                for (auto& row : t.rows)
                    for (auto& c : row.cells)
                        for (auto& cp : c.paras) fix(cp.runs);
        }
        if (n > n0) changed.emplace_back(sid, std::move(s));
    }
    if (changed.empty()) return 0;
    std::vector<Doc::Id> ids;
    for (const auto& c : changed) ids.push_back(c.first);
    j.run(to.empty() ? "Remove Hyperlink" : "Hyperlink Target", ids, [&] {
        for (auto& c : changed) d.put(c.first, std::move(c.second));
    });
    return n;
}

std::string page_link(const Doc::Id& page) { return "page:" + page; }   // s311

bool link_to_paragraph(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const Doc::Id& to_story, int to_para) {   // s311
    const auto* ts = d.as<Story>(to_story);
    if (!ts || to_para < 0 || to_para >= static_cast<int>(ts->paras.size()) || !d.as<Story>(story)) return false;
    if (b < a) std::swap(a, b);
    if (a == b) return false;
    std::string id;
    {
        const auto& para = ts->paras[static_cast<std::size_t>(to_para)];
        if (para.text.rfind(kMarkAnchor, 0) == 0 && !para.anchors.empty()) id = para.anchors.front();
    }
    bool did = false;
    j.run("Hyperlink", {story, to_story}, [&] {
        if (id.empty()) {
            id = insert_anchor(j, d, to_story, {to_para, 0});
            const int m = static_cast<int>(std::string(kMarkAnchor).size());
            if (story == to_story && a.para == to_para) a.byte += m;
            if (story == to_story && b.para == to_para) b.byte += m;
        }
        did = set_link(j, d, story, a, b, "#" + id) || !id.empty();
    });
    return did;
}

bool set_cell_link(DocJournal& j, Doc& d, const Doc::Id& story, int para, int row, int col, TextPos a, TextPos b,
                   const std::string& target) {   // s340
    const std::string to = normal_link(target);
    return set_cell_local(j, d, story, para, row, col, a, b, to.empty() ? "Remove hyperlink" : "Hyperlink", [&](Local& l) { l.link = to; });
}

bool cell_link_to_paragraph(DocJournal& j, Doc& d, const Doc::Id& story, int para, int row, int col, TextPos a, TextPos b,
                            const Doc::Id& to_story, int to_para) {   // s340
    const auto* ts = d.as<Story>(to_story);
    if (!ts || to_para < 0 || to_para >= static_cast<int>(ts->paras.size())) return false;
    if (story == to_story && to_para == para) return false;   // the table's own paragraph: not a place
    const auto* t = table_at(d, story, para);
    if (!t || owner_of(*t, row, col) != std::pair<int, int>{row, col}) return false;
    if (b < a) std::swap(a, b);
    if (a == b) return false;
    std::string id;
    {
        const auto& tp = ts->paras[static_cast<std::size_t>(to_para)];
        if (tp.text.rfind(kMarkAnchor, 0) == 0 && !tp.anchors.empty()) id = tp.anchors.front();
    }
    return j.run("Hyperlink", {story, to_story}, [&] {
        if (id.empty()) id = insert_anchor(j, d, to_story, {to_para, 0});   // within its own paragraph: the table keeps its place
        set_cell_local(j, d, story, para, row, col, a, b, "Hyperlink", [&](Local& l) { l.link = "#" + id; });
    });
}

std::vector<LinkPlace> link_places(const Doc& d) {   // s311
    std::vector<std::string> listed;
    for (const auto& lid : d.ids_of<GenList>())
        if (const auto& l = *d.as<GenList>(lid); l.kind == ListKind::Contents) listed.insert(listed.end(), l.from_styles.begin(), l.from_styles.end());
    const auto heading = [&](const std::string& st) {
        if (std::find(listed.begin(), listed.end(), st) != listed.end()) return true;
        const auto* s = d.as<Style>(st);
        return s && s->name.rfind("Heading", 0) == 0;
    };
    std::vector<LinkPlace> out;
    for (const auto& sid : stories_in_order(d)) {
        const auto& st = *d.as<Story>(sid);
        for (int p = 0; p < static_cast<int>(st.paras.size()); ++p) {
            const auto& para = st.paras[static_cast<std::size_t>(p)];
            bool anchored = false;
            for (auto i = para.text.find(kMarkAnchor); i != std::string::npos && !anchored; i = para.text.find(kMarkAnchor, i + 3))
                anchored = !note_at(para.text, i + 3);
            if (!anchored && !heading(para.style)) continue;
            std::string w;
            for (std::size_t i = 0; i < para.text.size() && w.size() < 60 && para.text[i] != '\t';) {
                if (static_cast<unsigned char>(para.text[i]) == 0xEE && i + 2 < para.text.size()) { i += 3; continue; }
                w += para.text[i++];
            }
            out.push_back({sid, p, w.empty() ? std::string("(no words)") : w});
        }
    }
    return out;
}

std::string link_where(const Doc& d, const std::string& target) {   // s311
    if (target.empty()) return {};
    if (target.rfind("page:", 0) == 0) {
        const auto pid = target.substr(5);
        return d.as<Page>(pid) ? "Page " + d.folio(pid) : std::string("Gone (a page deleted)");
    }
    if (target[0] == '#') {
        const auto at = find_anchor(d, target.substr(1));
        if (at.story.empty()) return "Gone (its anchor deleted)";
        const auto& para = d.as<Story>(at.story)->paras[static_cast<std::size_t>(at.at.para)].text;
        std::string w;
        for (std::size_t i = 0; i < para.size() && w.size() < 50 && para[i] != '\t';) {
            if (static_cast<unsigned char>(para[i]) == 0xEE && i + 2 < para.size()) { i += 3; continue; }
            w += para[i++];
        }
        return "\u201c" + w + "\u201d";
    }
    return target;
}

std::string link_at(const Doc& d, const Doc::Id& story, TextPos a, TextPos b) {   // s303
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return {};
    a = clamp_pos(*st, a);
    b = clamp_pos(*st, b);
    if (b < a) std::swap(a, b);
    if (a == b) {
        const auto& para = st->paras[static_cast<std::size_t>(a.para)];
        const auto before = local_at(para, a.byte).link, after = local_at(para, a.byte + 1).link;
        return a.byte > 0 && before == after ? before : (a.byte == 0 ? after : (before.empty() ? after : before));
    }
    std::optional<std::string> one;
    for (TextPos q = a; q < b; q = next_char(*st, q)) {
        const auto& para = st->paras[static_cast<std::size_t>(q.para)];
        if (q.byte >= static_cast<int>(para.text.size())) continue;
        const auto l = local_at(para, q.byte + 1).link;
        if (!one) one = l;
        else if (*one != l) return {};
    }
    return one.value_or(std::string());
}

namespace {
// s265: the character look at byte `byte` of paragraph p (its first character's for a range).
CharLook look_at(const Doc& d, const Para& para, int byte) {
    const Style ps = para_style(d, para);
    const Local l = local_at(para, byte + 1);
    return char_look(ps, d.as<Style>(char_style_at(para, byte + 1)), &l);
}
}  // namespace

bool nudge_spacing(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, double by) {   // s265
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return false;
    a = clamp_pos(*st, a);
    b = clamp_pos(*st, b);
    if (b < a) std::swap(a, b);
    if (a == b) {   // a caret: the pair it stands in
        const TextPos p = prev_char(*st, a);
        if (p.para != a.para || !(p < a)) return false;
        const auto& para = st->paras[static_cast<std::size_t>(a.para)];
        const double now = local_at(para, p.byte + 1).kern.value_or(0);
        const double to = std::clamp(now + by, -1000.0, 10000.0);
        return set_local(j, d, story, p, a, "Kerning", [&](Local& l) {
            if (std::abs(to) < 0.5) l.kern.reset(); else l.kern = to;
        }, "kern:" + story);
    }
    const auto& para = st->paras[static_cast<std::size_t>(a.para)];
    const double to = std::clamp(look_at(d, para, a.byte).tracking + by, -1000.0, 10000.0);
    return set_local(j, d, story, a, b, "Tracking", [&](Local& l) { l.tracking = to; }, "track:" + story);
}

bool nudge_shift(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, double by) {   // s265
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return false;
    a = clamp_pos(*st, a);
    b = clamp_pos(*st, b);
    if (b < a) std::swap(a, b);
    if (a == b) std::tie(a, b) = word_at(*st, a);
    if (a == b) return false;
    const auto& para = st->paras[static_cast<std::size_t>(a.para)];
    const double to = std::clamp(look_at(d, para, a.byte).shift + by, -1000.0, 1000.0);
    return set_local(j, d, story, a, b, "Baseline shift", [&](Local& l) { l.shift = to; }, "bshift:" + story);
}

// ── Based on / Next style (s037) ────────────────────────────────────────────
namespace {
struct StyleField {
    const char* key;
    const char* label;
    void (*copy)(Style&, const Style&);
    bool (*same)(const Style&, const Style&);
};
#define COMPOSIX_SF(k, label, m) \
    StyleField{k, label, [](Style& t, const Style& f) { t.m = f.m; }, [](const Style& a, const Style& b) { return a.m == b.m; }}
const std::vector<StyleField>& style_fields() {
    static const std::vector<StyleField> fs{
        COMPOSIX_SF("family", "Font", family),
        COMPOSIX_SF("size", "Size", size),
        COMPOSIX_SF("leading", "Leading", leading),
        COMPOSIX_SF("bold", "Weight", bold),
        COMPOSIX_SF("italic", "Slant", italic),
        COMPOSIX_SF("no_break", "No break", no_break),   // s075
        COMPOSIX_SF("tracking", "Tracking", tracking),   // s260
        COMPOSIX_SF("hscale", "Horizontal scale", hscale),   // s364
        COMPOSIX_SF("shift", "Baseline shift", shift),
        COMPOSIX_SF("position", "Position", position),
        COMPOSIX_SF("caps", "Case", caps),
        COMPOSIX_SF("underline", "Underline", underline),
        COMPOSIX_SF("strike", "Strikethrough", strike),
        COMPOSIX_SF("ot", "OpenType", ot),   // s264
        COMPOSIX_SF("color", "Color", color),
        COMPOSIX_SF("color_tint", "Tint", color_tint),
        COMPOSIX_SF("align", "Align", align),
        COMPOSIX_SF("space_before", "Space before", space_before),
        COMPOSIX_SF("space_after", "Space after", space_after),
        COMPOSIX_SF("top_space", "Space at the top", top_space),   // s242
        COMPOSIX_SF("left_indent", "Left indent", left_indent),
        COMPOSIX_SF("right_indent", "Right indent", right_indent),
        COMPOSIX_SF("first_indent", "First indent", first_indent),
        COMPOSIX_SF("skip_after_heading", "Indent when", skip_after_heading),
        COMPOSIX_SF("tabs", "Tabs", tabs),
        COMPOSIX_SF("drop_lines", "Drop cap", drop_lines),
        COMPOSIX_SF("drop_chars", "Drop letters", drop_chars),
        COMPOSIX_SF("drop_gap", "Drop gap", drop_gap),   // s374c
        COMPOSIX_SF("align_grid", "Baseline grid", align_grid),
        // s183: span / split columns ride together (one choice sets them).
        StyleField{"span", "Span columns",
                   [](Style& t, const Style& f) { t.span = f.span; t.split = f.split; t.split_gutter = f.split_gutter; t.split_run = f.split_run; },
                   [](const Style& a, const Style& b) { return a.span == b.span && a.split == b.split && a.split_gutter == b.split_gutter && a.split_run == b.split_run; }},
        COMPOSIX_SF("hyphenate", "Hyphenate", hyphenate),
        COMPOSIX_SF("lang", "Language", lang),   // s190
        COMPOSIX_SF("hyph_limit", "Hyphens in a row", hyph_limit),         // s065
        COMPOSIX_SF("hyph_shortest", "Shortest word", hyph_shortest),
        COMPOSIX_SF("hyph_last_word", "Hyphenate last word", hyph_last_word),
        COMPOSIX_SF("keep_next", "Keep with next", keep_next),
        COMPOSIX_SF("keep_lines", "Keep lines", keep_lines),
        COMPOSIX_SF("start", "Start", start),
        COMPOSIX_SF("contents", "Contents level", contents),   // s374
        COMPOSIX_SF("rule_above", "Rule above", rule_above),
        COMPOSIX_SF("rule_below", "Rule below", rule_below),
        COMPOSIX_SF("list", "List", list),
    };
    return fs;
}
#undef COMPOSIX_SF

bool owns(const Style& s, const std::string& key) {
    return std::find(s.own.begin(), s.own.end(), key) != s.own.end();
}
void add_own(Style& s, const std::vector<std::string>& keys) {
    s.own.insert(s.own.end(), keys.begin(), keys.end());
    std::sort(s.own.begin(), s.own.end());
    s.own.erase(std::unique(s.own.begin(), s.own.end()), s.own.end());
}
// Each descendant of `roots` takes its base's settings again (bases first).
void write_through(Doc& d, const std::vector<Doc::Id>& roots) {
    for (const auto& r : roots)
        for (const auto& id : style_descendants(d, r)) {
            const auto* cur = d.as<Style>(id);
            const auto* base = cur ? d.as<Style>(cur->based_on) : nullptr;
            if (!base) continue;
            Style t = *cur;
            inherit_from(t, *base);
            if (!(t == *cur)) d.put(id, t);
        }
}
// `roots` and every style based on them, once each.
std::vector<Doc::Id> with_descendants(const Doc& d, const std::vector<Doc::Id>& roots) {
    std::vector<Doc::Id> out = roots;
    for (const auto& r : roots) {
        const auto ds = style_descendants(d, r);
        out.insert(out.end(), ds.begin(), ds.end());
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
}  // namespace

const std::vector<std::string>& style_field_keys() {
    static const std::vector<std::string> keys = [] {
        std::vector<std::string> k;
        for (const auto& f : style_fields()) k.push_back(f.key);
        return k;
    }();
    return keys;
}

std::string style_field_label(const std::string& key) {
    for (const auto& f : style_fields()) if (key == f.key) return f.label;
    return key;
}

std::vector<std::string> style_differences(const Style& a, const Style& b) {
    std::vector<std::string> out;
    for (const auto& f : style_fields()) if (!f.same(a, b)) out.push_back(f.key);
    std::sort(out.begin(), out.end());
    return out;
}

void inherit_from(Style& child, const Style& base) {
    for (const auto& f : style_fields()) if (!owns(child, f.key)) f.copy(child, base);
}

std::vector<Doc::Id> style_descendants(const Doc& d, const Doc::Id& style) {
    std::vector<Doc::Id> out;
    std::vector<Doc::Id> frontier{style};
    std::set<Doc::Id> seen{style};
    const auto all = d.ids_of<Style>();
    while (!frontier.empty()) {
        std::vector<Doc::Id> next;
        for (const auto& p : frontier)
            for (const auto& id : all)
                if (d.as<Style>(id)->based_on == p && seen.insert(id).second) {
                    out.push_back(id);
                    next.push_back(id);
                }
        frontier = std::move(next);
    }
    return out;
}

bool can_base_on(const Doc& d, const Doc::Id& style, const Doc::Id& base) {
    const auto* s = d.as<Style>(style);
    if (!s) return false;
    if (base.empty()) return true;
    const auto* b = d.as<Style>(base);
    // s046: a character style on a character style, a paragraph style on a paragraph style.
    if (!b || b->kind != s->kind || base == style) return false;
    const auto ds = style_descendants(d, style);
    return std::find(ds.begin(), ds.end(), base) == ds.end();
}

bool set_style_base(DocJournal& j, Doc& d, const Doc::Id& style, const Doc::Id& base) {
    if (!can_base_on(d, style, base)) return false;
    const auto* s = d.as<Style>(style);
    if (s->based_on == base) return false;
    const auto* b = d.as<Style>(base);
    return j.run(b ? "Based on " + b->name : "Based on None", {style}, [&] {
        Style t = *d.as<Style>(style);
        t.based_on = base;
        t.own = b ? style_differences(t, *b) : std::vector<std::string>{};   // it looks the same as before
        d.put(style, t);
    });
}

bool reset_to_base(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids) {
    std::vector<Doc::Id> styles;
    for (const auto& id : ids)
        if (const auto* s = d.as<Style>(id); s && d.as<Style>(s->based_on) && !s->own.empty()) styles.push_back(id);
    if (styles.empty()) return false;
    return j.run("Reset to base", with_descendants(d, styles), [&] {
        for (const auto& id : styles) {
            Style t = *d.as<Style>(id);
            t.own.clear();
            inherit_from(t, *d.as<Style>(t.based_on));
            d.put(id, t);
        }
        write_through(d, styles);
    });
}

bool reset_style_fields(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::vector<std::string>& keys) {   // s092
    std::vector<Doc::Id> styles;
    for (const auto& id : ids)
        if (const auto* s = d.as<Style>(id); s && d.as<Style>(s->based_on))
            for (const auto& k : keys)
                if (owns(*s, k)) { styles.push_back(id); break; }
    if (styles.empty()) return false;
    std::string label = "Reset";
    for (const auto& k : keys) label += " " + style_field_label(k);
    return j.run(label, with_descendants(d, styles), [&] {
        for (const auto& id : styles) {
            Style t = *d.as<Style>(id);
            const Style& base = *d.as<Style>(t.based_on);
            for (const auto& k : keys) {
                std::erase(t.own, k);
                for (const auto& sf : style_fields())
                    if (k == sf.key) sf.copy(t, base);
            }
            d.put(id, t);
        }
        write_through(d, styles);
    });
}

Style para_style(const Doc& d, const Para& p) {   // s093
    Style s;
    if (const auto* st = d.as<Style>(p.style)) s = *st;
    const auto& o = p.over;
    if (o.align) s.align = *o.align;
    if (o.left_indent) s.left_indent = *o.left_indent;
    if (o.right_indent) s.right_indent = *o.right_indent;
    if (o.first_indent) s.first_indent = *o.first_indent;
    if (o.space_before) s.space_before = *o.space_before;
    if (o.space_after) s.space_after = *o.space_after;
    if (o.keep_next) s.keep_next = *o.keep_next;     // s094
    if (o.keep_lines) s.keep_lines = *o.keep_lines;
    if (o.hyphenate) s.hyphenate = *o.hyphenate;
    if (o.tabs) s.tabs = *o.tabs;   // s157
    if (o.leading) s.leading = *o.leading;   // s378
    s.tracking += p.fit;   // s358: its fit, over everything
    return s;
}

bool set_para_local(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const std::string& label,
                    const std::function<void(ParaLocal&)>& f) {   // s093
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return false;
    a = clamp_pos(*st, a);
    b = clamp_pos(*st, b);
    if (b < a) std::swap(a, b);
    Story s = *st;
    for (int p = a.para; p <= b.para; ++p) f(s.paras[static_cast<std::size_t>(p)].over);
    if (s == *st) return false;
    return j.run(label, {story}, [&] { d.put(story, s); });
}

bool clear_para_local(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const std::vector<std::string>& keys) {   // s093
    return set_para_local(j, d, story, a, b, "Paragraph's own settings off", [&](ParaLocal& o) {
        for (const auto& k : keys) {
            if (k == "align") o.align.reset();
            else if (k == "left_indent") o.left_indent.reset();
            else if (k == "right_indent") o.right_indent.reset();
            else if (k == "first_indent") o.first_indent.reset();
            else if (k == "space_before") o.space_before.reset();
            else if (k == "space_after") o.space_after.reset();
            else if (k == "keep_next") o.keep_next.reset();     // s094
            else if (k == "keep_lines") o.keep_lines.reset();
            else if (k == "hyphenate") o.hyphenate.reset();
            else if (k == "tabs") o.tabs.reset();   // s157
            else if (k == "leading") o.leading.reset();   // s378
        }
    });
}

std::string style_edit_label(const std::string& key) {   // s164
    static const std::map<std::string, std::string> labels{
        {"font", "Font"}, {"ssize", "Size"}, {"leading", "Leading"}, {"bold", "Weight"}, {"italic", "Slant"},
        {"align", "Align"}, {"before", "Space before"}, {"after", "Space after"}, {"top_space", "Space at the top"}, {"lindent", "Left indent"},
        {"rindent", "Right indent"}, {"findent", "First indent"}, {"indent_after", "Indent when"}, {"tabs", "Tabs"},
        {"drop_lines", "Drop cap"}, {"drop_chars", "Drop letters"}, {"drop_gap", "Drop gap"}, {"color", "Color"}, {"color_tint", "Tint"},
        {"nobreak", "No break"}, {"next_style", "Next style"}, {"list_cont", "Numbering"}, {"list_level", "Level"}, {"list_parent", "Number as"}, {"list_mstyle", "Marker style"},
        {"list_type", "List"}, {"list_bullet", "Bullet"}, {"list_num", "Numbers"}, {"list_hang", "Hang"},
        {"pstart", "Start"}, {"contents", "Contents level"}, {"keep_next", "Keep with next"}, {"keep_lines", "Keep lines"},
        {"hyph_limit", "Hyphens in a row"}, {"hyph_shortest", "Shortest word"}, {"hyph_last_word", "Hyphenate last word"},
        {"hyphenate", "Hyphenate"}, {"align_grid", "Align to grid"}, {"span", "Span columns"}, {"lang", "Language"}, {"clang", "Language"},
        {"split_gutter", "Split gutter"}, {"split_run", "Split together"},
        {"track", "Tracking"}, {"hscale", "Horizontal scale"}, {"bshift", "Baseline shift"}, {"cpos", "Position"}, {"ccase", "Case"}, {"uline", "Underline"},
        {"strike", "Strikethrough"}};   // s263
    if (const auto it = labels.find(key); it != labels.end()) return it->second;
    if (key.rfind("ot_", 0) == 0) {   // s264
        static const std::map<std::string, std::string> ol{{"ot_liga", "Ligatures"}, {"ot_kern", "Kerning"}, {"ot_fig", "Figures"},
                                                           {"ot_figsp", "Figure spacing"}, {"ot_sset", "Stylistic set"},
                                                           {"ot_dlig", "Discretionary ligatures"}, {"ot_frac", "Fractions"},
                                                           {"ot_ordn", "Ordinals"}, {"ot_swsh", "Swash"}};
        if (const auto it = ol.find(key); it != ol.end()) return it->second;
    }
    if (key.rfind("rule_a_", 0) == 0 || key.rfind("rule_b_", 0) == 0) {
        static const std::map<char, std::string> rl{{'w', "Rule"}, {'c', "Rule colour"}, {'t', "Rule tint"}, {'o', "Rule offset"},
                                                    {'x', "Rule width"}};
        if (const auto it = rl.find(key.back()); it != rl.end() && key.size() == 8) return it->second;
    }
    return {};
}

void style_edit(const Doc& d, Style& st, const std::string& key, const std::string& choice) {   // s164 (from the shell's handler)
    const bool para = st.kind == StyleKind::Paragraph;
    if (key == "font") { st.family = choice; return; }
    if (key == "top_space") { if (para) st.top_space = choice == "1"; return; }   // s242
    if (key == "ssize" || key == "leading" || key == "bold" || key == "italic" || key == "align" || key == "before" || key == "after") {
        const double v = std::stod(choice);
        if (key == "ssize") {
            // Leading follows the size when it was the usual ratio (or auto).
            if (st.size > 0 && st.leading > 0 && std::abs(st.leading - st.size * 1.2) < 1.5) st.leading = std::round(v * 1.2 * 2) / 2;
            st.size = v;
        }
        else if (key == "leading") st.leading = v;
        else if (key == "bold") st.bold = v != 0;
        else if (key == "italic") st.italic = v != 0;
        else if (key == "align") st.align = static_cast<Align>(static_cast<int>(v));
        else if (key == "before") st.space_before = v;
        else st.space_after = v;
        return;
    }
    if (key == "color") { st.color = choice; return; }
    if (key == "color_tint") { st.color_tint = std::stod(choice) / 100; return; }
    if (key == "nobreak") { if (!para) st.no_break = choice == "1"; return; }
    // s260: character attributes -- either kind of style.
    if (key == "track") { st.tracking = std::clamp(std::stod(choice), -1000.0, 10000.0); return; }
    if (key == "hscale") { st.hscale = std::clamp(std::stod(choice), kMinHScale, kMaxHScale); return; }   // s364
    if (key == "bshift") { st.shift = std::clamp(std::stod(choice), -1000.0, 1000.0); return; }
    if (key == "cpos") { st.position = std::clamp(std::stoi(choice), 0, 2); return; }
    if (key == "ccase") { st.caps = std::clamp(std::stoi(choice), 0, 2); return; }
    if (key == "uline") { st.underline = choice == "1"; return; }
    if (key == "strike") { st.strike = choice == "1"; return; }
    if (key.rfind("ot_", 0) == 0) { ot_edit(st.ot, key, choice); return; }   // s264
    if (key == "clang") { if (!para) st.lang = choice; return; }   // s226: "" the paragraph's, "none" no language
    if (!para) return;   // the rest: paragraph styles'
    if (key == "lindent") st.left_indent = std::stod(choice);
    else if (key == "rindent") st.right_indent = std::stod(choice);
    else if (key == "findent") st.first_indent = std::stod(choice);
    else if (key == "indent_after") st.skip_after_heading = choice == "1";
    else if (key == "tabs") st.tabs = tab_preset(d, choice);
    else if (key == "drop_lines") st.drop_lines = std::stoi(choice);
    else if (key == "drop_chars") st.drop_chars = std::stoi(choice);
    else if (key == "drop_gap") st.drop_gap = std::stod(choice) < 0 ? -1 : std::clamp(std::stod(choice), 0.0, 72.0);   // s374c
    else if (key == "next_style") st.next = choice;
    else if (key == "list_cont") st.list.continues = choice == "1";
    else if (key == "list_level") st.list.level = std::clamp(std::stoi(choice), 1, 9);
    else if (key == "list_parent") st.list.with_parent = choice == "1";   // s251
    else if (key == "list_mstyle") st.list.marker_style = choice;
    else if (key == "list_type") {
        st.list.type = static_cast<ListType>(std::clamp(std::stoi(choice), 0, 2));
        // Room for the marker: the text in from the column by the hang.
        if (st.list.type != ListType::None && st.left_indent < st.list.hang) st.left_indent = st.list.hang;
    }
    else if (key == "list_bullet") st.list.bullet = choice;
    else if (key == "list_num") st.list.numbering = static_cast<Numbering>(std::clamp(std::stoi(choice), 0, 4));
    else if (key == "list_hang") st.list.hang = std::stod(choice);
    else if (key == "pstart") st.start = static_cast<ParaStart>(std::clamp(std::stoi(choice), 0, 5));
    else if (key == "contents") st.contents = std::clamp(std::stoi(choice), 0, 3);   // s374
    else if (key == "keep_next") st.keep_next = std::clamp(std::stoi(choice), 0, 5);   // s257: lines
    else if (key == "keep_lines") st.keep_lines = std::stoi(choice);
    else if (key == "hyph_limit") st.hyph_limit = std::max(0, std::stoi(choice));
    else if (key == "hyph_shortest") st.hyph_shortest = std::clamp(std::stoi(choice), 4, 20);
    else if (key == "hyph_last_word") st.hyph_last_word = std::stoi(choice) != 0;
    else if (key == "hyphenate") st.hyphenate = choice == "1";
    else if (key == "lang") st.lang = choice == "en-US" ? std::string{} : choice;   // s190
    else if (key == "align_grid") st.align_grid = choice == "1";
    else if (key == "span") {   // s166; s183: "s2".."s4" -- split into that many
        st.span = choice == "1";
        st.split = choice.size() == 2 && choice[0] == 's' ? std::clamp(choice[1] - '0', 2, 4) : 0;
    }
    else if (key == "split_gutter") st.split_gutter = std::clamp(std::stod(choice), 0.0, 500.0);   // s183
    else if (key == "split_run") st.split_run = choice == "1";   // s293
    else if (key.rfind("rule_a_", 0) == 0 || key.rfind("rule_b_", 0) == 0) {   // s044: paragraph rules
        const bool above = key[5] == 'a';
        const char what = key.back();
        auto& r = above ? st.rule_above : st.rule_below;
        if (what == 'w') {
            const double w = std::stod(choice);
            // Turned on: sit clear of the text (above: a line's height up; below: a little down).
            if (r.weight <= 0 && w > 0 && r.offset == 0) r.offset = above ? std::round(st.size > 0 ? st.size : 11) : 4;
            r.weight = w;
        } else if (what == 'c') r.color = choice;
        else if (what == 't') r.tint = std::stod(choice) / 100;
        else if (what == 'o') r.offset = std::stod(choice);
        else r.text_width = choice == "1";
    }
}

bool styles_as_one(DocJournal& j, Doc& d, const std::string& label, const std::function<void()>& body) {   // s162
    if (j.in_gesture()) { body(); return false; }
    j.begin(label, d.ids_of<Style>());
    body();
    return j.commit();
}

bool set_para_tabs(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, const std::string& label,
                   std::vector<TabStop> stops) {   // s157
    std::sort(stops.begin(), stops.end(), [](const TabStop& x, const TabStop& y) { return x.pos < y.pos; });
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return false;
    a = clamp_pos(*st, a);
    b = clamp_pos(*st, b);
    if (b < a) std::swap(a, b);
    Story s = *st;
    for (int p = a.para; p <= b.para; ++p) {
        auto& para = s.paras[static_cast<std::size_t>(p)];
        const auto* style = d.as<Style>(para.style);
        if (style && style->tabs == stops) para.over.tabs.reset();   // the style's: follow it
        else para.over.tabs = stops;
    }
    if (s == *st) return false;
    return j.run(label, {story}, [&] { d.put(story, s); });
}

std::string style_key_of_edit(const std::string& e) {   // s092
    static const std::map<std::string, std::string> m{
        {"font", "family"}, {"ssize", "size"}, {"leading", "leading"}, {"bold", "bold"}, {"italic", "italic"},
        {"nobreak", "no_break"}, {"color", "color"}, {"color_tint", "color_tint"}, {"align", "align"},
        {"before", "space_before"}, {"after", "space_after"}, {"top_space", "top_space"}, {"lindent", "left_indent"}, {"rindent", "right_indent"},
        {"findent", "first_indent"}, {"indent_after", "skip_after_heading"}, {"tabs", "tabs"}, {"drop_lines", "drop_lines"},
        {"drop_chars", "drop_chars"}, {"drop_gap", "drop_gap"}, {"span", "span"}, {"split_gutter", "span"}, {"split_run", "span"}, {"align_grid", "align_grid"}, {"hyphenate", "hyphenate"}, {"lang", "lang"}, {"clang", "lang"}, {"hyph_limit", "hyph_limit"},
        {"hyph_shortest", "hyph_shortest"}, {"hyph_last_word", "hyph_last_word"}, {"keep_next", "keep_next"},
        {"keep_lines", "keep_lines"}, {"pstart", "start"}, {"contents", "contents"},
        {"track", "tracking"}, {"hscale", "hscale"}, {"bshift", "shift"}, {"cpos", "position"}, {"ccase", "caps"}, {"uline", "underline"}, {"strike", "strike"}};   // s260
    if (const auto it = m.find(e); it != m.end()) return it->second;
    if (e.rfind("ot_", 0) == 0) return "ot";   // s264
    if (e.rfind("rule_a", 0) == 0) return "rule_above";
    if (e.rfind("rule_b", 0) == 0) return "rule_below";
    if (e.rfind("list_", 0) == 0) return "list";
    return {};
}

int list_number(const Doc& d, const Story& s, int para) {
    if (para < 0 || para >= static_cast<int>(s.paras.size())) return 0;
    const auto& style = s.paras[static_cast<std::size_t>(para)].style;
    const auto* me = d.as<Style>(style);
    const bool on = me && me->list.continues;
    const int level = me ? me->list.level : 1;
    int n = 0;
    for (int p = para; p >= 0; --p) {
        const auto& q = s.paras[static_cast<std::size_t>(p)];
        if (q.style == style) {
            ++n;
            if (q.restart > 0) return q.restart + n - 1;
            continue;
        }
        const auto* qs = d.as<Style>(q.style);
        if (qs && qs->list.type != ListType::None && qs->list.level < level) break;   // a parent item
        if (qs && qs->list.type != ListType::None && qs->list.level > level) continue;   // its own sub-items: counts on
        if (!on) break;
    }
    return n;
}

bool set_list_restart(DocJournal& j, Doc& d, const Doc::Id& story, TextPos a, TextPos b, int n) {
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return false;
    Story s = *st;
    a = clamp_pos(s, a);
    b = clamp_pos(s, b);
    if (b < a) std::swap(a, b);
    for (int p = a.para; p <= b.para; ++p) s.paras[static_cast<std::size_t>(p)].restart = std::max(0, n);
    if (s == *st) return false;
    return j.run(n > 0 ? "Restart numbering" : "Continue numbering", {story}, [&] { d.put(story, s); });
}

TextPos insert_break(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, ParaStart kind) {
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return at;
    at = clamp_pos(*st, at);
    static const char* labels[] = {"Remove break", "Column break", "Frame break", "Page break", "Right-hand page break", "Left-hand page break"};
    TextPos caret = at;
    j.run(labels[static_cast<int>(kind)], {story}, [&] {
        if (at.byte > 0 && kind != ParaStart::Anywhere) {
            // Split here, the Enter way -- but the new paragraph keeps this style.
            Story s = *d.as<Story>(story);
            const std::string style = s.paras[static_cast<std::size_t>(at.para)].style;
            caret = edit_text(j, d, story, at, at, "\n");
            s = *d.as<Story>(story);
            s.paras[static_cast<std::size_t>(caret.para)].style = style;
            s.paras[static_cast<std::size_t>(caret.para)].brk = kind;
            d.put(story, s);
        } else {
            Story s = *d.as<Story>(story);
            s.paras[static_cast<std::size_t>(at.para)].brk = kind;
            caret = {at.para, 0};
            if (!(s == *d.as<Story>(story))) d.put(story, s);
        }
    });
    return caret;
}

ParaStart start_of(const Doc& d, const Para& p) {
    if (p.brk != ParaStart::Anywhere) return p.brk;
    const auto* s = d.as<Style>(p.style);
    return s ? s->start : ParaStart::Anywhere;
}

std::string list_marker(const Doc& d, const Story& s, int para) {
    if (para < 0 || para >= static_cast<int>(s.paras.size())) return {};
    const auto* st = d.as<Style>(s.paras[static_cast<std::size_t>(para)].style);
    if (!st || st->kind != StyleKind::Paragraph) return {};
    switch (st->list.type) {
    case ListType::None:   return {};
    case ListType::Bullet: return st->list.bullet;
    case ListType::Number: {
        std::string pre;   // s251: the levels above's numbers, outermost first
        if (st->list.with_parent)
            for (int p = list_parent(d, s, para), guard = 0; p >= 0 && guard < 9; ++guard) {
                const auto* ps = d.as<Style>(s.paras[static_cast<std::size_t>(p)].style);
                pre = format_folio(list_number(d, s, p), ps->list.numbering) + "." + pre;
                if (!ps->list.with_parent) break;
                p = list_parent(d, s, p);
            }
        return pre + format_folio(list_number(d, s, para), st->list.numbering) + st->list.after;
    }
    }
    return {};
}

int list_parent(const Doc& d, const Story& s, int para) {   // s251
    if (para <= 0 || para >= static_cast<int>(s.paras.size())) return -1;
    const auto* me = d.as<Style>(s.paras[static_cast<std::size_t>(para)].style);
    if (!me || me->list.type == ListType::None) return -1;
    for (int p = para - 1; p >= 0; --p) {
        const auto* q = d.as<Style>(s.paras[static_cast<std::size_t>(p)].style);
        if (!q || q->list.type == ListType::None) continue;
        if (q->list.level < me->list.level) return q->list.type == ListType::Number ? p : -1;
    }
    return -1;
}

Doc::Id next_style_of(const Doc& d, const Doc::Id& style) {
    const auto* s = d.as<Style>(style);
    if (!s || s->next.empty()) return style;
    const auto* n = d.as<Style>(s->next);
    return n && n->kind == StyleKind::Paragraph ? s->next : style;
}

bool edit_styles(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, const std::string& label,
                 const std::function<void(Style&)>& f) {
    std::vector<Doc::Id> styles;
    for (const auto& id : ids) if (d.as<Style>(id)) styles.push_back(id);
    if (styles.empty()) return false;
    return j.run(label, with_descendants(d, styles), [&] {
        for (const auto& id : styles) {
            const Style before = *d.as<Style>(id);
            Style st = before;
            f(st);
            // s037: a setting changed on a based-on style is its own now.
            if (d.as<Style>(st.based_on)) add_own(st, style_differences(before, st));
            d.put(id, st);
        }
        write_through(d, styles);
    });
}

Doc::Id duplicate_style(DocJournal& j, Doc& d, const Doc::Id& style) {
    const auto* st = d.as<Style>(style);
    if (!st) return {};
    Doc::Id made;
    j.run("Duplicate style " + st->name, {}, [&]() -> std::vector<Doc::Id> {
        Style copy = *d.as<Style>(style);
        copy.name += " copy";
        copy.pos = d.pos_after<Style>(style);
        made = d.fresh_id("style");
        d.put(made, copy);
        return {made};
    });
    return made;
}

std::string note_breaks(const std::string& text) {   // s116
    std::string t;
    t.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') { t += '\n'; if (i + 1 < text.size() && text[i + 1] == '\n') ++i; }
        else t += text[i];
    }
    return t;
}

// ── footnotes (s109) ────────────────────────────────────────────────────────
TextPos insert_note(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const std::string& text) {
    static int serial = 0;
    const std::string key = "insert-note." + std::to_string(++serial);
    const TextPos after = edit_text(j, d, story, at, at, kMarkNote, "Insert Footnote", key);
    // The mark is just before `after`: its note takes the words (the same step).
    const auto* st = d.as<Story>(story);
    if (!st || after.byte < 3) return after;
    const int k = note_index_at(*st, {after.para, after.byte - 3});
    if (k >= 0 && !text.empty()) set_note_text(j, d, story, after.para, k, text, key);
    return after;
}

bool set_note_text(DocJournal& j, Doc& d, const Doc::Id& story, int p, int k, const std::string& text,
                   const std::string& merge_key) {
    const auto* st = d.as<Story>(story);
    if (!st || p < 0 || p >= static_cast<int>(st->paras.size())) return false;
    Story s = *st;
    auto& para = s.paras[static_cast<std::size_t>(p)];
    fit_notes(para);
    if (k < 0 || k >= static_cast<int>(para.notes.size())) return false;
    auto& n = para.notes[static_cast<std::size_t>(k)];
    const std::string t = note_breaks(text);   // s116: paragraphs kept ('\n')
    if (n.text == t) return false;
    n.text = t;
    const int len = static_cast<int>(t.size());
    std::erase_if(n.runs, [&](const Run& r) { return r.start >= len; });
    for (auto& r : n.runs) r.end = std::min(r.end, len);
    j.run(merge_key.empty() ? "Footnote" : "Insert Footnote", {story}, [&] { d.put(story, s); }, merge_key);
    return true;
}

int note_index_at(const Story& s, TextPos at) {
    if (at.para < 0 || at.para >= static_cast<int>(s.paras.size())) return -1;
    const auto& t = s.paras[static_cast<std::size_t>(at.para)].text;
    if (!note_at(t, static_cast<std::size_t>(at.byte))) return -1;
    return notes_in(t, 0, static_cast<std::size_t>(at.byte));
}

// ── cross-references (s128) ────────────────────────────────────────────────
AnchorAt find_anchor(const Doc& d, const std::string& id) {
    if (id.empty()) return {};
    for (const auto& sid : d.ids_of<Story>()) {
        const auto& st = *d.as<Story>(sid);
        for (int p = 0; p < static_cast<int>(st.paras.size()); ++p) {
            const auto& para = st.paras[static_cast<std::size_t>(p)];
            int k = 0;
            for (std::size_t i = para.text.find(kMarkAnchor); i != std::string::npos; i = para.text.find(kMarkAnchor, i + 3), ++k)
                if (k < static_cast<int>(para.anchors.size()) && para.anchors[static_cast<std::size_t>(k)] == id)
                    return {sid, {p, static_cast<int>(i)}};
        }
    }
    return {};
}

namespace {
std::string fresh_anchor_id(const Doc& d) {
    for (int n = 1;; ++n) {
        const std::string id = "anchor." + std::to_string(n);
        if (find_anchor(d, id).story.empty()) return id;
    }
}
// The anchor id and the reference written into a copy of the story.
void put_mark(Story& s, TextPos at, const char* mark) {
    auto& para = s.paras[static_cast<std::size_t>(at.para)];
    para.text.insert(static_cast<std::size_t>(at.byte), mark);
    // Runs past the place move on.
    for (auto& r : para.runs) {
        if (r.start >= at.byte) r.start += 3;
        if (r.end > at.byte) r.end += 3;
    }
}
}  // namespace

std::string insert_anchor(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at) {
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return {};
    Story s = *st;
    at = clamp_pos(s, at);
    const std::string id = fresh_anchor_id(d);
    auto& para = s.paras[static_cast<std::size_t>(at.para)];
    fit_marks(para);
    const int k = marks_in(para.text, kMarkAnchor, 0, static_cast<std::size_t>(at.byte));
    put_mark(s, at, kMarkAnchor);
    para.anchors.insert(para.anchors.begin() + k, id);
    j.run("Insert Anchor", {story}, [&] { d.put(story, s); });
    return id;
}

TextPos insert_ref(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const std::string& target, RefShow show,
                   const std::string& pattern) {
    const auto* st = d.as<Story>(story);
    if (!st || st->paras.empty()) return at;
    Story s = *st;
    at = clamp_pos(s, at);
    auto& para = s.paras[static_cast<std::size_t>(at.para)];
    fit_marks(para);
    const int k = marks_in(para.text, kMarkRef, 0, static_cast<std::size_t>(at.byte));
    put_mark(s, at, kMarkRef);
    para.refs.insert(para.refs.begin() + k, XRef{target, show, keeps_pattern(show) ? pattern : std::string{}});
    j.run("Insert Cross-Reference", {story}, [&] { d.put(story, s); });
    return {at.para, at.byte + 3};
}

bool insert_ref_to(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const Doc::Id& to_story, int to_para, RefShow show,
                   const std::string& pattern) {
    const auto* ts = d.as<Story>(to_story);
    if (!ts || to_para < 0 || to_para >= static_cast<int>(ts->paras.size()) || !d.as<Story>(story)) return false;
    // The paragraph's anchor: the first in it, else one made at its start.
    std::string id;
    {
        const auto& para = ts->paras[static_cast<std::size_t>(to_para)];
        if (const auto i = para.text.find(kMarkAnchor); i != std::string::npos && !para.anchors.empty() && !para.anchors.front().empty())
            id = para.anchors.front();
    }
    bool did = false;
    j.run("Insert Cross-Reference", {story, to_story}, [&] {
        if (id.empty()) {
            id = insert_anchor(j, d, to_story, {to_para, 0});
            if (story == to_story && at.para == to_para) at.byte += 3;   // the anchor went in before it
        }
        insert_ref(j, d, story, at, id, show, pattern);
        did = true;
    });
    return did;
}

bool insert_ref_to_note(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const Doc::Id& to_story, int to_para, int k,
                        RefShow show, const std::string& pattern) {   // s129
    const auto* ts = d.as<Story>(to_story);
    if (!ts || !d.as<Story>(story) || to_para < 0 || to_para >= static_cast<int>(ts->paras.size())) return false;
    const int m = note_mark_byte(*ts, to_para, k);
    if (m < 0) return false;
    // An anchor right before the mark already: that one.
    std::string id;
    {
        const auto& para = ts->paras[static_cast<std::size_t>(to_para)];
        if (m >= 3 && para.text.compare(static_cast<std::size_t>(m - 3), 3, kMarkAnchor) == 0) {
            const int ai = marks_in(para.text, kMarkAnchor, 0, static_cast<std::size_t>(m - 3));
            if (ai < static_cast<int>(para.anchors.size())) id = para.anchors[static_cast<std::size_t>(ai)];
        }
    }
    bool did = false;
    j.run("Insert Cross-Reference", {story, to_story}, [&] {
        if (id.empty()) {
            id = insert_anchor(j, d, to_story, {to_para, m});
            if (story == to_story && at.para == to_para && at.byte >= m) at.byte += 3;
        }
        insert_ref(j, d, story, at, id, show, pattern);
        did = true;
    });
    return did;
}

RefAt ref_near(const Story& s, TextPos at) {   // s130
    if (at.para < 0 || at.para >= static_cast<int>(s.paras.size())) return {};
    const auto& para = s.paras[static_cast<std::size_t>(at.para)];
    for (const int b : {at.byte, at.byte - 3}) {
        if (b < 0 || static_cast<std::size_t>(b) + 3 > para.text.size()) continue;
        if (para.text.compare(static_cast<std::size_t>(b), 3, kMarkRef) != 0) continue;
        const int k = marks_in(para.text, kMarkRef, 0, static_cast<std::size_t>(b));
        if (k < static_cast<int>(para.refs.size())) return {at.para, k, b};
    }
    return {};
}

bool set_ref(DocJournal& j, Doc& d, const Doc::Id& story, int para, int k, RefShow show, const std::string& pattern) {   // s130
    const auto* st = d.as<Story>(story);
    if (!st || para < 0 || para >= static_cast<int>(st->paras.size()) || k < 0) return false;
    if (k >= static_cast<int>(st->paras[static_cast<std::size_t>(para)].refs.size())) return false;
    Story s = *st;
    auto& r = s.paras[static_cast<std::size_t>(para)].refs[static_cast<std::size_t>(k)];
    const XRef was = r;
    r.show = show;
    r.pattern = keeps_pattern(show) ? pattern : std::string{};
    if (show != RefShow::Cite) r.more.clear();   // s143: only a citation has others
    if (r == was) return false;
    j.run("Edit Cross-Reference", {story}, [&] { d.put(story, s); });
    return true;
}

namespace {
// The anchor a reference to paragraph p (note k, or -1) would point at; "" none yet.
std::string anchor_for(const Story& ts, int p, int note_k) {
    const auto& para = ts.paras[static_cast<std::size_t>(p)];
    if (note_k < 0) {
        if (para.text.find(kMarkAnchor) != std::string::npos && !para.anchors.empty()) return para.anchors.front();
        return {};
    }
    const int m = note_mark_byte(ts, p, note_k);
    if (m >= 3 && para.text.compare(static_cast<std::size_t>(m - 3), 3, kMarkAnchor) == 0) {
        const int ai = marks_in(para.text, kMarkAnchor, 0, static_cast<std::size_t>(m - 3));
        if (ai < static_cast<int>(para.anchors.size())) return para.anchors[static_cast<std::size_t>(ai)];
    }
    return {};
}
}  // namespace

bool retarget_ref(DocJournal& j, Doc& d, const Doc::Id& story, int para, int k, const Doc::Id& to_story, int to_para,
                  int note_k, RefShow show, const std::string& pattern) {   // s130
    const auto* st = d.as<Story>(story);
    const auto* ts = d.as<Story>(to_story);
    if (!st || !ts || to_para < 0 || to_para >= static_cast<int>(ts->paras.size())) return false;
    if (para < 0 || para >= static_cast<int>(st->paras.size()) || k < 0 ||
        k >= static_cast<int>(st->paras[static_cast<std::size_t>(para)].refs.size()))
        return false;
    int m = 0;
    if (note_k >= 0 && (m = note_mark_byte(*ts, to_para, note_k)) < 0) return false;
    std::string id = anchor_for(*ts, to_para, note_k);
    {   // Already pointing there, showing that: nothing.
        const XRef want{id, show, keeps_pattern(show) ? pattern : std::string{}};
        if (!id.empty() && st->paras[static_cast<std::size_t>(para)].refs[static_cast<std::size_t>(k)] == want) return false;
    }
    j.run("Edit Cross-Reference", {story, to_story}, [&] {
        if (id.empty()) id = insert_anchor(j, d, to_story, {to_para, m});   // (refs are counted, not placed: k holds)
        Story s = *d.as<Story>(story);
        s.paras[static_cast<std::size_t>(para)].refs[static_cast<std::size_t>(k)] =
            XRef{id, show, keeps_pattern(show) ? pattern : std::string{}};
        d.put(story, s);
    });
    return true;
}

namespace {
std::string trim_ws(std::string t) {
    const auto a = t.find_first_not_of(" \t\n\r");
    if (a == std::string::npos) return {};
    return t.substr(a, t.find_last_not_of(" \t\n\r") - a + 1);
}
}  // namespace

namespace {
IndexMark tidy(IndexMark m) {   // s136: each part trimmed
    m.term = trim_ws(m.term);
    m.sub = trim_ws(m.sub);
    m.see = trim_ws(m.see);
    if (m.see.empty()) m.also = false;
    if (!m.see.empty() && !m.also) m.span = IndexSpan::Point;   // s139: a See has no pages to cover
    m.count = m.span == IndexSpan::Paragraphs ? std::clamp(m.count, 1, 9999) : 1;
    return m;
}
}  // namespace

bool heading_para(const Doc& d, const Para& p) {   // s139
    for (const auto& lid : d.ids_of<GenList>()) {
        const auto& l = *d.as<GenList>(lid);
        if (l.kind == ListKind::Contents && std::find(l.from_styles.begin(), l.from_styles.end(), p.style) != l.from_styles.end())
            return true;
    }
    const auto* s = d.as<Style>(p.style);
    return s && s->name.rfind("Heading", 0) == 0;
}

int index_span_end(const Doc& d, const Story& s, int p, const IndexMark& m) {   // s139
    const int last = static_cast<int>(s.paras.size()) - 1;
    switch (m.span) {
    case IndexSpan::Point:
    case IndexSpan::Paragraph: return p;
    case IndexSpan::Paragraphs: return std::min(last, p + std::max(1, m.count) - 1);
    case IndexSpan::StoryEnd: return last;
    case IndexSpan::NextHeading:
        for (int q = p + 1; q <= last; ++q)
            if (heading_para(d, s.paras[static_cast<std::size_t>(q)])) return q - 1;
        return last;
    }
    return p;
}

TextPos insert_index_mark(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const std::string& term,
                          const std::string& sub) {   // s134
    return insert_index_mark(j, d, story, at, IndexMark{term, sub});
}

TextPos insert_index_mark(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const IndexMark& mark) {   // s136
    const auto* st = d.as<Story>(story);
    const auto m = tidy(mark);
    if (!st || st->paras.empty() || m.term.empty()) return at;
    Story s = *st;
    at = clamp_pos(s, at);
    auto& para = s.paras[static_cast<std::size_t>(at.para)];
    fit_marks(para);
    const int k = marks_in(para.text, kMarkIndex, 0, static_cast<std::size_t>(at.byte));
    put_mark(s, at, kMarkIndex);
    para.index.insert(para.index.begin() + k, m);
    j.run("Index Entry", {story}, [&] { d.put(story, s); });
    return {at.para, at.byte + 3};
}

IndexAt index_near(const Story& s, TextPos at) {   // s134
    if (at.para < 0 || at.para >= static_cast<int>(s.paras.size())) return {};
    const auto& para = s.paras[static_cast<std::size_t>(at.para)];
    for (const int b : {at.byte, at.byte - 3}) {
        if (b < 0 || static_cast<std::size_t>(b) + 3 > para.text.size()) continue;
        if (para.text.compare(static_cast<std::size_t>(b), 3, kMarkIndex) != 0) continue;
        const int k = marks_in(para.text, kMarkIndex, 0, static_cast<std::size_t>(b));
        if (k < static_cast<int>(para.index.size())) return {at.para, k, b};
    }
    return {};
}

bool set_index_mark(DocJournal& j, Doc& d, const Doc::Id& story, int para, int k, const std::string& term,
                    const std::string& sub) {   // s134
    const auto* st = d.as<Story>(story);
    if (!st || para < 0 || para >= static_cast<int>(st->paras.size()) || k < 0 ||
        k >= static_cast<int>(st->paras[static_cast<std::size_t>(para)].index.size()))
        return false;
    IndexMark m = st->paras[static_cast<std::size_t>(para)].index[static_cast<std::size_t>(k)];   // its see kept
    m.term = term;
    m.sub = sub;
    return set_index_mark(j, d, story, para, k, m);
}

bool set_index_mark(DocJournal& j, Doc& d, const Doc::Id& story, int para, int k, const IndexMark& mark) {   // s136
    const auto* st = d.as<Story>(story);
    const auto want = tidy(mark);
    if (!st || want.term.empty() || para < 0 || para >= static_cast<int>(st->paras.size()) || k < 0 ||
        k >= static_cast<int>(st->paras[static_cast<std::size_t>(para)].index.size()))
        return false;
    Story s = *st;
    auto& m = s.paras[static_cast<std::size_t>(para)].index[static_cast<std::size_t>(k)];
    if (m == want) return false;
    m = want;
    j.run("Index Entry", {story}, [&] { d.put(story, s); });
    return true;
}

bool insert_citation(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const Doc::Id& to_story, int to_para) {   // s141
    return insert_citation(j, d, story, at, std::vector<SourceAt>{{to_story, to_para}});
}

bool insert_citation(DocJournal& j, Doc& d, const Doc::Id& story, TextPos at, const std::vector<SourceAt>& sources,
                     const std::string& locator) {   // s143
    std::vector<SourceAt> ok;
    for (const auto& s : sources)
        if (const auto* ts = d.as<Story>(s.story); ts && source_number(d, *ts, s.para) > 0 &&
                                                   std::none_of(ok.begin(), ok.end(), [&](const SourceAt& o) { return o.story == s.story && o.para == s.para; }))
            ok.push_back(s);
    if (ok.empty() || !d.as<Story>(story)) return false;
    std::vector<Doc::Id> ids{story};
    for (const auto& s : ok) if (std::find(ids.begin(), ids.end(), s.story) == ids.end()) ids.push_back(s.story);
    const auto loc = trim_ws(locator);
    j.run("Insert Citation", ids, [&] {
        // Each source's anchor (made at its start if none); the reference to the first, the others with it.
        std::vector<std::string> anchors;
        for (const auto& s : ok) {
            std::string id = anchor_for(*d.as<Story>(s.story), s.para, -1);
            if (id.empty()) {
                id = insert_anchor(j, d, s.story, {s.para, 0});
                if (s.story == story && at.para == s.para) at.byte += 3;   // it went in before the place
            }
            anchors.push_back(id);
        }
        insert_ref(j, d, story, at, anchors.front(), RefShow::Cite, loc);
        if (anchors.size() > 1) {
            Story st = *d.as<Story>(story);
            auto& para = st.paras[static_cast<std::size_t>(at.para)];
            const int k = marks_in(para.text, kMarkRef, 0, static_cast<std::size_t>(at.byte));
            para.refs[static_cast<std::size_t>(k)].more.assign(anchors.begin() + 1, anchors.end());
            d.put(story, st);
        }
    });
    return true;
}

bool add_cite_source(DocJournal& j, Doc& d, const Doc::Id& story, int para, int k, const Doc::Id& to_story, int to_para) {   // s143
    const auto* st = d.as<Story>(story);
    const auto* ts = d.as<Story>(to_story);
    if (!st || !ts || para < 0 || para >= static_cast<int>(st->paras.size()) || k < 0 ||
        k >= static_cast<int>(st->paras[static_cast<std::size_t>(para)].refs.size()) || source_number(d, *ts, to_para) == 0)
        return false;
    const auto& r = st->paras[static_cast<std::size_t>(para)].refs[static_cast<std::size_t>(k)];
    if (r.show != RefShow::Cite) return false;
    std::string id = anchor_for(*ts, to_para, -1);
    if (!id.empty() && (id == r.target || std::find(r.more.begin(), r.more.end(), id) != r.more.end())) return false;
    j.run("Add Source to Citation", {story, to_story}, [&] {
        if (id.empty()) id = insert_anchor(j, d, to_story, {to_para, 0});   // (refs are counted: k holds)
        Story s = *d.as<Story>(story);
        s.paras[static_cast<std::size_t>(para)].refs[static_cast<std::size_t>(k)].more.push_back(id);
        d.put(story, s);
    });
    return true;
}

int note_mark_byte(const Story& s, int p, int k) {   // s113
    if (p < 0 || p >= static_cast<int>(s.paras.size()) || k < 0) return -1;
    const auto& t = s.paras[static_cast<std::size_t>(p)].text;
    int i = 0;
    for (std::size_t at = t.find(kMarkNote); at != std::string::npos; at = t.find(kMarkNote, at + 3), ++i)
        if (i == k) return static_cast<int>(at);
    return -1;
}

int change_note_words(DocJournal& j, Doc& d, const Doc::Id& story, int p, int k, int a, int b, bool set_text,
                      const std::string& text, const Doc::Id& cstyle, const std::string& label,
                      const std::function<void(Local&)>& fold) {   // s113
    const auto* st = d.as<Story>(story);
    if (!st || p < 0 || p >= static_cast<int>(st->paras.size())) return -1;
    const auto* sty = cstyle.empty() ? nullptr : d.as<Style>(cstyle);
    if (!cstyle.empty() && (!sty || sty->kind != StyleKind::Character)) return -1;
    Story s = *st;
    auto& para = s.paras[static_cast<std::size_t>(p)];
    fit_notes(para);
    if (k < 0 || k >= static_cast<int>(para.notes.size())) return -1;
    auto& note = para.notes[static_cast<std::size_t>(k)];
    const Para np{{}, note.text, note.runs};
    const int n = static_cast<int>(np.text.size());
    a = std::clamp(a, 0, n);
    b = std::clamp(b, 0, n);
    if (b < a) std::swap(a, b);
    std::vector<Span> sp = spans_of(np, 0, a);
    int end = b;
    if (set_text) {
        const std::string t = note_breaks(text);   // s116: paragraphs kept
        const int at = (b != a && a < n) ? a + 1 : a;  // the first replaced character's style, else the one before
        sp.push_back({t, char_style_at(np, at), local_at(np, at)});
        end = a + static_cast<int>(t.size());
    } else {
        const auto mid = spans_of(np, a, b);
        sp.insert(sp.end(), mid.begin(), mid.end());
    }
    if (!cstyle.empty() && end > a) {   // the stretch as it now is, in the style
        std::vector<Span> head;
        int at = 0;
        for (auto x : sp) {
            const int x0 = at, x1 = at + static_cast<int>(x.text.size());
            at = x1;
            if (x1 <= a || x0 >= end) { head.push_back(x); continue; }
            // Split at a and end.
            const auto piece = [&](int u, int v, bool styled) {
                if (v <= u) return;
                Span y = x;
                y.text = x.text.substr(static_cast<std::size_t>(u - x0), static_cast<std::size_t>(v - u));
                if (styled) {
                    y.style = cstyle;
                    if (fold) fold(y.local);
                }
                head.push_back(y);
            };
            piece(x0, std::max(x0, a), false);
            piece(std::max(x0, a), std::min(x1, end), true);
            piece(std::min(x1, end), x1, false);
        }
        sp = std::move(head);
    }
    const auto rest = spans_of(np, b, n);
    sp.insert(sp.end(), rest.begin(), rest.end());
    const Para made = para_of({}, sp);
    if (made.text == note.text && made.runs == note.runs) return -1;
    note.text = made.text;
    note.runs = made.runs;
    j.run(label, {story}, [&] { d.put(story, s); });
    return end;
}

// ── swatches (s058) ─────────────────────────────────────────────────────────
std::uint32_t swatch_preview(const Swatch& s) {
    const auto c = [](double v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0, 255.0))); };
    double r = 0, g = 0, b = 0;
    if (s.model == ColorModel::RGB) { r = s.v[0]; g = s.v[1]; b = s.v[2]; }
    else if (s.model == ColorModel::Gray) { r = g = b = 255 * (1 - std::clamp(s.v[0], 0.0, 100.0) / 100); }
    else {   // CMYK, or a spot's CMYK alternate
        const double C = s.v[0] / 100, M = s.v[1] / 100, Y = s.v[2] / 100, K = s.v[3] / 100;
        r = 255 * (1 - std::min(1.0, C)) * (1 - std::min(1.0, K));
        g = 255 * (1 - std::min(1.0, M)) * (1 - std::min(1.0, K));
        b = 255 * (1 - std::min(1.0, Y)) * (1 - std::min(1.0, K));
    }
    return (c(r) << 16) | (c(g) << 8) | c(b);
}

namespace {
struct ScreenHook {
    std::mutex                        mx;
    std::shared_ptr<const ScreenCmyk> f;
    std::atomic<std::uint64_t>        gen{1};
};
ScreenHook& screen_hook() {
    static ScreenHook h;
    return h;
}
}  // namespace

void set_screen_cmyk(ScreenCmyk f) {   // s107
    auto& h = screen_hook();
    std::lock_guard lk(h.mx);
    h.f = f ? std::make_shared<const ScreenCmyk>(std::move(f)) : nullptr;
    ++h.gen;
}

std::uint64_t screen_gen() { return screen_hook().gen.load(); }

std::uint32_t screen_rgb(const Swatch& s) {   // s107
    if (s.model != ColorModel::CMYK && s.model != ColorModel::Spot) return s.preview;
    std::shared_ptr<const ScreenCmyk> f;
    {
        auto& h = screen_hook();
        std::lock_guard lk(h.mx);
        f = h.f;
    }
    if (!f) return s.preview;
    const double v[4] = {s.v[0], s.v[1], s.v[2], s.v[3]};
    return (*f)(v);
}

void swatch_from_rgb(Swatch& s, std::uint32_t rgb) {
    const double r = ((rgb >> 16) & 0xff) / 255.0, g = ((rgb >> 8) & 0xff) / 255.0, b = (rgb & 0xff) / 255.0;
    s.v = {0, 0, 0, 0};
    if (s.model == ColorModel::RGB) {
        s.v = {r * 255, g * 255, b * 255, 0};
    } else if (s.model == ColorModel::Gray) {
        s.v[0] = std::round((1 - (0.299 * r + 0.587 * g + 0.114 * b)) * 100);
    } else {
        const double k = 1 - std::max({r, g, b});
        if (k < 1) {
            s.v[0] = std::round((1 - r - k) / (1 - k) * 100);
            s.v[1] = std::round((1 - g - k) / (1 - k) * 100);
            s.v[2] = std::round((1 - b - k) / (1 - k) * 100);
        }
        s.v[3] = std::round(k * 100);
    }
}

Doc::Id add_swatch(DocJournal& j, Doc& d, Swatch s) {
    Doc::Id made;
    s.preview = swatch_preview(s);
    double pos = 0;
    for (const auto& id : d.ids_of<Swatch>()) pos = std::max(pos, d.as<Swatch>(id)->pos);
    s.pos = pos + 1;
    if (s.name.empty()) s.name = "New Swatch";
    j.run("New swatch " + s.name, {}, [&]() -> std::vector<Doc::Id> {
        made = d.fresh_id("swatch");
        d.put(made, s);
        return {made};
    });
    return made;
}

Doc::Id take_colour_onto(DocJournal& j, Doc& d, const std::vector<Doc::Id>& frames, std::uint32_t rgb, bool stroke) {
    rgb &= 0xFFFFFFu;
    const auto ch = [](std::uint32_t c, int k) { return static_cast<int>((c >> k) & 0xFF); };
    Doc::Id sw;
    int best = 4;   // at most 1 a channel (3 in all) counts as the same colour
    for (const auto& id : d.ids_of<Swatch>()) {
        const auto c = doc::screen_rgb(*d.as<Swatch>(id));
        const int diff = std::abs(ch(c, 16) - ch(rgb, 16)) + std::abs(ch(c, 8) - ch(rgb, 8)) + std::abs(ch(c, 0) - ch(rgb, 0));
        if (std::max({std::abs(ch(c, 16) - ch(rgb, 16)), std::abs(ch(c, 8) - ch(rgb, 8)), std::abs(ch(c, 0) - ch(rgb, 0))}) <= 1 &&
            diff < best) { best = diff; sw = id; }
    }
    std::vector<Doc::Id> touch;
    for (const auto& id : frames) {
        const auto* f = d.as<Frame>(id);
        if (f && (sw.empty() || (stroke ? f->stroke : f->fill) != sw)) touch.push_back(id);
    }
    if (!sw.empty() && touch.empty()) return sw;
    char name[16];
    std::snprintf(name, sizeof name, "#%06X", rgb);
    const bool fresh = sw.empty();
    j.run(touch.empty() ? std::string("New swatch ") + name : stroke ? "Stroke from page" : "Fill from page", touch,
          [&]() -> std::vector<Doc::Id> {
              std::vector<Doc::Id> made;
              if (fresh) {
                  Swatch s{name, 0, ColorModel::RGB, {double(ch(rgb, 16)), double(ch(rgb, 8)), double(ch(rgb, 0)), 0}};
                  s.preview = swatch_preview(s);
                  double pos = 0;
                  for (const auto& id : d.ids_of<Swatch>()) pos = std::max(pos, d.as<Swatch>(id)->pos);
                  s.pos = pos + 1;
                  sw = d.fresh_id("swatch");
                  d.put(sw, s);
                  made.push_back(sw);
              }
              for (const auto& id : touch) {
                  Frame f = *d.as<Frame>(id);
                  (stroke ? f.stroke : f.fill) = sw;
                  if (stroke && f.stroke_w <= 0) f.stroke_w = 1;
                  d.put(id, f);
              }
              return made;
          });
    return sw;
}

bool edit_swatch(DocJournal& j, Doc& d, const Doc::Id& id, Swatch s) {
    const auto* cur = d.as<Swatch>(id);
    if (!cur) return false;
    s.pos = cur->pos;
    // The screen colour from the values -- unless they're as they were (a
    // swatch's own tuned preview, as the sample's, is kept).
    s.preview = (s.model == cur->model && s.v == cur->v) ? cur->preview : swatch_preview(s);
    if (s.name.empty()) s.name = cur->name;
    if (s == *cur) return false;
    return j.run("Edit swatch " + s.name, {id}, [&] { d.put(id, s); });
}

Doc::Id duplicate_swatch(DocJournal& j, Doc& d, const Doc::Id& id) {
    const auto* cur = d.as<Swatch>(id);
    if (!cur) return {};
    Swatch copy = *cur;
    copy.name += " copy";
    return add_swatch(j, d, copy);
}

bool delete_swatch(DocJournal& j, Doc& d, const Doc::Id& id) {
    const auto* cur = d.as<Swatch>(id);
    if (!cur || swatch_uses(d, id) > 0) return false;
    return j.run("Delete swatch " + cur->name, {id}, [&] { d.put(id, std::nullopt); });
}

std::vector<Doc::Id> unused_swatches(const Doc& d) {
    std::vector<std::pair<double, Doc::Id>> v;
    for (const auto& id : d.ids_of<Swatch>()) {
        const auto* s = d.as<Swatch>(id);
        if (s->name == "Black" || s->name == "Paper" || swatch_uses(d, id) > 0) continue;
        v.push_back({s->pos, id});
    }
    std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<Doc::Id> out;
    for (auto& [p, id] : v) out.push_back(id);
    return out;
}

int delete_unused_swatches(DocJournal& j, Doc& d) {
    const auto gone = unused_swatches(d);
    if (gone.empty()) return 0;
    const std::string label = gone.size() == 1 ? "Delete swatch " + d.as<Swatch>(gone.front())->name
                                               : "Delete " + std::to_string(gone.size()) + " unused swatches";
    j.run(label, gone, [&] { for (const auto& id : gone) d.put(id, std::nullopt); });
    return static_cast<int>(gone.size());
}

int style_uses(const Doc& d, const Doc::Id& style) {
    int n = 0;
    for (const auto& sid : d.ids_of<Story>())
        for (const auto& p : d.as<Story>(sid)->paras) {
            n += p.style == style;
            for (const auto& r : p.runs) n += r.style == style;
        }
    for (const auto& lid : d.ids_of<GenList>())
        for (const auto& fs : d.as<GenList>(lid)->from_styles) n += fs == style;
    for (const auto& id : d.ids_of<Style>()) {   // s253: a list's marker set in it
        const auto* s = d.as<Style>(id);
        n += id != style && s->list.type != ListType::None && s->list.marker_style == style;
    }
    return n;
}

int replace_style(DocJournal& j, Doc& d, const Doc::Id& from, const Doc::Id& to, bool remove) {   // s360
    const auto* a = d.as<Style>(from);
    const auto* b = d.as<Style>(to);
    if (!a || !b || from == to || a->kind != b->kind) return -1;
    int n = 0;
    std::vector<Doc::Id> ids;
    const auto swap_para = [&](Para& p) {
        int k = 0;
        if (p.style == from) { p.style = to; ++k; }
        for (auto& r : p.runs) if (r.style == from) { r.style = to; ++k; }
        for (auto& t : p.tables)
            for (auto& row : t.rows)
                for (auto& c : row.cells)
                    for (auto& cp : c.paras) {
                        if (cp.style == from) { cp.style = to; ++k; }
                        for (auto& r : cp.runs) if (r.style == from) { r.style = to; ++k; }
                    }
        return k;
    };
    std::map<Doc::Id, Story> stories;
    for (const auto& sid : d.ids_of<Story>()) {
        Story s = *d.as<Story>(sid);
        int k = 0;
        for (auto& p : s.paras) k += swap_para(p);
        if (k) { stories[sid] = std::move(s); ids.push_back(sid); n += k; }
    }
    std::map<Doc::Id, GenList> lists;
    for (const auto& lid : d.ids_of<GenList>()) {
        GenList g = *d.as<GenList>(lid);
        int k = 0;
        for (auto& fs : g.from_styles) if (fs == from) { fs = to; ++k; }
        if (k) { lists[lid] = std::move(g); ids.push_back(lid); n += k; }
    }
    std::map<Doc::Id, Style> markers;
    for (const auto& id : d.ids_of<Style>()) {
        const auto* s = d.as<Style>(id);
        if (id != from && s->list.type != ListType::None && s->list.marker_style == from) {
            Style t = *s;
            t.list.marker_style = to;
            markers[id] = std::move(t);
            ids.push_back(id);
            ++n;
        }
    }
    if (n == 0 && !remove) return 0;
    if (remove) {   // what deleting it touches: it, and the styles based on it / following it
        ids.push_back(from);
        for (const auto& id : d.ids_of<Style>()) {
            const auto* s = d.as<Style>(id);
            if (id != from && (s->based_on == from || s->next == from) && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
        }
    }
    const std::string label = remove ? "Delete Style \u201c" + a->name + "\u201d" : "Change Style to \u201c" + b->name + "\u201d";
    j.run(label, ids, [&] {
        for (auto& [id, s] : stories) d.put(id, s);
        for (auto& [id, g] : lists) d.put(id, g);
        for (auto& [id, s] : markers) d.put(id, s);
        if (remove) delete_styles(j, d, {from});   // nothing uses it now (a run inside a run just writes)
    });
    return n;
}

bool delete_styles(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids) {
    std::vector<Doc::Id> gone;
    for (const auto& id : ids) if (d.as<Style>(id) && style_uses(d, id) == 0) gone.push_back(id);
    if (gone.empty()) return false;
    const auto going = [&](const Doc::Id& id) { return std::find(gone.begin(), gone.end(), id) != gone.end(); };
    // s037: styles based on one going take its base instead (looking the
    // same), and a Next style that goes becomes "this one again".
    std::vector<Doc::Id> touched = gone;
    for (const auto& id : d.ids_of<Style>()) {
        const auto* s = d.as<Style>(id);
        if (!going(id) && (going(s->based_on) || going(s->next))) touched.push_back(id);
    }
    return j.run("Delete " + plural(gone.size(), "style", "styles"), touched, [&] {
        for (const auto& id : touched) {
            if (going(id)) continue;
            Style t = *d.as<Style>(id);
            if (going(t.next)) t.next.clear();
            if (going(t.based_on)) {
                Doc::Id base = t.based_on;
                for (int guard = 0; going(base) && guard < 64; ++guard) base = d.as<Style>(base)->based_on;
                const auto* b = going(base) ? nullptr : d.as<Style>(base);
                t.based_on = b ? base : Doc::Id{};
                if (b) add_own(t, style_differences(t, *b));
                else t.own.clear();
            }
            d.put(id, t);
        }
        for (const auto& id : gone) d.put(id, std::nullopt);
    });
}

// ── images (s009) ───────────────────────────────────────────────────────────
namespace {
// The linked asset for this file (the same path is one asset), or a new id.
Doc::Id asset_for(Doc& d, const ImageFile& f, bool& fresh) {
    for (const auto& a : d.ids_of<Asset>()) {
        const auto* r = d.as<Asset>(a);
        if (!r->embedded && r->path == f.path) { fresh = false; return a; }
    }
    fresh = true;
    return d.fresh_id("asset");
}
Asset asset_from(const ImageFile& f, double pos) {
    Asset a;
    a.name = f.name;
    a.pos = pos;
    a.path = f.path;
    a.color = f.color;
    a.px_w = f.vector ? 0 : f.px_w;
    a.px_h = f.vector ? 0 : f.px_h;
    if (f.vector) {   // s188: its own size (CSS pixels, 96 to the inch) as points
        a.vec_w = f.px_w * 72.0 / 96.0;
        a.vec_h = f.px_h * 72.0 / 96.0;
    }
    a.stamp = f.stamp;
    a.shape = f.shape;   // s173
    a.clip = f.clip;     // s189
    a.path_names = f.path_names;   // s227
    a.path_clips = f.path_clips;
    a.path_shapes = f.path_shapes;
    return a;
}
Doc::Id existing_asset(const Doc& d, const ImageFile& f) {
    for (const auto& a : d.ids_of<Asset>()) {
        const auto* r = d.as<Asset>(a);
        if (!r->embedded && r->path == f.path) return a;
    }
    return {};
}
}  // namespace

bool place_image(DocJournal& j, Doc& d, const Doc::Id& frame, const ImageFile& file) {
    const auto* f = d.as<Frame>(frame);
    if (!f || (f->kind != FrameKind::Image && f->kind != FrameKind::Shape) || file.path.empty()) return false;   // s210: a shape takes a picture too
    std::vector<Doc::Id> touched{frame};
    const Doc::Id old = f->asset;
    const Doc::Id same = existing_asset(d, file);
    if (!old.empty() && old == same) return false;   // already showing it
    if (!same.empty()) touched.push_back(same);
    const bool drop_old = !old.empty() && !used_by_other(d, old, {frame});
    if (drop_old) touched.push_back(old);
    return j.run("Place " + file.name, touched, [&]() -> std::vector<Doc::Id> {
        std::vector<Doc::Id> made;
        bool fresh = false;
        const Doc::Id a = asset_for(d, file, fresh);
        if (fresh) {
            d.put(a, asset_from(file, d.pos_after<Asset>({})));
            made.push_back(a);
        } else if (!file.shape.empty() && d.as<Asset>(a)->shape.empty()) {   // s175: an outline it didn't have
            Asset t = *d.as<Asset>(a);
            t.shape = file.shape;
            d.put(a, t);
        }
        Frame nf = *d.as<Frame>(frame);
        nf.asset = a;
        nf.kind = FrameKind::Image;   // s210: a shape placed into is a picture frame now
        d.put(frame, nf);
        if (drop_old) d.put(old, std::nullopt);
        return made;
    });
}

Doc::Id place_image_new(DocJournal& j, Doc& d, const Doc::Id& owner, const Rect& r, const ImageFile& file) {
    if (!d.as<Page>(owner) && !d.as<Master>(owner)) return {};
    if (r.w < 1 || r.h < 1 || file.path.empty()) return {};
    std::vector<Doc::Id> touched;
    if (const auto same = existing_asset(d, file); !same.empty()) touched.push_back(same);
    Doc::Id made_frame;
    j.run("Place " + file.name, touched, [&]() -> std::vector<Doc::Id> {
        std::vector<Doc::Id> made;
        bool fresh = false;
        const Doc::Id a = asset_for(d, file, fresh);
        if (fresh) {
            d.put(a, asset_from(file, d.pos_after<Asset>({})));
            made.push_back(a);
        }
        Frame f;
        f.owner = owner;
        f.kind = FrameKind::Image;
        f.layer = d.active_layer();   // s305
        f.x = r.x; f.y = r.y; f.w = r.w; f.h = r.h;
        double z = 0;
        for (const auto& o : d.frames_on(owner)) z = std::max(z, d.as<Frame>(o)->z);
        f.z = z + 1;
        f.asset = a;
        made_frame = d.fresh_id("frame");
        d.put(made_frame, f);
        made.push_back(made_frame);
        return made;
    });
    return made_frame;
}

}  // namespace doc

// ── s189 (G3): a Photoshop clipping path ─────────────────────────────────────
namespace {
unsigned cp_u8(const std::string& s, std::size_t i) { return i < s.size() ? static_cast<unsigned char>(s[i]) : 0u; }
std::uint32_t cp_be16(const std::string& s, std::size_t i) { return (cp_u8(s, i) << 8) | cp_u8(s, i + 1); }
std::uint32_t cp_be32(const std::string& s, std::size_t i) { return (cp_be16(s, i) << 16) | cp_be16(s, i + 2); }
// The image resource blocks: id -> (name, data).
struct Res { unsigned id; std::string name, data; };
std::vector<Res> resource_blocks(const std::string& b) {
    std::vector<Res> out;
    std::size_t at = 0;
    while (at + 12 <= b.size() && b.compare(at, 4, "8BIM") == 0) {
        Res r;
        r.id = cp_be16(b, at + 4);
        const std::size_t nl = cp_u8(b, at + 6);
        r.name = b.substr(at + 7, nl);
        std::size_t p = at + 6 + ((nl + 2) & ~std::size_t{1});   // the pascal name, padded to even
        if (p + 4 > b.size()) break;
        const std::size_t len = cp_be32(b, p);
        p += 4;
        if (p + len > b.size()) break;
        r.data = b.substr(p, len);
        out.push_back(std::move(r));
        at = p + ((len + 1) & ~std::size_t{1});
    }
    return out;
}
// The resource section of a PSD / JPEG / TIFF, "" when none.
std::string photoshop_resources(const ReadAt& read) {
    const std::string h = read(0, 32);
    if (h.size() >= 26 && h.compare(0, 4, "8BPS") == 0) {
        const std::uint64_t cm = cp_be32(read(26, 4), 0);
        const std::uint64_t at = 30 + cm;
        const std::uint32_t len = cp_be32(read(at, 4), 0);
        return len > (1u << 28) ? std::string{} : read(at + 4, len);
    }
    if (h.size() >= 4 && cp_u8(h, 0) == 0xFF && cp_u8(h, 1) == 0xD8) {   // JPEG: every APP13 Photoshop segment, joined
        std::string all;
        std::uint64_t at = 2;
        for (int guard = 0; guard < 4096; ++guard) {
            const std::string m = read(at, 4);
            if (m.size() < 4 || cp_u8(m, 0) != 0xFF) break;
            const unsigned code = cp_u8(m, 1);
            if (code == 0xFF) { ++at; continue; }
            if (code == 0xD8 || code == 0x01 || (code >= 0xD0 && code <= 0xD7)) { at += 2; continue; }
            if (code == 0xD9 || code == 0xDA) break;
            const unsigned len = cp_be16(m, 2);
            if (len < 2) break;
            if (code == 0xED) {
                const std::string seg = read(at + 4, len - 2);
                static const std::string sig("Photoshop 3.0\0", 14);
                if (seg.compare(0, sig.size(), sig) == 0) all += seg.substr(sig.size());
            }
            at += 2 + len;
        }
        return all;
    }
    if (h.size() >= 8 && ((h[0] == 'I' && h[1] == 'I') || (h[0] == 'M' && h[1] == 'M'))) {   // TIFF tag 34377
        const bool le = h[0] == 'I';
        const auto num = [&](const std::string& s, std::size_t i, int n) {
            std::uint64_t v = 0;
            for (int k = 0; k < n; ++k) v |= static_cast<std::uint64_t>(cp_u8(s, i + static_cast<std::size_t>(k))) << (8 * (le ? k : n - 1 - k));
            return v;
        };
        if (num(h, 2, 2) != 42) return {};
        const std::uint64_t ifd = num(h, 4, 4);
        const std::size_t n = static_cast<std::size_t>(num(read(ifd, 2), 0, 2));
        const std::string e = read(ifd + 2, n * 12);
        for (std::size_t i = 0; i + 12 <= e.size(); i += 12)
            if (num(e, i, 2) == 34377) {
                const std::uint64_t count = num(e, i + 4, 4);
                if (count > (1u << 28)) return {};
                return count <= 4 ? e.substr(i + 8, static_cast<std::size_t>(count)) : read(num(e, i + 8, 4), static_cast<std::size_t>(count));
            }
    }
    return {};
}
}  // namespace

namespace {
// s227: one path resource's knots, flattened -- closed subpaths as polygons.
void read_path(const std::string& data, ClipPath& out) {
    const auto fixed = [&](std::size_t i) { return static_cast<double>(static_cast<std::int32_t>(cp_be32(data, i))) / 16777216.0; };
    struct Knot { double px, py, ax, ay, lx, ly; };   // preceding control, anchor, leaving control
    std::vector<Knot> knots;
    int left = 0;
    bool closed = false;
    const auto finish = [&] {
        if (closed && knots.size() >= 2) {
            std::vector<std::array<double, 2>> poly;
            for (std::size_t i = 0; i < knots.size(); ++i) {
                const Knot& a = knots[i];
                const Knot& b = knots[(i + 1) % knots.size()];
                for (int s = 0; s < 16; ++s) {   // a cubic from a's anchor, by a's leaving and b's preceding controls
                    const double t = s / 16.0, u = 1 - t;
                    poly.push_back({u * u * u * a.ax + 3 * u * u * t * a.lx + 3 * u * t * t * b.px + t * t * t * b.ax,
                                    u * u * u * a.ay + 3 * u * u * t * a.ly + 3 * u * t * t * b.py + t * t * t * b.ay});
                }
            }
            out.polys.push_back(std::move(poly));
        }
        knots.clear();
    };
    for (std::size_t at = 0; at + 26 <= data.size(); at += 26) {
        const unsigned sel = cp_be16(data, at);
        if (sel == 0 || sel == 3) {   // a subpath's length record
            finish();
            closed = sel == 0;
            left = static_cast<int>(cp_be16(data, at + 2));
        } else if ((sel == 1 || sel == 2 || sel == 4 || sel == 5) && left > 0) {
            knots.push_back({fixed(at + 6), fixed(at + 2), fixed(at + 14), fixed(at + 10), fixed(at + 22), fixed(at + 18)});   // (vert, horiz) pairs
            --left;
        }
    }
    finish();
}
}  // namespace

ClipPath clipping_path(const ReadAt& read) {
    ClipPath out;
    const auto blocks = resource_blocks(photoshop_resources(read));
    std::string want;
    for (const auto& r : blocks)
        if (r.id == 2999 && !r.data.empty()) want = r.data.substr(1, cp_u8(r.data, 0));   // its name, a pascal string
    if (want.empty()) return out;
    for (const auto& r : blocks)
        if (r.id >= 2000 && r.id <= 2997 && r.name == want) {
            out.name = want;
            read_path(r.data, out);
            break;
        }
    return out;
}

std::vector<ClipPath> picture_paths(const ReadAt& read) {   // s227
    std::vector<ClipPath> out;
    for (const auto& r : resource_blocks(photoshop_resources(read))) {
        if (r.id < 2000 || r.id > 2997) continue;
        ClipPath p;
        p.name = r.name.empty() ? "Path " + std::to_string(out.size() + 1) : r.name;
        read_path(r.data, p);
        if (!p.polys.empty()) out.push_back(std::move(p));
    }
    return out;
}

std::vector<float> clip_shape(const ClipPath& p, double w, double h, int bands) {
    if (p.polys.empty() || w <= 0 || h <= 0) return {};
    const int W = 400, H = std::clamp(static_cast<int>(std::lround(W * h / w)), 1, 4000);
    std::vector<std::uint32_t> px(static_cast<std::size_t>(W) * static_cast<std::size_t>(H), 0u);
    std::vector<double> xs;
    for (int y = 0; y < H; ++y) {
        const double fy = (y + 0.5) / H;
        xs.clear();
        for (const auto& poly : p.polys)
            for (std::size_t i = 0; i < poly.size(); ++i) {
                const auto& a = poly[i];
                const auto& b = poly[(i + 1) % poly.size()];
                if ((a[1] <= fy) == (b[1] <= fy)) continue;
                xs.push_back(a[0] + (fy - a[1]) / (b[1] - a[1]) * (b[0] - a[0]));
            }
        std::sort(xs.begin(), xs.end());
        for (std::size_t k = 0; k + 1 < xs.size(); k += 2) {   // even-odd
            const int x0 = std::clamp(static_cast<int>(std::lround(xs[k] * W)), 0, W);
            const int x1 = std::clamp(static_cast<int>(std::lround(xs[k + 1] * W)), 0, W);
            for (int x = x0; x < x1; ++x) px[static_cast<std::size_t>(y) * W + static_cast<std::size_t>(x)] = 0xFF000000u;
        }
    }
    auto s = trace_shape(px.data(), W, H, W, bands);
    if (!s.empty()) s[0] = static_cast<float>(w / h);   // the picture's own aspect, not the mask's rounding
    return s;
}

std::vector<float> pack_clip(const ClipPath& p) {   // s189
    std::vector<float> out;
    for (const auto& poly : p.polys) {
        if (poly.size() < 3) continue;
        out.push_back(static_cast<float>(poly.size()));
        for (const auto& q : poly) { out.push_back(static_cast<float>(q[0])); out.push_back(static_cast<float>(q[1])); }
    }
    return out;
}

namespace {
std::vector<std::vector<std::array<double, 2>>> unpack_clip(const std::vector<float>& c, const Rect& pr) {
    std::vector<std::vector<std::array<double, 2>>> out;
    std::size_t i = 0;
    while (i < c.size()) {
        const auto n = static_cast<std::size_t>(c[i++]);
        if (n == 0 || i + 2 * n > c.size()) break;
        std::vector<std::array<double, 2>> poly;
        for (std::size_t k = 0; k < n; ++k, i += 2) poly.push_back({pr.x + c[i] * pr.w, pr.y + c[i + 1] * pr.h});
        out.push_back(std::move(poly));
    }
    return out;
}
const std::vector<float> kNoFloats;
}  // namespace

std::vector<std::vector<std::array<double, 2>>> clip_polys(const Asset& a, const Rect& pr) {   // s189
    return unpack_clip(a.clip, pr);
}

const std::vector<float>& frame_clip(const Frame& f, const Asset& a) {   // s227
    if (f.clip_path.empty()) return a.clip;
    if (f.clip_path == "none") return kNoFloats;
    for (std::size_t k = 0; k < a.path_names.size() && k < a.path_clips.size(); ++k)
        if (a.path_names[k] == f.clip_path) return a.path_clips[k];
    return a.clip;   // a name the picture no longer has: its own
}

const std::vector<float>& frame_shape(const Frame& f, const Asset& a) {
    if (f.clip_path.empty()) return a.shape;
    if (f.clip_path == "none") return a.clip.empty() ? a.shape : kNoFloats;   // (its shape was its path's: none to wrap now)
    for (std::size_t k = 0; k < a.path_names.size() && k < a.path_shapes.size(); ++k)
        if (a.path_names[k] == f.clip_path) return a.path_shapes[k];
    return a.shape;
}

std::vector<std::vector<std::array<double, 2>>> clip_polys(const Frame& f, const Asset& a, const Rect& pr) {
    return unpack_clip(frame_clip(f, a), pr);
}

// ── s184 (G5): a picture's colour space from its header ──────────────────────
std::string picture_color(const ReadAt& read) {
    const std::string h = read(0, 32);
    const auto u8 = [](const std::string& s, std::size_t i) { return i < s.size() ? static_cast<unsigned>(static_cast<unsigned char>(s[i])) : 0u; };
    if (h.size() >= 3 && u8(h, 0) == 0xFF && u8(h, 1) == 0xD8) {   // JPEG: marker to marker, to the frame header
        std::uint64_t at = 2;
        for (int guard = 0; guard < 4096; ++guard) {
            const std::string m = read(at, 4);
            if (m.size() < 4 || u8(m, 0) != 0xFF) return "";
            const unsigned code = u8(m, 1);
            if (code == 0xFF) { ++at; continue; }   // fill byte
            if (code == 0xD8 || code == 0x01 || (code >= 0xD0 && code <= 0xD7)) { at += 2; continue; }   // no length
            if (code == 0xD9 || code == 0xDA) return "";   // end / scan before a frame: not a picture we know
            const unsigned len = (u8(m, 2) << 8) | u8(m, 3);
            if (len < 2) return "";
            if (code >= 0xC0 && code <= 0xCF && code != 0xC4 && code != 0xC8 && code != 0xCC) {   // SOFn
                const std::string f = read(at + 4, 6);
                const unsigned n = u8(f, 5);   // precision, height(2), width(2), components
                return n == 1 ? "Gray" : n == 4 ? "CMYK" : n == 3 ? "RGB" : "";
            }
            at += 2 + len;
        }
        return "";
    }
    if (h.size() >= 26 && h.compare(1, 3, "PNG") == 0 && u8(h, 0) == 0x89) {
        const unsigned ct = u8(h, 25);   // IHDR's colour type
        return ct == 0 || ct == 4 ? "Gray" : "RGB";
    }
    if (h.size() >= 26 && h.compare(0, 4, "8BPS") == 0) {   // Photoshop
        switch ((u8(h, 24) << 8) | u8(h, 25)) {
        case 0: case 1: case 8: return "Gray";   // bitmap, grayscale, duotone
        case 4: return "CMYK";
        case 9: return "Lab";
        default: return "RGB";   // RGB, indexed, multichannel
        }
    }
    if (h.size() >= 8 && ((h[0] == 'I' && h[1] == 'I' && u8(h, 2) == 42 && u8(h, 3) == 0) ||
                          (h[0] == 'M' && h[1] == 'M' && u8(h, 2) == 0 && u8(h, 3) == 42))) {   // TIFF
        const bool le = h[0] == 'I';
        const auto num = [&](const std::string& s, std::size_t i, int n) {
            std::uint64_t v = 0;
            for (int k = 0; k < n; ++k) v |= static_cast<std::uint64_t>(u8(s, i + static_cast<std::size_t>(k))) << (8 * (le ? k : n - 1 - k));
            return v;
        };
        const std::uint64_t ifd = num(h, 4, 4);
        const std::string cnt = read(ifd, 2);
        if (cnt.size() < 2) return "";
        const std::size_t n = static_cast<std::size_t>(num(cnt, 0, 2));
        const std::string e = read(ifd + 2, n * 12);
        long photometric = -1, samples = 1;
        for (std::size_t i = 0; i + 12 <= e.size(); i += 12) {
            const auto tag = num(e, i, 2), type = num(e, i + 2, 2);
            const auto v = type == 3 ? num(e, i + 8, 2) : num(e, i + 8, 4);   // SHORT or LONG, inline
            if (tag == 262) photometric = static_cast<long>(v);
            if (tag == 277) samples = static_cast<long>(v);
        }
        switch (photometric) {
        case 0: case 1: return samples >= 3 ? "RGB" : "Gray";
        case 5: return "CMYK";   // separated (ink set 1)
        case 8: case 9: case 10: return "Lab";
        case -1: return "";
        default: return "RGB";   // RGB, palette, YCbCr ...
        }
    }
    if (h.size() >= 6 && (h.compare(0, 6, "GIF87a") == 0 || h.compare(0, 6, "GIF89a") == 0)) return "RGB";
    if (h.size() >= 2 && h[0] == 'B' && h[1] == 'M') return "RGB";
    if (h.size() >= 12 && h.compare(0, 4, "RIFF") == 0 && h.compare(8, 4, "WEBP") == 0) return "RGB";
    return "";
}

std::string picture_color(const std::string& bytes) {
    return picture_color([&bytes](std::uint64_t off, std::size_t n) {
        return off >= bytes.size() ? std::string{} : bytes.substr(static_cast<std::size_t>(off), n);
    });
}

namespace doc {

bool relink_assets(DocJournal& j, Doc& d, const std::vector<std::pair<Doc::Id, ImageFile>>& files) {
    std::vector<Doc::Id> ids;
    bool update = true;
    for (const auto& [id, f] : files) {
        const auto* a = d.as<Asset>(id);
        if (!a || f.path.empty() || std::find(ids.begin(), ids.end(), id) != ids.end()) continue;
        ids.push_back(id);
        if (a->embedded || a->path != f.path) update = false;
    }
    if (ids.empty()) return false;
    const std::string what = ids.size() == 1 ? d.as<Asset>(ids[0])->name : plural(ids.size(), "image", "images");
    return j.run((update ? "Update " : "Relink ") + what, ids, [&] {
        for (const auto& [id, f] : files) {
            const auto* a = d.as<Asset>(id);
            if (!a || f.path.empty()) continue;
            d.put(id, asset_from(f, a->pos));
        }
    });
}

bool embed_assets(DocJournal& j, Doc& d, const std::vector<std::pair<Doc::Id, std::string>>& rels) {
    std::vector<Doc::Id> ids;
    for (const auto& [id, rel] : rels)
        if (const auto* a = d.as<Asset>(id); a && !a->embedded && !rel.empty()) ids.push_back(id);
    if (ids.empty()) return false;
    const std::string what = ids.size() == 1 ? d.as<Asset>(ids[0])->name : plural(ids.size(), "image", "images");
    return j.run("Embed " + what, ids, [&] {
        for (const auto& [id, rel] : rels) {
            const auto* a = d.as<Asset>(id);
            if (!a || a->embedded || rel.empty()) continue;
            Asset na = *a;
            na.source = na.path;
            na.path = rel;
            na.embedded = true;
            d.put(id, na);
        }
    });
}

bool unembed_assets(DocJournal& j, Doc& d, const std::vector<Doc::Id>& assets) {
    std::vector<Doc::Id> ids;
    for (const auto& id : assets)
        if (const auto* a = d.as<Asset>(id); a && a->embedded && !a->source.empty()) ids.push_back(id);
    if (ids.empty()) return false;
    const std::string what = ids.size() == 1 ? d.as<Asset>(ids[0])->name : plural(ids.size(), "image", "images");
    return j.run("Unembed " + what, ids, [&] {
        for (const auto& id : ids) {
            Asset na = *d.as<Asset>(id);
            na.path = na.source;
            na.source.clear();
            na.embedded = false;
            na.stamp = file_stamp(na.path);
            d.put(id, na);
        }
    });
}

bool set_fit(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, ImageFit fit) {
    std::vector<Doc::Id> frames;
    for (const auto& id : ids)
        if (const auto* f = d.as<Frame>(id); f && f->kind == FrameKind::Image && f->fit != fit) frames.push_back(id);
    if (frames.empty()) return false;
    return j.run(fit == ImageFit::Fill ? "Fill frame" : fit == ImageFit::Fit ? "Fit in frame" : "Place by hand", frames, [&] {
        for (const auto& id : frames) {
            Frame f = *d.as<Frame>(id);
            f.fit = fit;
            d.put(id, f);
        }
    });
}

bool set_picture_scale(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, double percent) {
    std::vector<Doc::Id> frames;
    for (const auto& id : ids)
        if (const auto* f = d.as<Frame>(id); f && f->kind == FrameKind::Image && d.as<Asset>(f->asset)) frames.push_back(id);
    if (frames.empty() || percent <= 0) return false;
    return j.run("Picture scale", frames, [&] {
        for (const auto& id : frames) {
            Frame f = *d.as<Frame>(id);
            const auto& a = *d.as<Asset>(f.asset);
            const auto asp = picture_aspect(a);   // s188
    const double iw = asp.w, ih = asp.h;
            const Rect now = picture_rect({0, 0, f.w, f.h}, f, iw, ih);
            const auto nat = picture_natural(a);
            const double w = nat.w * percent / 100, h = w * ih / iw;
            f.fit = ImageFit::Custom;
            f.pic_w = w;   // about the picture's centre
            f.pic_x = now.x + now.w / 2 - w / 2;
            f.pic_y = now.y + now.h / 2 - h / 2;
            d.put(id, f);
        }
    });
}

bool set_picture_offset(DocJournal& j, Doc& d, const std::vector<Doc::Id>& ids, int axis, double pts) {   // s076
    if (axis < 0 || axis > 1) return false;
    std::vector<Doc::Id> frames;
    for (const auto& id : ids)
        if (const auto* f = d.as<Frame>(id); f && f->kind == FrameKind::Image && d.as<Asset>(f->asset)) {
            const auto& a = *d.as<Asset>(f->asset);
            const Rect now = picture_rect({0, 0, f->w, f->h}, *f, picture_aspect(a).w, picture_aspect(a).h);
            if (f->fit != ImageFit::Custom || std::abs((axis ? now.y : now.x) - pts) > 1e-9) frames.push_back(id);
        }
    if (frames.empty()) return false;
    return j.run("Picture position", frames, [&] {
        for (const auto& id : frames) {
            Frame f = *d.as<Frame>(id);
            const auto& a = *d.as<Asset>(f.asset);
            const Rect now = picture_rect({0, 0, f.w, f.h}, f, picture_aspect(a).w, picture_aspect(a).h);
            f.fit = ImageFit::Custom;
            f.pic_w = now.w;
            f.pic_x = axis == 0 ? pts : now.x;
            f.pic_y = axis == 1 ? pts : now.y;
            d.put(id, f);
        }
    });
}

bool thread_frames(DocJournal& j, Doc& d, const Doc::Id& from, const Doc::Id& to) {
    const auto* a = d.as<Frame>(from);
    const auto* b = d.as<Frame>(to);
    if (!a || !b || from == to) return false;
    if (a->kind != FrameKind::Text || b->kind != FrameKind::Text) return false;
    if (!b->next.empty() || !prev_of(d, to).empty()) return false;   // `to` already in a thread
    if (!b->story.empty() && b->story == a->story) return false;
    std::vector<Doc::Id> touched{from, to};
    if (!a->story.empty()) touched.push_back(a->story);
    if (!b->story.empty() && b->story != a->story) touched.push_back(b->story);
    return j.run("Thread frames", touched, [&] {
        Frame fa = *d.as<Frame>(from);
        Frame fb = *d.as<Frame>(to);
        // `from` may have no story yet (an unthreaded tail): it takes `to`'s.
        if (fa.story.empty()) {
            fa.story = fb.story;
            fb.story.clear();
        }
        if (!fb.story.empty() && fb.story != fa.story) {
            // Append `to`'s text (skipping one empty paragraph) to `from`'s story.
            Story sa = *d.as<Story>(fa.story);
            const Story sb = *d.as<Story>(fb.story);
            for (const auto& p : sb.paras)
                if (!(sb.paras.size() == 1 && p.text.empty())) sa.paras.push_back(p);
            d.put(fa.story, sa);
            bool used = false;
            for (const auto& o : d.ids_of<Frame>())
                if (o != to && d.as<Frame>(o)->story == fb.story) used = true;
            if (!used) d.put(fb.story, std::nullopt);
        }
        fb.story = fa.story;
        fb.next = fa.next;    // slot in after `from`
        fa.next = to;
        d.put(from, fa);
        d.put(to, fb);
    });
}

bool unthread_after(DocJournal& j, Doc& d, const Doc::Id& from) {
    const auto* a = d.as<Frame>(from);
    if (!a || a->next.empty()) return false;
    std::vector<Doc::Id> tail;
    for (Doc::Id k = a->next; !k.empty() && d.as<Frame>(k) &&
                              std::find(tail.begin(), tail.end(), k) == tail.end();
         k = d.as<Frame>(k)->next)
        tail.push_back(k);
    std::vector<Doc::Id> touched{from};
    touched.insert(touched.end(), tail.begin(), tail.end());
    return j.run("Break thread", touched, [&] {
        Frame fa = *d.as<Frame>(from);
        fa.next.clear();
        d.put(from, fa);
        for (const auto& t : tail) {
            Frame ft = *d.as<Frame>(t);
            ft.story.clear();
            ft.next.clear();
            d.put(t, ft);
        }
    });
}

Doc::Id add_guide(DocJournal& j, Doc& d, const Doc::Id& owner, bool vertical, double pos) {
    if (!d.as<Page>(owner) && !d.as<Master>(owner)) return {};
    Doc::Id made;
    j.run(vertical ? "Add vertical guide" : "Add horizontal guide", {}, [&] {
        made = d.fresh_id("guide");
        d.put(made, Guide{owner, vertical, pos});
        return std::vector<Doc::Id>{made};
    });
    return made;
}

void guide_begin(DocJournal& j, Doc& d, const Doc::Id& id) {
    if (d.as<Guide>(id)) j.begin("Move guide", {id});
}

void guide_set(DocJournal& j, Doc& d, const Doc::Id& id, double pos) {
    const auto* g0 = d.as<Guide>(id);
    if (!g0 || g0->pos == pos) return;
    Guide g = *g0;
    j.run("Move guide", {id}, [&] { g.pos = pos; d.put(id, g); });
}

// Dragged off its page: the guide goes, inside the open gesture -- the
// gesture's one step records it as a removal ("Move guide" becomes one undo
// that brings it back where it started).
void guide_remove_in_gesture(DocJournal& j, Doc& d, const Doc::Id& id) {
    if (!d.as<Guide>(id)) return;
    j.relabel("Remove guide");
    j.run("Remove guide", {id}, [&] { d.put(id, std::nullopt); });
}

bool remove_guide(DocJournal& j, Doc& d, const Doc::Id& id) {
    if (!d.as<Guide>(id)) return false;
    return j.run("Remove guide", {id}, [&] { d.put(id, std::nullopt); });
}
std::vector<Doc::Id> set_guides(DocJournal& j, Doc& d, const Doc::Id& owner, const std::vector<GuideRow>& rows) {
    double w = 0, h = 0;
    if (const auto* p = d.as<Page>(owner)) { w = p->w; h = p->h; }
    else if (const auto* m = d.as<Master>(owner)) { w = m->w; h = m->h; }
    else return {};
    const auto own = guides_on(d, owner);
    std::vector<Doc::Id> made;
    j.run("Edit guides", own, [&] {
        for (const auto& g : own) {
            const bool kept = std::any_of(rows.begin(), rows.end(), [&](const GuideRow& r) { return r.id == g; });
            if (!kept) d.put(g, std::nullopt);
        }
        for (const auto& r : rows) {
            const double at = std::clamp(r.pos, 0.0, r.vertical ? w : h);
            if (!r.id.empty() && std::find(own.begin(), own.end(), r.id) != own.end()) {
                Guide g = *d.as<Guide>(r.id);
                g.vertical = r.vertical;
                g.pos = at;
                d.put(r.id, g);
            } else if (r.id.empty()) {
                const auto id = d.fresh_id("guide");
                d.put(id, Guide{owner, r.vertical, at});
                made.push_back(id);
            }
        }
        return made;
    });
    return made;
}
void frames_cancel(DocJournal& j) { j.cancel(); }

const std::vector<Verb>& verbs() {
    // Each runs on the loaded sample. A verb the UI offers and this table
    // lacks is the gap the gate cannot see -- add it in the same change.
    static const std::vector<Verb> table = {
        {"add_pages", [](DocJournal& j, Doc& d) { add_pages(j, d, d.pages()[2], 2, "master.2"); }},
        {"insert_pages", [](DocJournal& j, Doc& d) { insert_pages(j, d, d.pages()[0], 2, "master.2"); }},   // s277
        {"duplicate_pages", [](DocJournal& j, Doc& d) { duplicate_pages(j, d, {d.pages()[1], d.pages()[2]}); }},   // s283
        {"remove_pages", [](DocJournal& j, Doc& d) {
             const auto p = d.pages();
             remove_pages(j, d, {p[0], p[4]});   // p[0] starts a section: it moves
         }},
        {"move_pages", [](DocJournal& j, Doc& d) {
             const auto p = d.pages();
             move_pages(j, d, {p[1], p[2]}, p[6]);
         }},
        {"set_master", [](DocJournal& j, Doc& d) {
             const auto p = d.pages();
             set_master(j, d, {p[1], p[3], p[5]}, "master.3");
         }},
        {"set_page_size", [](DocJournal& j, Doc& d) {
             const auto p = d.pages();
             set_page_size(j, d, {p[3]}, size_presets(d.settings())[1]);
         }},
        {"add_section", [](DocJournal& j, Doc& d) {
             add_section(j, d, d.pages()[9], "Appendix", Numbering::AlphaUpper, 1);
         }},
        {"set_numbering", [](DocJournal& j, Doc& d) {
             set_numbering(j, d, d.ids_of<Section>(), Numbering::RomanUpper);
         }},
        {"set_starts", [](DocJournal& j, Doc& d) {
             set_starts(j, d, d.ids_of<Section>(), Side::Left);
         }},
        {"remove_section", [](DocJournal& j, Doc& d) { remove_section(j, d, d.ids_of<Section>().back()); }},
        {"page_margins", [](DocJournal& j, Doc& d) {   // s062
             edit_page_margins(j, d, {d.pages().back()}, "Top margin", [](Margins& m) { m.top = 90; });
         }},
        {"rename_section", [](DocJournal& j, Doc& d) { rename_section(j, d, d.ids_of<Section>().back(), "Part One"); }},   // s060
        {"set_title", [](DocJournal& j, Doc& d) { set_title(j, d, "The Outer Ports"); }},   // s066
        {"set_trim", [](DocJournal& j, Doc& d) { set_trim(j, d, 5.5 * kPt, 8.5 * kPt); }},
        {"set_bleed", [](DocJournal& j, Doc& d) { set_bleed(j, d, d.settings().bleed + 9); }},
        {"set_master_size", [](DocJournal& j, Doc& d) { set_master_size(j, d, d.ids_of<Master>().front(), 8.5 * kPt, 11 * kPt); }},   // s147
        {"set_master_bleed", [](DocJournal& j, Doc& d) { set_master_bleed(j, d, d.ids_of<Master>().front(), 18); }},
        {"set_master_facing", [](DocJournal& j, Doc& d) { set_master_facing(j, d, d.ids_of<Master>().front(), false); }},
        {"set_facing", [](DocJournal& j, Doc& d) { set_facing(j, d, !d.settings().facing); }},
        {"set_wrap_beneath", [](DocJournal& j, Doc& d) { set_wrap_beneath(j, d, true); }},   // s069
        {"set_note_numbering", [](DocJournal& j, Doc& d) { set_note_numbering(j, d, NoteRestart::Page, NoteStyle::Symbols); }},   // s111
        {"set_note_area", [](DocJournal& j, Doc& d) { set_note_area(j, d, 50); }},   // s117
        {"set_note_look", [](DocJournal& j, Doc& d) { set_note_look(j, d, 100, 1, 3, "(continued)"); }},   // s118
        {"set_note_place", [](DocJournal& j, Doc& d) { set_note_place(j, d, NoteAt::StoryEnd, "Endnotes"); }},   // s120
        {"set_note_num", [](DocJournal& j, Doc& d) { set_note_num(j, d, Settings::NoteNum::Period); }},   // s126
        {"insert_anchor", [](DocJournal& j, Doc& d) { insert_anchor(j, d, "story.1", {4, 0}); }},   // s128
        {"insert_ref_to", [](DocJournal& j, Doc& d) { insert_ref_to(j, d, "story.1", {1, 4}, "story.1", 4, RefShow::TextPage); }},
        // s130: the sample has no reference -- one made and changed, as one step (the gate checks the step).
        {"set_ref", [](DocJournal& j, Doc& d) {
            j.run("t", {"story.1"}, [&] { insert_ref(j, d, "story.1", {1, 4}, "", RefShow::Page); set_ref(j, d, "story.1", 1, 0, RefShow::Custom, "p. #"); });
        }},
        {"retarget_ref", [](DocJournal& j, Doc& d) {
            j.run("t", {"story.1"}, [&] { insert_ref(j, d, "story.1", {1, 4}, "", RefShow::Page); retarget_ref(j, d, "story.1", 1, 0, "story.1", 4, -1, RefShow::Text); });
        }},
        {"insert_index_mark", [](DocJournal& j, Doc& d) { insert_index_mark(j, d, "story.1", {1, 4}, "Harbors", "smells"); }},   // s134
        {"set_index_mark", [](DocJournal& j, Doc& d) {   // s134: the sample has none -- made and changed in one step
            j.run("t", {"story.1"}, [&] { insert_index_mark(j, d, "story.1", {1, 4}, "Harbors"); set_index_mark(j, d, "story.1", 1, 0, "Ports", "fees"); });
        }},
        {"add_list", [](DocJournal& j, Doc& d) { add_list(j, d, ListKind::Index, "Index", d.pages().back()); }},   // s135
        {"set_list_cite_order", [](DocJournal& j, Doc& d) { set_list_cite_order(j, d, "list.2", true); }},   // s142
        {"insert_citation_several", [](DocJournal& j, Doc& d) {   // s143
            insert_citation(j, d, "story.1", {1, 4}, std::vector<SourceAt>{{"story.4", 0}, {"story.4", 2}}, "p. 14");
        }},
        {"add_cite_source", [](DocJournal& j, Doc& d) {   // s143: one made, then one added -- in one step
            j.run("t", {"story.1", "story.4"}, [&] { insert_citation(j, d, "story.1", {1, 4}, "story.4", 0); add_cite_source(j, d, "story.1", 1, 0, "story.4", 2); });
        }},
        {"insert_citation", [](DocJournal& j, Doc& d) { insert_citation(j, d, "story.1", {1, 4}, "story.4", 1); }},   // s141: the sample's Sources
        {"insert_ref_to_note", [](DocJournal& j, Doc& d) { insert_ref_to_note(j, d, "story.1", {1, 4}, "story.1", 5, 0, RefShow::Custom, "note *"); }},   // s129: the sample's note
        {"set_units", [](DocJournal& j, Doc& d) { set_units(j, d, Units::Millimetres); }},   // s073
        {"set_ruler_origin", [](DocJournal& j, Doc& d) { set_ruler_origin(j, d, RulerOrigin::Page); }},   // s154
        {"set_ruler_zero", [](DocJournal& j, Doc& d) { set_ruler_zero(j, d, 36, 18); }},
        {"override_master_items", [](DocJournal& j, Doc& d) {   // s169
            const auto pl = layout_pages(d, d.pages());
            override_master_items(j, d, master_items_in(d, pl, {-1e5, -1e5, 2e5, 2e5}));
        }},
        {"styles_as_one", [](DocJournal& j, Doc& d) {   // s162
            const auto st = d.ids_of<Style>();
            styles_as_one(j, d, "Style settings", [&] {
                edit_styles(j, d, {st.front()}, "Size", [](Style& s) { s.size = 13; });
                edit_styles(j, d, {st.front()}, "Leading", [](Style& s) { s.leading = 17; });
            });
        }},
        {"set_para_tabs", [](DocJournal& j, Doc& d) {   // s157
            for (const auto& sid : d.ids_of<Story>()) if (!d.as<Story>(sid)->paras.empty()) { set_para_tabs(j, d, sid, {0, 0}, {0, 0}, "Add tab", {{100, TabAlign::Left, ""}}); return; }
        }},
        {"set_shows_on", [](DocJournal& j, Doc& d) {   // s155
            for (const auto& m : d.ids_of<Master>())
                if (d.as<Master>(m)->facing && !d.frames_on(m).empty()) { set_shows_on(j, d, {d.frames_on(m).front()}, 3); return; }
        }},
        {"save_query", [](DocJournal& j, Doc& d) { save_query(j, d, {"Dashes", "--", "\u2014"}); }},   // s078
        {"delete_query", [](DocJournal& j, Doc& d) { delete_query(j, d, "Double spaces"); }},
        {"set_picture_offset", [](DocJournal& j, Doc& d) { set_picture_offset(j, d, {"frame.11"}, 0, -6); }},   // s076
        {"arrange_back", [](DocJournal& j, Doc& d) { arrange(j, d, {"frame.11"}, Arrange::Back); }},   // s070
        {"arrange_forward", [](DocJournal& j, Doc& d) { arrange(j, d, {"frame.1"}, Arrange::Forward); }},
        {"frame_role", [](DocJournal& j, Doc& d) {   // s275
             edit_frames(j, d, {"frame.1"}, "Header / footer", [](Frame& f) { f.role = 2; });
         }},
        {"ignore_wrap", [](DocJournal& j, Doc& d) {
             edit_frames(j, d, {"frame.1"}, "Ignore text wrap", [](Frame& f) { f.ignore_wrap = true; });
         }},
        {"section_start_at", [](DocJournal& j, Doc& d) { set_section_start_at(j, d, {d.ids_of<Section>().back()}, 5); }},
        {"section_master", [](DocJournal& j, Doc& d) {
             const auto sec = d.ids_of<Section>().back();
             for (const auto& m : d.ids_of<Master>())
                 if (m != d.as<Section>(sec)->master) { set_section_master(j, d, {sec}, m); break; }
         }},
        {"move_frames", [](DocJournal& j, Doc& d) { move_frames(j, d, {"frame.1", "frame.4"}, 9, -3); }},
        {"add_guide", [](DocJournal& j, Doc& d) { add_guide(j, d, "page.6", true, 100); }},
        {"frame_effects", [](DocJournal& j, Doc& d) {   // s375: shadow, feather, blur
             edit_frames(j, d, {"frame.1"}, "Effects", [](Frame& f) { f.fx.shadow = true; f.fx.feather = 6; f.fx.blur = 2; });
         }},
        {"set_guides", [](DocJournal& j, Doc& d) { set_guides(j, d, "page.6", {{"", true, 72.5}, {"", false, 144.25}}); }},   // s375
        {"add_text_frame", [](DocJournal& j, Doc& d) { add_frame(j, d, "page.8", FrameKind::Text, {54, 54, 200, 100}); }},
        {"add_image_frame", [](DocJournal& j, Doc& d) { add_frame(j, d, "page.8", FrameKind::Image, {54, 200, 200, 100}); }},
        {"add_shape", [](DocJournal& j, Doc& d) { add_frame(j, d, "page.8", FrameKind::Shape, {54, 400, 50, 50}); }},
        {"add_oval", [](DocJournal& j, Doc& d) { add_frame(j, d, "page.8", FrameKind::Shape, {54, 400, 50, 30}, 1, 12, false, ShapeKind::Oval); }},   // s197
        {"add_line", [](DocJournal& j, Doc& d) { add_path(j, d, "page.8", {corner_point(54, 300), corner_point(200, 300)}, true); }},
        {"add_path", [](DocJournal& j, Doc& d) {
             add_path(j, d, "page.8", {{54, 300, 54, 300, 80, 250, true}, {200, 330, 170, 360, 200, 330, false}, corner_point(120, 400)}, false); }},
        {"delete_frames", [](DocJournal& j, Doc& d) { delete_frames(j, d, {"frame.2", "frame.4"}); }},  // mid-thread
        {"duplicate_frames", [](DocJournal& j, Doc& d) { duplicate_frames(j, d, {"frame.2", "frame.4"}, 18, 18); }},   // s281
        {"step_repeat", [](DocJournal& j, Doc& d) { step_repeat(j, d, {"frame.2"}, 3, 12, 0); }},   // s284
        {"paste_text_frame", [](DocJournal& j, Doc& d) { paste_text_frame(j, d, "page.8", {54, 54, 200, 40}, "Words\nfrom elsewhere"); }},   // s297
        {"group_frames", [](DocJournal& j, Doc& d) { group_frames(j, d, {"frame.2", "frame.4"}); }},   // s300
        {"lock_frames", [](DocJournal& j, Doc& d) { lock_frames(j, d, {"frame.2"}, true); }},          // s301
        {"set_link", [](DocJournal& j, Doc& d) { set_link(j, d, "story.1", {1, 4}, {1, 12}, "www.example.com"); }},   // s303
        {"set_language", [](DocJournal& j, Doc& d) { set_language(j, d, "en_GB"); }},   // s307
        {"insert_table", [](DocJournal& j, Doc& d) { insert_table(j, d, "story.1", {1, 10}, make_table(3, 3, 288)); }},   // s314
        {"text_to_table", [](DocJournal& j, Doc& d) { text_to_table(j, d, "story.1", 1, 1, 240); }},   // s324
        // s332 - s334 (and s328's, missed then): a table's own verbs, on a table put in first (one gesture: one step)
        {"edit_cell", [](DocJournal& j, Doc& d) {   // s328
             j.begin("Table", {"story.1"});
             const int p = insert_table(j, d, "story.1", {1, 10}, make_table(2, 2, 200));
             edit_cell(j, d, "story.1", p, 0, 0, {0, 0}, {0, 0}, "Dover");
             j.commit();
         }},
        {"row_height", [](DocJournal& j, Doc& d) {   // s332
             j.begin("Table", {"story.1"});
             const int p = insert_table(j, d, "story.1", {1, 10}, make_table(2, 2, 200));
             edit_table(j, d, "story.1", p, "Row height", [](Table& t) { table_set_row_height(t, 1, 60); });
             j.commit();
         }},
        {"set_cell_local", [](DocJournal& j, Doc& d) {   // s333
             j.begin("Table", {"story.1"});
             const int p = insert_table(j, d, "story.1", {1, 10}, make_table(2, 2, 200));
             edit_cell(j, d, "story.1", p, 0, 0, {0, 0}, {0, 0}, "Dover Sole");
             set_cell_local(j, d, "story.1", p, 0, 0, {0, 0}, {0, 5}, "Bold", [](Local& l) { l.bold = 1; });
             j.commit();
         }},
        {"set_cell_char_style", [](DocJournal& j, Doc& d) {   // s336
             j.begin("Table", {"story.1"});
             const int p = insert_table(j, d, "story.1", {1, 10}, make_table(2, 2, 200));
             edit_cell(j, d, "story.1", p, 0, 0, {0, 0}, {0, 0}, "Dover Sole");
             set_cell_char_style(j, d, "story.1", p, 0, 0, {0, 0}, {0, 5}, "style.5");
             j.commit();
         }},
        {"set_cell_link", [](DocJournal& j, Doc& d) {   // s340
             j.begin("Table", {"story.1"});
             const int p = insert_table(j, d, "story.1", {1, 10}, make_table(2, 2, 200));
             edit_cell(j, d, "story.1", p, 0, 0, {0, 0}, {0, 0}, "the site");
             set_cell_link(j, d, "story.1", p, 0, 0, {0, 4}, {0, 8}, "example.com");
             j.commit();
         }},
        {"add_table_style", [](DocJournal& j, Doc& d) { add_table_style(j, d, "Grid"); }},   // s342
        {"add_cell_style", [](DocJournal& j, Doc& d) { add_cell_style(j, d, "Head"); }},
        {"cell_border", [](DocJournal& j, Doc& d) {   // s334
             j.begin("Table", {"story.1"});
             const int p = insert_table(j, d, "story.1", {1, 10}, make_table(2, 2, 200));
             CellBorder b;
             b.w = 2;
             edit_table(j, d, "story.1", p, "Cell border", [&](Table& t) { table_set_border(t, 0, 0, 15, b); });
             j.commit();
         }},
        {"link_to_paragraph", [](DocJournal& j, Doc& d) { link_to_paragraph(j, d, "story.2", {0, 0}, {0, 4}, "story.1", 4); }},   // s311
        {"replace_word", [](DocJournal& j, Doc& d) { replace_word(j, d, "story.1", 1, 4, 10, "harbor", "harbour"); }},
        {"change_all_words", [](DocJournal& j, Doc& d) { change_all_words(j, d, "the", "thee"); }},
        {"add_layer", [](DocJournal& j, Doc& d) { add_layer(j, d, "Notes"); }},   // s305
        {"align_frames", [](DocJournal& j, Doc& d) {   // s299
            align_frames(j, d, layout_pages(d, d.pages()), {"frame.1"}, 0, AlignTo::Page);
        }},
        {"paste_frames", [](DocJournal& j, Doc& d) { paste_frames(j, d, clip_frames(d, {"frame.2"}), "page.8", 12, 12); }},   // s282
        {"override_master_item", [](DocJournal& j, Doc& d) { override_master_item(j, d, "page.7", "frame.13"); }},   // s025
        {"remove_overrides", [](DocJournal& j, Doc& d) { remove_overrides(j, d, {"frame.15"}); }},
        {"override_all", [](DocJournal& j, Doc& d) { override_all(j, d, {"page.7", "page.8"}); }},   // s072
        {"remove_all_overrides", [](DocJournal& j, Doc& d) { remove_all_overrides(j, d, d.pages()); }},
        {"set_para_local", [](DocJournal& j, Doc& d) {   // s093
             set_para_local(j, d, "story.1", {1, 0}, {2, 0}, "Align", [](ParaLocal& o) { o.align = Align::Center; });
         }},
        {"clear_para_local", [](DocJournal& j, Doc& d) {   // s093: the sample's centred dedication
             clear_para_local(j, d, "story.3", {0, 0}, {0, 0}, {"align"});
         }},
        {"reset_style_fields", [](DocJournal& j, Doc& d) { reset_style_fields(j, d, {"style.10"}, {"first_indent"}); }},   // s092
        {"set_list_entry_style", [](DocJournal& j, Doc& d) { set_list_entry_style(j, d, "list.1", 1, "style.3"); }},   // s090
        {"set_list_numbers", [](DocJournal& j, Doc& d) { set_list_numbers(j, d, "list.1", false); }},                 // s090
        {"set_list_styles", [](DocJournal& j, Doc& d) { set_list_styles(j, d, "list.1", {"style.2", "style.3"}); }},   // s088
        {"build_list", [](DocJournal& j, Doc& d) {   // s087
             build_list(j, d, "list.1", {{"Chapter One", "1"}, {"Chapter Two", "3"}});
         }},
        {"set_export", [](DocJournal& j, Doc& d) {   // s032
             auto e = d.settings().exp;
             e.marks = true;
             e.standard = 2;
             set_export(j, d, e);
         }},
        {"thread_frames", [](DocJournal& j, Doc& d) { thread_frames(j, d, "frame.3", "frame.7"); }},   // merges a story
        {"unthread_after", [](DocJournal& j, Doc& d) { unthread_after(j, d, "frame.1"); }},
        {"drag_guide", [](DocJournal& j, Doc& d) {
             guide_begin(j, d, "guide.1");
             guide_set(j, d, "guide.1", 60);
             guide_set(j, d, "guide.1", 72);
             frames_end(j);
         }},
        {"drag_guide_off", [](DocJournal& j, Doc& d) {   // dragged off its page: removed, one step
             guide_begin(j, d, "guide.1");
             guide_set(j, d, "guide.1", -40);
             guide_remove_in_gesture(j, d, "guide.1");
             frames_end(j);
         }},
        {"remove_guide", [](DocJournal& j, Doc& d) { remove_guide(j, d, "guide.2"); }},
        // s010: text. Typing, Enter (a split), a paste across paragraphs, a cut.
        {"type_text", [](DocJournal& j, Doc& d) { edit_text(j, d, "story.1", {1, 3}, {1, 3}, "abc"); }},
        {"enter", [](DocJournal& j, Doc& d) { edit_text(j, d, "story.1", {1, 5}, {1, 5}, "\n"); }},
        {"paste_lines", [](DocJournal& j, Doc& d) { edit_text(j, d, "story.1", {0, 2}, {2, 4}, "one\ntwo\nthree", "Paste"); }},
        {"cut", [](DocJournal& j, Doc& d) { edit_text(j, d, "story.1", {1, 0}, {3, 0}, "", "Cut"); }},
        {"insert_note", [](DocJournal& j, Doc& d) { insert_note(j, d, "story.1", {1, 4}, "A note."); }},   // s109
        {"set_note_text", [](DocJournal& j, Doc& d) { set_note_text(j, d, "story.1", 5, 0, "The foldout opens left."); }},   // s114: the sample's note
        {"change_note_words", [](DocJournal& j, Doc& d) {   // s113
             change_note_words(j, d, "story.1", 5, 0, 4, 11, true, "map", "style.5", "Change");
         }},

        // s014: master margins / columns.
        {"edit_masters", [](DocJournal& j, Doc& d) {
             edit_masters(j, d, {"master.2", "master.3"}, "Margins", [](Master& m) { m.margins.top = 72; m.columns = 2; });
         }},
        // s012: columns.
        {"edit_frames", [](DocJournal& j, Doc& d) {
             edit_frames(j, d, {"frame.1", "frame.10"}, "Columns", [](Frame& f) { f.columns = 2; f.gutter = 18; f.widths = {2, 1}; });
         }},
        // s067: per-side insets / wrap offsets, a column's width typed.
        {"set_side_inset", [](DocJournal& j, Doc& d) { set_side(j, d, {"frame.1"}, SideOf::Inset, 3, 14); }},
        {"set_side_wrap", [](DocJournal& j, Doc& d) { set_side(j, d, {"frame.11"}, SideOf::Wrap, -1, 20); }},
        {"set_column_width", [](DocJournal& j, Doc& d) { set_column_width(j, d, {"frame.10"}, 0, 150); }},
        // s011: styles.
        {"set_para_style", [](DocJournal& j, Doc& d) { set_para_style(j, d, "story.1", {1, 0}, {3, 2}, "style.3"); }},
        {"set_char_style", [](DocJournal& j, Doc& d) { set_char_style(j, d, "story.1", {1, 4}, {2, 6}, "style.5"); }},
        {"clear_char_style", [](DocJournal& j, Doc& d) { set_char_style(j, d, "story.4", {0, 5}, {0, 12}, ""); }},
        {"set_local", [](DocJournal& j, Doc& d) {   // s030: bold words, directly
             set_local(j, d, "story.1", {1, 4}, {1, 10}, "Bold", [](Local& l) { l.bold = 1; });
         }},
        {"change_hits", [](DocJournal& j, Doc& d) {   // s022: Change All
             change_hits(j, d, find_all(d, {"the"}), {true, "THE"}, "Change All");
         }},
        {"edit_styles", [](DocJournal& j, Doc& d) {
             edit_styles(j, d, {"style.1", "style.4"}, "Size", [](Style& s) { s.size = 12; s.leading = 15; });
         }},
        {"duplicate_style", [](DocJournal& j, Doc& d) { duplicate_style(j, d, "style.1"); }},
        // s058: swatches.
        {"add_swatch", [](DocJournal& j, Doc& d) { add_swatch(j, d, Swatch{"Teal", 0, ColorModel::CMYK, {80, 0, 30, 10}}); }},
        {"edit_swatch", [](DocJournal& j, Doc& d) {
             auto s = *d.as<Swatch>("swatch.4");
             s.v = {20, 120, 200, 0};
             edit_swatch(j, d, "swatch.4", s);
         }},
        {"add_library_swatches", [](DocJournal& j, Doc& d) {   // s171
            doc::add_library_swatches(j, d, {Swatch{"Lib Red", 0, ColorModel::RGB, {200, 30, 30, 0}, "", 0xC81E1E},
                                             Swatch{"Lib Ink", 0, ColorModel::Spot, {0, 80, 90, 0}, "Lib Ink", 0xFF331A}}, "Test Library");
        }},
        {"duplicate_swatch", [](DocJournal& j, Doc& d) { duplicate_swatch(j, d, "swatch.3"); }},
        {"delete_unused_swatch", [](DocJournal& j, Doc& d) { delete_swatch(j, d, "swatch.4"); }},
        {"delete_unused_swatches", [](DocJournal& j, Doc& d) { delete_unused_swatches(j, d); }},   // s179
        {"delete_unused_style", [](DocJournal& j, Doc& d) { delete_styles(j, d, {"style.6", "style.1"}); }},  // Body is used: stays
        // s037: Based on / Next style.
        {"set_style_base", [](DocJournal& j, Doc& d) { set_style_base(j, d, "style.6", "style.1"); }},
        {"reset_to_base", [](DocJournal& j, Doc& d) { reset_to_base(j, d, {"style.10"}); }},
        {"next_style", [](DocJournal& j, Doc& d) {
             edit_styles(j, d, {"style.1"}, "Next style", [](Style& s) { s.next = "style.3"; });
         }},
        {"list_restart", [](DocJournal& j, Doc& d) { set_list_restart(j, d, "story.4", {1, 0}, {1, 0}, 5); }},   // s047
        {"column_break", [](DocJournal& j, Doc& d) { insert_break(j, d, "story.1", {1, 20}, ParaStart::NextColumn); }},   // s055
        {"enter_next_style", [](DocJournal& j, Doc& d) {   // Enter at the end of "Chapter One"
             edit_text(j, d, "story.1", {0, 11}, {0, 11}, "\n");
         }},
        // s009: images. The files are made up -- the core never opens them.
        {"place_image", [](DocJournal& j, Doc& d) {   // replaces harbor.psd, which goes
             place_image(j, d, "frame.4", {"/pics/cove.png", "cove.png", 2400, 1600, false, "RGB", 7});
         }},
        {"place_image_new", [](DocJournal& j, Doc& d) {
             place_image_new(j, d, "page.8", {54, 54, 288, 192}, {"/pics/cove.png", "cove.png", 2400, 1600, false, "RGB", 7});
         }},
        {"place_same_file", [](DocJournal& j, Doc& d) {   // into a frame showing a shared asset
             place_image(j, d, "frame.8", {"/pics/cove.png", "cove.png", 2400, 1600, false, "RGB", 7});
         }},
        {"wrap_shape", [](DocJournal& j, Doc& d) {   // s173: a traced outline, then the wrap
             set_wrap_shape(j, d, {"frame.4"}, {{d.as<Frame>("frame.4")->asset, {1.5f, 0.2f, 0.8f, 0.f, 1.f}}});
         }},
        {"relink_asset", [](DocJournal& j, Doc& d) {
             relink_assets(j, d, {{"asset.2", {"/pics/harbor.png", "harbor.png", 3000, 2000, false, "RGB", 9}}});
         }},
        {"embed_assets", [](DocJournal& j, Doc& d) { embed_assets(j, d, {{"asset.2", "assets/harbor.psd"}}); }},
        {"unembed_assets", [](DocJournal& j, Doc& d) { unembed_assets(j, d, {"asset.1", "asset.3"}); }},
        {"set_fit", [](DocJournal& j, Doc& d) { set_fit(j, d, {"frame.4", "frame.5", "frame.1"}, ImageFit::Fit); }},
        {"set_picture_scale", [](DocJournal& j, Doc& d) { set_picture_scale(j, d, {"frame.4"}, 50); }},   // s035
        {"delete_last_frames", [](DocJournal& j, Doc& d) {   // the story and the image go too
             delete_frames(j, d, {"frame.4", "frame.6"});
         }},
        {"drag_frames", [](DocJournal& j, Doc& d) {   // press .. drag .. release
             frames_begin(j, d, {"frame.5", "frame.6"}, "Resize 2 frames");
             frames_set(j, d, "frame.5", {20, 40, 900, 400});
             frames_set(j, d, "frame.6", {20, 450, 400, 50});
             frames_set(j, d, "frame.5", {24, 44, 880, 390});
             frames_end(j);
         }},
        // s228 / s231: turning frames
        {"rotate_frames", [](DocJournal& j, Doc& d) { rotate_frames(j, d, {"frame.4", "frame.5"}, 90, 200, 300); }},
        {"flip_frames", [](DocJournal& j, Doc& d) { flip_frames(j, d, {"frame.4"}, true, 200, 300); }},
        {"set_turn", [](DocJournal& j, Doc& d) { set_turn(j, d, {"frame.1", "frame.4"}, 12.5, 8, 0, "Rotation"); }},
        {"set_author", [](DocJournal& j, Doc& d) { set_author(j, d, "Scott"); }},   // s239
        {"set_reflow", [](DocJournal& j, Doc& d) { set_reflow(j, d, !d.settings().reflow); }},   // s255
        {"set_reflow_mode", [](DocJournal& j, Doc& d) { set_reflow_mode(j, d, 2); }},
        {"set_fit_limit", [](DocJournal& j, Doc& d) { set_fit_limit(j, d, 20); }},   // s358
        {"set_fit_live", [](DocJournal& j, Doc& d) { set_fit_live(j, d, !d.settings().fit_live); }},   // s362
        {"replace_style", [](DocJournal& j, Doc& d) {   // s360: the first paragraph style used, to another, and gone
            Doc::Id from, to;
            for (const auto& id : d.ids_of<Style>())
                if (d.as<Style>(id)->kind == StyleKind::Paragraph) {
                    if (from.empty() && style_uses(d, id) > 0) from = id;
                    else if (to.empty() && id != from) to = id;
                }
            replace_style(j, d, from, to, true);
        }},
        {"settle_fits", [](DocJournal& j, Doc& d) {   // s359: a fit put in (as Fit does), then accepted
            j.run("Fit", {"story.1"}, [&] {   // (one step: a run inside a run just writes)
                Story s = *d.as<Story>("story.1");
                s.paras[0].fit = -4;
                s.paras[0].fit_state = FitState::Fitted;
                d.put("story.1", s);
                settle_fits(j, d, "story.1", {}, true);
            });
        }},   // s256
        {"set_running", [](DocJournal& j, Doc& d) { set_running(j, d, 0, d.ids_of<Style>().front()); }},   // s240
        {"scale_frames", [](DocJournal& j, Doc& d) { scale_frames(j, d, {"frame.4", "frame.5"}, 1.5, 0.75, 100, 100); }},   // s232
        {"set_scale", [](DocJournal& j, Doc& d) { set_scale(j, d, {"frame.1"}, 1.25, 1.25, 8); }},
        {"rotate_drag", [](DocJournal& j, Doc& d) {   // press .. turn .. release
             const Frame f0 = *d.as<Frame>("frame.4");
             frames_begin(j, d, {"frame.4"}, "Rotate");
             for (double a : {5.0, 20.0, 33.0})
                 edit_frames(j, d, {"frame.4"}, "Rotate", [&](Frame& g) { g = rotated(f0, a, 100, 100); });
             frames_end(j);
         }},
    };
    return table;
}

}  // namespace doc
}  // namespace composix::core

namespace composix::core {

std::vector<std::vector<Doc::Id>> spreads(const Doc& d) {
    std::vector<std::vector<Doc::Id>> out;
    const auto pages = d.pages();
    for (std::size_t i = 0; i < pages.size(); ++i) {
        if (d.side_of(pages[i]) == Side::Left && i + 1 < pages.size() &&   // s147: facing is per master now
            d.side_of(pages[i + 1]) == Side::Right) {
            out.push_back({pages[i], pages[i + 1]});
            ++i;
        } else {
            out.push_back({pages[i]});
        }
    }
    return out;
}

std::vector<Doc::Id> spread_of(const Doc& d, const Doc::Id& page) {
    for (const auto& s : spreads(d))
        if (std::find(s.begin(), s.end(), page) != s.end()) return s;
    return {page};
}

std::vector<Placed> layout_pages(const Doc& d, const std::vector<Doc::Id>& ids, double gap) {
    std::vector<Placed> out;
    double x = 0;
    // s027: a left page and the right page of its spread meet at the spine.
    const auto spine = [&](std::size_t i) {
        if (i + 1 >= ids.size() || !d.as<Page>(ids[i]) || !d.as<Page>(ids[i + 1])) return false;
        const auto sp = spread_of(d, ids[i]);
        return sp.size() == 2 && sp[0] == ids[i] && sp[1] == ids[i + 1];
    };
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto& id = ids[i];
        double w = 0, h = 0;
        bool master = false;
        if (const auto* p = d.as<Page>(id))        { w = p->w; h = p->h; }
        else if (const auto* m = d.as<Master>(id)) {
            w = m->w; h = m->h; master = true;
            if (m->facing && m->folds.empty()) {   // s150 (Scott): its spread, left then right
                out.push_back({id, {x, 0, w, h}, true, Side::Left});
                out.push_back({id, {x + w, 0, w, h}, true, Side::Right});
                x += 2 * w + gap;
                continue;
            }
        }
        else continue;
        out.push_back({id, {x, 0, w, h}, master});
        x += w + (spine(i) ? 0 : gap);
    }
    return out;
}

std::vector<Doc::Id> pages_in_range(const Doc& d, const std::string& text, std::string* err) {
    const auto pages = d.pages();
    const auto trim = [](std::string t) {
        const auto a = t.find_first_not_of(" \t");
        if (a == std::string::npos) return std::string{};
        return t.substr(a, t.find_last_not_of(" \t") - a + 1);
    };
    std::string all = trim(text);
    std::string low = all;
    for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (all.empty() || low == "all") return pages;
    // An en dash typed or pasted reads as a hyphen.
    for (std::size_t at; (at = all.find("\u2013")) != std::string::npos;) all.replace(at, 3, "-");
    const auto index = [&](const std::string& folio) -> int {
        for (std::size_t i = 0; i < pages.size(); ++i) if (d.folio(pages[i]) == folio) return static_cast<int>(i);
        return -1;
    };
    std::vector<bool> take(pages.size(), false);
    std::size_t from = 0;
    while (from <= all.size()) {
        const auto comma = all.find(',', from);
        const std::string part = trim(all.substr(from, comma == std::string::npos ? std::string::npos : comma - from));
        from = comma == std::string::npos ? all.size() + 1 : comma + 1;
        if (part.empty()) continue;
        const auto dash = part.find('-', 1);
        const std::string a = trim(part.substr(0, dash)), b = dash == std::string::npos ? a : trim(part.substr(dash + 1));
        const int i = index(a), k = index(b);
        if (i < 0 || k < 0) {
            if (err) *err = "No page \u201c" + (i < 0 ? a : b) + "\u201d";
            return {};
        }
        if (k < i) {
            if (err) *err = "\u201c" + part + "\u201d runs backwards";
            return {};
        }
        for (int j = i; j <= k; ++j) take[static_cast<std::size_t>(j)] = true;
    }
    std::vector<Doc::Id> out;
    for (std::size_t i = 0; i < pages.size(); ++i) if (take[i]) out.push_back(pages[i]);
    if (out.empty() && err) *err = "No pages";
    return out;
}

std::vector<Doc::Id> master_chain(const Doc& d, const Doc::Id& id) {
    std::vector<Doc::Id> chain;
    Doc::Id m;
    if (const auto* p = d.as<Page>(id)) m = p->master;
    else if (const auto* ms = d.as<Master>(id)) m = ms->based_on;
    while (!m.empty() && d.as<Master>(m) &&
           std::find(chain.begin(), chain.end(), m) == chain.end()) {   // a cycle stops here
        chain.insert(chain.begin(), m);
        m = d.as<Master>(m)->based_on;
    }
    return chain;
}

double text_width(const Doc& d) {
    const auto& st = d.settings();
    const auto ms = d.ids_of<Master>();
    if (ms.empty()) return st.trim_w - 1.5 * kPt;
    const auto& m = *d.as<Master>(ms.front());
    return std::max(36.0, m.w - m.margins.inside - m.margins.outside);   // s147: the master's own width
}

double bleed_of(const Doc& d, const Doc::Id& owner) {   // s147
    if (const auto* m = d.as<Master>(owner)) return m->bleed;
    if (const auto* p = d.as<Page>(owner))
        if (const auto* m = d.as<Master>(p->master)) return m->bleed;
    return d.settings().bleed;
}

bool any_facing(const Doc& d) {   // s147
    for (const auto& id : d.ids_of<Master>()) if (d.as<Master>(id)->facing) return true;
    return d.ids_of<Master>().empty() && d.settings().facing;
}

std::string tabs_text(const std::vector<TabStop>& tabs) {
    if (tabs.empty()) return "None";
    if (tabs.size() > 1) return std::to_string(tabs.size()) + " stops";
    static const char* kind[] = {"Left", "Centre", "Right", "Decimal"};
    const auto& t = tabs.front();
    std::string s = std::string(kind[static_cast<int>(t.align)]) + " " + inches(t.pos) + " in";
    if (t.leader == ".") s += ", dots";
    else if (!t.leader.empty()) s += ", " + t.leader;
    return s;
}

std::vector<std::pair<std::string, std::string>> tab_presets(const Doc& d) {
    const std::string w = inches(text_width(d)) + " in";
    return {{"none", "None"},
            {"right.", "Right at " + w + ", dots (contents)"},
            {"right", "Right at " + w},
            {"center", "Centre at " + inches(text_width(d) / 2) + " in"},
            {"every", "Left, every \u00bd in"}};
}

std::vector<TabStop> tab_preset(const Doc& d, const std::string& id) {
    const double w = text_width(d);
    if (id == "right.") return {{w, TabAlign::Right, "."}};
    if (id == "right") return {{w, TabAlign::Right, ""}};
    if (id == "center") return {{w / 2, TabAlign::Center, ""}};
    if (id == "every") {
        std::vector<TabStop> v;
        for (double x = 36; x < w - 1; x += 36) v.push_back({x, TabAlign::Left, ""});
        return v;
    }
    return {};
}

std::string running_style(const Doc& d, int slot) {   // s240
    const auto& set = slot == 0 ? d.settings().run_head : d.settings().run_sub;
    if (!set.empty() && d.as<Style>(set)) return set;
    const auto named = [&](const char* n) -> std::string {
        for (const auto& id : d.ids_of<Style>())
            if (const auto* s = d.as<Style>(id); s->kind == StyleKind::Paragraph && s->name == n) return id;
        return {};
    };
    if (slot == 0) return named("Heading 1");
    auto s = named("Subtitle");
    return s.empty() ? named("Heading 2") : s;
}

int marker_at(const std::string& t, std::size_t i) {
    if (i + 3 > t.size()) return -1;
    if (static_cast<unsigned char>(t[i]) != 0xEE || static_cast<unsigned char>(t[i + 1]) != 0x80) return -1;
    const int k = static_cast<unsigned char>(t[i + 2]) - 0x80;
    return (k >= 0 && k <= 3) || (k >= 5 && k <= 11) ? k : -1;   // s128: 5 a reference, 6 an anchor; s134: 7 an index entry; s239: 8 title, 9 author; s240: 10 chapter, 11 subtitle
}

const char* marker_sign(int k) {   // s128 (the signs were s023's, in two places)
    switch (k) {
    case 0: return "\xEF\xBC\x83";   // ＃
    case 1: return "\xE2\xB8\xB9";   // ⸹
    case 2: return "\xE3\x80\x8B";   // 》
    case 3: return "\xE3\x80\x8A";   // 《
    case 5: return "\xE2\x86\x92";   // → a cross-reference
    case 6: return "\xE2\x81\xA0";   // word joiner: an anchor, unseen
    case 7: return "\xE2\x81\xA0";   // s134: and an index entry
    case 8: return "\xE2\x93\x89";   // s239: (T) circled -- the title
    case 9: return "\xE2\x92\xB6";   // (A) circled -- the author
    case 10: return "\xE2\x92\xB8";  // s240: (C) circled -- the chapter's name
    case 11: return "\xE2\x93\x88";  // (S) circled -- its subtitle
    default: return "\xEF\xBF\xBD";
    }
}

int marks_in(const std::string& t, const char* mark, std::size_t from, std::size_t to) {   // s128
    to = std::min(to, t.size());
    int n = 0;
    for (std::size_t i = t.find(mark, from); i != std::string::npos && i + 3 <= to; i = t.find(mark, i + 3)) ++n;
    return n;
}

void fit_marks(Para& p) {   // s128
    p.refs.resize(static_cast<std::size_t>(marks_in(p.text, kMarkRef)));
    p.anchors.resize(static_cast<std::size_t>(marks_in(p.text, kMarkAnchor)));
    p.index.resize(static_cast<std::size_t>(marks_in(p.text, kMarkIndex)));   // s134
    p.tables.resize(static_cast<std::size_t>(marks_in(p.text, kMarkTable)));   // s314
}

bool note_at(const std::string& t, std::size_t i) {   // s109
    return i + 3 <= t.size() && static_cast<unsigned char>(t[i]) == 0xEE && static_cast<unsigned char>(t[i + 1]) == 0x80 &&
           static_cast<unsigned char>(t[i + 2]) == 0x84;
}

int notes_in(const std::string& t, std::size_t from, std::size_t to) {
    to = std::min(to, t.size());
    int n = 0;
    for (std::size_t i = t.find(kMarkNote, from); i != std::string::npos && i + 3 <= to; i = t.find(kMarkNote, i + 3)) ++n;
    return n;
}

int note_number(const Story& s, int p, int k) {
    int n = 0;
    for (int i = 0; i < p && i < static_cast<int>(s.paras.size()); ++i) n += static_cast<int>(s.paras[static_cast<std::size_t>(i)].notes.size());
    return n + k + 1;
}

int note_number(const Doc& d, const Story& s, int p, int k) {   // s124
    if (d.settings().note_restart != NoteRestart::Chapter) return note_number(s, p, k);
    int from = 0;   // the chapter's first paragraph: the last at or before p that starts a page
    for (int i = std::min(p, static_cast<int>(s.paras.size()) - 1); i > 0; --i) {
        const auto sa = doc::start_of(d, s.paras[static_cast<std::size_t>(i)]);
        if (page_start(sa)) { from = i; break; }
    }
    int n = 0;
    for (int i = from; i < p && i < static_cast<int>(s.paras.size()); ++i) n += static_cast<int>(s.paras[static_cast<std::size_t>(i)].notes.size());
    return n + k + 1;
}

void fit_notes(Para& p) {
    const auto n = static_cast<std::size_t>(notes_in(p.text));
    if (p.notes.size() != n) p.notes.resize(n);
}

bool has_markers(const Story& s) {
    for (const auto& p : s.paras)
        if (p.text.find("\xEE\x80") != std::string::npos)
            for (std::size_t i = 0; i < p.text.size(); ++i)
                if (marker_at(p.text, i) >= 0) return true;
    return false;
}

std::uint32_t tint_rgb(std::uint32_t rgb, double t) {
    t = std::clamp(t, 0.0, 1.0);
    std::uint32_t out = 0;
    for (int sh : {16, 8, 0}) {
        const double c = (rgb >> sh) & 0xff;
        out |= static_cast<std::uint32_t>(std::lround(255 - t * (255 - c))) << sh;
    }
    return out;
}

const std::vector<int>& tint_steps() {
    static const std::vector<int> v{100, 90, 80, 70, 60, 50, 40, 30, 25, 20, 15, 10, 5};
    return v;
}

std::string tint_text(double t) { return std::to_string(static_cast<int>(std::lround(t * 100))) + "%"; }

namespace {
// s230: polygons (owner coordinates) scanned into bands `step` tall, each
// the span they cover, grown by `grow`; relative to (ox, oy).
std::vector<Band> scan_polys(const std::vector<std::vector<doc::XY>>& polys, bool closed, double grow, double step, double ox, double oy) {
    std::vector<Band> out;
    double top = 1e300, bot = -1e300;
    for (const auto& p : polys) for (const auto& q : p) { top = std::min(top, q.y); bot = std::max(bot, q.y); }
    if (bot < top || step <= 0) return out;
    for (double y0 = top - grow; y0 < bot + grow; y0 += step) {
        const double y1 = std::min(y0 + step, bot + grow);
        double lo = 1e300, hi = -1e300;
        for (const auto& poly : polys) {
            const std::size_t n = poly.size();
            const std::size_t segs = closed ? n : n - 1;
            for (std::size_t i = 0; i < segs && n >= 2; ++i) {
                const auto a = poly[i], b = poly[(i + 1) % n];
                const double ya = std::min(a.y, b.y) - grow, yb = std::max(a.y, b.y) + grow;
                if (yb < y0 || ya > y1) continue;
                for (const double y : {std::max(y0, std::min(a.y, b.y)), std::min(y1, std::max(a.y, b.y))}) {
                    double xa, xb;
                    if (std::abs(b.y - a.y) < 1e-12) { xa = std::min(a.x, b.x); xb = std::max(a.x, b.x); }
                    else { const double t = std::clamp((y - a.y) / (b.y - a.y), 0.0, 1.0); xa = xb = a.x + (b.x - a.x) * t; }
                    lo = std::min(lo, xa - grow);
                    hi = std::max(hi, xb + grow);
                }
            }
        }
        if (hi >= lo) out.push_back({lo - ox, y0 - oy, hi - ox, y1 - oy});
    }
    return out;
}

// s230: what a wrapping frame keeps text off, as polygons on its owner
// (before its turn): its outline, its picture's traced outline (each band a
// box), or its box. `closed`: an open path's outline isn't.
std::vector<std::vector<doc::XY>> wrap_polys(const Doc& d, const Frame& f, bool& closed, double& grow) {
    closed = true;
    grow = 0;
    std::vector<std::vector<doc::XY>> out;
    if (f.wrap == Wrap::Shape) {
        if (doc::has_outline(f)) {
            closed = !(f.shape == ShapeKind::Path && f.open);
            grow = d.as<Swatch>(f.stroke) && f.stroke_w > 0 ? f.stroke_w / 2 : 0;
            return doc::outline_polys(f, 0.25);
        }
        if (const auto* a = d.as<Asset>(f.asset); a && !frame_shape(f, *a).empty()) {
            for (const auto& b : shape_bands(f, *a))
                out.push_back({{f.x + b.x0, f.y + b.y0}, {f.x + b.x1, f.y + b.y0}, {f.x + b.x1, f.y + b.y1}, {f.x + b.x0, f.y + b.y1}});
            if (!out.empty()) return out;
        }
    }
    out.push_back({{f.x, f.y}, {f.x + f.w, f.y}, {f.x + f.w, f.y + f.h}, {f.x, f.y + f.h}});
    return out;
}
}  // namespace

std::vector<WrapRect> wrap_rects(const Doc& d, const Doc::Id& id) {
    std::vector<WrapRect> out;
    const auto* t = d.as<Frame>(id);
    if (t && t->on_path) return out;   // s216: text along a path -- nothing pushes it, its own outline doesn't hold it
    // s209: a text frame with a shape -- its lines kept inside it: what lies
    // outside the outline, band by band, is wrapped like any other frame.
    if (t && doc::has_outline(*t) && !(t->shape == ShapeKind::Path && t->open)) {
        Frame own = *t;
        own.stroke.clear();   // the words sit inside the outline itself
        const auto bands = outline_bands(own, d, 2);
        double y = 0;
        for (auto b : bands) {
            if (b.x1 - b.x0 < 24) continue;   // too narrow for words: a gap, as above and below the shape
            if (b.y0 > y + 0.01) out.push_back({-1, y, t->w + 1, b.y0, true});   // above the shape (a gap)
            if (b.x0 > 0.01) out.push_back({-1, b.y0, b.x0, b.y1, false});
            if (b.x1 < t->w - 0.01) out.push_back({b.x1, b.y0, t->w + 1, b.y1, false});
            y = std::max(y, b.y1);
        }
        if (y < t->h - 0.01) out.push_back({-1, y, t->w + 1, t->h + 1, true});
    }
    if (!t || t->ignore_wrap) return out;   // s069
    auto owners = master_chain(d, t->owner);
    owners.push_back(t->owner);
    // s069: the stacking order, bottom up -- the most basic master's frames
    // first, the text frame's own owner's last, each by z.
    const bool beneath = d.settings().wrap_beneath;
    bool above = false;   // walking up: past the text frame yet?
    for (const auto& o : owners)
        for (const auto& fid : d.frames_on(o)) {
            if (fid == id) { above = true; continue; }
            const auto* f = d.as<Frame>(fid);
            if (!f || f->wrap == Wrap::None) continue;
            if (beneath && !above) continue;   // below the text: it doesn't push
            if (o != t->owner && !master_item_on(d, fid, t->owner)) continue;   // s025: not shown on this page
            const double fx = f->x + (o != t->owner ? across_dx(d, *f, d.side_of(t->owner)) : 0.0);   // s155
            // s230: either turned -- the frame's outline through its turn (and back
            // through the text frame's, into its box), scanned into bands.
            if (turned(*f) || turned(*t)) {
                bool closed = true;
                double grow = 0;
                auto polys = wrap_polys(d, *f, closed, grow);
                const Xf fxf = frame_xf(*f), tin = frame_xf(*t).inverse();
                for (auto& poly : polys)
                    for (auto& q : poly) {
                        double x = q.x, y = q.y;
                        fxf.apply(x, y, x, y);
                        x += fx - f->x;
                        tin.apply(x, y, x, y);
                        q = {x, y};
                    }
                // a box that comes out level (only scaled / moved): its exact rect, not bands
                if (f->wrap != Wrap::Shape && polys.size() == 1 && polys[0].size() == 4) {
                    const auto& q = polys[0];
                    const bool level = (std::abs(q[0].y - q[1].y) < 1e-6 && std::abs(q[1].x - q[2].x) < 1e-6 && std::abs(q[2].y - q[3].y) < 1e-6 &&
                                        std::abs(q[3].x - q[0].x) < 1e-6) ||
                                       (std::abs(q[0].x - q[1].x) < 1e-6 && std::abs(q[1].y - q[2].y) < 1e-6 && std::abs(q[2].x - q[3].x) < 1e-6 &&
                                        std::abs(q[3].y - q[0].y) < 1e-6);
                    if (level) {
                        double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
                        for (const auto& p : q) { x0 = std::min(x0, p.x); y0 = std::min(y0, p.y); x1 = std::max(x1, p.x); y1 = std::max(y1, p.y); }
                        WrapRect r{x0 - t->x - f->wrap_off.left, y0 - t->y - f->wrap_off.top, x1 - t->x + f->wrap_off.right, y1 - t->y + f->wrap_off.bottom,
                                   f->wrap == Wrap::Jump};
                        if (!(r.x1 <= 0 || r.y1 <= 0 || r.x0 >= t->w || r.y0 >= t->h)) out.push_back(r);
                        continue;
                    }
                }
                const auto bands = scan_polys(polys, closed, grow, 3, t->x, t->y);
                if (f->wrap == Wrap::Jump && !bands.empty()) {   // jump: the whole reach, lines above and below only
                    double y0 = 1e300, y1 = -1e300;
                    for (const auto& b : bands) { y0 = std::min(y0, b.y0); y1 = std::max(y1, b.y1); }
                    WrapRect r{-1, y0 - f->wrap_off.top, t->w + 1, y1 + f->wrap_off.bottom, true};
                    if (!(r.y1 <= 0 || r.y0 >= t->h)) out.push_back(r);
                    continue;
                }
                for (const auto& b : bands) {
                    WrapRect r{b.x0 - f->wrap_off.left, b.y0 - f->wrap_off.top, b.x1 + f->wrap_off.right, b.y1 + f->wrap_off.bottom, false};
                    if (r.x1 <= 0 || r.y1 <= 0 || r.x0 >= t->w || r.y0 >= t->h) continue;
                    out.push_back(r);
                }
                continue;
            }
            // s173: Shape -- the picture's traced outline, band by band, grown by the offsets.
            if (f->wrap == Wrap::Shape)
                if (const auto* a = d.as<Asset>(f->asset); (a && !frame_shape(*f, *a).empty()) || doc::has_outline(*f)) {   // s227: its chosen path's
                    const auto bands = doc::has_outline(*f) ? outline_bands(*f, d) : shape_bands(*f, *a);   // s200: a shape's own outline (s209: a shaped picture's too)
                    if (!bands.empty()) {
                        for (const auto& b : bands) {
                            WrapRect r{fx + b.x0 - f->wrap_off.left - t->x, f->y + b.y0 - f->wrap_off.top - t->y,
                                       fx + b.x1 + f->wrap_off.right - t->x, f->y + b.y1 + f->wrap_off.bottom - t->y, false};
                            if (r.x1 <= 0 || r.y1 <= 0 || r.x0 >= t->w || r.y0 >= t->h) continue;
                            out.push_back(r);
                        }
                        continue;
                    }
                }
            WrapRect r{fx - f->wrap_off.left - t->x, f->y - f->wrap_off.top - t->y,
                       fx + f->w + f->wrap_off.right - t->x, f->y + f->h + f->wrap_off.bottom - t->y,
                       f->wrap == Wrap::Jump};
            // Only what overlaps the text frame matters.
            if (r.x1 <= 0 || r.y1 <= 0 || r.x0 >= t->w || r.y0 >= t->h) continue;
            out.push_back(r);
        }
    return out;
}

std::vector<float> trace_shape(const std::uint32_t* px, int w, int h, int stride, int bands) {
    std::vector<float> out;
    if (!px || w <= 0 || h <= 0 || stride < w) return out;
    const auto at = [&](int x, int y) { return px[static_cast<std::size_t>(y) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(x)]; };
    const auto ch = [](std::uint32_t c, int k) { return static_cast<int>((c >> (8 * k)) & 0xff); };
    bool clear = false;
    for (int y = 0; y < h && !clear; ++y)
        for (int x = 0; x < w; ++x)
            if (ch(at(x, y), 3) < 255) { clear = true; break; }
    // No see-through pixels: the corners' colour is the background, if they share one.
    constexpr int kTol = 24;
    const std::uint32_t corners[4] = {at(0, 0), at(w - 1, 0), at(0, h - 1), at(w - 1, h - 1)};
    const auto near = [&](std::uint32_t a, std::uint32_t b) {
        for (int k = 0; k < 3; ++k) if (std::abs(ch(a, k) - ch(b, k)) > kTol) return false;
        return true;
    };
    const std::uint32_t bg = corners[0];
    if (!clear)
        for (auto c : corners)
            if (!near(c, bg)) return out;   // a photo to its edges: nothing to trace
    const auto solid = [&](std::uint32_t c) { return clear ? ch(c, 3) >= 128 : !near(c, bg); };
    const int n = std::clamp(bands, 1, h);
    out.push_back(static_cast<float>(static_cast<double>(w) / h));
    bool any = false;
    for (int b = 0; b < n; ++b) {
        const int y0 = b * h / n, y1 = std::max(y0 + 1, (b + 1) * h / n);
        int lo = w, hi = -1;
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < lo; ++x) if (solid(at(x, y))) { lo = x; break; }
            for (int x = w - 1; x > hi; --x) if (solid(at(x, y))) { hi = x; break; }
        }
        if (hi < lo) { out.push_back(1.f); out.push_back(0.f); continue; }
        any = true;
        out.push_back(static_cast<float>(static_cast<double>(lo) / w));
        out.push_back(static_cast<float>(static_cast<double>(hi + 1) / w));
    }
    if (!any) out.clear();   // see-through all over: nothing to wrap
    return out;
}

std::vector<Band> shape_bands(const Frame& f, const Asset& a) {
    std::vector<Band> out;
    const auto& sh = frame_shape(f, a);   // s227: the frame's choice of path
    if (sh.size() < 3 || sh[0] <= 0) return out;
    const double aspect = sh[0];
    const Rect pr = picture_rect({0, 0, f.w, f.h}, f, aspect, 1.0);
    const std::size_t n = (sh.size() - 1) / 2;
    if (pr.w <= 0 || pr.h <= 0 || n == 0) return out;
    for (std::size_t i = 0; i < n; ++i) {
        const double s0 = sh[1 + 2 * i], s1 = sh[2 + 2 * i];
        if (s1 <= s0) continue;
        Band b{pr.x + s0 * pr.w, pr.y + pr.h * static_cast<double>(i) / static_cast<double>(n),
               pr.x + s1 * pr.w, pr.y + pr.h * static_cast<double>(i + 1) / static_cast<double>(n)};
        // The frame crops the picture.
        b.x0 = std::max(b.x0, 0.0); b.y0 = std::max(b.y0, 0.0);
        b.x1 = std::min(b.x1, f.w); b.y1 = std::min(b.y1, f.h);
        if (b.x1 > b.x0 && b.y1 > b.y0) out.push_back(b);
    }
    return out;
}

std::vector<Band> outline_bands(const Frame& f, const Doc& d, double step) {   // s200
    std::vector<Band> out;
    if (!doc::has_outline(f) || step <= 0) return out;
    const double grow = d.as<Swatch>(f.stroke) && f.stroke_w > 0 ? f.stroke_w / 2 : 0;
    const auto polys = doc::outline_polys(f, 0.25);
    for (double y0 = f.y - grow; y0 < f.y + f.h + grow; y0 += step) {
        const double y1 = std::min(y0 + step, f.y + f.h + grow);
        double lo = 1e300, hi = -1e300;
        for (const auto& poly : polys) {
            const std::size_t n = poly.size();
            const bool closed = !(f.shape == ShapeKind::Path && f.open);
            const std::size_t segs = closed ? n : n - 1;
            for (std::size_t i = 0; i < segs && n >= 2; ++i) {
                const auto a = poly[i], b = poly[(i + 1) % n];
                // The part of this edge inside the band (grown by the stroke).
                const double ya = std::min(a.y, b.y) - grow, yb = std::max(a.y, b.y) + grow;
                if (yb < y0 || ya > y1) continue;
                const auto x_at = [&](double y) {
                    if (std::abs(b.y - a.y) < 1e-12) return std::array<double, 2>{std::min(a.x, b.x), std::max(a.x, b.x)};
                    const double t = std::clamp((y - a.y) / (b.y - a.y), 0.0, 1.0);
                    const double x = a.x + (b.x - a.x) * t;
                    return std::array<double, 2>{x, x};
                };
                for (const double y : {std::max(y0, std::min(a.y, b.y)), std::min(y1, std::max(a.y, b.y))}) {
                    const auto xs = x_at(y);
                    lo = std::min(lo, xs[0] - grow);
                    hi = std::max(hi, xs[1] + grow);
                }
            }
        }
        if (hi < lo) continue;
        out.push_back({lo - f.x, y0 - f.y, hi - f.x, y1 - f.y});
    }
    return out;
}

bool on_panel(const Doc& d, const Placed& p, const Doc::Id& fid) {
    const auto* f = d.as<Frame>(fid);
    if (!f || f->owner != p.id) return false;
    return p.side == Side::Any || f->side == Side::Any || f->side == p.side;   // s155: across: Any, both
}

double across_dx(const Doc& d, const Frame& f, Side side) {   // s155
    if (!f.across || side != Side::Right) return 0;
    const auto* m = d.as<Master>(f.owner);
    return m ? -m->w : 0;
}

Side side_for(const Doc& d, const Doc::Id& id, Side panel) {   // s155
    if (d.as<Page>(id)) return d.side_of(id);
    return panel;
}

const Placed* panel_at(const std::vector<Placed>& pl, double x, double y) {
    for (const auto& p : pl)
        if (p.r.contains(x, y)) return &p;
    return nullptr;
}

// s150: the first panel it shows on (the canvas puts the panel last used
// first, so an item on both sides is handled where it was picked).
// ── s228: turned frames ──────────────────────────────────────────────────────
Xf Xf::inverse() const {
    const double det = xx * yy - xy * yx;
    if (std::abs(det) < 1e-12) return {};
    Xf r;
    r.xx = yy / det; r.xy = -xy / det;
    r.yx = -yx / det; r.yy = xx / det;
    r.x0 = -(r.xx * x0 + r.xy * y0);
    r.y0 = -(r.yx * x0 + r.yy * y0);
    return r;
}

Xf Xf::then(const Xf& b) const {
    Xf r;
    r.xx = b.xx * xx + b.xy * yx; r.xy = b.xx * xy + b.xy * yy;
    r.yx = b.yx * xx + b.yy * yx; r.yy = b.yx * xy + b.yy * yy;
    r.x0 = b.xx * x0 + b.xy * y0 + b.x0;
    r.y0 = b.yx * x0 + b.yy * y0 + b.y0;
    return r;
}

bool turned(const Frame& f) { return f.rot != 0 || f.shear != 0 || f.flip || f.sx != 1 || f.sy != 1; }

Xf frame_xf(const Frame& f) {
    if (!turned(f)) return {};
    const double cx = f.x + f.w / 2, cy = f.y + f.h / 2;
    const double a = -f.rot * M_PI / 180;   // counter-clockwise on the page: y runs down
    const double c = std::cos(a), s = std::sin(a);
    const double t = std::tan(std::clamp(f.shear, -85.0, 85.0) * M_PI / 180);
    const double fl = f.flip ? -1 : 1;
    // L = R . Shear . Flip; shear: x -= t y (the top, y < 0 about the centre, slides right)
    const double kx = f.sx > 0 ? f.sx : 1, ky = f.sy > 0 ? f.sy : 1;   // s232: innermost, the scale
    const double lxx = c * fl * kx, lyx = s * fl * kx;            // R . Sh . F . S applied to (1, 0)
    const double lxy = (c * -t - s) * ky, lyy = (s * -t + c) * ky;  // ... to (0, 1)
    Xf m;
    m.xx = lxx; m.yx = lyx; m.xy = lxy; m.yy = lyy;
    m.x0 = cx - (lxx * cx + lxy * cy);
    m.y0 = cy - (lyx * cx + lyy * cy);
    return m;
}

Xf about(double px, double py, double xx, double yx, double xy, double yy) {   // s232
    Xf m;
    m.xx = xx; m.yx = yx; m.xy = xy; m.yy = yy;
    m.x0 = px - (xx * px + xy * py);
    m.y0 = py - (yx * px + yy * py);
    return m;
}

Frame transformed(const Frame& f0, const Xf& a) {   // s232
    Frame f = f0;
    const Xf m0 = frame_xf(f0);
    // the new linear part: a's, after the frame's own
    const double L00 = a.xx * m0.xx + a.xy * m0.yx, L10 = a.yx * m0.xx + a.yy * m0.yx;   // first column
    const double L01 = a.xx * m0.xy + a.xy * m0.yy, L11 = a.yx * m0.xy + a.yy * m0.yy;   // second
    // L = R(al) . U, U upper triangular [[u11, u12], [0, u22]] = [[fl sx, -t sy], [0, sy]]
    double al = std::atan2(L10, L00);
    double u11 = std::hypot(L00, L10);
    double u12 = std::cos(al) * L01 + std::sin(al) * L11;
    double u22 = -std::sin(al) * L01 + std::cos(al) * L11;
    if (u22 < 0) { al += M_PI; u11 = -u11; u12 = -u12; u22 = -u22; }   // sy stays positive: a half turn, the flip takes it
    const auto tidy = [](double v) { const double r = std::round(v * 1e9) / 1e9; return std::abs(r - 1) < 1e-8 ? 1.0 : r; };
    if (u22 < 1e-9 || std::abs(u11) < 1e-9) return f0;   // flat: no inverse -- left as it was
    f.flip = u11 < 0;
    f.sx = tidy(std::abs(u11));
    f.sy = tidy(u22);
    const double t = -u12 / u22;
    f.shear = std::clamp(std::round(std::atan(t) * 180 / M_PI * 1e9) / 1e9, -85.0, 85.0);
    if (std::abs(f.shear) < 1e-7) f.shear = 0;
    {   // (-180, 180], kept exact (norm_deg rounds for what's typed)
        double r = std::fmod(-al * 180 / M_PI, 360.0);
        if (r <= -180) r += 360;
        if (r > 180) r -= 360;
        r = std::round(r * 1e9) / 1e9;
        f.rot = std::abs(r) < 1e-7 ? 0.0 : r;
    }
    // its centre where a takes it (the box keeps its size; the turn is about its centre)
    double cx = f0.x + f0.w / 2, cy = f0.y + f0.h / 2;
    a.apply(cx, cy, cx, cy);
    f.x = cx - f.w / 2;
    f.y = cy - f.h / 2;
    return f;
}

void to_box(const Frame& f, double& x, double& y) {
    if (!turned(f)) return;
    frame_xf(f).inverse().apply(x, y, x, y);
}

void from_box(const Frame& f, double& x, double& y) {
    if (!turned(f)) return;
    frame_xf(f).apply(x, y, x, y);
}

Rect frame_bounds(const Frame& f) {
    if (!turned(f)) return frame_rect(f);
    const Xf m = frame_xf(f);
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    const auto add = [&](double x, double y) {
        double ox, oy;
        m.apply(x, y, ox, oy);
        x0 = std::min(x0, ox); y0 = std::min(y0, oy); x1 = std::max(x1, ox); y1 = std::max(y1, oy);
    };
    if (doc::has_outline(f)) {
        for (const auto& poly : doc::outline_polys(f, 0.5)) for (const auto& p : poly) add(p.x, p.y);
    }
    if (x1 < x0) { add(f.x, f.y); add(f.x + f.w, f.y); add(f.x, f.y + f.h); add(f.x + f.w, f.y + f.h); }
    return {x0, y0, x1 - x0, y1 - y0};
}

Rect turned_resize(const Frame& f0, int handle, double dx, double dy, bool shift, bool alt) {   // s229
    const Xf inv = frame_xf(f0).inverse();
    const double ldx = inv.xx * dx + inv.xy * dy, ldy = inv.yx * dx + inv.yy * dy;   // along its own axes
    const auto h = static_cast<Handle>(handle);
    const Rect b0 = frame_rect(f0);
    Rect nb = resize_rect(b0, h, ldx, ldy, shift, alt);
    // The fixed place, in the box (unturned): the opposite handle's, or the centre.
    const bool L = h == Handle::NW || h == Handle::W || h == Handle::SW, R = h == Handle::NE || h == Handle::E || h == Handle::SE;
    const bool T = h == Handle::NW || h == Handle::N || h == Handle::NE, B = h == Handle::SW || h == Handle::S || h == Handle::SE;
    const double ax = alt || !(L || R) ? b0.cx() : L ? b0.r() : b0.x;
    const double ay = alt || !(T || B) ? b0.cy() : T ? b0.b() : b0.y;
    double bx = ax, by = ay;   // on the page before
    from_box(f0, bx, by);
    Frame f1 = f0;
    f1.x = nb.x; f1.y = nb.y; f1.w = nb.w; f1.h = nb.h;
    double cx = ax, cy = ay;   // after (the same place in the new box: resize_rect keeps it)
    from_box(f1, cx, cy);
    nb.x += bx - cx;
    nb.y += by - cy;
    return nb;
}

Frame scaled_by_handle(const Frame& f0, int handle, double dx, double dy, bool shift, bool alt) {   // s233
    Frame v = f0;   // its turn without the scale: the axes it's scaled along
    v.sx = v.sy = 1;
    const Xf inv = frame_xf(v).inverse();
    const double ldx = inv.xx * dx + inv.xy * dy, ldy = inv.yx * dx + inv.yy * dy;
    const auto h = static_cast<Handle>(handle);
    const Rect b0{0, 0, f0.w * f0.sx, f0.h * f0.sy};   // the box as seen
    const Rect nb = resize_rect(b0, h, ldx, ldy, shift, alt, 0.5);
    static constexpr int opposite[] = {4, 8, 7, 6, 3, 0, 1, 2, 5};   // by Handle (None, NW, N, NE, E, SE, S, SW, W): the place held
    const int ref = alt ? 4 : opposite[std::clamp(handle, 0, 8)];
    const doc::XY before = doc::ref_point(f0, ref);
    Frame f = f0;
    f.sx = std::round(std::clamp(f0.sx * nb.w / std::max(1e-9, b0.w), 0.01, 100.0) * 1e6) / 1e6;
    f.sy = std::round(std::clamp(f0.sy * nb.h / std::max(1e-9, b0.h), 0.01, 100.0) * 1e6) / 1e6;
    const doc::XY after = doc::ref_point(f, ref);
    f.x += before.x - after.x;
    f.y += before.y - after.y;
    return f;
}

Frame skewed_by_edge(const Frame& f0, int handle, double dx, double dy) {   // s233
    const Xf m = frame_xf(f0), inv = m.inverse();
    const double ldx = inv.xx * dx + inv.xy * dy, ldy = inv.yx * dx + inv.yy * dy;   // in its box
    Xf local;   // in its box (before the turn): the edge slides, the opposite one stays
    const auto h = static_cast<Handle>(handle);
    if (h == Handle::N || h == Handle::S) {
        const double ya = h == Handle::N ? f0.y + f0.h : f0.y;   // the edge held
        const double k = ldx / (h == Handle::N ? -f0.h : f0.h);
        local.xy = k;
        local.x0 = -k * ya;
    } else if (h == Handle::E || h == Handle::W) {
        const double xa = h == Handle::W ? f0.x + f0.w : f0.x;
        const double k = ldy / (h == Handle::W ? -f0.w : f0.w);
        local.yx = k;
        local.y0 = -k * xa;
    } else {
        return f0;
    }
    return transformed(f0, inv.then(local).then(m));
}

std::array<std::array<double, 2>, 8> turned_handles(const Frame& f) {
    auto pts = handle_points(frame_rect(f));
    for (auto& p : pts) from_box(f, p[0], p[1]);
    return pts;
}

Rect frame_in_layout(const Doc& d, const std::vector<Placed>& pl, const Doc::Id& id) {
    const auto* f = d.as<Frame>(id);
    if (!f) return {};
    for (const auto& p : pl)
        if (on_panel(d, p, id)) return {p.r.x + f->x + across_dx(d, *f, p.side), p.r.y + f->y, f->w, f->h};
    return {};
}

Doc::Id hit_frame(const Doc& d, const std::vector<Placed>& pl, double x, double y, double tol) {
    const auto all = hit_frames(d, pl, x, y, tol, 1);
    return all.empty() ? Doc::Id{} : all.front();
}

std::vector<Doc::Id> hit_frames(const Doc& d, const std::vector<Placed>& pl, double x, double y, double tol, std::size_t most) {
    std::vector<Doc::Id> out;
    // Every placed page's frames, even off the page: a frame may hang onto
    // the pasteboard.
    for (const auto& p : pl) {
        const auto own = d.frames_on(p.id);
        for (auto it = own.rbegin(); it != own.rend(); ++it) {   // topmost first
            if (!on_panel(d, p, *it)) continue;
            const auto& fr = *d.as<Frame>(*it);
            if (doc::frame_held(d, fr)) continue;   // s301: a locked frame isn't picked (s305: nor one on a locked / hidden layer)
            double bx = x - p.r.x, by = y - p.r.y;   // s228: in its box, before the turn
            to_box(fr, bx, by);
            const bool in = doc::has_outline(fr) ? doc::shape_hit(fr, bx, by, tol)   // s203: a line or a path by its outline, not its box
                                                 : Rect{fr.x - tol, fr.y - tol, fr.w + 2 * tol, fr.h + 2 * tol}.contains(bx, by);
            if (in && std::find(out.begin(), out.end(), *it) == out.end()) {
                out.push_back(*it);
                if (most && out.size() >= most) return out;
            }
        }
    }
    return out;
}

bool master_item_on(const Doc& d, const Doc::Id& fid, const Doc::Id& page) {
    const auto* f = d.as<Frame>(fid);
    if (!f || !d.as<Page>(page)) return true;
    if (f->side != Side::Any && d.side_of(page) != Side::Any && f->side != d.side_of(page)) return false;
    for (const auto& own : d.frames_on(page))
        if (d.as<Frame>(own)->overrides == fid) return false;
    return true;
}

Doc::Id hit_master_item(const Doc& d, const std::vector<Placed>& pl, double x, double y, double tol, Doc::Id* page) {
    for (const auto& p : pl) {
        if (!d.as<Page>(p.id)) continue;
        auto chain = master_chain(d, p.id);
        for (auto m = chain.rbegin(); m != chain.rend(); ++m) {   // nearest master first
            const auto items = d.frames_on(*m);
            for (auto it = items.rbegin(); it != items.rend(); ++it) {
                if (!master_item_on(d, *it, p.id)) continue;
                const auto& f = *d.as<Frame>(*it);
                const Side sd = d.side_of(p.id);
                // s155: an item across the spine is this page's only on its side of it
                if (f.across && (sd == Side::Left ? x > p.r.r() : sd == Side::Right ? x < p.r.x : false)) continue;
                double bx = x - p.r.x - across_dx(d, f, sd), by = y - p.r.y;   // s228: in its box, before the turn
                to_box(f, bx, by);
                if (doc::has_outline(f) ? doc::shape_hit(f, bx, by, tol)   // s203
                                        : Rect{f.x - tol, f.y - tol, f.w + 2 * tol, f.h + 2 * tol}.contains(bx, by)) {
                    if (page) *page = p.id;
                    return *it;
                }
            }
        }
    }
    return {};
}

std::vector<MasterItemOn> master_items_in(const Doc& d, const std::vector<Placed>& pl, const Rect& r) {   // s169
    std::vector<MasterItemOn> out;
    for (const auto& p : pl) {
        if (!d.as<Page>(p.id)) continue;
        const Side sd = d.side_of(p.id);
        for (const auto& m : master_chain(d, p.id))
            for (const auto& fid : d.frames_on(m)) {
                if (!master_item_on(d, fid, p.id)) continue;
                const auto& f = *d.as<Frame>(fid);
                Rect fr{p.r.x + f.x + across_dx(d, f, sd), p.r.y + f.y, f.w, f.h};
                if (f.across && sd == Side::Left) fr.w = std::max(0.0, std::min(fr.r(), p.r.r()) - fr.x);
                if (f.across && sd == Side::Right) { const double rr = fr.r(); fr.x = std::max(fr.x, p.r.x); fr.w = std::max(0.0, rr - fr.x); }
                const bool touch = fr.x <= r.r() && fr.r() >= r.x && fr.y <= r.b() && fr.b() >= r.y;
                if (touch && fr.w > 0) out.push_back({p.id, fid});
            }
    }
    return out;
}

std::vector<Doc::Id> frames_in(const Doc& d, const std::vector<Placed>& pl, const Rect& r) {
    std::vector<Doc::Id> out;
    for (const auto& p : pl)
        for (const auto& f : d.frames_on(p.id)) {
            if (!on_panel(d, p, f) || std::find(out.begin(), out.end(), f) != out.end()) continue;
            const auto& fr = *d.as<Frame>(f);
            if (doc::frame_held(d, fr)) continue;   // s301; s305
            const Rect b = frame_bounds(fr);   // s228: where it reaches, turned
            if (Rect{p.r.x + b.x, p.r.y + b.y, b.w, b.h}.intersects(r)) out.push_back(f);   // s150: per panel
        }
    return out;
}

std::vector<Doc::Id> with_groups(const Doc& d, const std::vector<Doc::Id>& ids) {   // s300
    std::vector<Doc::Id> out = ids;
    std::set<std::string> groups;
    for (const auto& id : ids)
        if (const auto* f = d.as<Frame>(id); f && !f->group.empty()) groups.insert(f->group);
    if (groups.empty()) return out;
    for (const auto& id : d.ids_of<Frame>())
        if (const auto* f = d.as<Frame>(id); groups.count(f->group) && !doc::frame_held(d, *f) && std::find(out.begin(), out.end(), id) == out.end())
            out.push_back(id);
    return out;
}

std::pair<int, int> thread_place(const Doc& d, const Doc::Id& id) {
    const auto* f = d.as<Frame>(id);
    if (!f || f->kind != FrameKind::Text || f->story.empty()) return {0, 0};
    // The head: the frame of this story nobody points to.
    std::vector<Doc::Id> mine;
    for (const auto& o : d.ids_of<Frame>())
        if (d.as<Frame>(o)->story == f->story) mine.push_back(o);
    Doc::Id head;
    for (const auto& o : mine) {
        bool pointed = false;
        for (const auto& q : mine) pointed = pointed || d.as<Frame>(q)->next == o;
        if (!pointed) { head = o; break; }
    }
    int at = 0, n = 0;
    for (Doc::Id k = head; !k.empty() && n <= static_cast<int>(mine.size()); k = d.as<Frame>(k)->next) {
        ++n;
        if (k == id) at = n;
        if (!d.as<Frame>(k)) break;
    }
    return {at, n};
}

}  // namespace composix::core

namespace composix::core {

std::vector<Doc::Id> guides_on(const Doc& d, const Doc::Id& owner) {
    std::vector<Doc::Id> out;
    for (const auto& id : d.ids_of<Guide>())
        if (d.as<Guide>(id)->owner == owner) out.push_back(id);
    return out;
}

Doc::Id hit_guide(const Doc& d, const std::vector<Placed>& pl, double x, double y, double tol) {
    for (const auto& p : pl) {
        if (!p.r.contains(x, y)) continue;
        for (const auto& g : guides_on(d, p.id)) {
            const auto& gd = *d.as<Guide>(g);
            const double at = gd.vertical ? p.r.x + gd.pos : p.r.y + gd.pos;
            if (std::abs((gd.vertical ? x : y) - at) <= tol) return g;
        }
    }
    return {};
}

Doc::Id page_at(const std::vector<Placed>& pl, double x, double y) {
    for (const auto& p : pl)
        if (p.r.contains(x, y)) return p.id;
    return {};
}

namespace {
const Master* master_of(const Doc& d, const Doc::Id& id) {
    if (const auto* m = d.as<Master>(id)) return m;
    if (const auto* p = d.as<Page>(id)) return d.as<Master>(p->master);
    return nullptr;
}
}  // namespace

const Margins* margins_of(const Doc& d, const Doc::Id& id) {
    if (const auto* p = d.as<Page>(id); p && p->margins) return &*p->margins;   // s062
    const auto* m = master_of(d, id);
    return m ? &m->margins : nullptr;
}

Rect margin_rect(const Doc& d, const Doc::Id& id) { return margin_rect(d, id, Side::Any); }

Rect margin_rect(const Doc& d, const Doc::Id& id, Side side) {
    const auto* m = master_of(d, id);
    const auto* pg = d.as<Page>(id);
    if (!m && !(pg && pg->margins)) return {};
    double w = m ? m->w : pg->w, h = m ? m->h : pg->h;
    if (pg) { w = pg->w; h = pg->h; }
    const auto& mg = *margins_of(d, id);
    // A left-hand page: the spine is on its right.
    const bool left = d.as<Page>(id) ? d.side_of(id) == Side::Left : side == Side::Left;   // s150: a master's left panel
    const double l = left ? mg.outside : mg.inside, r = left ? mg.inside : mg.outside;
    if (w - l - r < 1 || h - mg.top - mg.bottom < 1) return {};
    return {l, mg.top, w - l - r, h - mg.top - mg.bottom};
}

BaselineGrid baseline_grid(const Doc& d, const Doc::Id& id) {
    const auto* m = master_of(d, id);
    if (!m || m->grid < 1) return {};
    // s062: from the page's own top margin; s350: or the page's top, and its start below that
    return {(m->grid_from_page ? 0.0 : margins_of(d, id)->top) + m->grid_start, m->grid};
}

const std::vector<GridColour>& grid_colours() {   // s353
    static const std::vector<GridColour> all{
        {"", "Light Blue", 0.35, 0.60, 0.95}, {"cyan", "Cyan", 0.00, 0.70, 0.85}, {"magenta", "Magenta", 0.85, 0.20, 0.70},
        {"green", "Green", 0.20, 0.65, 0.30}, {"orange", "Orange", 0.95, 0.55, 0.10}, {"red", "Red", 0.85, 0.20, 0.20},
        {"grey", "Grey", 0.55, 0.55, 0.55}};
    return all;
}

const GridColour& grid_colour(const std::string& key) {
    for (const auto& c : grid_colours()) if (c.key == key) return c;
    return grid_colours().front();
}

Doc::Id master_id_of(const Doc& d, const Doc::Id& id) {   // s353
    if (d.as<Master>(id)) return id;
    if (const auto* p = d.as<Page>(id)) return d.as<Master>(p->master) ? p->master : Doc::Id{};
    if (const auto* f = d.as<Frame>(id)) return f->owner == id ? Doc::Id{} : master_id_of(d, f->owner);
    return {};
}

double body_leading(const Doc& d, const Doc::Id& story) {   // s353
    const auto* st = d.as<Story>(story);
    if (!st) return 0;
    std::map<std::string, std::size_t> bytes;
    for (const auto& p : st->paras) bytes[p.style] += p.text.size();
    std::string best;
    std::size_t most = 0;
    for (const auto& [sid, n] : bytes) if (n > most) { most = n; best = sid; }
    // the style's leading, else its base's
    for (int hop = 0; hop < 16 && !best.empty(); ++hop) {
        const auto* sty = d.as<Style>(best);
        if (!sty) break;
        if (sty->leading > 0) return sty->leading;
        best = sty->based_on;
    }
    return 0;
}

std::pair<int, double> page_column_setup(const Doc& d, const Doc::Id& id) {
    const auto* m = master_of(d, id);
    if (!m) return {1, 12};
    return {std::clamp(m->columns, 1, 24), std::max(0.0, m->gutter)};
}

std::vector<ColumnSpan> page_columns(const Doc& d, const Doc::Id& id) { return page_columns(d, id, Side::Any); }

std::vector<ColumnSpan> page_columns(const Doc& d, const Doc::Id& id, Side side) {
    const Rect r = margin_rect(d, id, side);
    if (r.w <= 0) return {};
    const auto [n, g] = page_column_setup(d, id);
    const double cw = (r.w - g * (n - 1)) / n;
    if (cw < 1) return {{r.x, r.r()}};
    std::vector<ColumnSpan> out;
    for (int c = 0; c < n; ++c) out.push_back({r.x + c * (cw + g), r.x + c * (cw + g) + cw});
    return out;
}

SnapTargets snap_targets(const Doc& d, const std::vector<Placed>& pl, const std::vector<Doc::Id>& exclude) {
    SnapTargets t;
    const auto skip = [&](const Doc::Id& id) { return std::find(exclude.begin(), exclude.end(), id) != exclude.end(); };
    for (const auto& p : pl) {
        t.xs.insert(t.xs.end(), {p.r.x, p.r.cx(), p.r.r()});
        t.ys.insert(t.ys.end(), {p.r.y, p.r.cy(), p.r.b()});
        const std::vector<double>* folds = nullptr;
        if (const auto* pg = d.as<Page>(p.id)) folds = &pg->folds;
        else if (const auto* m = d.as<Master>(p.id)) folds = &m->folds;
        if (folds) for (double f : *folds) t.xs.push_back(p.r.x + f);
        // s014: margins and the page's column edges.
        if (const Rect mr = margin_rect(d, p.id, p.side); mr.w > 0) {
            t.ys.insert(t.ys.end(), {p.r.y + mr.y, p.r.y + mr.b()});
            for (const auto& c : page_columns(d, p.id, p.side)) t.xs.insert(t.xs.end(), {p.r.x + c.x0, p.r.x + c.x1});
        }
        auto owners = p.master ? std::vector<Doc::Id>{} : master_chain(d, p.id);
        owners.push_back(p.id);
        for (const auto& o : owners) {
            for (const auto& g : guides_on(d, o)) {
                if (skip(g)) continue;   // s153: a guide being dragged isn't its own target
                const auto& gd = *d.as<Guide>(g);
                (gd.vertical ? t.xs : t.ys).push_back((gd.vertical ? p.r.x : p.r.y) + gd.pos);
            }
            for (const auto& f : d.frames_on(o)) {
                if (skip(f)) continue;
                if (o == p.id ? !on_panel(d, p, f) : !master_item_on(d, f, p.id)) continue;   // s150: what shows here
                const auto& fr = *d.as<Frame>(f);
                const Rect fb = frame_bounds(fr);   // s229: a turned frame's bounds
                const Rect r{p.r.x + fb.x + across_dx(d, fr, side_for(d, p.id, p.side)), p.r.y + fb.y, fb.w, fb.h};   // s155
                t.xs.insert(t.xs.end(), {r.x, r.cx(), r.r()});
                t.ys.insert(t.ys.end(), {r.y, r.cy(), r.b()});
            }
        }
    }
    return t;
}

SnapHit snap_any(const std::vector<double>& vs, const std::vector<double>& targets, double tol) {
    SnapHit best;
    double gap = tol;
    for (double v : vs)
        for (double t : targets) {
            const double dd = t - v;
            if (std::abs(dd) <= gap) {
                gap = std::abs(dd);
                best.delta = dd;
                best.line = t;
            }
        }
    return best;
}

// ── the rulers' zero (s154) ─────────────────────────────────────────────────
namespace {
// The origin alone (no dragged zero point), from the owner's top-left.
Zero origin_of(const Doc& d, const Doc::Id& owner, Side side) {
    const auto o = d.settings().ruler_origin;
    if (o == RulerOrigin::Page) return {};
    if (const auto* m = d.as<Master>(owner)) {
        const bool spread = m->facing && m->folds.empty();
        const bool right = spread && side == Side::Right;
        if (o == RulerOrigin::Spread) return {right ? -m->w : 0.0, 0};
        return {spread && !right ? m->w : 0.0, 0};   // Spine: a both-sides item reads as on the left
    }
    const auto* pg = d.as<Page>(owner);
    if (!pg) return {};
    if (o == RulerOrigin::Spine) return {d.side_of(owner) == Side::Left ? pg->w : 0.0, 0};
    double before = 0;   // Spread: the pages before it in its spread
    for (const auto& id : spread_of(d, owner)) {
        if (id == owner) break;
        if (const auto* q = d.as<Page>(id)) before += q->w;
    }
    return {-before, 0};
}
}  // namespace

Zero ruler_zero(const Doc& d, const Doc::Id& owner, Side side) {
    Zero z = origin_of(d, owner, side);
    if (d.settings().ruler_origin != RulerOrigin::Spine) { z.x += d.settings().zero_x; z.y += d.settings().zero_y; }
    return z;
}

std::vector<RulerSpan> ruler_spans(const Doc& d, const std::vector<Placed>& pl) {
    std::vector<RulerSpan> out;
    const double inf = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < pl.size(); ++i) {
        const auto& p = pl[i];
        const double z = p.r.x + ruler_zero(d, p.id, p.side).x;
        if (!out.empty() && std::abs(pl[i - 1].r.r() - p.r.x) < 1e-6 && std::abs(out.back().zero - z) < 1e-6) {
            out.back().hi = p.r.r();
            continue;
        }
        if (!out.empty()) {
            const double cut = (pl[i - 1].r.r() + p.r.x) / 2;
            out.back().hi = cut;
            out.push_back({cut, p.r.r(), z});
        } else {
            out.push_back({-inf, p.r.r(), z});
        }
    }
    if (!out.empty()) out.back().hi = inf;
    else out.push_back({-inf, inf, d.settings().zero_x});
    return out;
}

Zero zero_at(const Doc& d, const std::vector<Placed>& pl, double x, double y) {
    const Placed* p = panel_at(pl, x, y);
    if (!p) {   // over the pasteboard: the page nearest across
        double best = std::numeric_limits<double>::infinity();
        for (const auto& q : pl) {
            const double gap = x < q.r.x ? q.r.x - x : (x > q.r.r() ? x - q.r.r() : 0);
            if (gap < best) { best = gap; p = &q; }
        }
    }
    if (!p) return {x, y};
    const Zero o = origin_of(d, p->id, p->side);
    return {x - p->r.x - o.x, y - p->r.y - o.y};
}

}  // namespace composix::core

namespace composix::core {
std::string ref_pattern(const XRef& r) {   // s129
    switch (r.show) {
    case RefShow::Page:     return "#";
    case RefShow::Text:     return "%";
    case RefShow::TextPage: return "\u201c%\u201d on page #";
    case RefShow::Note:     return "*";
    case RefShow::Custom:   return r.pattern.empty() ? std::string("#") : r.pattern;
    case RefShow::Cite: {   // s141; s143: a locator -- held to its number (no-break spaces: "[2, p. 14]" never splits)
        if (r.pattern.empty()) return "[^]";
        std::string loc;
        for (const char c : r.pattern) loc += c == ' ' ? std::string("\u00a0") : std::string(1, c);
        return "[^,\u00a0" + loc + "]";
    }
    }
    return "#";
}

int source_number(const Doc& d, const Story& s, int p) {   // s141
    std::vector<std::string> styles;
    for (const auto& lid : d.ids_of<GenList>())
        if (const auto& l = *d.as<GenList>(lid); l.kind == ListKind::Bibliography)
            styles.insert(styles.end(), l.from_styles.begin(), l.from_styles.end());
    const auto is_source = [&](const Para& x) { return std::find(styles.begin(), styles.end(), x.style) != styles.end(); };
    if (p < 0 || p >= static_cast<int>(s.paras.size()) || !is_source(s.paras[static_cast<std::size_t>(p)])) return 0;
    int n = 0;
    for (int q = 0; q <= p; ++q) n += is_source(s.paras[static_cast<std::size_t>(q)]);
    return n;
}

}  // namespace composix::core
