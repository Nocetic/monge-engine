// Yüzey boyama: Orca'nın TriangleSelector'ı ve ModelVolume FacetsAnnotation'ları (supported_facets,
// seam_facets, mmu_segmentation_facets) üzerinde C arayüzü. libslic3r değiştirilmez; fırça, akıllı doldurma
// ve kova Orca'nın kendi seçicisiyle yapılır (üçgen bölme dahil), dilimleme Orca'daki gibi bu verileri okur
// ve 3MF'ye Orca/Bambu biçiminde (paint_supports, paint_seam, paint_color) yazılır.
//
// Boyama verisinin taşınabilir ikili biçimi (mc_paint_get / mc_paint_set; core/PROTOCOL.md):
//   "MPNT" | u32 sürüm (1) | u32 tür | u32 hacim sayısı
//   her model parçası hacmi için (nesnedeki sırayla):
//     u32 üçgen sayısı (doğrulama) | u32 kayıt sayısı n | n × (i32 üçgen, i32 bit başlangıcı) | u32 bit sayısı b
//     | ceil(b/8) bayt (bitler küçük-endian: bit i → bayt i/8, bit i%8)
// Kayıtlar ve bit dizisi Orca TriangleSelector::TriangleSplittingData ile birebirdir.

#include "monge_core.h"
#include "session_ext.hpp"

#include <libslic3r/AABBTreeIndirect.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/TriangleSelector.hpp>

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <optional>
#include <set>

using namespace Slic3r;

namespace monge {

struct PaintCache {
    std::shared_ptr<const TriangleMesh> mesh; // seçici bu ağa gösterici tutar; yaşadığı sürece geçerli
    std::unique_ptr<TriangleSelector> selector;
    AABBTreeIndirect::Tree3f tree;
    uint64_t timestamp = 0; // FacetsAnnotation zaman damgası (son eşitlemede)
};

} // namespace monge

namespace {

using namespace monge;

constexpr uint32_t kBlobVersion = 1;

bool valid_kind(int kind) { return kind >= MC_PAINT_SUPPORT && kind <= MC_PAINT_COLOR; }

FacetsAnnotation &facets_of(ModelVolume &v, int kind)
{
    switch (kind) {
    case MC_PAINT_SUPPORT: return v.supported_facets;
    case MC_PAINT_SEAM: return v.seam_facets;
    default: return v.mmu_segmentation_facets;
    }
}

/// Türün geçerli en büyük durumu: destek/dikiş zorla/engelle, renk 16 filament.
int max_state(int kind) { return kind == MC_PAINT_COLOR ? MC_PAINT_MAX_STATE : MC_PAINT_BLOCKER; }

ModelObject *object_of(mc_session &s, long id)
{
    const int i = scene_index(s, id);
    return i < 0 ? nullptr : scene_model(s).objects[size_t(i)];
}

std::vector<ModelVolume *> model_parts(const ModelObject &o)
{
    std::vector<ModelVolume *> out;
    for (ModelVolume *v : o.volumes)
        if (v->is_model_part()) out.push_back(v);
    return out;
}

/// Sahnede artık bulunmayan hacimlerin önbelleğini bırakır.
void drop_missing(mc_session &s)
{
    auto &map = ext(s).paint;
    if (map.empty()) return;
    std::set<size_t> alive;
    for (const ModelObject *o : scene_model(s).objects)
        for (const ModelVolume *v : o->volumes) alive.insert(v->id().id);
    for (auto it = map.begin(); it != map.end();)
        it = alive.count(it->first.first) ? std::next(it) : map.erase(it);
}

PaintCache &cache_for(mc_session &s, ModelVolume &v, int kind)
{
    auto &map = ext(s).paint;
    const auto key = std::make_pair(v.id().id, kind);
    FacetsAnnotation &facets = facets_of(v, kind);
    if (auto it = map.find(key); it != map.end() && it->second->mesh == v.mesh_ptr() && it->second->timestamp == facets.timestamp())
        return *it->second;
    auto cache = std::make_shared<PaintCache>();
    cache->mesh = v.mesh_ptr();
    cache->selector = std::make_unique<TriangleSelector>(*cache->mesh);
    if (!facets.empty()) cache->selector->deserialize(facets.get_data(), true, EnforcerBlockerType(max_state(kind)));
    cache->tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(cache->mesh->its.vertices, cache->mesh->its.indices);
    cache->timestamp = facets.timestamp();
    map[key] = cache;
    return *cache;
}

/// Seçicideki durumu hacmin boyamasına yazar ve önbelleği yeni zaman damgasıyla eşler.
void commit(PaintCache &cache, ModelVolume &v, int kind)
{
    FacetsAnnotation &facets = facets_of(v, kind);
    facets.set(*cache.selector);
    cache.timestamp = facets.timestamp();
}

struct RayHit {
    ModelVolume *volume = nullptr;
    int facet = -1;
    Vec3f point;        // ağ (hacim) koordinatı
    double t = 0;       // ışın parametresi (dünya ışınıyla aynı)
    Transform3d trafo;  // ağ → dünya
};

std::optional<RayHit> cast_ray(mc_session &s, ModelObject &object, int kind, const Vec3d &origin, const Vec3d &dir)
{
    std::optional<RayHit> best;
    const Transform3d instance = object.instances.front()->get_matrix();
    for (ModelVolume *v : model_parts(object)) {
        const Transform3d trafo = instance * v->get_matrix();
        const Transform3d inverse = trafo.inverse();
        const Vec3d local_origin = inverse * origin;
        const Vec3d local_dir = inverse.linear() * dir; // dünyadaki t ile aynı parametre
        PaintCache &cache = cache_for(s, *v, kind);
        igl::Hit<float> hit;
        if (!AABBTreeIndirect::intersect_ray_first_hit(cache.mesh->its.vertices, cache.mesh->its.indices, cache.tree, local_origin,
                                                       local_dir, hit))
            continue;
        if (hit.t <= 0 || (best && hit.t >= best->t)) continue;
        RayHit h;
        h.volume = v;
        h.facet = hit.id;
        h.point = (local_origin + local_dir * double(hit.t)).cast<float>();
        h.t = hit.t;
        h.trafo = trafo;
        best = h;
    }
    return best;
}

// --- İkili biçim ---

void put_u32(std::vector<unsigned char> &out, uint32_t v)
{
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
}

struct Reader {
    const unsigned char *p;
    size_t left;
    bool ok = true;
    uint32_t u32()
    {
        if (left < 4) { ok = false; return 0; }
        uint32_t v = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        p += 4;
        left -= 4;
        return v;
    }
    const unsigned char *bytes(size_t n)
    {
        if (left < n) { ok = false; return nullptr; }
        const unsigned char *r = p;
        p += n;
        left -= n;
        return r;
    }
};

/// Orca bit dizisinin bir üçgen kaydını, Orca'nın TriangleSelector::deserialize'ı gibi okur; sınır dışına
/// taşan ya da geçersiz durum içeren kayıtları reddeder (bozuk veri seçiciye hiç verilmez). leaves: yaprak
/// durumları (isteğe bağlı).
bool walk_triangle(const std::vector<bool> &bits, size_t start, size_t end, int max_state_value, std::vector<int> *leaves)
{
    size_t ibit = start;
    auto nibble = [&](int &out) {
        if (ibit + 4 > end) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) out |= int(bits[ibit++]) << i;
        return true;
    };
    // Açık çocuk sayaçları (derinlik öncelikli).
    std::vector<int> pending;
    size_t nodes = 0;
    while (true) {
        int code = 0;
        if (!nibble(code)) return false;
        if (++nodes > (1u << 22)) return false; // anormal derinlik/genişlik
        const int sides = code & 0b11;
        if (sides != 0) {
            // Orca Triangle::set_division: özel kenar 0–2; üç kenar bölünmüşse 0.
            const int special = code >> 2;
            if (special > 2 || (sides == 3 && special != 0)) return false;
            if (!pending.empty()) --pending.back();
            pending.push_back(sides + 1);
            continue;
        }
        int state = code >> 2;
        if ((code & 0b1100) == 0b1100) {
            int extra = 0;
            if (!nibble(extra)) return false;
            state = extra + 3;
        }
        if (state > max_state_value) return false;
        if (leaves) leaves->push_back(state);
        if (pending.empty()) return true; // bölünmemiş kök
        --pending.back();
        while (!pending.empty() && pending.back() == 0) pending.pop_back();
        if (pending.empty()) return true;
    }
}

bool validate(const TriangleSelector::TriangleSplittingData &data, size_t facet_count, int max_state_value)
{
    const auto &map = data.triangles_to_split;
    for (size_t k = 0; k < map.size(); ++k) {
        const auto &m = map[k];
        if (m.triangle_idx < 0 || size_t(m.triangle_idx) >= facet_count) return false;
        if (k > 0 && (m.triangle_idx <= map[k - 1].triangle_idx || m.bitstream_start_idx <= map[k - 1].bitstream_start_idx)) return false;
        if (m.bitstream_start_idx < 0 || size_t(m.bitstream_start_idx) >= data.bitstream.size()) return false;
        const size_t end = k + 1 < map.size() ? size_t(map[k + 1].bitstream_start_idx) : data.bitstream.size();
        if (!walk_triangle(data.bitstream, size_t(m.bitstream_start_idx), end, max_state_value, nullptr)) return false;
    }
    return map.empty() == data.bitstream.empty();
}

void encode_volume(std::vector<unsigned char> &out, const ModelVolume &v, const TriangleSelector::TriangleSplittingData &data)
{
    put_u32(out, uint32_t(v.mesh().its.indices.size()));
    put_u32(out, uint32_t(data.triangles_to_split.size()));
    for (const auto &m : data.triangles_to_split) {
        put_u32(out, uint32_t(m.triangle_idx));
        put_u32(out, uint32_t(m.bitstream_start_idx));
    }
    put_u32(out, uint32_t(data.bitstream.size()));
    std::vector<unsigned char> packed((data.bitstream.size() + 7) / 8, 0);
    for (size_t i = 0; i < data.bitstream.size(); ++i)
        if (data.bitstream[i]) packed[i / 8] |= static_cast<unsigned char>(1u << (i % 8));
    out.insert(out.end(), packed.begin(), packed.end());
}

/// Kaydı çözer ve doğrular. Hata metni boş değilse geçersiz.
std::vector<TriangleSelector::TriangleSplittingData> decode(const unsigned char *data, long bytes, int kind,
                                                            const std::vector<ModelVolume *> &parts, std::string &error)
{
    std::vector<TriangleSelector::TriangleSplittingData> out(parts.size());
    if (bytes == 0) return out; // temizle
    Reader r{data, size_t(bytes)};
    const unsigned char *magic = r.bytes(4);
    if (!magic || std::memcmp(magic, "MPNT", 4) != 0) { error = "Boyama verisi tanınmadı"; return {}; }
    const uint32_t version = r.u32(), stored_kind = r.u32(), volumes = r.u32();
    if (!r.ok || version != kBlobVersion) { error = "Boyama verisi sürümü desteklenmiyor"; return {}; }
    if (int(stored_kind) != kind) { error = "Boyama verisi başka bir türe ait"; return {}; }
    if (volumes != parts.size()) { error = "Boyama verisi bu nesnenin parçalarıyla eşleşmiyor"; return {}; }
    for (size_t k = 0; k < parts.size(); ++k) {
        const uint32_t facets = r.u32(), splits = r.u32();
        if (!r.ok || facets != parts[k]->mesh().its.indices.size()) { error = "Boyama verisi bu nesnenin üçgen sayısıyla eşleşmiyor"; return {}; }
        if (splits > facets) { error = "Boyama verisi bozuk"; return {}; }
        auto &d = out[k];
        d.triangles_to_split.reserve(splits);
        for (uint32_t i = 0; i < splits; ++i) {
            const int32_t tri = int32_t(r.u32()), start = int32_t(r.u32());
            d.triangles_to_split.emplace_back(tri, start);
        }
        const uint32_t bits = r.u32();
        const unsigned char *packed = r.bytes((size_t(bits) + 7) / 8);
        if (!r.ok) { error = "Boyama verisi eksik"; return {}; }
        d.bitstream.resize(bits);
        for (uint32_t i = 0; i < bits; ++i) d.bitstream[i] = (packed[i / 8] >> (i % 8)) & 1;
        if (!validate(d, facets, max_state(kind))) { error = "Boyama verisi bozuk"; return {}; }
        d.reset_used_states();
        if (!d.bitstream.empty()) d.update_used_states(0);
    }
    if (r.left != 0) { error = "Boyama verisinin sonunda fazladan bayt var"; return {}; }
    return out;
}

/// Özgün üçgen başına özet durum (bölünmüş ve karışık: 255).
void summarize(const TriangleSelector::TriangleSplittingData &data, size_t facet_count, std::vector<unsigned char> &out)
{
    const size_t base = out.size();
    out.resize(base + facet_count, MC_PAINT_NONE);
    const auto &map = data.triangles_to_split;
    std::vector<int> leaves;
    for (size_t k = 0; k < map.size(); ++k) {
        const size_t end = k + 1 < map.size() ? size_t(map[k + 1].bitstream_start_idx) : data.bitstream.size();
        leaves.clear();
        if (!walk_triangle(data.bitstream, size_t(map[k].bitstream_start_idx), end, MC_PAINT_MAX_STATE, &leaves) || leaves.empty())
            continue;
        const bool uniform = std::all_of(leaves.begin(), leaves.end(), [&](int st) { return st == leaves.front(); });
        out[base + size_t(map[k].triangle_idx)] = uniform ? static_cast<unsigned char>(leaves.front()) : 255;
    }
}

int fail_int(mc_session *s, const std::string &message)
{
    if (s) set_error(*s, message);
    return -1;
}

} // namespace

namespace monge {

void drop_stale_paint_caches(mc_session &s) { drop_missing(s); }

} // namespace monge

extern "C" {

int mc_paint_stroke(mc_session *s, long id, const mc_paint_brush *brush, const mc_ray *rays, int count)
{
    if (!s || !brush || (count > 0 && !rays) || count < 0) return fail_int(s, "Geçersiz bağımsız değişken");
    if (!valid_kind(brush->kind)) return fail_int(s, "Bilinmeyen boyama türü");
    if (brush->state < 0 || brush->state > max_state(brush->kind)) return fail_int(s, "Geçersiz boyama durumu");
    ModelObject *object = object_of(*s, id);
    if (!object) return fail_int(s, "Nesne bulunamadı");
    try {
        drop_missing(*s);
        SessionExt &e = ext(*s);
        const auto state = EnforcerBlockerType(brush->state);
        const Vec3d camera(brush->camera[0], brush->camera[1], brush->camera[2]);
        const float radius = float(std::clamp(brush->radius, 0.05, 200.0));
        const float overhang = float(std::clamp(brush->overhang_angle, 0.0, 89.9));
        const float fill_angle = float(std::clamp(brush->fill_angle, 0.0, 180.0));
        const TriangleSelector::ClippingPlane no_clipping;
        if (!brush->continue_stroke || e.stroke.object != id || e.stroke.kind != brush->kind) e.stroke = {};
        std::set<std::pair<ModelVolume *, PaintCache *>> touched;
        int hits = 0;
        for (int i = 0; i < count; ++i) {
            const mc_ray &ray = rays[i];
            const Vec3d dir(ray.dx, ray.dy, ray.dz);
            if (dir.norm() < 1e-12) continue;
            const std::optional<RayHit> hit = cast_ray(*s, *object, brush->kind, Vec3d(ray.ox, ray.oy, ray.oz), dir);
            if (!hit) { e.stroke = {}; continue; } // nesneden çıkınca çizgi kopar
            ++hits;
            PaintCache &cache = cache_for(*s, *hit->volume, brush->kind);
            const Vec3f eye = (hit->trafo.inverse() * camera).cast<float>();
            Transform3d no_translate = hit->trafo;
            no_translate.translation() = Vec3d::Zero();
            switch (brush->brush) {
            case MC_BRUSH_CIRCLE:
            case MC_BRUSH_SPHERE: {
                const auto type = brush->brush == MC_BRUSH_SPHERE ? TriangleSelector::SPHERE : TriangleSelector::CIRCLE;
                std::unique_ptr<TriangleSelector::Cursor> cursor;
                if (e.stroke.valid && e.stroke.object == id && e.stroke.volume == hit->volume->id().id &&
                    (e.stroke.last - hit->point).norm() > 1e-6f)
                    cursor = TriangleSelector::DoublePointCursor::cursor_factory(e.stroke.last, hit->point, eye, radius, type, hit->trafo, no_clipping);
                else
                    cursor = TriangleSelector::SinglePointCursor::cursor_factory(hit->point, eye, radius, type, hit->trafo, no_clipping);
                cache.selector->select_patch(hit->facet, std::move(cursor), state, no_translate, true, overhang);
                break;
            }
            case MC_BRUSH_SMART_FILL:
                cache.selector->seed_fill_select_triangles(hit->point, hit->facet, no_translate, no_clipping, fill_angle, overhang, true);
                cache.selector->seed_fill_apply_on_triangles(state);
                break;
            case MC_BRUSH_BUCKET:
                cache.selector->bucket_fill_select_triangles(hit->point, hit->facet, no_clipping, fill_angle, true, true);
                cache.selector->seed_fill_apply_on_triangles(state);
                break;
            case MC_BRUSH_TRIANGLE:
                // Orca "üçgen" aracı: yayılmayan kova; yalnızca isabet eden (alt) üçgen.
                cache.selector->bucket_fill_select_triangles(hit->point, hit->facet, no_clipping, -1.f, false, true);
                cache.selector->seed_fill_apply_on_triangles(state);
                break;
            default: return fail_int(s, "Bilinmeyen fırça");
            }
            e.stroke.valid = true;
            e.stroke.object = id;
            e.stroke.kind = brush->kind;
            e.stroke.volume = hit->volume->id().id;
            e.stroke.last = hit->point;
            touched.insert({hit->volume, &cache});
        }
        for (auto [volume, cache] : touched) commit(*cache, *volume, brush->kind);
        return hits;
    } catch (const std::exception &ex) {
        return fail_int(s, std::string("Boyanamadı: ") + ex.what());
    }
}

long mc_paint_mesh(mc_session *s, long id, int kind, mc_paint_triangle **out)
{
    if (!s || !out || !valid_kind(kind)) return fail_int(s, "Geçersiz bağımsız değişken");
    *out = nullptr;
    ModelObject *object = object_of(*s, id);
    if (!object) return fail_int(s, "Nesne bulunamadı");
    try {
        drop_missing(*s);
        std::vector<mc_paint_triangle> triangles;
        std::vector<indexed_triangle_set> per_state;
        for (ModelVolume *v : model_parts(*object)) {
            FacetsAnnotation &facets = facets_of(*v, kind);
            if (facets.empty()) continue;
            const auto key = std::make_pair(v->id().id, kind);
            auto &map = ext(*s).paint;
            if (auto it = map.find(key); it != map.end() && it->second->mesh == v->mesh_ptr() && it->second->timestamp == facets.timestamp())
                it->second->selector->get_facets(per_state);
            else
                facets.get_facets(*v, per_state);
            const Transform3f m = v->get_matrix().cast<float>();
            for (size_t st = 1; st < per_state.size(); ++st) {
                const indexed_triangle_set &its = per_state[st];
                for (const auto &face : its.indices) {
                    mc_paint_triangle t {};
                    for (int k = 0; k < 3; ++k) {
                        const Vec3f p = m * its.vertices[face[k]];
                        t.v[k * 3] = p.x();
                        t.v[k * 3 + 1] = p.y();
                        t.v[k * 3 + 2] = p.z();
                    }
                    t.state = static_cast<unsigned char>(st);
                    triangles.push_back(t);
                }
            }
        }
        if (!triangles.empty()) {
            *out = static_cast<mc_paint_triangle *>(std::malloc(triangles.size() * sizeof(mc_paint_triangle)));
            std::memcpy(*out, triangles.data(), triangles.size() * sizeof(mc_paint_triangle));
        }
        return long(triangles.size());
    } catch (const std::exception &ex) {
        return fail_int(s, std::string("Boyama okunamadı: ") + ex.what());
    }
}

long mc_paint_get(mc_session *s, long id, int kind, unsigned char **out)
{
    if (!s || !out || !valid_kind(kind)) return fail_int(s, "Geçersiz bağımsız değişken");
    *out = nullptr;
    ModelObject *object = object_of(*s, id);
    if (!object) return fail_int(s, "Nesne bulunamadı");
    const std::vector<ModelVolume *> parts = model_parts(*object);
    std::vector<unsigned char> blob = {'M', 'P', 'N', 'T'};
    put_u32(blob, kBlobVersion);
    put_u32(blob, uint32_t(kind));
    put_u32(blob, uint32_t(parts.size()));
    for (ModelVolume *v : parts) encode_volume(blob, *v, facets_of(*v, kind).get_data());
    *out = static_cast<unsigned char *>(std::malloc(blob.size()));
    std::memcpy(*out, blob.data(), blob.size());
    return long(blob.size());
}

mc_status mc_paint_set(mc_session *s, long id, int kind, const unsigned char *data, long bytes)
{
    if (!s || !valid_kind(kind) || bytes < 0 || (bytes > 0 && !data)) {
        if (s) set_error(*s, "Geçersiz bağımsız değişken");
        return MC_ERROR;
    }
    ModelObject *object = object_of(*s, id);
    if (!object) { set_error(*s, "Nesne bulunamadı"); return MC_ERROR; }
    const std::vector<ModelVolume *> parts = model_parts(*object);
    std::string error;
    std::vector<TriangleSelector::TriangleSplittingData> decoded = decode(data, bytes, kind, parts, error);
    if (!error.empty()) { set_error(*s, error); return MC_INVALID_VALUE; }
    for (size_t k = 0; k < parts.size(); ++k) {
        FacetsAnnotation &facets = facets_of(*parts[k], kind);
        if (facets.get_data() == decoded[k]) continue; // aynı: zaman damgası değişmesin (dilim geçersizlenmesin)
        if (decoded[k].triangles_to_split.empty()) facets.reset();
        else facets.set_data(std::move(decoded[k]));
    }
    drop_missing(*s);
    return MC_OK;
}

long mc_paint_get_states(mc_session *s, long id, int kind, unsigned char **out)
{
    if (!s || !out || !valid_kind(kind)) return fail_int(s, "Geçersiz bağımsız değişken");
    *out = nullptr;
    ModelObject *object = object_of(*s, id);
    if (!object) return fail_int(s, "Nesne bulunamadı");
    std::vector<unsigned char> states;
    for (ModelVolume *v : model_parts(*object)) summarize(facets_of(*v, kind).get_data(), v->mesh().its.indices.size(), states);
    *out = static_cast<unsigned char *>(std::malloc(std::max<size_t>(states.size(), 1)));
    if (!states.empty()) std::memcpy(*out, states.data(), states.size());
    return long(states.size());
}

mc_status mc_paint_set_states(mc_session *s, long id, int kind, const unsigned char *states, long count)
{
    if (!s || !valid_kind(kind) || count < 0 || (count > 0 && !states)) {
        if (s) set_error(*s, "Geçersiz bağımsız değişken");
        return MC_ERROR;
    }
    ModelObject *object = object_of(*s, id);
    if (!object) { set_error(*s, "Nesne bulunamadı"); return MC_ERROR; }
    const std::vector<ModelVolume *> parts = model_parts(*object);
    size_t total = 0;
    for (ModelVolume *v : parts) total += v->mesh().its.indices.size();
    if (size_t(count) != total) { set_error(*s, "Durum sayısı üçgen sayısına eşit olmalı (" + std::to_string(total) + ")"); return MC_INVALID_VALUE; }
    for (long i = 0; i < count; ++i)
        if (states[i] > max_state(kind)) { set_error(*s, "Geçersiz boyama durumu"); return MC_INVALID_VALUE; }
    try {
        size_t offset = 0;
        for (ModelVolume *v : parts) {
            PaintCache &cache = cache_for(*s, *v, kind);
            cache.selector->reset();
            const size_t n = v->mesh().its.indices.size();
            for (size_t f = 0; f < n; ++f)
                if (states[offset + f] != MC_PAINT_NONE) cache.selector->set_facet(int(f), EnforcerBlockerType(states[offset + f]));
            offset += n;
            commit(cache, *v, kind);
        }
        return MC_OK;
    } catch (const std::exception &ex) {
        set_error(*s, std::string("Boyanamadı: ") + ex.what());
        return MC_ERROR;
    }
}

mc_status mc_paint_facets(mc_session *s, long id, int kind, const int *facets, long count, int state)
{
    if (!s || !valid_kind(kind) || count < 0 || (count > 0 && !facets)) {
        if (s) set_error(*s, "Geçersiz bağımsız değişken");
        return MC_ERROR;
    }
    if (state < 0 || state > max_state(kind)) { set_error(*s, "Geçersiz boyama durumu"); return MC_INVALID_VALUE; }
    ModelObject *object = object_of(*s, id);
    if (!object) { set_error(*s, "Nesne bulunamadı"); return MC_ERROR; }
    const std::vector<ModelVolume *> parts = model_parts(*object);
    std::vector<size_t> offsets;
    size_t total = 0;
    for (ModelVolume *v : parts) { offsets.push_back(total); total += v->mesh().its.indices.size(); }
    for (long i = 0; i < count; ++i)
        if (facets[i] < 0 || size_t(facets[i]) >= total) {
            set_error(*s, "Geçersiz üçgen numarası: " + std::to_string(facets[i]) + " (" + std::to_string(total) + " üçgen)");
            return MC_INVALID_VALUE;
        }
    try {
        drop_missing(*s);
        std::vector<char> touched(parts.size(), 0);
        for (long i = 0; i < count; ++i) {
            const size_t f = size_t(facets[i]);
            const size_t part = size_t(std::upper_bound(offsets.begin(), offsets.end(), f) - offsets.begin()) - 1;
            cache_for(*s, *parts[part], kind).selector->set_facet(int(f - offsets[part]), EnforcerBlockerType(state));
            touched[part] = 1;
        }
        for (size_t p = 0; p < parts.size(); ++p)
            if (touched[p]) commit(cache_for(*s, *parts[p], kind), *parts[p], kind);
        return MC_OK;
    } catch (const std::exception &ex) {
        set_error(*s, std::string("Boyanamadı: ") + ex.what());
        return MC_ERROR;
    }
}

long mc_paint_height_range(mc_session *s, long id, int kind, double z_from, double z_to, int state)
{
    if (!s || !valid_kind(kind)) return fail_int(s, "Geçersiz bağımsız değişken");
    if (state < 0 || state > max_state(kind)) return fail_int(s, "Geçersiz boyama durumu");
    ModelObject *object = object_of(*s, id);
    if (!object) return fail_int(s, "Nesne bulunamadı");
    if (z_to < z_from) std::swap(z_from, z_to);
    try {
        drop_missing(*s);
        const Transform3d instance = object->instances.front()->get_matrix();
        const TriangleSelector::ClippingPlane no_clipping;
        long touched = 0;
        for (ModelVolume *v : model_parts(*object)) {
            const Transform3d trafo = instance * v->get_matrix();
            Transform3d no_translate = trafo;
            no_translate.translation() = Vec3d::Zero();
            const indexed_triangle_set &its = v->mesh().its;
            std::vector<float> z(its.vertices.size());
            for (size_t i = 0; i < its.vertices.size(); ++i) z[i] = float((trafo * its.vertices[i].cast<double>()).z());
            std::vector<char> in_band(its.indices.size(), 0);
            size_t count = 0;
            for (size_t f = 0; f < its.indices.size(); ++f) {
                const Vec3i32 &t = its.indices[f];
                const float lo = std::min({ z[t[0]], z[t[1]], z[t[2]] }), hi = std::max({ z[t[0]], z[t[1]], z[t[2]] });
                if (hi >= z_from && lo <= z_to) { in_band[f] = 1; ++count; }
            }
            if (count == 0) continue;
            touched += long(count);
            // Orca arayüzü tek tohumla yayar; bant birden çok kopuk bölgeye düşebileceği için her bağlı bölge ayrı tohumlanır.
            const std::vector<Vec3i32> neighbors = its_face_neighbors(its);
            std::vector<char> seen(its.indices.size(), 0);
            PaintCache &cache = cache_for(*s, *v, kind);
            const Vec3f eye = (trafo.inverse() * Vec3d(0, 0, 1e5)).cast<float>();
            std::vector<int> stack;
            for (size_t f = 0; f < its.indices.size(); ++f) {
                if (!in_band[f] || seen[f]) continue;
                stack.assign(1, int(f));
                seen[f] = 1;
                while (!stack.empty()) {
                    const int g = stack.back();
                    stack.pop_back();
                    for (int k = 0; k < 3; ++k) {
                        const int n = neighbors[size_t(g)][k];
                        if (n >= 0 && in_band[size_t(n)] && !seen[size_t(n)]) { seen[size_t(n)] = 1; stack.push_back(n); }
                    }
                }
                auto cursor = TriangleSelector::SinglePointCursor::cursor_factory(float(z_from), eye, float(z_to - z_from), trafo, no_clipping);
                cache.selector->select_patch(int(f), std::move(cursor), EnforcerBlockerType(state), no_translate, true);
            }
            commit(cache, *v, kind);
        }
        return touched;
    } catch (const std::exception &ex) {
        return fail_int(s, std::string("Boyanamadı: ") + ex.what());
    }
}

long mc_paint_fill_overhangs(mc_session *s, long id, double threshold_deg, int state)
{
    if (!s || state < MC_PAINT_ENFORCER || state > MC_PAINT_BLOCKER) return fail_int(s, "Geçersiz bağımsız değişken");
    ModelObject *object = object_of(*s, id);
    if (!object) return fail_int(s, "Nesne bulunamadı");
    try {
        // Orca/PrusaSlicer GLGizmoFdmSupports::select_facets_by_angle ile aynı ölçüt: yüz normali dünya aşağı
        // yönüne eşik açısından yakınsa (eğimi yataydan eşikten az olan çıkıntı) boyanır.
        const float threshold = float(Geometry::deg2rad(std::clamp(threshold_deg, 0.0, 90.0)));
        long painted = 0;
        for (ModelVolume *v : model_parts(*object)) {
            const Transform3d trafo = object->instances.front()->get_matrix_no_offset() * v->get_matrix_no_offset();
            const Vec3f down = (trafo.inverse() * (-Vec3d::UnitZ())).cast<float>().normalized();
            const Vec3f limit = (trafo.inverse() * Vec3d(std::sin(threshold), 0, -std::cos(threshold))).cast<float>().normalized();
            const float dot_limit = limit.dot(down);
            PaintCache &cache = cache_for(*s, *v, MC_PAINT_SUPPORT);
            // Yalnızca boyanmamış (ve bölünmemiş) üçgenler: mevcut boyamaya dokunulmaz.
            std::vector<unsigned char> summary;
            summarize(v->supported_facets.get_data(), v->mesh().its.indices.size(), summary);
            const indexed_triangle_set &its = v->mesh().its;
            for (size_t f = 0; f < its.indices.size(); ++f) {
                if (summary[f] != MC_PAINT_NONE) continue;
                if (its_face_normal(its, int(f)).dot(down) > dot_limit) {
                    cache.selector->set_facet(int(f), EnforcerBlockerType(state));
                    ++painted;
                }
            }
            commit(cache, *v, MC_PAINT_SUPPORT);
        }
        return painted;
    } catch (const std::exception &ex) {
        return fail_int(s, std::string("Boyanamadı: ") + ex.what());
    }
}

mc_status mc_paint_remove_filament(mc_session *s, long id, int filament, int replace)
{
    if (!s || filament < 1 || filament > MC_PAINT_MAX_STATE || replace < 0 || replace > MC_PAINT_MAX_STATE) {
        if (s) set_error(*s, "Geçersiz bağımsız değişken");
        return MC_ERROR;
    }
    ModelObject *object = object_of(*s, id);
    if (!object) { set_error(*s, "Nesne bulunamadı"); return MC_ERROR; }
    try {
        for (ModelVolume *v : model_parts(*object)) {
            FacetsAnnotation &facets = v->mmu_segmentation_facets;
            if (facets.empty()) continue;
            PaintCache &cache = cache_for(*s, *v, MC_PAINT_COLOR);
            // Orca TriangleSelector::deserialize: silinen filament replace olur, büyükler bir azalır.
            cache.selector->deserialize(facets.get_data(), true, EnforcerBlockerType::ExtruderMax, EnforcerBlockerType(filament),
                                        EnforcerBlockerType(replace));
            commit(cache, *v, MC_PAINT_COLOR);
        }
        return MC_OK;
    } catch (const std::exception &ex) {
        set_error(*s, std::string("Renk boyası güncellenemedi: ") + ex.what());
        return MC_ERROR;
    }
}

char *mc_paint_info(mc_session *s, long id)
{
    if (!s) return nullptr;
    ModelObject *object = object_of(*s, id);
    if (!object) { set_error(*s, "Nesne bulunamadı"); return nullptr; }
    nlohmann::ordered_json out = nlohmann::ordered_json::object();
    const char *names[] = {"support", "seam", "color"};
    for (int kind = MC_PAINT_SUPPORT; kind <= MC_PAINT_COLOR; ++kind) {
        std::set<int> used;
        bool painted = false;
        for (ModelVolume *v : model_parts(*object)) {
            const auto &data = facets_of(*v, kind).get_data();
            if (data.triangles_to_split.empty()) continue;
            painted = true;
            for (auto st : TriangleSelector::extract_used_facet_states(data))
                if (st != EnforcerBlockerType::NONE) used.insert(int(st));
        }
        out[names[kind]] = {{"painted", painted && !used.empty()}, {"states", std::vector<int>(used.begin(), used.end())}};
    }
    const std::string text = out.dump();
    char *raw = static_cast<char *>(std::malloc(text.size() + 1));
    std::memcpy(raw, text.c_str(), text.size() + 1);
    return raw;
}

} // extern "C"
