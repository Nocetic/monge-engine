// Çoklu filament (tek nozul + renk değiştirici: Anycubic ACE, Bambu AMS, Prusa MMU…). Orca CLI'nin çoklu
// filament akışını izler (src/OrcaSlicer.cpp): her filament profilinin vektör ayarları yuva sırasıyla birleşik
// yapılandırmaya yazılır, filament_map tek nozulda hepsi 1, temizleme (flush) matrisi Orca'nın renk tabanlı
// hesabıyla (FlushVolCalculator) n×n, kule (prime tower) konumu tablada nesnelerle çakışmayan köşeye.
// libslic3r değiştirilmez.

#include "monge_core.h"
#include "session_ext.hpp"

#include <libslic3r/FlushVolCalc.hpp>
#include <libslic3r/GCode/GCodeProcessor.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/TriangleSelector.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

using namespace Slic3r;
using ojson = nlohmann::ordered_json;

namespace {

using namespace monge;

constexpr int kMaxFilaments = 16; // Orca boyama durumu üst sınırı (EnforcerBlockerType::ExtruderMax)

char *dup(const std::string &s)
{
    char *out = static_cast<char *>(std::malloc(s.size() + 1));
    std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

/// "#RRGGBB" / "#RRGGBBAA" → RGBA (Orca BitmapCache::parse_color4 gibi; alfa yoksa 255). Okunamazsa beyaz.
std::array<unsigned char, 4> parse_colour(const std::string &text)
{
    std::array<unsigned char, 4> rgba{255, 255, 255, 255};
    std::string hex = text;
    if (!hex.empty() && hex[0] == '#') hex.erase(0, 1);
    if (hex.size() != 6 && hex.size() != 8) return rgba;
    for (char c : hex)
        if (!std::isxdigit(static_cast<unsigned char>(c))) return rgba;
    for (size_t i = 0; i < hex.size() / 2; ++i) rgba[i] = static_cast<unsigned char>(std::strtol(hex.substr(i * 2, 2).c_str(), nullptr, 16));
    return rgba;
}

/// Yuvanın geçerli filament değerleri (profil + değişiklikler).
DynamicPrintConfig slot_config(const FilamentSlot &slot)
{
    DynamicPrintConfig c = slot.base;
    c.apply(slot.edits, true);
    return c;
}

/// Orca Plater.cpp get_min_flush_volumes: nozul hacmi, uzun geri çekme (kesme) açıksa onun kadar azaltılmış.
std::vector<int> min_flush_volumes(const DynamicPrintConfig &config, size_t filaments)
{
    const auto *nozzle_volume = config.option<ConfigOptionFloatsNullable>("nozzle_volume");
    const int nozzle_volume_val = nozzle_volume && !nozzle_volume->values.empty() ? int(nozzle_volume->get_at(0)) : 0;
    const auto *level_opt = config.option<ConfigOptionInt>("enable_long_retraction_when_cut");
    const int level = level_opt ? level_opt->value : 0;
    const auto *machine_long = config.option<ConfigOptionBools>("long_retractions_when_cut");
    const bool machine_activated = machine_long && !machine_long->values.empty() && machine_long->values[0] == 1;
    const auto *printer_dist = config.option<ConfigOptionFloats>("retraction_distances_when_cut");
    const auto *fil_dist = config.option<ConfigOptionFloats>("filament_retraction_distances_when_cut");
    const auto *fil_long = config.option<ConfigOptionBools>("filament_long_retractions_when_cut");
    std::vector<int> out;
    for (size_t i = 0; i < filaments; ++i) {
        const double printer_retract = printer_dist && !printer_dist->values.empty() ? printer_dist->get_at(0) : 18.0;
        int retract = level && machine_activated ? int(printer_retract) : 0;
        const unsigned char activated = fil_long && i < fil_long->values.size() ? fil_long->values[i] : 0;
        if (activated == 0) retract = 0;
        else if (activated == 1 && level == int(LongRectrationLevel::EnableFilament)) {
            const double d = fil_dist && i < fil_dist->values.size() ? fil_dist->values[i] : NAN;
            retract = std::isnan(d) ? int(printer_retract) : int(d);
        }
        out.push_back(int(nozzle_volume_val - PI * 1.75 * 1.75 / 4 * retract));
    }
    return out;
}

/// Orca CLI (OrcaSlicer.cpp) ile aynı renk tabanlı temizleme matrisi: satır önceki, sütun sonraki filament.
std::vector<double> auto_flush_matrix(const DynamicPrintConfig &config, const std::vector<std::string> &colours)
{
    const size_t n = colours.size();
    std::vector<double> m(n * n, 0.0);
    const std::vector<int> mins = min_flush_volumes(config, n);
    const auto *dataset_opt = config.option<ConfigOptionIntsNullable>("nozzle_flush_dataset");
    const int dataset = dataset_opt && !dataset_opt->values.empty() && !dataset_opt->is_nil(0) ? dataset_opt->get_at(0) : 0;
    const auto *support = config.option<ConfigOptionBools>("filament_is_support");
    for (size_t from = 0; from < n; ++from) {
        const auto a = parse_colour(colours[from]);
        const bool from_support = support && support->get_at(from);
        for (size_t to = 0; to < n; ++to) {
            if (from == to) continue;
            int volume;
            if (support && support->get_at(to)) {
                volume = g_flush_volume_to_support;
            } else {
                const auto b = parse_colour(colours[to]);
                FlushVolCalculator calc(mins[from], g_max_flush_volume, dataset);
                volume = calc.calc_flush_vol(a[3], a[0], a[1], a[2], b[3], b[0], b[1], b[2]);
                if (from_support) volume = std::max(g_min_flush_volume_from_support, volume);
            }
            m[n * from + to] = volume;
        }
    }
    return m;
}

/// Sahnede kullanılan en büyük filament numarası (nesne/parça ataması ve renk boyaması) ve açıklaması.
std::pair<int, std::string> highest_filament(const Model &model)
{
    int best = 0;
    std::string where;
    for (const ModelObject *o : model.objects) {
        for (const ModelVolume *v : o->volumes) {
            if (!v->is_model_part()) continue;
            const int e = v->extruder_id();
            if (e > best) { best = e; where = "“" + o->name + "” filament " + std::to_string(e) + "'e atanmış"; }
            if (!v->mmu_segmentation_facets.empty())
                for (EnforcerBlockerType st : TriangleSelector::extract_used_facet_states(v->mmu_segmentation_facets.get_data()))
                    if (int(st) > best) { best = int(st); where = "“" + o->name + "” " + std::to_string(int(st)) + ". filament rengiyle boyanmış"; }
        }
    }
    return {best, where};
}

bool painted_with_colour(const Model &model)
{
    for (const ModelObject *o : model.objects)
        for (const ModelVolume *v : o->volumes)
            if (v->is_model_part() && v->is_mm_painted()) return true;
    return false;
}

struct TowerBox {
    double x0, y0, x1, y1;
};

bool overlaps(const TowerBox &a, const BoundingBoxf3 &b, double gap)
{
    return a.x0 < b.max.x() + gap && a.x1 > b.min.x() - gap && a.y0 < b.max.y() + gap && a.y1 > b.min.y() - gap;
}

/// Kule için aday köşeler (arka sağ, arka sol, ön sağ, ön sol; tabla kenarından 15 mm — Orca CLI payı).
/// footprint: kulenin konuma göre kapladığı alan (min/max, brim dahil). İlk uyan aday; yoksa nullopt.
std::optional<Vec2d> place_tower(const Model &model, const BoundingBoxf &bed, const BoundingBoxf &footprint)
{
    const double margin = 15.0, gap = 5.0;
    const double w = footprint.max.x() - footprint.min.x(), d = footprint.max.y() - footprint.min.y();
    const double left = bed.min.x() + margin, right = bed.max.x() - margin - w;
    const double front = bed.min.y() + margin, back = bed.max.y() - margin - d;
    const std::vector<Vec2d> corners = {{right, back}, {left, back}, {right, front}, {left, front}};
    for (const Vec2d &c : corners) {
        // c: kulenin kapladığı alanın sol-ön köşesi → konum = c - footprint.min
        const TowerBox box{c.x(), c.y(), c.x() + w, c.y() + d};
        if (box.x0 < bed.min.x() || box.y0 < bed.min.y() || box.x1 > bed.max.x() || box.y1 > bed.max.y()) continue;
        bool free = true;
        for (const ModelObject *o : model.objects)
            if (overlaps(box, o->instance_bounding_box(0), gap)) { free = false; break; }
        if (free) return Vec2d(c.x() - footprint.min.x(), c.y() - footprint.min.y());
    }
    return std::nullopt;
}

int fail_status(mc_session *s, const std::string &message, mc_status status = MC_ERROR)
{
    if (s) set_error(*s, message);
    return status;
}

} // namespace

namespace monge {

int apply_filaments(mc_session &s, DynamicPrintConfig &config, const Model &model, bool for_slicing)
{
    SessionExt &e = ext(s);
    const size_t n = 1 + e.extra_filaments.size();

    // Yuva 1'in filament değerleri birleşik yapılandırmada zaten var (dizin 0). Diğer yuvalar: her vektör
    // ayarın 0. öğesi n. sıraya (Orca CLI: set_at(src, index - 1, 0)); profil dışı ayarlar motor varsayılanı.
    if (n > 1) {
        std::set<std::string> keys;
        for (const std::string &key : Preset::filament_options()) keys.insert(key);
        keys.insert("filament_colour");
        for (const FilamentSlot &slot : e.extra_filaments)
            for (const std::string &key : slot_config(slot).keys()) keys.insert(key);
        static const std::set<std::string> skipped = {"compatible_prints", "compatible_printers", "filament_settings_id",
                                                      "filament_map", "filament_self_index", "inherits"};
        const DynamicPrintConfig &defaults = DynamicPrintConfig::full_print_config();
        std::vector<DynamicPrintConfig> slots;
        for (const FilamentSlot &slot : e.extra_filaments) slots.push_back(slot_config(slot));
        for (const std::string &key : keys) {
            if (skipped.count(key)) continue;
            auto *dst = dynamic_cast<ConfigOptionVectorBase *>(config.option(key));
            if (!dst || dst->size() == 0) continue;
            const ConfigOption *fallback = defaults.option(key);
            dst->resize(1);
            for (size_t k = 0; k < slots.size(); ++k) {
                const ConfigOption *src = slots[k].option(key);
                if (!src || src->type() != dst->type() || (dynamic_cast<const ConfigOptionVectorBase *>(src) &&
                                                            static_cast<const ConfigOptionVectorBase *>(src)->size() == 0))
                    src = fallback && fallback->type() == dst->type() ? fallback : config.option(key);
                dst->set_at(src, k + 1, 0);
            }
        }
        // Profil adları ve renkler yuvanın kendi alanlarından.
        auto *ids = config.option<ConfigOptionStrings>("filament_settings_id", true);
        ids->values.resize(n, ids->values.empty() ? std::string() : ids->values.front());
        auto *colours = config.option<ConfigOptionStrings>("filament_colour", true);
        colours->values.resize(n, "#FFFFFF");
        for (size_t k = 0; k < e.extra_filaments.size(); ++k) {
            if (!e.extra_filaments[k].name.empty()) ids->values[k + 1] = e.extra_filaments[k].name;
            if (!e.extra_filaments[k].colour.empty()) colours->values[k + 1] = e.extra_filaments[k].colour;
        }
    }

    // Tek nozul: her filament 1. ekstrüdere (Orca CLI). Kendi dizinleri 1..n.
    config.option<ConfigOptionInts>("filament_map", true)->values.assign(n, 1);
    if (print_config_def.get("filament_self_index")) {
        auto *self = config.option<ConfigOptionInts>("filament_self_index", true);
        self->values.resize(n);
        for (size_t i = 0; i < n; ++i) self->values[i] = int(i + 1);
    }

    // Temizleme matrisi: elle verilmişse o (boyut tutmalı), yoksa renklerden Orca hesabı. Varsayılan 4×4 matris
    // n ≠ 4'te yanlış okunur (Orca filament_colour boyutuyla dizinler), bu yüzden her zaman n×n yazılır.
    if (n > 1) {
        const auto &colours = config.option<ConfigOptionStrings>("filament_colour")->values;
        std::vector<double> matrix = e.flush_matrix.size() == n * n ? e.flush_matrix : auto_flush_matrix(config, colours);
        config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = matrix;
        // Çarpan proje ayarıdır; profil ya da kullanıcı vermediyse Orca CLI gibi 1.
        if (!option_from_user(s, "flush_multiplier")) config.option<ConfigOptionFloats>("flush_multiplier", true)->values.assign(1, 1.0);
    }

    if (!for_slicing) return int(n);

    // Kapsam: atanmış/boyanmış filament yuva sayısını aşmasın.
    const auto [highest, where] = highest_filament(model);
    if (n > 1 && highest > int(n))
        throw Slic3r::RuntimeError(where + ", ama yalnızca " + std::to_string(n) + " filament var");

    // Kule konumu: kullanıcı/proje vermediyse tablada nesnelerle çakışmayan köşe (Orca'nın varsayılanı 15,220
    // Kobra X'te tablaya sığmayabilir). Son iyi konum oturumda saklanır; dilimden sonra gerçek boyutla denetlenir.
    if (n > 1 && config.opt_bool("enable_prime_tower") && !option_from_user(s, "wipe_tower_x") && !option_from_user(s, "wipe_tower_y")) {
        const BoundingBoxf bed(config.option<ConfigOptionPoints>("printable_area")->values);
        // İlk tahmin yalnızca ayarlardan (kare; derinlik dilimden önce bilinmez): kesin dilim oturum geçmişine
        // bağlı olmasın. Gerçek boyut çakışırsa relocate_wipe_tower aynı kuralla taşır.
        const double w = config.opt_float("prime_tower_width");
        const double brim = std::max(0.0, config.opt_float("prime_tower_brim_width"));
        const BoundingBoxf footprint(Vec2d(-brim, -brim), Vec2d(w + brim, w + brim));
        std::optional<Vec2d> pos = place_tower(model, bed, footprint);
        if (pos) {
            config.option<ConfigOptionFloats>("wipe_tower_x", true)->values.assign(1, pos->x());
            config.option<ConfigOptionFloats>("wipe_tower_y", true)->values.assign(1, pos->y());
        }
    }
    return int(n);
}

bool relocate_wipe_tower(mc_session &s, const Print &print, const Model &model, DynamicPrintConfig &config)
{
    if (!print.has_wipe_tower() || option_from_user(s, "wipe_tower_x") || option_from_user(s, "wipe_tower_y")) return false;
    const BoundingBoxf bbx = print.get_wipe_tower_bbx();
    if (!bbx.defined) return false;
    const BoundingBoxf bed(config.option<ConfigOptionPoints>("printable_area")->values);
    const double x = config.option<ConfigOptionFloats>("wipe_tower_x")->get_at(0), y = config.option<ConfigOptionFloats>("wipe_tower_y")->get_at(0);
    const TowerBox now{x + bbx.min.x(), y + bbx.min.y(), x + bbx.max.x(), y + bbx.max.y()};
    bool ok = now.x0 >= bed.min.x() && now.y0 >= bed.min.y() && now.x1 <= bed.max.x() && now.y1 <= bed.max.y();
    for (const ModelObject *o : model.objects)
        if (ok && overlaps(now, o->instance_bounding_box(0), 2.0)) ok = false;
    if (ok) return false;
    const std::optional<Vec2d> pos = place_tower(model, bed, bbx);
    if (!pos) return false; // yer yok: Orca konumuyla kalır, uyarı rapordan
    config.option<ConfigOptionFloats>("wipe_tower_x", true)->values.assign(1, pos->x());
    config.option<ConfigOptionFloats>("wipe_tower_y", true)->values.assign(1, pos->y());
    return true;
}

void add_filament_stats(ojson &out, const Print &print, const GCodeProcessorResult &result, const DynamicPrintConfig &config)
{
    const auto &ps = result.print_statistics;
    const auto &diameters = config.option<ConfigOptionFloats>("filament_diameter")->values;
    const auto &densities = config.option<ConfigOptionFloats>("filament_density")->values;
    const auto *colours = config.option<ConfigOptionStrings>("filament_colour");
    const size_t n = diameters.size();
    auto grams = [&](size_t id, double volume) { return volume * (id < densities.size() ? densities[id] : densities.front()) * 0.001; };
    auto mm = [&](size_t id, double volume) {
        const double d = id < diameters.size() ? diameters[id] : diameters.front();
        return volume / (PI * 0.25 * d * d);
    };
    auto value = [](const std::map<size_t, double> &m, size_t id) {
        auto it = m.find(id);
        return it == m.end() ? 0.0 : it->second;
    };
    // Orca GCodeViewer filament tablosu: model, destek, temizleme (flush), kule sütunları; toplam = dördünün toplamı.
    ojson list = ojson::array();
    double model_g = 0, support_g = 0, flush_g = 0, tower_g = 0;
    for (size_t id = 0; id < n; ++id) {
        // Orca filament tablosu gibi satır toplamı = sütunların toplamı (toplam hacim haritası kule payını
        // filamentler arasında farklı dağıtabiliyor; genel toplam ikisinde de aynıdır).
        const double vm = value(ps.model_volumes_per_extruder, id), vs = value(ps.support_volumes_per_extruder, id),
                     vf = value(ps.flush_per_filament, id), vt = value(ps.wipe_tower_volumes_per_extruder, id);
        const double total = vm + vs + vf + vt;
        if (total <= 0) continue;
        const double m = grams(id, vm), su = grams(id, vs), fl = grams(id, vf), tw = grams(id, vt);
        model_g += m;
        support_g += su;
        flush_g += fl;
        tower_g += tw;
        list.push_back({{"index", id + 1},
                        {"colour", colours && id < colours->values.size() ? colours->values[id] : ""},
                        {"model_g", m}, {"support_g", su}, {"flush_g", fl}, {"tower_g", tw},
                        {"total_g", grams(id, total)}, {"total_mm", mm(id, total)}});
    }
    out["filaments"] = list;
    out["model_g"] = model_g;
    out["support_g"] = support_g;
    out["flush_g"] = flush_g;
    out["tower_g"] = tower_g;
    out["filament_changes"] = ps.total_filament_changes;
    // Temizleme yazıcıda mı? Tek nozul + renk değişimi var + Orca'nın G-code'unda temizleme hacmi yok
    // (Kobra X: değiştirme makrosundaki itme hareketleri yorum satırı; ACE kendi miktarını uygular).
    const bool smm = config.opt_bool("single_extruder_multi_material");
    out["purge_in_printer"] = smm && ps.total_filament_changes > 0 && flush_g <= 1e-9 && !config.opt_bool("purge_in_prime_tower");
    if (print.has_wipe_tower()) {
        const BoundingBoxf bbx = print.get_wipe_tower_bbx();
        const double x = config.option<ConfigOptionFloats>("wipe_tower_x")->get_at(0), y = config.option<ConfigOptionFloats>("wipe_tower_y")->get_at(0);
        out["wipe_tower"] = {{"x0", x + bbx.min.x()}, {"y0", y + bbx.min.y()}, {"x1", x + bbx.max.x()}, {"y1", y + bbx.max.y()},
                             {"height", print.wipe_tower_data().height}};
    } else {
        out["wipe_tower"] = nullptr;
    }
    // Orca: bit 2 tabla dışı ekstrüzyon (+2 mm tolerans).
    if (result.gcode_check_result.error_code & (1 << 2)) out["warnings"].push_back("Baskının bir kısmı (ör. kule) tablanın dışına taşıyor");
    if (n > 1 && print.has_wipe_tower()) {
        const BoundingBoxf bed(config.option<ConfigOptionPoints>("printable_area")->values);
        const auto &tower = out["wipe_tower"];
        if (tower["x0"].get<double>() < bed.min.x() || tower["y0"].get<double>() < bed.min.y() || tower["x1"].get<double>() > bed.max.x() ||
            tower["y1"].get<double>() > bed.max.y())
            out["warnings"].push_back("Temizleme kulesi için tablada yer yok; nesneleri yaklaştırın ya da kule genişliğini azaltın");
    }
}

ojson split_project_filaments(DynamicPrintConfig &config)
{
    ojson slots = ojson::array();
    const auto *ids = config.option<ConfigOptionStrings>("filament_settings_id");
    const auto *colours = config.option<ConfigOptionStrings>("filament_colour");
    size_t n = std::max(ids ? ids->values.size() : 0, colours ? colours->values.size() : 0);
    if (n <= 1) return slots;
    std::set<std::string> keys;
    for (const std::string &key : Preset::filament_options()) keys.insert(key);
    keys.insert("filament_colour");
    keys.insert("filament_settings_id");
    for (size_t k = 0; k < n; ++k) {
        ojson values = ojson::object();
        for (const std::string &key : keys) {
            const auto *v = dynamic_cast<const ConfigOptionVectorBase *>(config.option(key));
            if (!v || v->size() < n) continue;
            std::unique_ptr<ConfigOption> one(config.option(key)->clone());
            auto *single = static_cast<ConfigOptionVectorBase *>(one.get());
            single->set_at(config.option(key), 0, k);
            single->resize(1);
            values[key] = one->serialize();
        }
        slots.push_back({{"name", ids && k < ids->values.size() ? ids->values[k] : ""},
                         {"colour", colours && k < colours->values.size() ? colours->values[k] : ""}, {"values", values}});
    }
    // Yuva 1'in değerleri oturumun filament kapsamına gider: birleşik yapılandırmada tek öğeye indirilir.
    for (const std::string &key : keys)
        if (auto *v = dynamic_cast<ConfigOptionVectorBase *>(config.option(key)); v && v->size() >= n) v->resize(1);
    for (const char *key : {"filament_map", "flush_volumes_matrix", "flush_volumes_vector", "filament_self_index"}) config.erase(key);
    return slots;
}

TriangleSelector::TriangleSplittingData remap_paint_states(const TriangleSelector::TriangleSplittingData &data, const std::vector<int> &state_map)
{
    // Orca TriangleSelector::serialize biçimi: her özgün üçgen için 2 bit bölünme sayısı (0–3); bölünmüşse 2 bit özel
    // kenar ve ardından (bölünme + 1) çocuk; yaprakta durum 2 bit, 3 ve üstü için "11" + 4 bit (durum − 3).
    TriangleSelector::TriangleSplittingData out;
    out.used_states.assign(data.used_states.size(), false);
    const std::vector<bool> &bits = data.bitstream;
    struct Walker {
        const std::vector<bool> &bits;
        const std::vector<int> &map;
        TriangleSelector::TriangleSplittingData &out;
        size_t pos = 0;
        bool next()
        {
            if (pos >= bits.size()) throw Slic3r::RuntimeError("Boyama verisi bozuk");
            return bits[pos++];
        }
        void put(bool bit) { out.bitstream.push_back(bit); }
        void triangle()
        {
            const bool s0 = next(), s1 = next();
            put(s0);
            put(s1);
            const int split = int(s0) | (int(s1) << 1);
            if (split) {
                put(next());
                put(next());
                for (int child = 0; child <= split; ++child) triangle();
                return;
            }
            const bool a = next(), b = next();
            int state = int(a) | (int(b) << 1);
            if (state == 3) {
                int rest = 0;
                for (int i = 0; i < 4; ++i) rest |= int(next()) << i;
                state = rest + 3;
            }
            const int mapped = state > 0 && state < int(map.size()) ? map[size_t(state)] : state;
            if (mapped >= 0 && size_t(mapped) < out.used_states.size()) out.used_states[size_t(mapped)] = true;
            if (mapped >= 3) {
                put(true);
                put(true);
                for (int i = 0; i < 4; ++i) put(((mapped - 3) >> i) & 1);
            } else {
                put(mapped & 0b01);
                put(mapped & 0b10);
            }
        }
    } walker{bits, state_map, out};
    for (const auto &entry : data.triangles_to_split) {
        walker.pos = size_t(entry.bitstream_start_idx);
        out.triangles_to_split.emplace_back(entry.triangle_idx, int(out.bitstream.size()));
        walker.triangle();
    }
    return out;
}

void apply_slot_map(mc_session &s, DynamicPrintConfig &config, Model &model)
{
    const std::vector<int> map = ext(s).slot_map;
    if (map.empty()) return;
    auto *colours = config.option<ConfigOptionStrings>("filament_colour", true);
    const size_t n = std::max<size_t>(colours->values.size(), 1);
    if (map.size() != n)
        throw Slic3r::RuntimeError("Yuva eşlemesi " + std::to_string(map.size()) + " filament için, projede " + std::to_string(n) + " filament var");
    const int slots = *std::max_element(map.begin(), map.end());
    bool identity = slots == int(n);
    for (size_t k = 0; k < n; ++k) identity = identity && map[k] == int(k + 1);
    if (identity) return;

    // Fiziksel yuva başına kaynak filament (boş yuva: -1; değerleri 1. filamentten, gri, hiçbir şey ona atanmaz).
    std::vector<int> source(size_t(slots), -1);
    for (size_t k = 0; k < n; ++k) source[size_t(map[k] - 1)] = int(k);
    std::set<std::string> keys;
    for (const std::string &key : Preset::filament_options()) keys.insert(key);
    for (const char *key : {"filament_colour", "filament_settings_id", "filament_type"}) keys.insert(key);
    for (const std::string &key : keys) {
        auto *v = dynamic_cast<ConfigOptionVectorBase *>(config.option(key));
        if (!v || v->size() == 0 || v->size() % n != 0) continue;
        const size_t stride = v->size() / n; // ör. ekstrüder çeşidine göre çoğaltılmış filament ayarları
        std::unique_ptr<ConfigOption> old(config.option(key)->clone());
        v->resize(size_t(slots) * stride, old.get());
        for (size_t p = 0; p < size_t(slots); ++p) {
            const size_t from = size_t(source[p] >= 0 ? source[p] : 0);
            for (size_t b = 0; b < stride; ++b) v->set_at(old.get(), p * stride + b, from * stride + b);
        }
    }
    for (size_t p = 0; p < size_t(slots); ++p)
        if (source[p] < 0) colours->values[p] = "#808080";
    config.option<ConfigOptionInts>("filament_map", true)->values.assign(size_t(slots), 1);
    if (print_config_def.get("filament_self_index")) {
        auto *self = config.option<ConfigOptionInts>("filament_self_index", true);
        self->values.resize(size_t(slots));
        for (size_t p = 0; p < size_t(slots); ++p) self->values[p] = int(p + 1);
    }
    // Temizleme matrisi yuvalara göre: renklerden (Orca) ya da kullanıcının matrisi eşlenmiş çiftlere.
    std::vector<double> matrix = auto_flush_matrix(config, colours->values);
    const std::vector<double> &user = ext(s).flush_matrix;
    if (user.size() == n * n)
        for (size_t i = 0; i < n; ++i)
            for (size_t j = 0; j < n; ++j) matrix[size_t(map[i] - 1) * size_t(slots) + size_t(map[j] - 1)] = user[i * n + j];
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = matrix;

    auto mapped = [&](int filament) { return filament >= 1 && filament <= int(n) ? map[size_t(filament - 1)] : filament; };
    // Filament numarası tutan baskı ayarları (0: varsayılan, dokunulmaz).
    for (const char *key : {"support_filament", "support_interface_filament", "wipe_tower_filament"})
        if (auto *o = config.option<ConfigOptionInt>(key)) o->value = mapped(o->value);
    std::vector<int> state_map(size_t(kMaxFilaments) + 1);
    for (size_t i = 0; i < state_map.size(); ++i) state_map[i] = int(i);
    for (size_t k = 0; k < n; ++k) state_map[k + 1] = map[k];
    for (ModelObject *object : model.objects) {
        // Atamasız nesne 1. filamenttir (ModelVolume::extruder_id); eşlenince açıkça yazılır.
        const ConfigOption *own = object->config.option("extruder");
        object->config.set("extruder", mapped(own && own->getInt() > 0 ? own->getInt() : 1));
        for (const char *key : {"support_filament", "support_interface_filament"})
            if (const ConfigOption *o = object->config.option(key); o && o->getInt() > 0) object->config.set(key, mapped(o->getInt()));
        for (ModelVolume *volume : object->volumes) {
            if (!volume->is_model_part()) continue;
            if (const ConfigOption *e = volume->config.option("extruder"); e && e->getInt() > 0)
                volume->config.set("extruder", mapped(e->getInt()));
            if (!volume->mmu_segmentation_facets.empty())
                volume->mmu_segmentation_facets.set_data(remap_paint_states(volume->mmu_segmentation_facets.get_data(), state_map));
        }
    }
}

void write_header_extras(const std::string &gcode_path, const DynamicPrintConfig &config, const ojson &filaments)
{
    if (config.opt_string("printer_model").rfind("Anycubic", 0) != 0) return;
    // Anycubic Slicer Next 2.0 biçimi (anahtarlar alfabetik, boşluksuz): kullanılan her filament için tür, RGB renk
    // ve G-code'daki T numarası (0'dan).
    const auto *types = config.option<ConfigOptionStrings>("filament_type");
    nlohmann::json list = nlohmann::json::array();
    for (const auto &f : filaments) {
        const size_t index = f.value("index", size_t(1)) - 1;
        const auto rgba = parse_colour(f.value("colour", std::string("#FFFFFF")));
        list.push_back({{"material_type", types && index < types->values.size() ? types->values[index] : "PLA"},
                        {"paint_color", {int(rgba[0]), int(rgba[1]), int(rgba[2])}},
                        {"paint_index", int(index)}});
    }
    if (list.empty()) return;
    const std::string line = "; paint_info = " + list.dump() + "\n";
    const std::string marker = "; HEADER_BLOCK_END";

    // Başlık dosyanın başındadır; geçici dosyaya yazılıp yerine taşınır (yarım dosya kalmaz).
    std::FILE *in = std::fopen(gcode_path.c_str(), "rb");
    if (!in) throw Slic3r::RuntimeError("G-code başlığı yazılamadı: dosya açılamadı");
    std::string head(65536, '\0');
    head.resize(std::fread(head.data(), 1, head.size(), in));
    const size_t at = head.find(marker);
    if (at == std::string::npos) { std::fclose(in); return; } // başlık bloğu yoksa dokunulmaz
    const std::string temp = gcode_path + ".monge-header";
    std::FILE *out = std::fopen(temp.c_str(), "wb");
    if (!out) { std::fclose(in); throw Slic3r::RuntimeError("G-code başlığı yazılamadı: geçici dosya"); }
    bool ok = std::fwrite(head.data(), 1, at, out) == at && std::fwrite(line.data(), 1, line.size(), out) == line.size() &&
              std::fwrite(head.data() + at, 1, head.size() - at, out) == head.size() - at;
    std::vector<char> buffer(1 << 20);
    while (ok) {
        const size_t got = std::fread(buffer.data(), 1, buffer.size(), in);
        if (got == 0) break;
        ok = std::fwrite(buffer.data(), 1, got, out) == got;
    }
    ok = ok && !std::ferror(in);
    std::fclose(in);
    ok = std::fclose(out) == 0 && ok;
    if (!ok || std::rename(temp.c_str(), gcode_path.c_str()) != 0) {
        std::remove(temp.c_str());
        throw Slic3r::RuntimeError("G-code başlığı yazılamadı");
    }
}

} // namespace monge

extern "C" {

mc_status mc_set_filament_slots(mc_session *s, const mc_filament_slot *slots, int count)
{
    if (!s || count < 0 || count >= kMaxFilaments || (count > 0 && !slots)) return mc_status(fail_status(s, "Geçersiz bağımsız değişken"));
    std::vector<FilamentSlot> out;
    try {
        for (int i = 0; i < count; ++i) {
            const mc_filament_slot &in = slots[i];
            FilamentSlot slot;
            if (in.profile_path && *in.profile_path) {
                ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Enable);
                std::map<std::string, std::string> key_values;
                std::string reason;
                if (slot.base.load_from_json(in.profile_path, context, true, key_values, reason) != 0)
                    return mc_status(fail_status(s, "Filament profili yüklenemedi: " + reason));
            } else {
                slot.base = filament_scope_config(*s); // yuva 1'in profili (değişiklikleriyle)
            }
            if (in.values_json && *in.values_json) {
                const ojson values = ojson::parse(in.values_json, nullptr, false);
                if (values.is_discarded() || !values.is_object()) return mc_status(fail_status(s, "Filament değerleri JSON nesnesi olmalı"));
                ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Disable);
                for (const auto &[key, value] : values.items()) {
                    if (!value.is_string()) continue;
                    if (!print_config_def.get(key)) continue; // tanınmayan anahtarlar (eski sürüm) atlanır
                    DynamicPrintConfig probe;
                    if (!probe.set_deserialize_nothrow(key, value.get<std::string>(), context))
                        return mc_status(fail_status(s, "Filament değeri çevrilemedi: " + key + " = " + value.get<std::string>(), MC_INVALID_VALUE));
                    slot.edits.set_key_value(key, probe.option(key)->clone());
                }
            }
            if (in.name) slot.name = in.name;
            if (in.colour) {
                slot.colour = in.colour;
                const std::string c = slot.colour;
                if (c.size() != 7 && c.size() != 9) return mc_status(fail_status(s, "Renk #RRGGBB biçiminde olmalı: " + c, MC_INVALID_VALUE));
            }
            out.push_back(std::move(slot));
        }
    } catch (const std::exception &ex) {
        return mc_status(fail_status(s, std::string("Filament yuvaları ayarlanamadı: ") + ex.what()));
    }
    SessionExt &e = ext(*s);
    if (out.size() != e.extra_filaments.size()) e.flush_matrix.clear(); // boyutu değişen elle matris geçersiz
    e.extra_filaments = std::move(out);
    return MC_OK;
}

mc_status mc_set_filament_slot_map(mc_session *s, const int *slots, int count)
{
    if (!s || count < 0 || (count > 0 && !slots) || count > kMaxFilaments)
        return mc_status(fail_status(s, "Geçersiz bağımsız değişken", MC_INVALID_VALUE));
    std::vector<int> map(slots, slots + count);
    std::set<int> seen;
    for (int slot : map)
        if (slot < 1 || slot > kMaxFilaments || !seen.insert(slot).second)
            return mc_status(fail_status(s, "Yuva numaraları 1–16 arası ve birbirinden farklı olmalı", MC_INVALID_VALUE));
    ext(*s).slot_map = std::move(map);
    return MC_OK;
}

int mc_filament_count(mc_session *s) { return s ? 1 + int(ext(*s).extra_filaments.size()) : 0; }

mc_status mc_set_flush_matrix(mc_session *s, const double *matrix, int count)
{
    if (!s || count < 0 || (count > 0 && !matrix)) return mc_status(fail_status(s, "Geçersiz bağımsız değişken"));
    const size_t n = 1 + ext(*s).extra_filaments.size();
    if (count != 0 && size_t(count) != n * n)
        return mc_status(fail_status(s, "Temizleme matrisi " + std::to_string(n) + "×" + std::to_string(n) + " olmalı", MC_INVALID_VALUE));
    for (int i = 0; i < count; ++i)
        if (!(matrix[i] >= 0 && matrix[i] <= g_max_flush_volume))
            return mc_status(fail_status(s, "Temizleme hacmi 0–" + std::to_string(g_max_flush_volume) + " mm³ olmalı", MC_INVALID_VALUE));
    ext(*s).flush_matrix.assign(matrix, matrix + count);
    return MC_OK;
}

char *mc_flush_info(mc_session *s)
{
    if (!s) return nullptr;
    try {
        DynamicPrintConfig config = merged_config(*s);
        const int n = apply_filaments(*s, config, scene_model(*s), false);
        ojson out;
        out["filaments"] = n;
        out["auto"] = ext(*s).flush_matrix.empty();
        out["matrix"] = n > 1 ? config.option<ConfigOptionFloats>("flush_volumes_matrix")->values : std::vector<double>{0.0};
        out["multiplier"] = config.option<ConfigOptionFloats>("flush_multiplier")->get_at(0);
        out["colours"] = config.option<ConfigOptionStrings>("filament_colour")->values;
        out["purge_in_prime_tower"] = config.opt_bool("purge_in_prime_tower");
        out["single_extruder_multi_material"] = config.opt_bool("single_extruder_multi_material");
        out["enable_prime_tower"] = config.opt_bool("enable_prime_tower");
        return dup(out.dump());
    } catch (const std::exception &ex) {
        set_error(*s, std::string("Temizleme bilgisi okunamadı: ") + ex.what());
        return nullptr;
    }
}

mc_status mc_scene_set_volume_extruder(mc_session *s, long id, int volume_index, int extruder)
{
    const int i = s ? scene_index(*s, id) : -1;
    if (i < 0) return mc_status(fail_status(s, "Nesne bulunamadı"));
    if (extruder < 0 || extruder > kMaxFilaments) return mc_status(fail_status(s, "Geçersiz filament numarası", MC_INVALID_VALUE));
    ModelObject *object = scene_model(*s).objects[size_t(i)];
    int k = 0;
    for (ModelVolume *v : object->volumes) {
        if (!v->is_model_part()) continue;
        if (k++ != volume_index) continue;
        if (extruder == 0) v->config.erase("extruder");
        else v->config.set("extruder", extruder);
        return MC_OK;
    }
    return mc_status(fail_status(s, "Parça bulunamadı"));
}

char *mc_scene_parts(mc_session *s, long id)
{
    const int i = s ? scene_index(*s, id) : -1;
    if (i < 0) { if (s) set_error(*s, "Nesne bulunamadı"); return nullptr; }
    const ModelObject *object = scene_model(*s).objects[size_t(i)];
    ojson out = ojson::array();
    for (const ModelVolume *v : object->volumes) {
        if (!v->is_model_part()) continue;
        const ConfigOption *own = v->config.option("extruder");
        out.push_back({{"name", v->name}, {"extruder", own ? own->getInt() : 0}, {"effective_extruder", v->extruder_id()},
                       {"triangles", v->mesh().its.indices.size()}});
    }
    return dup(out.dump());
}

} // extern "C"
