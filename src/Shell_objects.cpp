// Shell_objects.cpp -- s376 (Scott: "trying to select an object under
// another ... the objects in the layer as a hierarchical list"): the Layers
// card lists each layer's objects on the pages on show, top first, a group's
// frames under it; a click picks one on the canvas (Shift: adds / drops it).
#include "Shell.hpp"
#include "Log.hpp"

#include <algorithm>
#include <cstdint>
#include <set>

namespace composix {

namespace {

std::string object_title(const core::Doc& d, const core::Frame& f, const std::set<std::string>& continued, const std::string& id) {
    std::string t;
    switch (f.kind) {
    case core::FrameKind::Text: {
        if (continued.count(id)) { t = "Text (continued)"; break; }
        std::string words;
        if (const auto* st = d.as<core::Story>(f.story))
            for (const auto& p : st->paras) {
                if (!words.empty()) words += ' ';
                words += p.text;
                if (words.size() > 40) break;
            }
        {   // marks for fields, anchors, notes (private use, U+FFFC) and control characters out
            std::string clean;
            for (std::size_t i = 0; i < words.size();) {
                const unsigned char c = static_cast<unsigned char>(words[i]);
                const std::size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
                std::uint32_t cp = c;
                if (n == 2 && i + 1 < words.size()) cp = ((c & 0x1F) << 6) | (words[i + 1] & 0x3F);
                if (n == 3 && i + 2 < words.size()) cp = ((c & 0x0F) << 12) | ((words[i + 1] & 0x3F) << 6) | (words[i + 2] & 0x3F);
                const bool mark = cp < 0x20 || (cp >= 0xE000 && cp <= 0xF8FF) || (cp >= 0xFFF9 && cp <= 0xFFFC);
                if (!mark) clean += words.substr(i, n);
                else if (cp == '\t' || cp == '\n') clean += ' ';
                i += n;
            }
            words = clean;
        }
        while (!words.empty() && (words.front() == ' ' || words.front() == '\t')) words.erase(words.begin());
        if (words.size() > 32) {   // cut at a character's start
            std::size_t k = 32;
            while (k > 0 && (static_cast<unsigned char>(words[k]) & 0xC0) == 0x80) --k;
            words = words.substr(0, k) + "…";
        }
        t = words.empty() ? "Text frame" : "Text: " + words;
        break;
    }
    case core::FrameKind::Image: {
        const auto* a = d.as<core::Asset>(f.asset);
        t = a ? "Picture: " + a->name : "Picture frame (empty)";
        break;
    }
    case core::FrameKind::Shape:
        t = f.shape == core::ShapeKind::Oval ? "Oval"
            : f.shape == core::ShapeKind::Rect ? (f.radius > 0 ? "Rounded rectangle" : "Rectangle")
            : f.open && f.path.size() == 2 ? "Line" : "Path";
        break;
    }
    if (f.locked) t += "  (locked)";
    return t;
}

}  // namespace

void Shell::layer_objects_sync() {  // helper
    auto& cv = m_canvas_view.canvas();
    std::vector<std::string> pages;
    for (const auto& p : cv.shown())
        if (m_doc.as<core::Page>(p) || m_doc.as<core::Master>(p)) pages.push_back(p);
    if (pages.size() > 12) pages.resize(12);   // a long run on show: its first spreads
    const auto ls = core::doc::layers(m_doc);
    const auto layer_id = [&](const core::Frame& f) -> std::string {
        if (ls.empty()) return "layer.default";
        return m_doc.as<core::Layer>(f.layer) ? f.layer : ls.front();   // none / gone: the bottom one (as frames_on ranks it)
    };
    std::set<std::string> continued;   // a thread's later frames
    for (const auto& id : m_doc.ids_of<core::Frame>())
        if (const auto& nx = m_doc.as<core::Frame>(id)->next; !nx.empty()) continued.insert(nx);
    const auto& sel = cv.selection();
    const auto picked = [&](const std::string& id) { return std::find(sel.begin(), sel.end(), id) != sel.end(); };
    std::map<std::string, std::vector<views::Navigator::ObjRow>> out;
    for (const auto& pg : pages) {
        const auto own = m_doc.frames_on(pg);
        const std::string where = pages.size() > 1 ? "  · " + (m_doc.as<core::Page>(pg) ? "p " + m_doc.folio(pg) : std::string("master")) : "";
        std::set<std::string> groups_done;
        for (auto it = own.rbegin(); it != own.rend(); ++it) {   // top first
            const auto& f = *m_doc.as<core::Frame>(*it);
            auto& rows = out[layer_id(f)];
            if (!f.group.empty()) {
                if (groups_done.count(f.group)) continue;
                groups_done.insert(f.group);
                std::vector<std::string> members;
                for (auto jt = it; jt != own.rend(); ++jt)
                    if (m_doc.as<core::Frame>(*jt)->group == f.group) members.push_back(*jt);
                const bool all = std::all_of(members.begin(), members.end(), picked);
                rows.push_back({"group:" + f.group + "@" + pg, "Group (" + std::to_string(members.size()) + ")" + where, 0, all});
                for (const auto& m : members)
                    rows.push_back({m, object_title(m_doc, *m_doc.as<core::Frame>(m), continued, m), 1, picked(m)});
                continue;
            }
            rows.push_back({*it, object_title(m_doc, f, continued, *it) + where, 0, picked(*it)});
        }
    }
    m_nav.set_layer_objects(std::move(out));
}

void Shell::on_object_pick(const std::string& id, bool ctrl, bool shift) {  // handler
    auto& cv = m_canvas_view.canvas();
    std::vector<std::string> ids;
    if (id.rfind("group:", 0) == 0) {   // "group:<group>@<page>": its frames on that page
        const auto at = id.find('@');
        const std::string g = id.substr(6, at == std::string::npos ? std::string::npos : at - 6);
        const std::string pg = at == std::string::npos ? std::string{} : id.substr(at + 1);
        for (const auto& f : m_doc.frames_on(pg))
            if (m_doc.as<core::Frame>(f)->group == g) ids.push_back(f);
    } else if (m_doc.as<core::Frame>(id)) {
        ids = {id};
    }
    std::erase_if(ids, [&](const std::string& f) { return core::doc::frame_held(m_doc, *m_doc.as<core::Frame>(f)); });   // locked: not picked, as on the canvas
    if (ids.empty()) return;
    std::vector<std::string> next;
    if (shift || ctrl) {   // add it, or take it out if it's in
        next = cv.selection();
        const bool in = std::all_of(ids.begin(), ids.end(), [&](const std::string& f) { return std::find(next.begin(), next.end(), f) != next.end(); });
        for (const auto& f : ids) {
            const auto it = std::find(next.begin(), next.end(), f);
            if (in && it != next.end()) next.erase(it);
            else if (!in && it == next.end()) next.push_back(f);
        }
    } else {
        next = ids;
    }
    if (m_main.get_visible_child_name() != "canvas") m_main.set_visible_child("canvas");
    cv.set_selection(next);
    cv.grab_focus();
    on_canvas_selection();
    if (auto lg = log::get(log::Area::Shell)) lg->info("objects: {} picked from the Layers card -> {} frame(s)", id, next.size());
}

}  // namespace composix
