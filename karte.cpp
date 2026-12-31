// Berechnet die Karte für das Handyspiel REVIER aus einem OpenStreetMap-Auszug.
//
// Aufruf: karte AUSZUG.osm.pbf GRENZE.poly ZIELORDNER STAND
//
// Ein Ausschnitt ist 0,015 Grad hoch und 0,024 Grad breit (etwa 1,7 km). Je 4 x 4 Ausschnitte liegen in einem Paket:
//   v1/846_130.bin    Straßen, Flächen, Gewässer, Orte
//   v1/846_130_h.bin  Häuser
// Ein Paket ist gepackter Text (gzip). Erste Zeile: {"v":1,"a":846,"b":130,"s":"2026-12-30","t":"ffff"}, t = Bits der Ausschnitte
// innerhalb der Grenze. Danach je Zeile ein Objekt: Bits der Ausschnitte (hexadezimal), Tabulator, JSON.
//   Weg:   ["w",Nummer,{Merkmale},[Breite,Länge,Unterschied Breite,Unterschied Länge,...]]   in 1e-7 Grad
//   Punkt: ["n",Nummer,{Merkmale},[Breite,Länge]]
//   Haus:  [Nummer,[Breite,Länge,...]]
// Bit = (Zeile im Paket) * 4 + Spalte. Die Auswahl entspricht genau diesen Overpass-Abfragen je Ausschnitt:
//   Häuser:  way[building]
//   Straßen: siehe street() unten, Orte im Umkreis von 7 km um die Mitte, Sehenswürdigkeiten mit Namen
#include <osmium/index/map/sparse_mmap_array.hpp>
#include <osmium/index/id_set.hpp>
#include <osmium/handler/node_locations_for_ways.hpp>
#include <osmium/io/pbf_input.hpp>
#ifdef MIT_XML
#include <osmium/io/xml_input.hpp>
#endif
#include <osmium/visitor.hpp>
#include <zlib.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

static const int64_t H = 150000, W = 240000;   // Ausschnitt in 1e-7 Grad
static const int N = 4;                          // Ausschnitte je Paket und Richtung
static const size_t SPILL = 48 * 1024;

static int64_t fdiv(int64_t a, int64_t b) { int64_t q = a / b; return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q; }

struct Pt { int64_t lat, lon; };

// ---------- Auswahl der Objekte ----------
static bool any(const char* v, std::initializer_list<const char*> l) { if (v) for (auto s : l) if (!std::strcmp(v, s)) return true; return false; }
static bool has(const char* v, const char* part) { return v && std::strstr(v, part); }
static bool sight(const osmium::TagList& t) {
    return t["name"] && (any(t["tourism"], {"attraction", "museum", "viewpoint", "zoo"}) || any(t["historic"], {"castle", "tower", "city_gate", "manor"}) ||
                         any(t["man_made"], {"water_tower", "lighthouse", "windmill"}) || any(t["amenity"], {"theatre", "townhall"}));
}
static bool street(const osmium::TagList& t) {
    if (any(t["highway"], {"trunk", "primary", "secondary", "tertiary", "unclassified", "residential", "living_street", "pedestrian", "footway", "path", "track", "cycleway", "service"}) &&
        !has(t["footway"], "crossing") && !has(t["footway"], "sidewalk") && !has(t["service"], "parking_aisle") && !has(t["service"], "driveway")) return true;
    return any(t["waterway"], {"river", "stream", "canal"}) || any(t["natural"], {"water", "wood"}) ||
           any(t["landuse"], {"forest", "farmland", "meadow", "grass", "landfill", "quarry", "military", "railway", "construction"}) ||
           any(t["leisure"], {"park"}) || any(t["railway"], {"rail"}) || sight(t);
}
static bool place(const osmium::TagList& t) { return t["name"] && any(t["place"], {"city", "town", "suburb", "village", "quarter"}); }

// Nur Merkmale, die das Spiel auswertet
static const char* KEYS[] = {"name", "place", "highway", "access", "foot", "railway", "waterway", "natural", "landuse", "leisure", "tourism", "historic", "man_made", "amenity"};
static void text(std::string& o, const char* s) {
    o += '"';
    for (; *s; ++s) {
        const unsigned char c = *s;
        if (c == '"' || c == '\\') { o += '\\'; o += *s; }
        else if (c < 32) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += *s;
    }
    o += '"';
}
static void tags(std::string& o, const osmium::TagList& t) {
    o += '{'; bool first = true;
    for (auto k : KEYS) if (const char* v = t[k]) { if (!first) o += ','; first = false; text(o, k); o += ':'; text(o, v); }
    o += '}';
}
static void line(std::string& o, const std::vector<Pt>& p) {
    o += '['; int64_t y = 0, x = 0;
    for (size_t i = 0; i < p.size(); ++i) { if (i) o += ','; o += std::to_string(p[i].lat - y); o += ','; o += std::to_string(p[i].lon - x); y = p[i].lat; x = p[i].lon; }
    o += ']';
}

// ---------- Welche Ausschnitte berührt ein Objekt? ----------
// Wie Overpass: ein Punkt liegt darin oder eine Kante geht hindurch. Eine Fläche ganz drumherum zählt nicht.
static bool crosses(Pt p, Pt q, int64_t a, int64_t b) {
    const double s = a * H, n = s + H, w = b * W, e = w + W; double t0 = 0, t1 = 1; const double dy = q.lat - p.lat, dx = q.lon - p.lon;
    const double c[4][2] = {{-dy, p.lat - s}, {dy, n - p.lat}, {-dx, p.lon - w}, {dx, e - p.lon}};
    for (auto& k : c) { if (k[0] == 0) { if (k[1] < 0) return false; } else { const double r = k[1] / k[0]; if (k[0] < 0) t0 = std::max(t0, r); else t1 = std::min(t1, r); if (t0 > t1) return false; } }
    return true;
}
using Hit = std::map<std::pair<int64_t, int64_t>, uint32_t>; // Paket -> Bits
static void mark(Hit& h, int64_t a, int64_t b) { const int64_t A = fdiv(a, N), B = fdiv(b, N); h[{A, B}] |= 1u << ((a - A * N) * N + (b - B * N)); }
static void touch(Hit& h, const std::vector<Pt>& p) {
    for (size_t i = 0; i < p.size(); ++i) {
        const Pt u = p[i], v = p[i ? i - 1 : 0];
        // Untere Grenze gehört dazu, die obere auch: Punkte genau auf der Linie zählen zu beiden Seiten
        const int64_t a0 = fdiv(std::min(u.lat, v.lat) - 1, H), a1 = fdiv(std::max(u.lat, v.lat), H), b0 = fdiv(std::min(u.lon, v.lon) - 1, W), b1 = fdiv(std::max(u.lon, v.lon), W);
        if (a0 == a1 && b0 == b1) { mark(h, a0, b0); continue; }
        for (int64_t a = a0; a <= a1; ++a) for (int64_t b = b0; b <= b1; ++b) if (crosses(v, u, a, b)) mark(h, a, b);
    }
}
static double meters(double y1, double x1, double y2, double x2) { // Kugel wie bei Overpass
    const double g = M_PI / 180; double c = std::cos((y2 - y1) * g) + std::cos(y1 * g) * std::cos(y2 * g) * (std::cos((x2 - x1) * g) - 1);
    return std::acos(std::min(1.0, c)) * 2e7 / M_PI;
}

// ---------- Grenze des Gebiets ----------
struct Border {
    std::vector<std::vector<Pt>> rings;
    explicit Border(const char* file) {
        std::ifstream f(file); std::string l; bool in = false; std::getline(f, l);
        while (std::getline(f, l)) {
            std::istringstream s(l); std::string x, y; s >> x >> y; if (x.empty()) continue;
            if (x == "END") { in = false; continue; }
            if (!in) { in = true; rings.emplace_back(); continue; }
            rings.back().push_back({std::llround(std::stod(y) * 1e7), std::llround(std::stod(x) * 1e7)});
        }
        if (rings.empty() || rings[0].size() < 3) throw std::runtime_error("Grenze ist leer");
    }
    bool inside(int64_t y, int64_t x) const {
        bool c = false;
        for (auto& r : rings) for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++)
            if ((r[i].lat > y) != (r[j].lat > y) && double(x) < double(r[j].lon - r[i].lon) * double(y - r[i].lat) / double(r[j].lat - r[i].lat) + double(r[i].lon)) c = !c;
        return c;
    }
    Hit tiles() const { // Ausschnitte, die ganz oder teilweise im Gebiet liegen
        Hit h; int64_t s = INT64_MAX, n = INT64_MIN, w = INT64_MAX, e = INT64_MIN;
        for (auto& r : rings) for (auto& p : r) { s = std::min(s, p.lat); n = std::max(n, p.lat); w = std::min(w, p.lon); e = std::max(e, p.lon); mark(h, fdiv(p.lat, H), fdiv(p.lon, W)); }
        for (int64_t a = fdiv(s, H); a <= fdiv(n, H) + 1; ++a) for (int64_t b = fdiv(w, W); b <= fdiv(e, W) + 1; ++b)
            if (inside(a * H, b * W)) for (int i = 0; i < 2; ++i) for (int j = 0; j < 2; ++j) mark(h, a - i, b - j); // Ecke liegt darin, also alle vier Nachbarn
        return h;
    }
};

// ---------- Pakete ----------
static std::string pack(const std::string& s, int level) {
    z_stream z{}; if (deflateInit2(&z, level, Z_DEFLATED, 15 + 16, 9, Z_DEFAULT_STRATEGY) != Z_OK) throw std::runtime_error("gzip");
    std::string o(deflateBound(&z, s.size()) + 32, 0); z.next_in = (Bytef*)s.data(); z.avail_in = s.size(); z.next_out = (Bytef*)&o[0]; z.avail_out = o.size();
    if (deflate(&z, Z_FINISH) != Z_STREAM_END) throw std::runtime_error("gzip"); o.resize(z.total_out); deflateEnd(&z); return o;
}
static std::string unpack(const std::string& s) { // auch mehrere Teile hintereinander
    std::string o; size_t pos = 0; char b[65536];
    while (pos < s.size()) {
        z_stream z{}; inflateInit2(&z, 15 + 16); z.next_in = (Bytef*)s.data() + pos; z.avail_in = s.size() - pos; int r;
        do { z.next_out = (Bytef*)b; z.avail_out = sizeof b; r = inflate(&z, Z_NO_FLUSH); if (r != Z_OK && r != Z_STREAM_END) throw std::runtime_error("Zwischendatei defekt"); o.append(b, sizeof b - z.avail_out); } while (r != Z_STREAM_END);
        pos = s.size() - z.avail_in; inflateEnd(&z);
    }
    return o;
}
struct Pack { int64_t a, b; bool house; uint32_t in; std::string buf; bool spilled = false; uint64_t n = 0; };
struct Store {
    std::string dir; std::vector<Pack> packs; std::map<std::pair<int64_t, int64_t>, size_t> at; // Straßen auf at, Häuser auf at + 1
    Store(const std::string& d, const Hit& area) : dir(d) { for (auto& [k, m] : area) { at[k] = packs.size(); for (bool h : {false, true}) packs.push_back({k.first, k.second, h, m, "", false, 0}); } }
    std::string tmp(const Pack& p) const { return dir + "/tmp/" + name(p); }
    static std::string name(const Pack& p) { return std::to_string(p.a) + "_" + std::to_string(p.b) + (p.house ? "_h" : "") + ".bin"; }
    void add(const Hit& h, bool house, const std::string& json) {
        for (auto& [k, m] : h) {
            auto i = at.find(k); if (i == at.end()) continue; Pack& p = packs[i->second + house]; const uint32_t bits = m & p.in; if (!bits) continue;
            char b[16]; std::snprintf(b, sizeof b, "%x\t", bits); p.buf += b; p.buf += json; p.buf += '\n'; ++p.n; if (p.buf.size() > SPILL) spill(p);
        }
    }
    void spill(Pack& p) { const std::string z = pack(p.buf, 1); std::ofstream f(tmp(p), std::ios::binary | std::ios::app); f << z; if (!f.flush()) throw std::runtime_error("Speicherplatz reicht nicht"); p.spilled = true; p.buf.clear(); }
    void finish(const std::string& stand) {
        std::atomic<size_t> next{0}, files{0}, bytes{0}, big{0}; std::atomic<bool> bad{false}; std::vector<std::thread> th;
        for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t) th.emplace_back([&] {
            try {
                for (size_t i; !bad && (i = next++) < packs.size();) {
                    Pack& p = packs[i]; if (p.house && !p.n) continue; // Pakete ohne Häuser entfallen, Straßenpakete gibt es immer
                    char head[160]; std::snprintf(head, sizeof head, "{\"v\":1,\"a\":%lld,\"b\":%lld,\"s\":\"%s\",\"t\":\"%x\"}\n", (long long)p.a, (long long)p.b, stand.c_str(), p.in); std::string all = head;
                    if (p.spilled) { std::ifstream f(tmp(p), std::ios::binary); std::stringstream s; s << f.rdbuf(); all += unpack(s.str()); std::filesystem::remove(tmp(p)); }
                    all += p.buf; std::string().swap(p.buf); const std::string z = pack(all, 9);
                    std::ofstream f(dir + "/v1/" + name(p), std::ios::binary); f << z; if (!f.flush()) throw std::runtime_error("Speicherplatz reicht nicht");
                    ++files; bytes += z.size(); size_t o = big; while (z.size() > o && !big.compare_exchange_weak(o, z.size())) {}
                }
            } catch (const std::exception& e) { std::cerr << e.what() << "\n"; bad = true; }
        });
        for (auto& t : th) t.join(); if (bad) throw std::runtime_error("Pakete konnten nicht geschrieben werden");
        std::filesystem::remove_all(dir + "/tmp"); std::cout << "Dateien: " << files << ", zusammen " << bytes / 1000000 << " MB, größte " << big / 1000 << " KB\n";
    }
};

// ---------- Ablauf ----------
struct Need : osmium::handler::Handler { // 1. Durchgang: Welche Punkte brauchen wir?
    osmium::index::IdSetDense<osmium::unsigned_object_id_type> ids; uint64_t ways = 0;
    void way(const osmium::Way& w) { if (w.tags()["building"] || street(w.tags())) { ++ways; for (auto& n : w.nodes()) ids.set(n.positive_ref()); } }
};
using Index = osmium::index::map::SparseMmapArray<osmium::unsigned_object_id_type, osmium::Location>;
struct Build : osmium::handler::Handler { // 2. Durchgang. Reihenfolge wie bei Overpass: Punkte, dann Wege, jeweils nach Nummer
    const Need& need; Store& out; Index idx; bool sorted = false; uint64_t nodes = 0, roads = 0, houses = 0, gaps = 0, last = 0; std::vector<Pt> p; std::string j;
    Build(const Need& n, Store& s) : need(n), out(s) {}
    void node(const osmium::Node& n) {
        if (!n.location().valid()) return; if (need.ids.get(n.positive_id())) idx.set(n.positive_id(), n.location());
        if (n.tags().empty()) return; const bool pl = place(n.tags()), si = sight(n.tags()); if (!pl && !si) return;
        const Pt q{n.location().y(), n.location().x()}; Hit h; if (si) { p.assign(1, q); touch(h, p); }
        if (pl) {
            const int64_t a = fdiv(q.lat, H), b = fdiv(q.lon, W); const int64_t db = 1 + int64_t(7000 / (111000 * std::cos(std::min(85.0, std::abs(q.lat / 1e7) + 1) * M_PI / 180) * 0.024)) + 1;
            for (int64_t y = a - 6; y <= a + 6; ++y) for (int64_t x = b - db; x <= b + db; ++x) if (meters(q.lat / 1e7, q.lon / 1e7, (y + .5) * 0.015, (x + .5) * 0.024) <= 7000) mark(h, y, x);
        }
        ++nodes; j = "[\"n\"," + std::to_string(n.id()) + ","; tags(j, n.tags()); j += ','; p.assign(1, q); line(j, p); j += ']'; out.add(h, false, j);
    }
    void way(const osmium::Way& w) {
        if (!sorted) { idx.sort(); sorted = true; } if (w.positive_id() <= last) throw std::runtime_error("Auszug ist nicht nach Nummern sortiert"); last = w.positive_id();
        const bool house = w.tags()["building"], road = street(w.tags()); if (!house && !road) return;
        p.clear(); for (auto& n : w.nodes()) { const auto l = idx.get_noexcept(n.positive_ref()); if (l.valid()) p.push_back({l.y(), l.x()}); else ++gaps; }
        if (p.empty()) return; Hit h; touch(h, p);
        if (house) { ++houses; j = "[" + std::to_string(w.id()) + ","; line(j, p); j += ']'; out.add(h, true, j); }
        if (road) { ++roads; j = "[\"w\"," + std::to_string(w.id()) + ","; tags(j, w.tags()); j += ','; line(j, p); j += ']'; out.add(h, false, j); }
    }
};

int main(int c, char** v) {
    try {
        if (c != 5) throw std::runtime_error("Aufruf: karte AUSZUG.osm.pbf GRENZE.poly ZIELORDNER STAND");
        const std::string dir = v[3], stand = v[4]; for (char ch : stand) if (!std::isdigit((unsigned char)ch) && ch != '-') throw std::runtime_error("STAND muss ein Datum sein");
        std::filesystem::create_directories(dir + "/v1"); std::filesystem::create_directories(dir + "/tmp");
        const Border border(v[2]); const Hit area = border.tiles(); size_t tiles = 0; for (auto& [k, m] : area) tiles += __builtin_popcount(m);
        std::cout << "Ausschnitte: " << tiles << ", Pakete: " << area.size() << std::endl; Store store(dir, area);
        Need need; { osmium::io::Reader r(v[1], osmium::osm_entity_bits::way); osmium::apply(r, need); r.close(); } std::cout << "Wege: " << need.ways << ", Punkte: " << need.ids.size() << std::endl;
        { Build b(need, store); osmium::io::Reader r(v[1], osmium::osm_entity_bits::node | osmium::osm_entity_bits::way); osmium::apply(r, b); r.close();
          std::cout << "Orte und Sehenswertes: " << b.nodes << ", Straßen und Flächen: " << b.roads << ", Häuser: " << b.houses << ", fehlende Punkte: " << b.gaps << std::endl;
          std::ofstream(dir + "/stand.json") << "{\"stand\":\"" << stand << "\",\"ausschnitte\":" << tiles << ",\"pakete\":" << area.size() << ",\"strassen\":" << b.roads << ",\"haeuser\":" << b.houses << "}\n"; }
        store.finish(stand); return 0;
    } catch (const std::exception& e) { std::cerr << "Fehler: " << e.what() << "\n"; return 1; }
}
