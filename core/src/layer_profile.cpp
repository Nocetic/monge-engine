// Değişken katman yüksekliği: nesne başına katman profili (Orca ModelObject::layer_height_profile).
// Profil, nesnenin tabanından ölçülen (z, katman kalınlığı) çiftleridir. Orca bunu dilimlemede
// (PrintObject::update_layer_height_profile → generate_object_layers) ve 3MF'de
// (Metadata/layer_heights_profile.txt) kullanır; adaptif üretim ve yumuşatma Orca'nın kendi işlevleridir
// (layer_height_profile_adaptive, smooth_height_profile). Orca kaynağı değiştirilmez.
//
// Geçerlilik Orca'nın kuralıyla aynıdır: profilin son z'si nesne yüksekliğine (1e-3 içinde) ve ilk kalınlığı ilk
// katman yüksekliğine eşit olmalı. Değilse Orca profili sessizce yok sayar ve sabit katmanla dilimler; bu yüzden
// sonuçta "valid" bildirilir. "basis" profilin girdilerinin (katman ayarları, nesnenin yönü/ölçeği) parmak izidir:
// değişince adaptif profil yeniden üretilmelidir.

#include "layer_profile.hpp"

#include <libslic3r/libslic3r.h>
#include <libslic3r/Model.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Slicing.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace Slic3r;
using ojson = nlohmann::ordered_json;

namespace {

constexpr const char *kMetadataPrefix = "Monge";

char *dup_string(const std::string &s)
{
    char *out = static_cast<char *>(std::malloc(s.size() + 1));
    std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

mc_status fail(mc_session *s, const std::string &message, mc_status status = MC_ERROR)
{
    monge::set_error(s, message);
    return status;
}

/// Filament büzülme telafisi (Print::shrinkage_compensation ile aynı, tek filament).
Vec3d shrinkage(const DynamicPrintConfig &config)
{
    auto first = [&](const char *key) {
        const auto *opt = config.option<ConfigOptionPercents>(key);
        const double v = opt && !opt->values.empty() ? opt->values.front() : 100.;
        return v > 0. ? 100. / v : 1.;
    };
    const double xy = first("filament_shrink");
    return Vec3d(xy, xy, first("filament_shrinkage_compensation_z"));
}

/// Nesnenin dilimleme parametreleri: Print'in kullandığıyla aynı (PrintObject::slicing_parameters, yükseklik
/// örneğin dönüşümüyle ModelObject::max_z).
SlicingParameters slicing_params(const DynamicPrintConfig &config, const ModelObject &object)
{
    return PrintObject::slicing_parameters(config, object, float(object.max_z()), shrinkage(config));
}

/// Orca'nın PrintObject::update_layer_height_profile içindeki doğrulaması.
bool profile_valid(const std::vector<coordf_t> &profile, const SlicingParameters &sp)
{
    if (profile.size() < 4 || (profile.size() & 1) != 0) return false;
    if (std::abs(profile[profile.size() - 2] - sp.object_print_z_uncompensated_max + sp.object_print_z_min) > 1e-3) return false;
    return profile[1] == sp.first_object_layer_height;
}

/// Profilin girdilerinin kararlı parmak izi (FNV-1a 64): katman sınırları, ilk katman, raft, nesne yüksekliği ve
/// örneğin döndürme/ölçeği (öteleme hariç; tabla üzerinde taşımak profili etkilemez).
std::string basis_of(const SlicingParameters &sp, const ModelObject &object)
{
    char buf[512];
    const Transform3d m = object.instances.front()->get_matrix_no_offset();
    int n = std::snprintf(buf, sizeof buf, "%.5f|%.5f|%.5f|%.5f|%.5f|%zu|%.4f|", sp.min_layer_height, sp.max_layer_height,
                          sp.layer_height, sp.first_object_layer_height, sp.object_print_z_uncompensated_height(),
                          sp.raft_layers(), sp.object_print_z_min);
    for (int r = 0; r < 3 && n > 0 && n < int(sizeof buf); ++r)
        for (int c = 0; c < 3 && n < int(sizeof buf); ++c) n += std::snprintf(buf + n, sizeof buf - size_t(n), "%.6f,", m(r, c) + 0.0);
    std::uint64_t h = 1469598103934665603ull;
    for (const char *p = buf; *p; ++p) {
        h ^= static_cast<unsigned char>(*p);
        h *= 1099511628211ull;
    }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(h));
    return out;
}

/// Dilimlenecek profil: geçerliyse nesnenin profili, değilse Orca'nın yedeği (katman aralıkları / sabit).
std::vector<coordf_t> effective_profile(const ModelObject &object, const SlicingParameters &sp)
{
    std::vector<coordf_t> profile;
    PrintObject::update_layer_height_profile(object, sp, profile);
    return profile;
}

/// Profil 3MF'nin saklama hassasiyetine (Orca "%f": 6 ondalık) yuvarlanır; böylece kaydedilip açılan proje bellekteki
/// profille bit bit aynı olur ve aynı G-code'u üretir. İlk katman kalınlığı Orca'nın tam eşitlik denetimi için korunur.
std::vector<coordf_t> quantized(std::vector<coordf_t> profile, const SlicingParameters &sp)
{
    for (size_t i = 0; i < profile.size(); ++i) {
        const coordf_t q = std::round(profile[i] * 1e6) / 1e6;
        profile[i] = (i & 1) && std::abs(profile[i] - sp.first_object_layer_height) < 5e-7 ? sp.first_object_layer_height : q;
    }
    return profile;
}

// Profil değişince ayrıca bir şey gerekmez: Print::apply profilin zaman damgasındaki farkı görüp o nesnenin bütün
// adımlarını geçersiz kılar (PrintApply.cpp, layer_height_profile.timestamp_matches), artımlı dilim kesin dilimle
// aynı sonucu verir (core/tests/mc_layer_test.c, tek nesne ve iki nesne + destek).

} // namespace

namespace monge {

ojson take_project_metadata(const Model &loaded, Model &scene)
{
    ojson out = ojson::object();
    if (scene.model_info) {
        auto &items = scene.model_info->metadata_items;
        for (auto it = items.begin(); it != items.end();)
            it = it->first.rfind(kMetadataPrefix, 0) == 0 ? items.erase(it) : std::next(it);
    }
    if (!loaded.model_info) return out;
    for (const auto &[key, value] : loaded.model_info->metadata_items) {
        if (key.rfind(kMetadataPrefix, 0) != 0) continue;
        if (!scene.model_info) scene.model_info = std::make_shared<ModelInfo>();
        scene.model_info->metadata_items[key] = value;
        out[key] = value;
    }
    return out;
}

} // namespace monge

extern "C" {

mc_status mc_scene_layer_profile_adaptive(mc_session *s, long id, double quality)
{
    ModelObject *object = monge::scene_object(s, id);
    if (!object) return MC_ERROR;
    if (!std::isfinite(quality)) return fail(s, "Kalite 0 ile 1 arasında olmalı", MC_INVALID_VALUE);
    try {
        const SlicingParameters sp = slicing_params(monge::scene_config(s), *object);
        // Orca'nın kalite çarpanı ters yöndedir: 0 en ince (en az yüzey sapması), 1 en kalın.
        const float factor = float(1.0 - std::clamp(quality, 0.0, 1.0));
        std::vector<coordf_t> profile = quantized(layer_height_profile_adaptive(sp, *object, factor), sp);
        if (!profile_valid(profile, sp)) return fail(s, "Adaptif katman profili üretilemedi");
        object->layer_height_profile.set(std::move(profile));
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Adaptif katman profili üretilemedi: ") + e.what());
    }
}

mc_status mc_scene_layer_profile_smooth(mc_session *s, long id, int radius, int keep_min)
{
    ModelObject *object = monge::scene_object(s, id);
    if (!object) return MC_ERROR;
    if (radius < 1 || radius > 10) return fail(s, "Yumuşatma yarıçapı 1 ile 10 arasında olmalı", MC_INVALID_VALUE);
    try {
        const SlicingParameters sp = slicing_params(monge::scene_config(s), *object);
        const std::vector<coordf_t> current = object->layer_height_profile.get();
        if (current.empty()) return fail(s, "Nesnede değişken katman profili yok");
        if (!profile_valid(current, sp)) return fail(s, "Katman profili nesneyle uyuşmuyor; önce yeniden oluşturun");
        std::vector<coordf_t> smoothed = quantized(smooth_height_profile(current, sp, HeightProfileSmoothingParams(unsigned(radius), keep_min != 0)), sp);
        object->layer_height_profile.set(std::move(smoothed));
        return MC_OK;
    } catch (const std::exception &e) {
        return fail(s, std::string("Katman profili yumuşatılamadı: ") + e.what());
    }
}

mc_status mc_scene_set_layer_profile(mc_session *s, long id, const double *values, int count)
{
    ModelObject *object = monge::scene_object(s, id);
    if (!object) return MC_ERROR;
    if (count == 0) return mc_scene_clear_layer_profile(s, id);
    if (!values || count < 4 || (count & 1) != 0)
        return fail(s, "Katman profili en az iki (z, yükseklik) çifti olmalı", MC_INVALID_VALUE);
    std::vector<coordf_t> profile(values, values + count);
    for (int i = 0; i < count; i += 2) {
        const double z = profile[size_t(i)], h = profile[size_t(i) + 1];
        if (!std::isfinite(z) || !std::isfinite(h) || z < 0 || h <= 0 || h > 10)
            return fail(s, "Katman profilinde geçersiz değer", MC_INVALID_VALUE);
        if (i > 0 && z < profile[size_t(i) - 2]) return fail(s, "Katman profilinde z artan sırada olmalı", MC_INVALID_VALUE);
    }
    try {
        profile = quantized(std::move(profile), slicing_params(monge::scene_config(s), *object));
    } catch (const std::exception &e) {
        return fail(s, std::string("Katman profili atanamadı: ") + e.what());
    }
    object->layer_height_profile.set(std::move(profile)); // aynıysa zaman damgası değişmez (Orca)
    return MC_OK;
}

mc_status mc_scene_clear_layer_profile(mc_session *s, long id)
{
    ModelObject *object = monge::scene_object(s, id);
    if (!object) return MC_ERROR;
    if (!object->layer_height_profile.empty()) object->layer_height_profile.clear();
    return MC_OK;
}

char *mc_scene_layer_profile(mc_session *s, long id)
{
    ModelObject *object = monge::scene_object(s, id);
    if (!object) return nullptr;
    try {
        const DynamicPrintConfig config = monge::scene_config(s);
        const SlicingParameters sp = slicing_params(config, *object);
        const std::vector<coordf_t> profile = object->layer_height_profile.get();
        const bool valid = profile_valid(profile, sp);
        const auto *precise = config.option<ConfigOptionBool>("precise_z_height");
        // Dilimlemede oluşacak katmanlar (alt, üst çiftleri; nesne tabanından, raft hariç) — üstleri döner.
        const std::vector<coordf_t> layers = generate_object_layers(sp, effective_profile(*object, sp), precise && precise->value);
        ojson tops = ojson::array();
        for (size_t i = 1; i < layers.size(); i += 2) tops.push_back(std::round(layers[i] * 1e6) / 1e6);
        ojson out;
        out["profile"] = profile;
        out["valid"] = valid;
        out["layers"] = tops;
        out["layer_count"] = layers.size() / 2;
        out["object_height"] = sp.object_print_z_uncompensated_height();
        out["layer_height"] = sp.layer_height;
        out["first_layer_height"] = sp.first_object_layer_height;
        out["min_layer_height"] = sp.min_layer_height;
        out["max_layer_height"] = sp.max_layer_height;
        out["basis"] = basis_of(sp, *object);
        return dup_string(out.dump());
    } catch (const std::exception &e) {
        fail(s, std::string("Katman profili okunamadı: ") + e.what());
        return nullptr;
    }
}

mc_status mc_project_set_metadata(mc_session *s, const char *key, const char *value)
{
    if (!s || !key) return fail(s, "Geçersiz bağımsız değişken");
    const std::string k = key;
    if (k.rfind(kMetadataPrefix, 0) != 0 || k.size() <= std::strlen(kMetadataPrefix) ||
        k.find_first_of("<>&\"' \t\r\n") != std::string::npos)
        return fail(s, std::string("Üst veri anahtarı \"") + kMetadataPrefix + "\" ile başlamalı ve boşluk/işaret içermemeli", MC_INVALID_VALUE);
    Model &model = monge::scene_model(s);
    if (!value) {
        if (model.model_info) model.model_info->metadata_items.erase(k);
        return MC_OK;
    }
    if (!model.model_info) model.model_info = std::make_shared<ModelInfo>();
    model.model_info->metadata_items[k] = value;
    return MC_OK;
}

} // extern "C"
