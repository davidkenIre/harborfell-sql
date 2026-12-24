#include "ErDiagram.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <map>
#include <set>

namespace sqc::er {

namespace {

std::string Upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string Unquoted(std::string s) {
    while (!s.empty() && (s.front() == '"' || s.front() == '`' || s.front() == '[')) s.erase(s.begin());
    while (!s.empty() && (s.back() == '"' || s.back() == '`' || s.back() == ']')) s.pop_back();
    // A column in an index list can carry ASC/DESC; a foreign key's cannot, but be safe.
    if (const size_t sp = s.find(' '); sp != std::string::npos) s.erase(sp);
    return s;
}

int ColumnIndex(const Table& t, const std::string& name) {
    const std::string want = Upper(Unquoted(name));
    for (size_t i = 0; i < t.columns.size(); ++i)
        if (Upper(t.columns[i].name) == want) return static_cast<int>(i);
    return -1;
}

std::string Escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

std::string Num(float v) {
    char b[32];
    snprintf(b, sizeof b, "%.1f", v);
    return b;
}

}  // namespace

float Height(const Table& t) { return kHeaderH + std::max<size_t>(t.columns.size(), 1) * kRowH + kPadY; }

float MarkWidth(const Table& t) {
    for (const auto& c : t.columns)
        if (c.key && c.foreign) return kMarkW + 20;
    return kMarkW;
}

Diagram Build(const std::vector<design::Table>& designs, const std::string& focus) {
    Diagram all;
    std::map<std::string, size_t> byName;  // upper-case name, and schema.name
    for (const auto& d : designs) {
        Table t;
        t.schema = d.schema;
        t.name = d.name;
        for (const auto& c : d.columns) t.columns.push_back({c.name, c.type, c.key, false, c.nullable});
        byName[Upper(d.name)] = all.tables.size();
        byName[Upper(d.schema + "." + d.name)] = all.tables.size();
        all.tables.push_back(std::move(t));
    }
    for (size_t i = 0; i < designs.size(); ++i)
        for (const auto& f : designs[i].foreignKeys) {
            auto to = byName.find(Upper(Unquoted(f.refTable)));
            if (to == byName.end()) continue;  // a table in another schema: not drawn
            Link l;
            l.from = i;
            l.to = to->second;
            l.name = f.name;
            for (const auto& c : design::SplitList(f.columns))
                if (const int at = ColumnIndex(all.tables[i], c); at >= 0) {
                    l.fromColumns.push_back(static_cast<size_t>(at));
                    all.tables[i].columns[static_cast<size_t>(at)].foreign = true;
                }
            for (const auto& c : design::SplitList(f.refColumns))
                if (const int at = ColumnIndex(all.tables[l.to], c); at >= 0) l.toColumns.push_back(static_cast<size_t>(at));
            all.links.push_back(std::move(l));
        }
    if (focus.empty()) return all;
    // The focus and its neighbours, the links among them kept.
    const auto f = byName.find(Upper(focus));
    if (f == byName.end()) return {};
    std::set<size_t> keep = {f->second};
    for (const auto& l : all.links)
        if (l.from == f->second || l.to == f->second) keep.insert(l.from == f->second ? l.to : l.from);
    Diagram out;
    std::map<size_t, size_t> moved;
    for (size_t i : keep) {
        moved[i] = out.tables.size();
        out.tables.push_back(all.tables[i]);
    }
    for (const auto& l : all.links)
        if (keep.count(l.from) && keep.count(l.to)) {
            Link m = l;
            m.from = moved[l.from];
            m.to = moved[l.to];
            out.links.push_back(std::move(m));
        }
    // A neighbour's key columns to tables not drawn are still keys; leave the marks.
    return out;
}

void Layout(Diagram& d, float gapX, float gapY) {
    const size_t n = d.tables.size();
    for (auto& l : d.links) l.via.clear();
    if (n == 0) return;
    std::vector<std::vector<size_t>> parents(n), children(n);
    std::vector<bool> linked(n);
    for (const auto& l : d.links) {
        if (l.from == l.to) continue;  // a self-reference changes nothing here
        parents[l.from].push_back(l.to);
        children[l.to].push_back(l.from);
        linked[l.from] = linked[l.to] = true;
    }
    // Layer: one right of every parent. A cycle (A references B references A) is broken
    // where the walk finds it: that link just runs the other way.
    std::vector<int> layer(n, -1);
    std::vector<int> state(n, 0);  // 0 new, 1 on the walk, 2 done
    std::function<int(size_t)> depth = [&](size_t i) -> int {
        if (state[i] == 2) return layer[i];
        if (state[i] == 1) return -1;  // the cycle's back edge
        state[i] = 1;
        int l = 0;
        for (size_t p : parents[i]) l = std::max(l, depth(p) + 1);
        state[i] = 2;
        return layer[i] = l;
    };
    std::vector<size_t> loose;
    int layerCount = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!linked[i]) {
            loose.push_back(i);
            continue;
        }
        layerCount = std::max(layerCount, depth(i) + 1);
    }
    // Issue #126: a table that references nothing moves right, to just left of the nearest
    // table referencing it, so its links are short. Done from the right, so a child's column
    // is settled before its parents look at it. Only tables with no parents move: one with
    // parents is already as far left as they allow, and moving it would lengthen theirs.
    std::vector<size_t> order;
    for (size_t i = 0; i < n; ++i)
        if (linked[i]) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return layer[a] > layer[b]; });
    for (size_t i : order) {
        if (!parents[i].empty()) continue;
        int nearest = layerCount;
        for (size_t c : children[i])
            if (layer[c] > layer[i]) nearest = std::min(nearest, layer[c]);
        if (nearest < layerCount && nearest - 1 > layer[i]) layer[i] = nearest - 1;
    }

    // The graph the ordering works on: the tables, and a slot (a dummy node) in each column a
    // link crosses, so the link keeps a gap there. Neighbours are by side: left, right.
    struct Node {
        size_t table = SIZE_MAX;  // SIZE_MAX: a slot
        size_t link = 0;          // a slot's link, and its place along it
        size_t step = 0;
        float h = 0;
    };
    std::vector<Node> nodes;
    for (size_t i = 0; i < n; ++i) nodes.push_back({i, 0, 0, d.tables[i].h});
    std::vector<std::vector<size_t>> left(n), right(n);
    std::vector<int> nodeLayer(layer);
    auto join = [&](size_t a, size_t b) {  // a in the column left of b
        right[a].push_back(b);
        left[b].push_back(a);
    };
    constexpr float kSlotH = 6;
    for (size_t li = 0; li < d.links.size(); ++li) {
        const Link& l = d.links[li];
        if (l.from == l.to) continue;
        const size_t lo = layer[l.from] <= layer[l.to] ? l.from : l.to, hi = lo == l.from ? l.to : l.from;
        size_t prev = lo;
        for (int k = layer[lo] + 1; k < layer[hi]; ++k) {
            const size_t slot = nodes.size();
            nodes.push_back({SIZE_MAX, li, static_cast<size_t>(k - layer[lo] - 1), kSlotH});
            nodeLayer.push_back(k);
            left.emplace_back();
            right.emplace_back();
            join(prev, slot);
            prev = slot;
        }
        if (layer[lo] != layer[hi]) join(prev, hi);
    }
    std::vector<std::vector<size_t>> layers(static_cast<size_t>(layerCount));
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].table == SIZE_MAX || linked[i]) layers[static_cast<size_t>(nodeLayer[i])].push_back(i);
    // Order within layers: by name to start (slots after), then barycentres, sweeping right
    // then left.
    auto name = [&](size_t i) { return nodes[i].table == SIZE_MAX ? std::string("\x7f") : Upper(d.tables[i].name); };
    for (auto& L : layers) std::stable_sort(L.begin(), L.end(), [&](size_t a, size_t b) { return name(a) < name(b); });
    std::vector<double> pos(nodes.size(), 0);
    for (auto& L : layers)
        for (size_t k = 0; k < L.size(); ++k) pos[L[k]] = static_cast<double>(k);
    for (int sweep = 0; sweep < 8; ++sweep) {
        const bool rightward = sweep % 2 == 0;
        for (size_t li = 0; li < layers.size(); ++li) {
            auto& L = layers[rightward ? li : layers.size() - 1 - li];
            std::vector<std::pair<double, size_t>> keyed;
            for (size_t i : L) {
                const auto& nb = rightward ? left[i] : right[i];
                double sum = 0;
                for (size_t j : nb) sum += pos[j];
                keyed.push_back({nb.empty() ? pos[i] : sum / nb.size(), i});
            }
            std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (size_t k = 0; k < keyed.size(); ++k) {
                L[k] = keyed[k].second;
                pos[L[k]] = static_cast<double>(k);
            }
        }
    }
    // Positions: each layer a column, as wide as its widest table, centred on the tallest. A
    // slot takes its height and a smaller gap than a table, enough to keep a line clear.
    const float slotGap = gapY / 2;
    auto gapOf = [&](size_t i) { return nodes[i].table == SIZE_MAX ? slotGap : gapY; };
    std::vector<float> heights(layers.size(), 0);
    for (size_t li = 0; li < layers.size(); ++li) {
        for (size_t i : layers[li]) heights[li] += nodes[i].h + gapOf(i);
        if (!layers[li].empty()) heights[li] -= gapOf(layers[li].back());
    }
    const float tallest = heights.empty() ? 0 : *std::max_element(heights.begin(), heights.end());
    std::vector<float> columnX(layers.size() + 1, 0), columnW(layers.size(), 0);
    float x = 0;
    for (size_t li = 0; li < layers.size(); ++li) {
        for (size_t i : layers[li])
            if (nodes[i].table != SIZE_MAX) columnW[li] = std::max(columnW[li], d.tables[i].w);
        if (columnW[li] == 0) columnW[li] = 40;  // a column of slots only (a broken cycle)
        columnX[li] = x;
        x += columnW[li] + gapX;
    }
    std::vector<std::vector<Via>> vias(d.links.size());
    for (size_t li = 0; li < layers.size(); ++li) {
        float y = (tallest - heights[li]) / 2;
        for (size_t i : layers[li]) {
            const Node& nd = nodes[i];
            if (nd.table != SIZE_MAX) {
                d.tables[i].x = columnX[li];
                d.tables[i].y = y;
            } else {
                auto& v = vias[nd.link];
                if (v.size() <= nd.step) v.resize(nd.step + 1);
                v[nd.step] = {columnX[li], columnX[li] + columnW[li], y + nd.h / 2};
            }
            y += nd.h + gapOf(i);
        }
    }
    // A link's vias run from its "from" side: reversed where "from" is the right-hand table.
    for (size_t li = 0; li < d.links.size(); ++li) {
        Link& l = d.links[li];
        l.via = std::move(vias[li]);
        if (l.from != l.to && layer[l.from] > layer[l.to]) std::reverse(l.via.begin(), l.via.end());
    }
    // The loose tables in rows underneath, as wide as the layered part (or a few across).
    std::sort(loose.begin(), loose.end(), [&](size_t a, size_t b) { return Upper(d.tables[a].name) < Upper(d.tables[b].name); });
    const float width = std::max(x - gapX, 4 * 220.0f);
    float lx = 0, ly = tallest + (layers.empty() ? 0 : gapY * 2), rowH = 0;
    for (size_t i : loose) {
        Table& t = d.tables[i];
        if (lx > 0 && lx + t.w > width) {
            lx = 0;
            ly += rowH + gapY;
            rowH = 0;
        }
        t.x = lx;
        t.y = ly;
        lx += t.w + gapY;
        rowH = std::max(rowH, t.h);
    }
}

std::vector<Point> Route(const Diagram& d, const Link& l) {
    const Table& a = d.tables[l.from];
    const Table& b = d.tables[l.to];
    auto rowY = [](const Table& t, const std::vector<size_t>& cols) {
        const size_t c = cols.empty() ? 0 : cols.front();
        return t.y + kHeaderH + (cols.empty() ? -kHeaderH / 2 : c * kRowH + kRowH / 2);
    };
    const float ay = rowY(a, l.fromColumns), by = rowY(b, l.toColumns);
    if (l.from == l.to) {
        const float x = a.x + a.w;
        return {{x, ay}, {x + 46, ay}, {x + 46, by}, {x, by}};
    }
    // An S-curve between two side points, leaving and arriving horizontally in direction dir.
    auto curve = [](std::vector<Point>& out, Point p, Point q, float dir) {
        const float pull = std::max(30.0f, std::abs(q.x - p.x) * 0.45f);
        out.push_back({p.x + dir * pull, p.y});
        out.push_back({q.x - dir * pull, q.y});
        out.push_back(q);
    };
    if (!l.via.empty()) {
        // Issue #126: across each column it crosses, straight through its slot.
        const float dir = l.via.front().left >= a.x + a.w / 2 ? 1.0f : -1.0f;
        std::vector<Point> out = {{dir > 0 ? a.x + a.w : a.x, ay}};
        for (const Via& v : l.via) {
            const Point in = {dir > 0 ? v.left : v.right, v.y}, through = {dir > 0 ? v.right : v.left, v.y};
            curve(out, out.back(), in, dir);
            out.push_back({in.x + (through.x - in.x) / 3, v.y});
            out.push_back({in.x + 2 * (through.x - in.x) / 3, v.y});
            out.push_back(through);
        }
        curve(out, out.back(), {dir > 0 ? b.x : b.x + b.w, by}, dir);
        return out;
    }
    // The sides that face each other; overlapping boxes (one above the other) leave and
    // enter on the right.
    float ax, bx, dir;
    if (b.x + b.w < a.x) {
        ax = a.x;
        bx = b.x + b.w;
        dir = -1;
    } else if (a.x + a.w < b.x) {
        ax = a.x + a.w;
        bx = b.x;
        dir = 1;
    } else {
        ax = a.x + a.w;
        bx = b.x + b.w;
        const float bend = std::max(40.0f, std::abs(ay - by) * 0.25f);
        return {{ax, ay}, {std::max(ax, bx) + bend, ay}, {std::max(ax, bx) + bend, by}, {bx, by}};
    }
    std::vector<Point> out = {{ax, ay}};
    curve(out, out.back(), {bx, by}, dir);
    return out;
}

void Bounds(const Diagram& d, float& left, float& top, float& right, float& bottom) {
    left = top = 1e9f;
    right = bottom = -1e9f;
    for (const auto& t : d.tables) {
        left = std::min(left, t.x);
        top = std::min(top, t.y);
        right = std::max(right, t.x + t.w);
        bottom = std::max(bottom, t.y + t.h);
    }
    for (const auto& l : d.links)
        for (const auto& p : Route(d, l)) right = std::max(right, p.x);  // self-reference loops
    if (d.tables.empty()) left = top = right = bottom = 0;
}

std::string ToSvg(const Diagram& d, const std::string& title) {
    float l, t, r, b;
    Bounds(d, l, t, r, b);
    const float m = 24;
    const float w = r - l + 2 * m, h = b - t + 2 * m;
    std::string s = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + Num(w) +
                    "\" height=\"" + Num(h) + "\" viewBox=\"" + Num(l - m) + " " + Num(t - m) + " " + Num(w) + " " + Num(h) +
                    "\" font-family=\"Segoe UI, Helvetica, Arial, sans-serif\" font-size=\"12\">\n<title>" + Escape(title) +
                    "</title>\n<defs><marker id=\"arrow\" viewBox=\"0 0 10 10\" refX=\"10\" refY=\"5\" markerWidth=\"8\" "
                    "markerHeight=\"8\" orient=\"auto-start-reverse\"><path d=\"M0,0 L10,5 L0,10 z\" fill=\"#6b7280\"/></marker></defs>\n"
                    "<rect x=\"" + Num(l - m) + "\" y=\"" + Num(t - m) + "\" width=\"" + Num(w) + "\" height=\"" + Num(h) +
                    "\" fill=\"#ffffff\"/>\n";
    for (const auto& link : d.links) {
        const auto p = Route(d, link);
        s += "<path d=\"M" + Num(p[0].x) + "," + Num(p[0].y) + " C";
        for (size_t i = 1; i < p.size(); ++i) s += (i > 1 ? " " : "") + Num(p[i].x) + "," + Num(p[i].y);
        s += "\" fill=\"none\" stroke=\"#6b7280\" stroke-width=\"1.4\" marker-end=\"url(#arrow)\"><title>" + Escape(link.name) +
             "</title></path>\n";
    }
    for (const auto& tb : d.tables) {
        s += "<g>\n<rect x=\"" + Num(tb.x) + "\" y=\"" + Num(tb.y) + "\" width=\"" + Num(tb.w) + "\" height=\"" + Num(tb.h) +
             "\" rx=\"6\" fill=\"#ffffff\" stroke=\"#9ca3af\"/>\n";
        s += "<path d=\"M" + Num(tb.x) + "," + Num(tb.y + kHeaderH) + " V" + Num(tb.y + 6) + " Q" + Num(tb.x) + "," + Num(tb.y) + " " +
             Num(tb.x + 6) + "," + Num(tb.y) + " H" + Num(tb.x + tb.w - 6) + " Q" + Num(tb.x + tb.w) + "," + Num(tb.y) + " " +
             Num(tb.x + tb.w) + "," + Num(tb.y + 6) + " V" + Num(tb.y + kHeaderH) + " z\" fill=\"#e8eef7\" stroke=\"#9ca3af\"/>\n";
        s += "<text x=\"" + Num(tb.x + 10) + "\" y=\"" + Num(tb.y + 20) + "\" font-weight=\"600\" font-size=\"13\">" + Escape(tb.name) +
             "</text>\n";
        const float marks = MarkWidth(tb);
        for (size_t i = 0; i < tb.columns.size(); ++i) {
            const Column& c = tb.columns[i];
            const float y = tb.y + kHeaderH + i * kRowH + 15;
            // Both marks for a column that is both (issue #126): PK, then FK beside it.
            if (c.key)
                s += "<text x=\"" + Num(tb.x + 8) + "\" y=\"" + Num(y) + "\" font-size=\"9\" font-weight=\"700\" fill=\"#b45309\">PK</text>\n";
            if (c.foreign)
                s += "<text x=\"" + Num(tb.x + (c.key ? 28 : 8)) + "\" y=\"" + Num(y) +
                     "\" font-size=\"9\" font-weight=\"700\" fill=\"#2563eb\">FK</text>\n";
            s += "<text x=\"" + Num(tb.x + marks) + "\" y=\"" + Num(y) + "\"" + (c.key ? " font-weight=\"600\"" : "") + ">" + Escape(c.name) +
                 "</text>\n";
            s += "<text x=\"" + Num(tb.x + tb.w - 8) + "\" y=\"" + Num(y) + "\" text-anchor=\"end\" fill=\"#6b7280\">" + Escape(c.type) + "</text>\n";
        }
        s += "</g>\n";
    }
    s += "</svg>\n";
    return s;
}

}  // namespace sqc::er
