// Monge Core C arayüzünün uygulaması. Bkz. include/monge_core.h.
// Dilimleme adımları Orca CLI'nin (src/OrcaSlicer.cpp) tek tabla akışını izler:
// yapılandırma birleştirme → model yükleme ve yerleştirme → Print::apply → validate → process → export_gcode.

#include "monge_core.h"
#include "print_dependencies.hpp"
#include "layer_profile.hpp"
#include "session_ext.hpp"

#include <libslic3r/libslic3r.h>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/GCode/GCodeProcessor.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/ModelArrange.hpp>
#include <libslic3r/Orient.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/GCode/ThumbnailData.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <libslic3r/CutUtils.hpp>
#include <libslic3r/ClipperUtils.hpp>
#include <libslic3r/TriangleMeshSlicer.hpp>
#include <libslic3r/calib.hpp>
#include "libslic3r_version.h"

#include <nlohmann/json.hpp>

#include <boost/filesystem.hpp>

#include <atomic>
#include <ctime>
#include <functional>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <algorithm>
#include <set>
#include <vector>

using namespace Slic3r;
// Slic3r ad alanında da bir `json` takma adı var; çakışmasın diye ayrı ad.
using ojson = nlohmann::ordered_json;

struct mc_session {
    DynamicPrintConfig base[3];  // profillerden yüklenen değerler
    DynamicPrintConfig edits[3]; // bu oturumdaki değişiklikler
    std::string last_error;

    std::vector<mc_segment> last_segments; // son başarılı dilimlemenin takım yolları

    // Tabla sahnesi: nesne başına tek örnek (instance). scene_ids[i] ↔ scene.objects[i].
    Model scene;
    std::vector<long> scene_ids;
    long next_scene_id = 1;

    // Kalibrasyon kulesi parametreleri (Print::set_calib_params).
    Calib_Params calib;

    // G-code'a gömülecek küçük resimler (arayüzün çizdiği; RGBA, satırlar alttan üste). Profilin
    // "thumbnails" ayarındaki her boyut için birebir eşleşen, yoksa en büyüğünden ölçeklenen verilir;
    // biçime (PNG/JPG/QOI/COLPIC/BTT_TFT) Orca kodlar.
    std::vector<ThumbnailData> thumbnails;

    // Sahne dilimlemesi için kalıcı Print (artımlı dilimleme): Print::apply yalnızca değişen ayar ve
    // nesnelerin etkilediği adımları geçersiz kılar, process() yalnızca onları yeniden hesaplar (Orca'nın
    // arayüzündeki arka plan dilimlemesiyle aynı). Kalibrasyon modu değişince ya da sahne boşalınca sıfırlanır.
    std::unique_ptr<Print> scene_print;
    std::string scene_print_calib;

    std::mutex print_mutex;
    Print *active_print = nullptr;
    std::atomic<bool> cancel_requested { false };

    // Yüzey boyama ve çoklu filament durumu (painting.cpp, multimaterial.cpp).
    monge::SessionExt ext;
};

namespace {

/// İstenen boyutlarda küçük resim: birebir eşleşen, yoksa en büyük resimden en yakın komşu ile ölçeklenmiş.
ThumbnailsList thumbnails_for(const std::vector<ThumbnailData> &available, const ThumbnailsParams &params)
{
    ThumbnailsList out;
    for (const Vec2d &size : params.sizes) {
        const unsigned w = unsigned(std::lround(size.x())), h = unsigned(std::lround(size.y()));
        if (w == 0 || h == 0) continue;
        const ThumbnailData *exact = nullptr, *largest = nullptr;
        for (const ThumbnailData &t : available) {
            if (!t.is_valid()) continue;
            if (t.width == w && t.height == h) exact = &t;
            if (!largest || t.width * t.height > largest->width * largest->height) largest = &t;
        }
        if (exact) { out.push_back(*exact); continue; }
        if (!largest) continue;
        ThumbnailData scaled;
        scaled.set(w, h);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const unsigned sx = std::min(largest->width - 1, x * largest->width / w);
                const unsigned sy = std::min(largest->height - 1, y * largest->height / h);
                std::memcpy(&scaled.pixels[(size_t(y) * w + x) * 4], &largest->pixels[(size_t(sy) * largest->width + sx) * 4], 4);
            }
        out.push_back(std::move(scaled));
    }
    return out;
}

const char *scope_name(int scope)
{
    switch (scope) {
    case MC_SCOPE_PRINTER: return "printer";
    case MC_SCOPE_PRINT: return "print";
    case MC_SCOPE_FILAMENT: return "filament";
    }
    return "unknown";
}

bool valid_scope(int scope) { return scope >= MC_SCOPE_PRINTER && scope <= MC_SCOPE_FILAMENT; }

char *dup_string(const std::string &s)
{
    char *out = static_cast<char *>(std::malloc(s.size() + 1));
    std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

mc_status fail(mc_session *s, const std::string &message, mc_status status = MC_ERROR)
{
    if (s) s->last_error = message;
    return status;
}

// Kapsamın geçerli değerleri: profil + değişiklikler.
DynamicPrintConfig effective(const mc_session &s, int scope)
{
    DynamicPrintConfig c = s.base[scope];
    c.apply(s.edits[scope], true);
    return c;
}

// Orca'nın statik varsayılan yapılandırmasındaki (FullPrintConfig) genel enum seçenekleri, varsayılan
// değeri set() ile kopyaladığı için anahtar tablosunu (keys_map) taşımaz. Değerler doğru kalır ama
// serileştirme boş metin üretir; bu, G-code yorum bloğunda ve 3MF proje ayarlarında [""] olarak çıkar ve
// Orca dosyayı açınca boş vektörler oluşur. Tablolar ayar tanımlarından geri yüklenir.
void restore_enum_keys(DynamicPrintConfig &c)
{
    for (const std::string &key : c.keys()) {
        const ConfigOptionDef *def = print_config_def.get(key);
        if (!def || !def->enum_keys_map) continue;
        ConfigOption *opt = c.option(key);
        if (auto *v = dynamic_cast<ConfigOptionEnumsGeneric *>(opt); v && !v->keys_map) v->keys_map = def->enum_keys_map;
        else if (auto *n = dynamic_cast<ConfigOptionEnumsGenericNullable *>(opt); n && !n->keys_map) n->keys_map = def->enum_keys_map;
        else if (auto *e = dynamic_cast<ConfigOptionEnumGeneric *>(opt); e && !e->keys_map) e->keys_map = def->enum_keys_map;
    }
}

// Yazıcının varsayılan tabla tipi: Orca 2.4.2 Preset::get_default_bed_type ile aynı kural. Makine profilindeki
// default_bed_type sayıysa (> 0) o tip, değilse High Temp; Bambu X1 Carbon / X1 / X1E Cool Plate; diğer her yazıcı
// High Temp Plate (pürüzsüz PEI). Tabla tipi profillerde değil projede durur; Orca arayüzü yazıcı seçilince bu
// varsayılanı projeye yazar. Yazılmazsa motor yapılandırma varsayılanına (Cool Plate, PLA'da 35 °C) düşerdi.
BedType default_bed_type(const DynamicPrintConfig &c)
{
    if (const auto *o = c.option<ConfigOptionString>("default_bed_type"); o && !o->value.empty()) {
        const int v = std::atoi(o->value.c_str());
        return v > 0 && v < btCount ? BedType(v) : btPEI;
    }
    const std::string model = c.opt_string("printer_model");
    if (model == "Bambu Lab X1 Carbon" || model == "Bambu Lab X1" || model == "Bambu Lab X1E") return btPC;
    return btPEI;
}

// Motor varsayılanları üzerine yazıcı, baskı ve filament değerleri (Orca'daki sıra). with_edits=false:
// yalnızca yüklü profiller (kullanıcı değişiklikleri olmadan). Tabla tipi hiçbir kapsamda verilmemişse
// yazıcının varsayılanı kullanılır (default_bed_type).
DynamicPrintConfig merged(const mc_session &s, bool with_edits = true)
{
    DynamicPrintConfig c = DynamicPrintConfig::full_print_config();
    bool bed_type_given = false;
    for (int scope : { MC_SCOPE_PRINTER, MC_SCOPE_PRINT, MC_SCOPE_FILAMENT }) {
        c.apply(with_edits ? effective(s, scope) : s.base[scope], true);
        bed_type_given = bed_type_given || s.base[scope].has("curr_bed_type") || (with_edits && s.edits[scope].has("curr_bed_type"));
    }
    if (!bed_type_given) c.set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(default_bed_type(c)));
    c.normalize_fdm();
    restore_enum_keys(c);
    return c;
}

// Model dosyasını yükler ve dilimlemedekiyle aynı biçimde tablaya yerleştirir (önizleme ve
// dilimleme aynı yerleşimi görsün diye tek yerde).
Model prepare_model(const std::string &path, const DynamicPrintConfig &config)
{
    Model model = Model::read_from_file(path, nullptr, nullptr, LoadStrategy::AddDefaultInstances | LoadStrategy::LoadModel);
    if (model.objects.empty()) throw Slic3r::RuntimeError("Modelde nesne yok");
    for (ModelObject *object : model.objects)
        object->ensure_on_bed();
    const auto &bed = config.option<ConfigOptionPoints>("printable_area")->values;
    model.center_instances_around_point(BoundingBoxf(bed).center());
    return model;
}

// Önizleme sadeleştirme toleransı (mm). Çizgi genişliğinin ~1/40'ı; görüntüde fark edilmez.
constexpr float kPreviewTolerance = 0.01f;

// Aynı katman, rol, genişlik ve yükseklikteki ardışık ekstrüzyon parçalarını tek çoklu çizgi
// sayıp Ramer–Douglas–Peucker ile sadeleştirir. Gyroid gibi eğrilerde parça sayısını büyük ölçüde
// azaltır; boş hareketlere ve G-code'a dokunmaz (yalnızca önizleme verisi).
std::vector<mc_segment> simplify_segments(const std::vector<mc_segment> &in, float tolerance)
{
    auto same_run = [](const mc_segment &a, const mc_segment &b) {
        return a.role != MC_ROLE_TRAVEL && b.role == a.role && b.layer == a.layer &&
               b.x0 == a.x1 && b.y0 == a.y1 && b.z0 == a.z1 && b.z1 == a.z1 &&
               std::abs(b.width - a.width) < 1e-4f && std::abs(b.height - a.height) < 1e-4f;
    };
    auto point = [&](size_t run_start, size_t k) {
        // k = 0: ilk parçanın başı; k > 0: (run_start + k - 1). parçanın sonu
        const mc_segment &s = in[run_start + (k == 0 ? 0 : k - 1)];
        return k == 0 ? Vec3f(s.x0, s.y0, s.z0) : Vec3f(s.x1, s.y1, s.z1);
    };
    const float tol2 = tolerance * tolerance;
    std::vector<mc_segment> out;
    out.reserve(in.size());
    std::vector<char> keep;
    std::vector<std::pair<size_t, size_t>> stack;
    size_t i = 0;
    while (i < in.size()) {
        size_t j = i + 1;
        while (j < in.size() && same_run(in[j - 1], in[j])) ++j;
        const size_t n = j - i; // parça sayısı; nokta sayısı n + 1
        if (n < 2) {
            out.push_back(in[i]);
            i = j;
            continue;
        }
        keep.assign(n + 1, 0);
        keep[0] = keep[n] = 1;
        stack.assign(1, { 0, n });
        while (!stack.empty()) {
            auto [a, b] = stack.back();
            stack.pop_back();
            const Vec3f pa = point(i, a), pb = point(i, b), ab = pb - pa;
            const float len2 = ab.squaredNorm();
            float worst = -1.f;
            size_t worst_k = a;
            for (size_t k = a + 1; k < b; ++k) {
                const Vec3f ap = point(i, k) - pa;
                const float d2 = len2 > 0.f ? (ap - ab * std::clamp(ap.dot(ab) / len2, 0.f, 1.f)).squaredNorm() : ap.squaredNorm();
                if (d2 > worst) { worst = d2; worst_k = k; }
            }
            if (worst > tol2) {
                keep[worst_k] = 1;
                stack.push_back({ a, worst_k });
                stack.push_back({ worst_k, b });
            }
        }
        size_t prev = 0;
        for (size_t k = 1; k <= n; ++k) {
            if (!keep[k]) continue;
            mc_segment s = in[i];
            const Vec3f p0 = point(i, prev), p1 = point(i, k);
            s.x0 = p0.x(); s.y0 = p0.y(); s.z0 = p0.z();
            s.x1 = p1.x(); s.y1 = p1.y(); s.z1 = p1.z();
            out.push_back(s);
            prev = k;
        }
        i = j;
    }
    return out;
}

// GCodeProcessor hareketlerinden önizleme parçaları. Katman, ekstrüzyonların farklı z
// değerlerinin sırasıdır; boş hareketler son ekstrüzyonun katmanında sayılır.
std::vector<mc_segment> build_segments(const GCodeProcessorResult &result)
{
    const auto &moves = result.moves;
    std::vector<float> zs;
    for (const auto &m : moves)
        if (m.type == EMoveType::Extrude && m.width > 0.f) zs.push_back(std::round(m.position.z() * 1000.f) / 1000.f);
    std::sort(zs.begin(), zs.end());
    zs.erase(std::unique(zs.begin(), zs.end()), zs.end());

    std::vector<mc_segment> out;
    out.reserve(moves.size());
    unsigned int layer = 0;
    for (size_t i = 1; i < moves.size(); ++i) {
        const auto &a = moves[i - 1].position;
        const auto &m = moves[i];
        const bool extrude = m.type == EMoveType::Extrude && m.width > 0.f && m.height > 0.f;
        const bool travel = m.type == EMoveType::Travel;
        if (!extrude && !travel) continue;
        if (extrude) {
            float z = std::round(m.position.z() * 1000.f) / 1000.f;
            layer = static_cast<unsigned int>(std::lower_bound(zs.begin(), zs.end(), z) - zs.begin());
        }
        mc_segment s {};
        s.x0 = a.x(); s.y0 = a.y(); s.z0 = a.z();
        s.x1 = m.position.x(); s.y1 = m.position.y(); s.z1 = m.position.z();
        s.width = extrude ? m.width : 0.f;
        s.height = extrude ? m.height : 0.f;
        s.layer = layer;
        s.role = extrude ? static_cast<unsigned char>(m.extrusion_role) : MC_ROLE_TRAVEL;
        s.reserved[0] = m.extruder_id; // filament (0'dan); önizlemede filament rengi için
        out.push_back(s);
    }
    return simplify_segments(out, kPreviewTolerance);
}

struct BedInfo {
    BoundingBoxf area;
    double height;
};

BedInfo bed_info(const DynamicPrintConfig &config)
{
    return { BoundingBoxf(config.option<ConfigOptionPoints>("printable_area")->values), config.opt_float("printable_height") };
}

int scene_index(const mc_session &s, long id)
{
    for (size_t i = 0; i < s.scene_ids.size(); ++i)
        if (s.scene_ids[i] == id) return int(i);
    return -1;
}

// Tablaya sığma: nesnenin dünya sınır kutusu yazdırılabilir alanın ve yüksekliğin içinde mi?
bool outside_bed(const ModelObject &object, const BedInfo &bed)
{
    const BoundingBoxf3 bb = object.instance_bounding_box(0);
    const double eps = 1e-3;
    return bb.min.x() < bed.area.min.x() - eps || bb.min.y() < bed.area.min.y() - eps ||
           bb.max.x() > bed.area.max.x() + eps || bb.max.y() > bed.area.max.y() + eps || bb.max.z() > bed.height + eps;
}

// Orca yerleştiricisi. only boşsa tüm nesneler; doluysa yalnızca bu dizinler yerleştirilir, diğerleri sabit engel.
bool arrange_scene(mc_session &s, const std::vector<size_t> &only)
{
    const DynamicPrintConfig config = merged(s);
    const BedInfo bed = bed_info(config);
    arrangement::ArrangeParams params;
    params.min_obj_distance = scaled(6.0);
    params.allow_rotations = false;
    params.printable_height = float(bed.height);
    params.progressind = [](unsigned, std::string) {}; // varsayılanı stdout'a yazar
    arrangement::ArrangePolygons items, fixed;
    std::vector<ModelInstance *> instances;
    for (size_t i = 0; i < s.scene.objects.size(); ++i) {
        ModelInstance *inst = s.scene.objects[i]->instances.front();
        arrangement::ArrangePolygon ap;
        inst->get_arrange_polygon(&ap, config);
        ap.bed_idx = 0;
        if (only.empty() || std::find(only.begin(), only.end(), i) != only.end()) {
            items.push_back(ap);
            instances.push_back(inst);
        } else {
            fixed.push_back(ap);
        }
    }
    const BoundingBox bed_box(scaled(bed.area.min), scaled(bed.area.max));
    arrangement::arrange(items, fixed, bed_box, params);
    bool all_fit = true;
    for (size_t k = 0; k < items.size(); ++k) {
        if (items[k].bed_idx != 0) { all_fit = false; continue; }
        instances[k]->apply_arrange_result(items[k].translation.cast<double>(), items[k].rotation);
    }
    for (ModelObject *object : s.scene.objects) object->ensure_on_bed();
    return all_fit;
}

// Yüklenen modeldeki her örneği (instance) ayrı sahne nesnesi olarak ekler; yerel orijin geometri
// merkezine taşınır. keep_placement: örneğin dünyadaki yerleşimi korunur (proje açma); değilse nesne
// tabla ortasına konur (model ekleme). Ekleme ve proje açma aynı sırayı üretir; arayüz, dilimleme
// oturumunda sahneyi dosya + sıra numarasıyla yeniden kurar.
std::vector<size_t> add_flattened(mc_session &s, const Model &loaded, bool keep_placement, const Vec2d &bed_center)
{
    std::vector<size_t> added;
    for (const ModelObject *source : loaded.objects) {
        const size_t instance_count = std::max<size_t>(source->instances.size(), 1);
        for (size_t k = 0; k < instance_count; ++k) {
            ModelObject *object = s.scene.add_object(*source);
            // Yalnızca k. örnek kalsın.
            for (size_t j = object->instances.size(); j-- > 0;)
                if (j != k) object->delete_instance(j);
            if (object->instances.empty()) object->add_instance();
            ModelInstance *inst = object->instances.front();
            const Vec3d center = object->raw_mesh_bounding_box().center();
            object->center_around_origin(false);
            if (keep_placement)
                inst->set_offset(inst->get_offset() + inst->get_matrix_no_offset() * center);
            else
                inst->set_offset(Vec3d(bed_center.x(), bed_center.y(), 0));
            object->invalidate_bounding_box();
            object->ensure_on_bed();
            s.scene_ids.push_back(s.next_scene_id++);
            added.push_back(s.scene.objects.size() - 1);
        }
    }
    return added;
}

// Örneğin döndürme ve ölçeğini hacimlere işler: nesne koordinatı = dünya − örnek konumu (kesme düzlemi ve
// bağlantı konumları böylece dünya yönleriyle verilir).
void bake_instance(ModelObject &object)
{
    ModelInstance *inst = object.instances.front();
    const Transform3d m = inst->get_matrix_no_offset();
    for (ModelVolume *v : object.volumes) v->set_transformation(Geometry::Transformation(m * v->get_matrix()));
    inst->set_transformation(Geometry::Transformation(Geometry::translation_transform(inst->get_offset())));
    object.invalidate_bounding_box();
}

// Kesit içine bağlantı noktaları: kesit, bağlantı yarıçapı + 1.5 mm duvar kadar içeri küçültülür; nokta
// adayları ağırlık merkezleri ve küçültülmüş sınırdan eşit aralıklı noktalardır; en uzak nokta seçimiyle
// birbirinden uzak `count` nokta alınır. Noktalar düzlem koordinatında (mm) döner.
std::vector<Vec2d> connector_points(const indexed_triangle_set &plane_mesh, int count, double radius)
{
    MeshSlicingParamsEx params;
    const std::vector<ExPolygons> sections = slice_mesh_ex(plane_mesh, { 0.f }, params);
    if (sections.empty() || sections.front().empty()) return {};
    const ExPolygons inner = offset_ex(sections.front(), -float(scale_(radius + 1.5)));
    if (inner.empty()) return {};
    std::vector<Point> candidates;
    std::vector<Point> seeds;
    for (const ExPolygon &e : inner) {
        const Point c = e.contour.centroid();
        if (e.contains(c)) seeds.push_back(c);
        for (const Point &p : e.contour.equally_spaced_points(scale_(1.0))) candidates.push_back(p);
    }
    if (seeds.empty()) seeds.push_back(candidates.front());
    for (const Point &p : seeds) candidates.push_back(p);
    std::vector<Point> chosen;
    // Ada sayısı çoksa her adaya bir bağlantı (büyükten küçüğe).
    if (int(seeds.size()) >= count) {
        chosen.assign(seeds.begin(), seeds.begin() + count);
    } else {
        if (count == 1) {
            chosen = { seeds.front() };
        } else {
            // Birden çok bağlantı: merkezden en uzak adaydan başla (dar kesitte de iki uca yerleşsin).
            const Point c = seeds.front();
            chosen = { *std::max_element(candidates.begin(), candidates.end(), [&](const Point &a, const Point &b) {
                return (a - c).cast<double>().squaredNorm() < (b - c).cast<double>().squaredNorm();
            }) };
        }
        while (int(chosen.size()) < count) {
            double best = -1;
            Point pick;
            for (const Point &p : candidates) {
                double d = DBL_MAX;
                for (const Point &q : chosen) d = std::min(d, (p - q).cast<double>().norm());
                if (d > best) { best = d; pick = p; }
            }
            if (best < scale_(radius * 2.5)) break; // sığmıyor: üst üste binmesin
            chosen.push_back(pick);
        }
    }
    std::vector<Vec2d> out;
    for (const Point &p : chosen) out.emplace_back(unscale<double>(p.x()), unscale<double>(p.y()));
    return out;
}

// Tek nesneli 3MF (yerel koordinatlar, örnek dönüşümü birim): kesilen parçanın yeniden kurulabilmesi için.
// Orca'nın 3MF yazıcısı proje ayarlarını her zaman yazar; ayar verilmezse boş göstericiye erişir.
bool store_object_3mf(const ModelObject &object, const std::string &path, DynamicPrintConfig config)
{
    Model model;
    ModelObject *copy = model.add_object(object);
    copy->instances.front()->set_transformation(Geometry::Transformation());
    PlateData plate;
    plate.plate_index = 0;
    plate.objects_and_instances.emplace_back(0, 0);
    StoreParams params;
    params.path = path.c_str();
    params.model = &model;
    params.plate_data_list = { &plate };
    params.config = &config;
    params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::ShareMesh;
    return store_bbs_3mf(params);
}

std::string format_time(float seconds)
{
    int total = static_cast<int>(seconds); // Orca gibi aşağı yuvarla
    int h = total / 3600, m = (total % 3600) / 60, sec = total % 60;
    char buf[32];
    if (h > 0)
        std::snprintf(buf, sizeof(buf), "%dh%dm%ds", h, m, sec);
    else
        std::snprintf(buf, sizeof(buf), "%dm%ds", m, sec);
    return buf;
}

// Sayısal değerleri şemadaki min/max ile denetler (vektörlerde her öğe).
std::string range_problem(const ConfigOptionDef &def, const std::string &serialized)
{
    switch (def.type) {
    case coFloat: case coFloats: case coInt: case coInts: case coPercent: case coPercents:
    case coFloatOrPercent: case coFloatsOrPercents: break;
    default: return {};
    }
    size_t start = 0;
    while (start <= serialized.size()) {
        size_t end = serialized.find(',', start);
        std::string item = serialized.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? serialized.size() + 1 : end + 1;
        if (item.empty() || item == "nil") continue;
        bool percent = item.back() == '%';
        if (percent && (def.type == coFloatOrPercent || def.type == coFloatsOrPercents)) continue;
        char *parse_end = nullptr;
        double v = std::strtod(percent ? item.substr(0, item.size() - 1).c_str() : item.c_str(), &parse_end);
        if (def.min != -FLT_MAX && v < def.min) return "En az " + float_to_string_decimal_point(def.min) + " olmalı";
        if (def.max != FLT_MAX && v > def.max) return "En fazla " + float_to_string_decimal_point(def.max) + " olmalı";
    }
    return {};
}

} // namespace

extern "C" {

mc_status mc_init(const char *resources_dir, const char *data_dir, const char *temp_dir)
{
    try {
        set_logging_level(1); // yalnızca hatalar
        if (resources_dir) {
            std::string r(resources_dir);
            set_resources_dir(r);
            set_var_dir(r + "/images");
            set_local_dir(r + "/i18n");
            set_sys_shapes_dir(r + "/shapes");
        }
        if (data_dir) set_data_dir(data_dir);
        if (temp_dir) set_temporary_dir(temp_dir);
        return MC_OK;
    } catch (const std::exception &) {
        return MC_ERROR;
    }
}

mc_session *mc_session_create(void) { return new mc_session(); }

void mc_session_destroy(mc_session *s) { delete s; }

mc_status mc_load_profile(mc_session *s, mc_scope scope, const char *path)
{
    if (!s || !valid_scope(scope) || !path) return fail(s, "Geçersiz bağımsız değişken");
    try {
        DynamicPrintConfig config;
        ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Enable);
        std::map<std::string, std::string> key_values;
        std::string reason;
        if (config.load_from_json(path, context, true, key_values, reason) != 0)
            return fail(s, "Profil yüklenemedi: " + reason);
        s->base[scope] = std::move(config);
        s->edits[scope].clear();
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Profil yüklenemedi: ") + e.what());
    }
}

mc_status mc_set_option(mc_session *s, mc_scope scope, const char *key, const char *value)
{
    if (!s || !valid_scope(scope) || !key) return fail(s, "Geçersiz bağımsız değişken");
    if (!print_config_def.get(key)) return fail(s, std::string("Bilinmeyen ayar: ") + key, MC_UNKNOWN_KEY);
    if (!value) {
        s->edits[scope].erase(key);
        return MC_OK;
    }
    try {
        DynamicPrintConfig probe;
        ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Disable);
        if (!probe.set_deserialize_nothrow(key, value, context))
            return fail(s, std::string("Değer çevrilemedi: ") + key + " = " + value, MC_INVALID_VALUE);
        s->edits[scope].set_key_value(key, probe.option(key)->clone());
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Değer çevrilemedi: ") + e.what(), MC_INVALID_VALUE);
    }
}

char *mc_resolved_option(mc_session *s, const char *key)
{
    if (!s || !key || !print_config_def.get(key)) return nullptr;
    try {
        const DynamicPrintConfig config = merged(*s);
        const ConfigOption *opt = config.option(key);
        return opt ? dup_string(opt->serialize()) : nullptr;
    } catch (const std::exception &e) {
        s->last_error = e.what();
        return nullptr;
    }
}

char *mc_get_option(mc_session *s, mc_scope scope, const char *key)
{
    if (!s || !valid_scope(scope) || !key) return nullptr;
    const ConfigOption *opt = s->edits[scope].option(key);
    if (!opt) opt = s->base[scope].option(key);
    return opt ? dup_string(opt->serialize()) : nullptr;
}

char *mc_evaluate_dependencies(mc_session *s)
{
    if (!s) return nullptr;
    try {
        ojson out = ojson::object();
        for (const auto &[key, state] : monge::evaluate_print_dependencies(merged(*s))) {
            if (state.enabled && state.visible) continue;
            ojson j = { {"enabled", state.enabled}, {"visible", state.visible} };
            if (!state.reason.empty()) j["reason"] = state.reason;
            out[key] = j;
        }
        return dup_string(out.dump());
    } catch (const std::exception &e) {
        fail(s, std::string("Bağımlılıklar değerlendirilemedi: ") + e.what());
        return nullptr;
    }
}

char *mc_validate(mc_session *s)
{
    if (!s) return nullptr;
    ojson out = ojson::array();
    for (int scope : { MC_SCOPE_PRINTER, MC_SCOPE_PRINT, MC_SCOPE_FILAMENT }) {
        DynamicPrintConfig c = effective(*s, scope);
        for (const std::string &key : c.keys()) {
            const ConfigOptionDef *def = print_config_def.get(key);
            if (!def) continue;
            std::string value = c.option(key)->serialize();
            std::string problem = range_problem(*def, value);
            if (!problem.empty())
                out.push_back({ {"scope", scope_name(scope)}, {"key", key}, {"value", value}, {"message", problem} });
        }
    }
    return dup_string(out.dump());
}

} // extern "C"

namespace {

// Dilimleme: make_model birleşik yapılandırmayla dilimlenecek modeli hazırlar.
/// Orca'nın bağımlılık tablosu duvarlar yeniden üretildiğinde duvar sadeleştirme ve çıkıntı kaldırma
/// tespitini geçersiz saymaz (PrintObject::invalidate_step, posPerimeters). Bu durumda artımlı sonuç sıfırdan
/// dilimlemeden farklı olur; böyle bir Print yeniden kurulur.
bool stale_after_apply(const Print &print)
{
    for (const PrintObject *object : print.objects())
        if (!object->is_step_done(posPerimeters) &&
            (object->is_step_done(posSimplifyWall) || object->is_step_done(posDetectOverhangsForLift)))
            return true;
    return false;
}

// holder: oturumdaki kalıcı Print (sahne dilimlemesi, artımlı); nullptr ise bu dilim için yenisi kurulur.
char *slice_model(mc_session *s, const std::function<Model(const DynamicPrintConfig &)> &make_model,
                  const char *gcode_path, mc_progress_fn progress, void *user, std::unique_ptr<Print> *holder = nullptr)
{
    ojson out;
    out["status"] = "error";
    auto report = [&](int percent, const std::string &text) {
        if (progress) progress(percent, text.c_str(), user);
    };
    std::unique_ptr<Print> local;
    if (!holder) local = std::make_unique<Print>();
    Print *pp = holder ? holder->get() : local.get();
    pp->restart(); // önceki iptalin durumu temizlenir; geçerli adımlar korunur
    {
        std::lock_guard<std::mutex> lock(s->print_mutex);
        s->active_print = pp;
        s->cancel_requested = false;
    }
    try {
        report(0, "Model yükleniyor");
        s->last_segments.clear();
        DynamicPrintConfig config = merged(*s);

        Model model = make_model(config);

        // Filament yuvaları (tek nozul): Orca CLI'nin çoklu filament birleştirmesi (multimaterial.cpp).
        const int filament_count = monge::apply_filaments(*s, config, model, true);
        // Yazıcının fiziksel yuvalarına eşleme (ACE): filamentler yuva sırasına, atamalar ve boya yuvalara.
        monge::apply_slot_map(*s, config, model);
        // Orca 2.x ekstrüdere bağlı ayarları nozul hacim tipine göre seçer; motor varsayılanı boş vektördür
        // ve boş kalırsa bu ayarların hepsi boşalır (süre/malzeme hesabı bozulur). CLI de burada Standard atar.
        const size_t extruder_count = config.option<ConfigOptionFloats>("nozzle_diameter")->values.size();
        auto *nozzle_volume_type = config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true);
        if (nozzle_volume_type->values.size() < extruder_count)
            nozzle_volume_type->values.resize(extruder_count, nvtStandard);

        // Orca durum geri çağrısını dilimleme iş parçacıklarından eşzamanlı çağırabilir; paylaşılan
        // sonuç nesnesi ve kullanıcı geri çağrısı tek kilit altında kullanılır.
        std::mutex status_mutex;
        auto prepare = [&](Print &p) {
            p.set_status_callback([&](const PrintBase::SlicingStatus &status) {
                std::lock_guard<std::mutex> lock(status_mutex);
                if (status.percent >= 0) report(status.percent, status.text);
                else if (!status.text.empty()) out["warnings"].push_back(status.text);
            });
            if (s->cancel_requested) p.cancel();
            // Print'in iki üyesi kurucuda başlatılmaz (Orca): tabla orijini (m_origin, G-code koordinatlarında
            // kullanılır) ve Bambu yazıcı bayrağı (m_isBBLPrinter; açıksa M981 gibi Bambu komutları üretilir).
            // Orca CLI ikisini de her tabla için atar; atanmazsa sonuç bellekteki rastgele değere bağlı olur.
            p.set_plate_origin(Vec3d::Zero());
            const std::string &printer_model = config.opt_string("printer_model");
            p.is_BBL_printer() = printer_model.rfind("Bambu Lab", 0) == 0;
            p.set_calib_params(s->calib);
            p.apply(model, config);
        };
        // Önceki dilimden durum taşıyan Print artımlıdır; ilk kez kullanılan Print sıfırdan (kesin) dilimler.
        bool incremental = holder != nullptr && !pp->objects().empty();
        prepare(*pp);
        if (holder && stale_after_apply(*pp)) {
            {
                std::lock_guard<std::mutex> lock(s->print_mutex);
                *holder = std::make_unique<Print>();
                pp = holder->get();
                s->active_print = pp;
            }
            prepare(*pp);
            incremental = false;
        }
        out["incremental"] = incremental;
        Print &print = *pp;
        Model::setExtruderParams(config, filament_count);
        Model::setPrintSpeedTable(config, print.config());

        StringObjectException warning;
        StringObjectException err = print.validate(&warning);
        if (!err.string.empty()) throw Slic3r::RuntimeError(err.string);
        if (!warning.string.empty()) out["warnings"].push_back(warning.string);
        if (print.empty()) throw Slic3r::RuntimeError("Dilimlenecek nesne yok; model tabla dışında olabilir");

        print.process();
        // Çoklu filament kulesi tabla dışında ya da nesneyle çakışıyorsa gerçek boyutuyla başka köşeye taşınır.
        if (monge::relocate_wipe_tower(*s, print, model, config)) {
            print.apply(model, config);
            print.process();
        }
        GCodeProcessorResult result;
        ThumbnailsGeneratorCallback thumbnail_cb = nullptr;
        if (!s->thumbnails.empty())
            thumbnail_cb = [s](const ThumbnailsParams &params) { return thumbnails_for(s->thumbnails, params); };
        std::string written = print.export_gcode(gcode_path, &result, thumbnail_cb);

        const auto &mode = result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)];
        size_t layers = 0;
        for (const PrintObject *object : print.objects())
            layers = std::max(layers, object->layer_count());
        const PrintStatistics &stats = print.print_statistics();
        out["status"] = "ok";
        out["print_time_s"] = mode.time;
        out["print_time"] = format_time(mode.time);
        out["filament_g"] = stats.total_weight;
        out["filament_mm"] = stats.total_used_filament;
        out["layers"] = layers;
        out["gcode_path"] = written;
        monge::add_filament_stats(out, print, result, config);
        monge::write_header_extras(written, config, out["filaments"]); // Anycubic: ; paint_info (ACE eşleştirmesi)
        s->last_segments = build_segments(result);
        report(100, "Tamamlandı");
    } catch (const CanceledException &) {
        out["status"] = "canceled";
        out["message"] = "Dilimleme iptal edildi";
    } catch (const std::exception &e) {
        out["message"] = e.what();
        s->last_error = e.what();
    }
    {
        std::lock_guard<std::mutex> lock(s->print_mutex);
        s->active_print = nullptr;
    }
    if (!out.contains("warnings")) out["warnings"] = ojson::array();
    return dup_string(out.dump());
}

} // namespace

extern "C" {

char *mc_slice(mc_session *s, const char *model_path, const char *gcode_path, mc_progress_fn progress, void *user)
{
    if (!s || !model_path || !gcode_path) return nullptr;
    std::string path = model_path;
    return slice_model(s, [&](const DynamicPrintConfig &config) { return prepare_model(path, config); }, gcode_path, progress, user);
}

char *mc_scene_add(mc_session *s, const char *model_path)
{
    if (!s || !model_path) return nullptr;
    try {
        const DynamicPrintConfig config = merged(*s);
        Model loaded = Model::read_from_file(model_path, nullptr, nullptr, LoadStrategy::AddDefaultInstances | LoadStrategy::LoadModel);
        if (loaded.objects.empty()) throw Slic3r::RuntimeError("Modelde nesne yok");
        size_t parts = 0;
        for (const ModelObject *o : loaded.objects) parts += std::max<size_t>(o->instances.size(), 1);
        const Vec2d bed_center = bed_info(config).area.center();
        // Tek nesne tabla ortasına; çok nesneli dosyada (ör. kalibrasyon 3MF'leri) dosyadaki yerleşim
        // korunur ve grup bütün olarak tabla ortasına taşınır.
        const std::vector<size_t> added = add_flattened(*s, loaded, parts > 1, bed_center);
        if (parts > 1) {
            BoundingBoxf3 group;
            for (size_t i : added) group.merge(s->scene.objects[i]->instance_bounding_box(0));
            const Vec3d shift(bed_center.x() - group.center().x(), bed_center.y() - group.center().y(), 0);
            for (size_t i : added) {
                ModelInstance *inst = s->scene.objects[i]->instances.front();
                inst->set_offset(inst->get_offset() + shift);
                s->scene.objects[i]->invalidate_bounding_box();
            }
        }
        ojson ids = ojson::array();
        for (size_t i : added) ids.push_back(s->scene_ids[i]);
        // Yeni nesneler mevcutlarla çakışmasın: yalnızca yeniler yerleştirilir.
        if (s->scene.objects.size() > added.size()) arrange_scene(*s, added);
        return dup_string(ojson({ { "ids", ids } }).dump());
    } catch (const std::exception &e) {
        s->last_error = std::string("Model yüklenemedi: ") + e.what();
        return nullptr;
    }
}

long mc_scene_duplicate(mc_session *s, long id)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return -1;
    try {
        s->scene.add_object(*s->scene.objects[i]);
        const long new_id = s->next_scene_id++;
        s->scene_ids.push_back(new_id);
        arrange_scene(*s, { s->scene.objects.size() - 1 });
        return new_id;
    } catch (const std::exception &e) {
        s->last_error = e.what();
        return -1;
    }
}

mc_status mc_scene_remove(mc_session *s, long id)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return fail(s, "Nesne bulunamadı");
    s->scene.delete_object(size_t(i));
    s->scene_ids.erase(s->scene_ids.begin() + i);
    return MC_OK;
}

mc_status mc_scene_clear(mc_session *s)
{
    if (!s) return MC_ERROR;
    s->scene.clear_objects();
    s->scene_ids.clear();
    s->scene_print.reset(); // dilim belleği bırakılır
    return MC_OK;
}

mc_status mc_scene_set_transform(mc_session *s, long id, const mc_transform *t)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0 || !t) return fail(s, "Nesne bulunamadı");
    if (t->sx <= 0 || t->sy <= 0 || t->sz <= 0) return fail(s, "Ölçek sıfırdan büyük olmalı", MC_INVALID_VALUE);
    ModelObject *object = s->scene.objects[i];
    ModelInstance *inst = object->instances.front();
    inst->set_rotation(Vec3d(Geometry::deg2rad(t->rx), Geometry::deg2rad(t->ry), Geometry::deg2rad(t->rz)));
    inst->set_scaling_factor(Vec3d(t->sx, t->sy, t->sz));
    inst->set_offset(Vec3d(t->x, t->y, inst->get_offset().z()));
    object->invalidate_bounding_box();
    object->ensure_on_bed(); // z her zaman tablaya oturtulur
    return MC_OK;
}

mc_status mc_scene_rotate(mc_session *s, long id, double ax, double ay, double az, double angle_deg)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return fail(s, "Nesne bulunamadı");
    Vec3d axis(ax, ay, az);
    if (axis.norm() < 1e-9) return fail(s, "Geçersiz eksen", MC_INVALID_VALUE);
    ModelObject *object = s->scene.objects[i];
    // Örnek orijini geometri merkezidir; döndürme nesnenin merkezi etrafında, dünya ekseninde uygulanır.
    object->instances.front()->rotate(Eigen::AngleAxisd(Geometry::deg2rad(angle_deg), axis.normalized()).toRotationMatrix());
    object->invalidate_bounding_box();
    object->ensure_on_bed();
    return MC_OK;
}

mc_status mc_scene_lay_on_face(mc_session *s, long id, double nx, double ny, double nz)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return fail(s, "Nesne bulunamadı");
    Vec3d wanted(nx, ny, nz);
    if (wanted.norm() < 1e-9) return fail(s, "Geçersiz yüzey normali", MC_INVALID_VALUE);
    wanted.normalize();
    try {
        ModelObject *object = s->scene.objects[i];
        ModelInstance *inst = object->instances.front();
        // Nesne yalnızca dışbükey zarfının bir yüzü üzerinde kararlı durabilir (Orca "yüzeye yatır" gibi):
        // tıklanan yönün normaline en yakın zarf yüzü seçilir ve aşağı (-Z) çevrilir.
        TriangleMesh world = object->raw_mesh();
        inst->transform_mesh(&world);
        const TriangleMesh hull = world.convex_hull_3d();
        Vec3d best = Vec3d::Zero();
        double best_dot = -2;
        for (const auto &f : hull.its.indices) {
            const Vec3d a = hull.its.vertices[f[0]].cast<double>(), b = hull.its.vertices[f[1]].cast<double>(),
                        c = hull.its.vertices[f[2]].cast<double>();
            Vec3d n = (b - a).cross(c - a);
            if (n.norm() < 1e-12) continue;
            n.normalize();
            const double d = n.dot(wanted);
            if (d > best_dot) { best_dot = d; best = n; }
        }
        if (best_dot < -1) return fail(s, "Dışbükey zarf hesaplanamadı");
        Vec3d axis;
        double angle;
        Matrix3d rotation = Matrix3d::Identity();
        Geometry::rotation_from_two_vectors(best, Vec3d(0, 0, -1), axis, angle, &rotation);
        inst->rotate(rotation);
        object->invalidate_bounding_box();
        object->ensure_on_bed();
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Yüzeye yatırılamadı: ") + e.what());
    }
}

mc_status mc_scene_auto_orient(mc_session *s, long id)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return fail(s, "Nesne bulunamadı");
    try {
        ModelObject *object = s->scene.objects[i];
        orientation::orient(object->instances.front()); // Orca: çıkıntı/taban alanı maliyetine göre
        object->invalidate_bounding_box();
        object->ensure_on_bed();
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Yönlendirilemedi: ") + e.what());
    }
}

mc_status mc_scene_get_transform(mc_session *s, long id, mc_transform *t, float *matrix)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return fail(s, "Nesne bulunamadı");
    const ModelInstance *inst = s->scene.objects[i]->instances.front();
    if (t) {
        const Vec3d o = inst->get_offset(), r = inst->get_rotation(), k = inst->get_scaling_factor();
        *t = { o.x(), o.y(), o.z(), Geometry::rad2deg(r.x()), Geometry::rad2deg(r.y()), Geometry::rad2deg(r.z()), k.x(), k.y(), k.z() };
    }
    if (matrix) {
        const Eigen::Matrix4d m = inst->get_matrix().matrix(); // sütun öncelikli
        for (int k = 0; k < 16; ++k) matrix[k] = float(m.data()[k]);
    }
    return MC_OK;
}

long mc_scene_mesh(mc_session *s, long id, float **out_vertices)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0 || !out_vertices) return -1;
    const indexed_triangle_set its = s->scene.objects[i]->raw_indexed_triangle_set();
    float *v = static_cast<float *>(std::malloc(its.indices.size() * 9 * sizeof(float)));
    size_t n = 0;
    for (const auto &face : its.indices)
        for (int k = 0; k < 3; ++k)
            for (int c = 0; c < 3; ++c) v[n++] = its.vertices[face[k]][c];
    *out_vertices = v;
    return long(its.indices.size());
}

char *mc_scene_info(mc_session *s)
{
    if (!s) return nullptr;
    const BedInfo bed = bed_info(merged(*s));
    ojson out = ojson::array();
    for (size_t i = 0; i < s->scene.objects.size(); ++i) {
        const ModelObject *object = s->scene.objects[i];
        const BoundingBoxf3 bb = object->instance_bounding_box(0);
        int negative = 0;
        for (const ModelVolume *v : object->volumes) negative += v->is_negative_volume() ? 1 : 0;
        ojson options = ojson::object();
        for (const std::string &key : object->config.keys()) options[key] = object->config.opt_serialize(key);
        out.push_back({ { "id", s->scene_ids[i] }, { "name", object->name }, { "triangles", object->facets_count() },
                        { "min", { bb.min.x(), bb.min.y(), bb.min.z() } }, { "max", { bb.max.x(), bb.max.y(), bb.max.z() } },
                        { "outside", outside_bed(*object, bed) }, { "volumes", object->volumes.size() },
                        { "negative_volumes", negative }, { "options", options } });
    }
    return dup_string(out.dump());
}

mc_status mc_scene_set_object_option(mc_session *s, long id, const char *key, const char *value)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0 || !key) return fail(s, "Nesne bulunamadı");
    ModelObject *object = s->scene.objects[i];
    if (!value) {
        object->config.erase(key);
        return MC_OK;
    }
    // Yalnızca nesne ve bölge düzeyindeki ayarlar nesneye atanabilir (Orca'daki nesne ayarları gibi).
    static const std::set<std::string> allowed = [] {
        std::set<std::string> keys;
        for (const std::string &k : PrintObjectConfig().keys()) keys.insert(k);
        for (const std::string &k : PrintRegionConfig().keys()) keys.insert(k);
        return keys;
    }();
    if (!allowed.count(key) && std::string(key) != "extruder") return fail(s, std::string("Nesneye atanamayan ayar: ") + key);
    try {
        ConfigSubstitutionContext ctx(ForwardCompatibilitySubstitutionRule::Disable);
        object->config.set_deserialize(key, value, ctx);
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Geçersiz değer: ") + key + " = " + value + " (" + e.what() + ")");
    }
}

char *mc_scene_object_options(mc_session *s, long id)
{
    int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return nullptr;
    ojson out = ojson::object();
    const ModelObject *object = s->scene.objects[i];
    for (const std::string &key : object->config.keys()) out[key] = object->config.opt_serialize(key);
    return dup_string(out.dump());
}

void mc_set_calibration(mc_session *s, mc_calibration mode, double start, double end, double step)
{
    if (!s) return;
    Calib_Params p;
    switch (mode) {
    case MC_CALIB_TEMP_TOWER: p.mode = CalibMode::Calib_Temp_Tower; break;
    case MC_CALIB_PA_TOWER: p.mode = CalibMode::Calib_PA_Tower; break;
    case MC_CALIB_RETRACTION_TOWER: p.mode = CalibMode::Calib_Retraction_tower; break;
    default: p.mode = CalibMode::Calib_None; break;
    }
    p.start = start;
    p.end = end;
    p.step = step;
    p.print_numbers = false;
    s->calib = p;
}

char *mc_compose_parts(mc_session *s, const char *parts_json, const char *out_path)
{
    if (!s || !parts_json || !out_path) return nullptr;
    try {
        const ojson spec = ojson::parse(parts_json);
        const ojson &parts = spec.at("parts");
        if (!parts.is_array() || parts.empty()) throw Slic3r::RuntimeError("Parça yok");
        Model model;
        ModelObject *object = model.add_object();
        object->name = spec.value("name", std::string("Tasarım"));
        size_t triangles = 0, open_edges = 0;
        for (const ojson &part : parts) {
            const std::string path = part.at("path").get<std::string>();
            const std::string name = part.value("name", boost::filesystem::path(path).stem().string());
            const int extruder = part.value("extruder", 0);
            if (extruder < 0 || extruder > 16) throw Slic3r::RuntimeError("Geçersiz filament numarası: " + std::to_string(extruder));
            Model loaded = Model::read_from_file(path, nullptr, nullptr, LoadStrategy::LoadModel);
            indexed_triangle_set its;
            for (const ModelObject *o : loaded.objects)
                for (const ModelVolume *v : o->volumes)
                    if (v->is_model_part()) {
                        indexed_triangle_set placed = v->mesh().its;
                        its_transform(placed, v->get_matrix());
                        its_merge(its, placed);
                    }
            if (its.indices.empty()) throw Slic3r::RuntimeError("Parça boş: " + name);
            TriangleMesh mesh(std::move(its));
            triangles += mesh.its.indices.size();
            open_edges += size_t(mesh.stats().open_edges);
            ModelVolume *volume = object->add_volume(std::move(mesh));
            volume->name = name;
            if (extruder > 0) volume->config.set("extruder", extruder);
        }
        // Parçalar kendi konumlarında; bütün nesne XY merkezine ve tabana taşınır (birbirlerine göre kaymazlar).
        BoundingBoxf3 box;
        for (const ModelVolume *v : object->volumes) box.merge(v->mesh().transformed_bounding_box(v->get_matrix()));
        const Vec3d shift(-box.center().x(), -box.center().y(), -box.min.z());
        for (ModelVolume *v : object->volumes) v->set_offset(v->get_offset() + shift);
        object->add_instance();
        object->invalidate_bounding_box();
        if (!store_object_3mf(*object, out_path, merged(*s))) throw Slic3r::RuntimeError(std::string("Kaydedilemedi: ") + out_path);
        return dup_string(ojson({ { "triangles", triangles }, { "open_edges", open_edges } }).dump());
    } catch (const std::exception &e) {
        s->last_error = std::string("Parçalar birleştirilemedi: ") + e.what();
        return nullptr;
    }
}

char *mc_scene_cut(mc_session *s, long id, const mc_cut *cut, const char *parts_dir)
{
    int index = s ? scene_index(*s, id) : -1;
    if (index < 0 || !cut || !parts_dir) { fail(s, "Nesne bulunamadı"); return nullptr; }
    try {
        Vec3d normal(cut->nx, cut->ny, cut->nz);
        if (normal.norm() < 1e-9) throw Slic3r::RuntimeError("Kesme düzlemi normali geçersiz");
        normal.normalize();
        bool connectors = cut->connector != MC_CONNECTOR_NONE && cut->connector_count > 0;
        int keep = connectors ? MC_KEEP_BOTH : cut->keep;
        if (!(keep & MC_KEEP_BOTH)) throw Slic3r::RuntimeError("Hiçbir parça tutulmuyor");

        // Çalışma kopyası: kesme başarısız olursa sahnedeki nesne bozulmaz.
        Model work;
        ModelObject *object = work.add_object(*s->scene.objects[index]);
        bake_instance(*object);
        const Vec3d offset = object->instances.front()->get_offset();
        const Vec3d center = Vec3d(cut->px, cut->py, cut->pz) - offset; // nesne koordinatı
        const Transform3d rotation(Eigen::Quaterniond::FromTwoVectors(Vec3d::UnitZ(), normal));
        const Transform3d cut_matrix = Geometry::translation_transform(center) * rotation;

        int placed = 0;
        if (connectors) {
            // Kesiti düzlem koordinatına taşı ve bağlantı noktalarını seç.
            indexed_triangle_set its = object->raw_indexed_triangle_set();
            const Transform3d to_plane = cut_matrix.inverse();
            for (auto &v : its.vertices) v = (to_plane * v.cast<double>()).cast<float>();
            const double radius = std::clamp(cut->connector_radius, 1.0, 20.0);
            const double depth = std::clamp(cut->connector_depth, 2.0, 40.0);
            const std::vector<Vec2d> points = connector_points(its, std::clamp(cut->connector_count, 1, 8), radius);
            // Kesit bağlantıya yetmiyorsa bağlantısız kesilir; sonuçtaki "connectors": 0 bunu bildirir.
            if (points.empty()) { connectors = false; keep = cut->keep; }
            const CutConnectorType type = cut->connector == MC_CONNECTOR_DOWEL ? CutConnectorType::Dowel : CutConnectorType::Plug;
            if (connectors && object->cut_id.id().invalid()) object->cut_id.init();
            size_t connector_id = object->cut_id.connectors_cnt();
            for (const Vec2d &p : (connectors ? points : std::vector<Vec2d>{})) {
                Vec3d pos = cut_matrix * Vec3d(p.x(), p.y(), 0.0);
                double height = depth;
                // Orca GLGizmoCut3D::apply_connectors_in_model ile aynı: dübel iki parçaya eşit gömülür,
                // pimin merkezi düzlemden yarım yükseklik yukarıdadır.
                if (type == CutConnectorType::Dowel) height *= 2;
                else pos += normal * 0.5 * height;
                ModelVolume *volume = object->add_volume(TriangleMesh(its_make_cylinder(1.0, 1.0, 2 * PI / 360)), ModelVolumeType::NEGATIVE_VOLUME);
                volume->set_transformation(Geometry::translation_transform(pos) * rotation *
                                           Geometry::scale_transform(Vec3d(radius, radius, height)));
                volume->cut_info = ModelVolume::CutInfo(type, 0.05f, 0.1f);
                volume->name = "Connector-" + std::to_string(++connector_id);
                ++placed;
            }
            if (placed > 0) object->cut_id.increase_connectors_cnt(size_t(placed));
        }

        ModelObjectCutAttributes attributes =
            only_if(keep & MC_KEEP_UPPER, ModelObjectCutAttribute::KeepUpper) |
            only_if(keep & MC_KEEP_LOWER, ModelObjectCutAttribute::KeepLower) |
            only_if(cut->place_on_cut && (keep & MC_KEEP_UPPER), ModelObjectCutAttribute::PlaceOnCutUpper) |
            // Pim alt parçada çıkıntıdır; o parça kesik yüzü üstte kalacak şekilde bırakılır.
            only_if(cut->place_on_cut && (keep & MC_KEEP_LOWER) && cut->connector != MC_CONNECTOR_PLUG, ModelObjectCutAttribute::PlaceOnCutLower) |
            only_if(connectors && cut->connector == MC_CONNECTOR_DOWEL, ModelObjectCutAttribute::CreateDowels) |
            only_if(!connectors && object->cut_id.id().invalid(), ModelObjectCutAttribute::InvalidateCutInfo);
        if (connectors) {
            int cut_objects = 1 + (cut->connector == MC_CONNECTOR_DOWEL ? placed : 0);
            object->cut_id.increase_check_sum(size_t(cut_objects));
        }

        Cut cutter(object, 0, cut_matrix, attributes);
        const ModelObjectPtrs &parts = cutter.perform_with_plane();
        if (parts.empty()) throw Slic3r::RuntimeError("Kesme düzlemi nesneyi kesmiyor");

        Model result;
        for (const ModelObject *part : parts) result.add_object(*part);
        const std::string base = s->scene.objects[index]->name.empty() ? "parca" : s->scene.objects[index]->name;
        s->scene.delete_object(size_t(index));
        s->scene_ids.erase(s->scene_ids.begin() + index);
        const std::vector<size_t> added = add_flattened(*s, result, true, Vec2d::Zero());
        if (!cut->keep_in_place) arrange_scene(*s, added);

        boost::filesystem::create_directories(parts_dir);
        const DynamicPrintConfig config = merged(*s);
        ojson ids = ojson::array(), files = ojson::array();
        for (size_t k = 0; k < added.size(); ++k) {
            ModelObject *part = s->scene.objects[added[k]];
            const long part_id = s->scene_ids[added[k]];
            const std::string file = (boost::filesystem::path(parts_dir) /
                                      (std::to_string(part_id) + "-" + std::to_string(std::time(nullptr)) + ".3mf")).string();
            if (!store_object_3mf(*part, file, config)) throw Slic3r::RuntimeError("Parça kaydedilemedi: " + file);
            ids.push_back(part_id);
            files.push_back(file);
        }
        (void)base;
        return dup_string(ojson({ { "ids", ids }, { "files", files }, { "connectors", placed } }).dump());
    } catch (const std::exception &e) {
        s->last_error = std::string("Kesilemedi: ") + e.what();
        return nullptr;
    }
}

mc_status mc_scene_arrange(mc_session *s)
{
    if (!s) return MC_ERROR;
    try {
        return arrange_scene(*s, {}) ? MC_OK : fail(s, "Nesnelerin hepsi tablaya sığmadı");
    } catch (const std::exception &e) {
        return fail(s, std::string("Yerleştirilemedi: ") + e.what());
    }
}

char *mc_slice_scene(mc_session *s, const char *gcode_path, mc_progress_fn progress, void *user)
{
    if (!s || !gcode_path) return nullptr;
    // Kalibrasyon parametreleri Print'e apply dışında verilir; değişince kalıcı Print baştan kurulur.
    const Calib_Params &c = s->calib;
    const std::string calib = std::to_string(int(c.mode)) + "/" + std::to_string(c.start) + "/" + std::to_string(c.end) + "/" + std::to_string(c.step);
    // MONGE_NO_INCREMENTAL=1: her dilimde yeni Print (artımlı dilimlemeyi kapatır; karşılaştırma ve geri dönüş için).
    static const bool no_incremental = std::getenv("MONGE_NO_INCREMENTAL") != nullptr;
    if (!s->scene_print || s->scene_print_calib != calib || no_incremental) {
        s->scene_print = std::make_unique<Print>();
        s->scene_print_calib = calib;
    }
    // Model kopyası nesne kimliklerini korur (Model::assign_copy → copy_id); Print::apply değişmeyen
    // nesnelerin dilimlerini bu kimliklerle eşleştirip korur.
    return slice_model(s, [&](const DynamicPrintConfig &config) {
        if (s->scene.objects.empty()) throw Slic3r::RuntimeError("Tablada nesne yok");
        const BedInfo bed = bed_info(config);
        for (const ModelObject *object : s->scene.objects)
            if (outside_bed(*object, bed)) throw Slic3r::RuntimeError("\"" + object->name + "\" tablanın dışında; dilimlemeden önce tablaya taşıyın");
        return Model(s->scene);
    }, gcode_path, progress, user, &s->scene_print);
}

mc_status mc_project_save(mc_session *s, const char *path, const char *printer_name, const char *print_name,
                          const char *filament_name, const unsigned char *thumbnail_rgba, int thumbnail_width, int thumbnail_height)
{
    if (!s || !path) return fail(s, "Geçersiz bağımsız değişken");
    if (s->scene.objects.empty()) return fail(s, "Tablada nesne yok");
    try {
        DynamicPrintConfig config = merged(*s);
        // Orca, 3MF'deki etkin profil adlarını bu alanlardan okur.
        if (printer_name) config.set_key_value("printer_settings_id", new ConfigOptionString(printer_name));
        if (print_name) config.set_key_value("print_settings_id", new ConfigOptionString(print_name));
        if (filament_name) config.set_key_value("filament_settings_id", new ConfigOptionStrings({ filament_name }));
        monge::apply_filaments(*s, config, s->scene, false); // çoklu filament vektörleri, adlar ve temizleme matrisi

        Model model(s->scene);
        PlateData plate;
        plate.plate_index = 0;
        for (size_t i = 0; i < model.objects.size(); ++i) plate.objects_and_instances.emplace_back(int(i), 0);
        ThumbnailData thumbnail;
        if (thumbnail_rgba && thumbnail_width > 0 && thumbnail_height > 0) {
            thumbnail.set(unsigned(thumbnail_width), unsigned(thumbnail_height));
            std::memcpy(thumbnail.pixels.data(), thumbnail_rgba, size_t(thumbnail_width) * thumbnail_height * 4);
        }

        StoreParams params;
        params.path = path;
        params.model = &model;
        params.plate_data_list = { &plate };
        params.config = &config;
        if (thumbnail.is_valid()) params.thumbnail_data = { &thumbnail };
        params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::ShareMesh;
        if (!store_bbs_3mf(params)) return fail(s, std::string("Proje kaydedilemedi: ") + path);
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Proje kaydedilemedi: ") + e.what());
    }
}

char *mc_project_open(mc_session *s, const char *path)
{
    if (!s || !path) return nullptr;
    try {
        DynamicPrintConfig config;
        ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::EnableSilent);
        PlateDataPtrs plates;
        std::vector<Preset *> presets;
        bool is_bbl_3mf = false;
        Semver version;
        Model loaded = Model::read_from_file(path, &config, &substitutions,
                                             LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::AddDefaultInstances,
                                             &plates, &presets, &is_bbl_3mf, &version);
        release_PlateData_list(plates);
        for (Preset *preset : presets) delete preset;
        if (loaded.objects.empty()) throw Slic3r::RuntimeError("Projede nesne yok");

        s->scene.clear_objects();
        s->scene_ids.clear();
        const std::vector<size_t> added = add_flattened(*s, loaded, true, Vec2d::Zero());

        ojson out;
        // Çoklu filament projesi: yuva başına ad/renk/değerler; birleşik yapılandırma 1. yuvaya iner.
        out["filaments"] = monge::split_project_filaments(config);
        ojson ids = ojson::array();
        for (size_t i : added) ids.push_back(s->scene_ids[i]);
        out["ids"] = ids;
        ojson values = ojson::object();
        for (const std::string &key : config.keys()) values[key] = config.option(key)->serialize();
        out["config"] = values;
        // Yüklü profillerin birleşik (normalize edilmiş) değeriyle aynı olanlar: arayüz bunları fark saymaz.
        // Ör. profilde olmayan extruder_type, normalize_fdm ile "Direct Drive" olur ve 3MF'ye öyle yazılır.
        const DynamicPrintConfig profiles = merged(*s, false);
        ojson same = ojson::array();
        for (const std::string &key : config.keys())
            if (const ConfigOption *o = profiles.option(key); o && o->serialize() == config.option(key)->serialize()) same.push_back(key);
        out["same_as_profiles"] = same;
        auto first_string = [&](const char *key) -> std::string {
            const ConfigOption *o = config.option(key);
            if (const auto *v = dynamic_cast<const ConfigOptionStrings *>(o)) return v->values.empty() ? "" : v->values.front();
            return o ? o->serialize() : "";
        };
        out["names"] = { { "printer", first_string("printer_settings_id") }, { "print", first_string("print_settings_id") },
                         { "filament", first_string("filament_settings_id") } };
        out["bambu_3mf"] = is_bbl_3mf;
        out["metadata"] = monge::take_project_metadata(loaded, s->scene); // Monge üst verisi (layer_profile.cpp)
        return dup_string(out.dump());
    } catch (const std::exception &e) {
        s->last_error = std::string("Proje açılamadı: ") + e.what();
        return nullptr;
    }
}

long mc_toolpaths(mc_session *s, mc_segment **out_segments)
{
    if (!s || !out_segments) return -1;
    *out_segments = nullptr;
    if (s->last_segments.empty()) return 0;
    size_t bytes = s->last_segments.size() * sizeof(mc_segment);
    *out_segments = static_cast<mc_segment *>(std::malloc(bytes));
    std::memcpy(*out_segments, s->last_segments.data(), bytes);
    return static_cast<long>(s->last_segments.size());
}

long mc_model_geometry(mc_session *s, const char *model_path, float **out_vertices)
{
    if (!s || !model_path || !out_vertices) return -1;
    *out_vertices = nullptr;
    try {
        Model model = prepare_model(model_path, merged(*s));
        std::vector<float> v;
        for (const ModelObject *object : model.objects)
            for (const ModelInstance *instance : object->instances)
                for (const ModelVolume *volume : object->volumes) {
                    if (!volume->is_model_part()) continue;
                    const Transform3d trafo = instance->get_matrix() * volume->get_matrix();
                    const indexed_triangle_set &its = volume->mesh().its;
                    for (const auto &face : its.indices)
                        for (int k = 0; k < 3; ++k) {
                            Vec3d p = trafo * its.vertices[face[k]].cast<double>();
                            v.push_back(float(p.x())); v.push_back(float(p.y())); v.push_back(float(p.z()));
                        }
                }
        *out_vertices = static_cast<float *>(std::malloc(v.size() * sizeof(float)));
        std::memcpy(*out_vertices, v.data(), v.size() * sizeof(float));
        return static_cast<long>(v.size() / 9);
    } catch (const std::exception &e) {
        s->last_error = std::string("Model yüklenemedi: ") + e.what();
        return -1;
    }
}

void mc_free_buffer(void *buffer) { std::free(buffer); }

void mc_cancel(mc_session *s)
{
    if (!s) return;
    std::lock_guard<std::mutex> lock(s->print_mutex);
    s->cancel_requested = true;
    if (s->active_print) s->active_print->cancel();
}

const char *mc_last_error(mc_session *s) { return s ? s->last_error.c_str() : ""; }

const char *mc_engine_version(void) { return "OrcaSlicer " SoftFever_VERSION " (" GIT_COMMIT_HASH ")"; }

void mc_free(char *ptr) { std::free(ptr); }

} // extern "C"

mc_status mc_set_thumbnails(mc_session *s, const mc_image *images, int count)
{
    if (!s || count < 0 || (count > 0 && !images)) return fail(s, "Geçersiz bağımsız değişken");
    s->thumbnails.clear();
    for (int i = 0; i < count; ++i) {
        const mc_image &image = images[i];
        if (image.width <= 0 || image.height <= 0 || !image.rgba) continue;
        ThumbnailData data;
        data.set(unsigned(image.width), unsigned(image.height));
        std::memcpy(data.pixels.data(), image.rgba, size_t(image.width) * size_t(image.height) * 4);
        s->thumbnails.push_back(std::move(data));
    }
    return MC_OK;
}

void mc_reset_slice_cache(mc_session *s)
{
    if (!s) return;
    std::lock_guard<std::mutex> lock(s->print_mutex);
    if (!s->active_print) s->scene_print.reset();
}

// --- Değişken katman (layer_profile.cpp) için oturum erişimi ---
namespace monge {

Slic3r::ModelObject *scene_object(mc_session *s, long id)
{
    const int i = s ? scene_index(*s, id) : -1;
    if (i < 0) { fail(s, "Nesne bulunamadı"); return nullptr; }
    return s->scene.objects[size_t(i)];
}

Slic3r::Model &scene_model(mc_session *s) { return s->scene; }

Slic3r::DynamicPrintConfig scene_config(const mc_session *s) { return merged(*s); }

void set_error(mc_session *s, const std::string &message) { fail(s, message); }

// --- Ek özellik dosyalarına (painting.cpp, multimaterial.cpp) açılan iç erişimler; bkz. session_ext.hpp ---
Model &scene_model(mc_session &s) { return s.scene; }
std::vector<long> &scene_ids(mc_session &s) { return s.scene_ids; }
int scene_index(const mc_session &s, long id) { return ::scene_index(s, id); }
SessionExt &ext(mc_session &s) { return s.ext; }
DynamicPrintConfig merged_config(const mc_session &s) { return merged(s); }
void set_error(mc_session &s, const std::string &message) { s.last_error = message; }
bool option_from_user(const mc_session &s, const std::string &key)
{
    for (int scope : { MC_SCOPE_PRINTER, MC_SCOPE_PRINT, MC_SCOPE_FILAMENT })
        if (s.base[scope].has(key) || s.edits[scope].has(key)) return true;
    return false;
}
DynamicPrintConfig filament_scope_config(const mc_session &s) { return effective(s, MC_SCOPE_FILAMENT); }
} // namespace monge
