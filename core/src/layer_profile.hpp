// Değişken katman yüksekliği (nesne başına katman profili) — motor içi bağlantılar.
// C arayüzü include/monge_core.h sonundadır; uygulaması layer_profile.cpp. Oturumun iç yapısı
// monge_core.cpp'de kaldığından bu dosya yalnızca orada tanımlanan küçük erişim işlevlerini bildirir.

#ifndef MONGE_LAYER_PROFILE_HPP
#define MONGE_LAYER_PROFILE_HPP

#include "monge_core.h"

#include <nlohmann/json.hpp>

#include <string>

namespace Slic3r {
class DynamicPrintConfig;
class Model;
class ModelObject;
} // namespace Slic3r

namespace monge {

// --- monge_core.cpp'de tanımlı oturum erişimi ---
// Sahnedeki nesne; bulunamazsa nullptr (hata metni oturuma yazılır).
Slic3r::ModelObject *scene_object(mc_session *s, long id);
// Sahne modeli (proje üst verisi için).
Slic3r::Model &scene_model(mc_session *s);
// Dilimlemede kullanılan birleşik yapılandırma (profiller + değişiklikler).
Slic3r::DynamicPrintConfig scene_config(const mc_session *s);
void set_error(mc_session *s, const std::string &message);

// --- layer_profile.cpp ---
// Proje açılırken: 3MF'deki "Monge" önekli üst veri öğeleri sahne modeline taşınır ve sonuç olarak döner
// ({anahtar: değer}). Arayüz bunları (ör. değişken katman ayarları) bir sonraki kayıtta aynen yazdırabilir.
nlohmann::ordered_json take_project_metadata(const Slic3r::Model &loaded, Slic3r::Model &scene);

} // namespace monge

#endif
