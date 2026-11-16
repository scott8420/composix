// plate/qpdf -- a PDF page as a RawForm (s371, Composix). See plate/qpdf.hpp.
#include "plate/qpdf.hpp"

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>

#include <map>
#include <memory>

namespace plate {

namespace {

// Walks the graph from the form, numbering each indirect object it meets.
struct Copier {
    std::map<QPDFObjGen, int> index;
    std::vector<QPDFObjectHandle> todo;
    RawForm out;

    int ref(QPDFObjectHandle h) {
        const auto og = h.getObjGen();
        if (auto it = index.find(og); it != index.end()) return it->second;
        const int i = static_cast<int>(out.objects.size());
        index[og] = i;
        out.objects.emplace_back();
        todo.push_back(h);
        return i;
    }
    // A direct value into `o` (its last piece grows; a ref opens a new piece).
    void value(QPDFObjectHandle h, RawObject& o, bool top = false) {
        if (!top && h.isIndirect()) {
            o.refs.push_back(ref(h));
            o.pieces.emplace_back();
            return;
        }
        auto& t = o.pieces.back();
        if (h.isArray()) {
            o.pieces.back() += "[";
            for (int i = 0; i < h.getArrayNItems(); ++i) {
                if (i) o.pieces.back() += " ";
                value(h.getArrayItem(i), o);
            }
            o.pieces.back() += "]";
        } else if (h.isDictionary() || h.isStream()) {
            entries(h.isStream() ? h.getDict() : h, o, true, false);
        } else {
            t += h.unparseBinary();   // null, bool, number, name, string -- as PDF writes them
        }
    }
    // A dictionary's entries; `wrap`: with << >>; `stream`: /Length left out (plate writes it).
    void entries(QPDFObjectHandle d, RawObject& o, bool wrap, bool stream) {
        if (wrap) o.pieces.back() += "<<";
        for (const auto& key : d.getKeys()) {
            if (stream && key == "/Length") continue;
            if (key == "/Parent") continue;   // a page's parent would pull in the whole page tree
            o.pieces.back() += " " + QPDFObjectHandle::newName(key).unparse() + " ";
            value(d.getKey(key), o);
        }
        if (wrap) o.pieces.back() += " >>";
    }
    void body(int i, QPDFObjectHandle h) {
        RawObject o;
        if (h.isStream()) {
            o.stream = true;
            entries(h.getDict(), o, false, true);
            auto raw = h.getRawStreamData();
            o.data.assign(reinterpret_cast<const char*>(raw->getBuffer()), raw->getSize());
        } else {
            value(h, o, true);
        }
        out.objects[static_cast<std::size_t>(i)] = std::move(o);
    }
};

}  // namespace

std::optional<RawForm> pdf_page_form(const std::string& path, int page, std::string* err) {
    try {
        QPDF q;
        q.setSuppressWarnings(true);
        q.processFile(path.c_str());
        auto pages = QPDFPageDocumentHelper(q).getAllPages();
        if (page < 0 || page >= static_cast<int>(pages.size())) { if (err) *err = "no page " + std::to_string(page + 1); return std::nullopt; }
        QPDFObjectHandle form = pages[static_cast<std::size_t>(page)].getFormXObjectForPage(true);
        // The form qpdf makes is direct-built (new); make it indirect so it numbers like the rest.
        if (!form.isIndirect()) form = q.makeIndirectObject(form);
        Copier c;
        c.ref(form);
        for (std::size_t k = 0; k < c.todo.size(); ++k) c.body(static_cast<int>(k), c.todo[k]);
        // The BBox, in the form's own space -- after its /Matrix (the page's rotation).
        auto bb = form.getDict().getKey("/BBox");
        if (!bb.isArray() || bb.getArrayNItems() != 4) { if (err) *err = "no page box"; return std::nullopt; }
        double v[4];
        for (int i = 0; i < 4; ++i) v[i] = bb.getArrayItem(i).getNumericValue();
        double x0 = std::min(v[0], v[2]), y0 = std::min(v[1], v[3]), x1 = std::max(v[0], v[2]), y1 = std::max(v[1], v[3]);
        auto m = form.getDict().getKey("/Matrix");
        if (m.isArray() && m.getArrayNItems() == 6) {   // the box through the matrix: what the form shows
            double a[6];
            for (int i = 0; i < 6; ++i) a[i] = m.getArrayItem(i).getNumericValue();
            double X0 = 1e300, Y0 = 1e300, X1 = -1e300, Y1 = -1e300;
            for (const auto& [px, py] : {std::pair{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}) {
                const double X = a[0] * px + a[2] * py + a[4], Y = a[1] * px + a[3] * py + a[5];
                X0 = std::min(X0, X); Y0 = std::min(Y0, Y); X1 = std::max(X1, X); Y1 = std::max(Y1, Y);
            }
            x0 = X0; y0 = Y0; x1 = X1; y1 = Y1;
        }
        c.out.bbox = {x0, y0, x1 - x0, y1 - y0};
        return std::move(c.out);
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return std::nullopt;
    }
}

int pdf_page_count(const std::string& path) {
    try {
        QPDF q;
        q.setSuppressWarnings(true);
        q.processFile(path.c_str());
        return static_cast<int>(QPDFPageDocumentHelper(q).getAllPages().size());
    } catch (const std::exception&) {
        return 0;
    }
}

}  // namespace plate
