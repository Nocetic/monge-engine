// Monge Core iç başlığı: mc_session'a ek özelliklerin (yüzey boyama, çoklu filament) durumu ve
// monge_core.cpp'nin bu dosyalara açtığı erişim fonksiyonları. Yalnızca motorun kendi kaynakları içindir;
// dışarı açık arayüz include/monge_core.h'dir.

#ifndef MONGE_SESSION_EXT_HPP
#define MONGE_SESSION_EXT_HPP

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Model.hpp>

#include <nlohmann/json.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct mc_session;

namespace Slic3r {
class Print;
struct GCodeProcessorResult;
} // namespace Slic3r

namespace monge {

struct PaintCache; // painting.cpp

/// Ek filament yuvası (2. ve sonraki): kalıtımı çözülmüş Orca filament profili + bu oturumdaki değişiklikler.
/// 1. yuva her zaman oturumun filament kapsamıdır (base[FILAMENT] + edits[FILAMENT]).
struct FilamentSlot {
    Slic3r::DynamicPrintConfig base;
    Slic3r::DynamicPrintConfig edits;
    std::string name;   // filament_settings_id
    std::string colour; // "#RRGGBB"; boşsa profilin rengi
};

/// Süren fırça çizgisi: ardışık isabetler aynı hacimdeyse aralarına kapsül uygulanır (Orca gibi kesintisiz).
struct StrokeState {
    bool valid = false;
    long object = -1;
    int kind = -1;
    size_t volume = 0;
    Slic3r::Vec3f last = Slic3r::Vec3f::Zero();
};

struct SessionExt {
    /// Etkileşimli boyama önbelleği: (hacim kimliği, tür) → TriangleSelector. Hacim sahneden kalkınca ya da
    /// boyama başka yoldan değişince (zaman damgası) geçersiz sayılıp yeniden kurulur.
    std::map<std::pair<size_t, int>, std::shared_ptr<PaintCache>> paint;
    StrokeState stroke;
    std::vector<FilamentSlot> extra_filaments;
    /// Kullanıcının elle verdiği temizleme (flush) matrisi (n×n, mm³); boşsa renklerden Orca hesaplar.
    std::vector<double> flush_matrix;
    /// Proje filamenti → yazıcının fiziksel yuvası (ör. ACE; 1'den): slot_map[k] = (k+1). filamentin yuvası. Boş:
    /// yuva = filament numarası. Yalnızca dilimlemede uygulanır (sahne ve proje, proje numaralarıyla kalır).
    std::vector<int> slot_map;
};

// --- monge_core.cpp'de tanımlı erişimler ---
Slic3r::Model &scene_model(mc_session &s);
std::vector<long> &scene_ids(mc_session &s);
int scene_index(const mc_session &s, long id);
SessionExt &ext(mc_session &s);
/// Motor varsayılanları + yazıcı + baskı + (1. yuva) filament, düzenlemelerle; normalize edilmiş.
Slic3r::DynamicPrintConfig merged_config(const mc_session &s);
void set_error(mc_session &s, const std::string &message);
/// Ayar profillerden (yazıcı/baskı/filament tabanı) ya da kullanıcı değişikliklerinden mi geliyor (motor varsayılanı değil)?
bool option_from_user(const mc_session &s, const std::string &key);
/// Filament kapsamının (1. yuva) geçerli değerleri: profil + değişiklikler.
Slic3r::DynamicPrintConfig filament_scope_config(const mc_session &s);

// --- painting.cpp ---
/// Önbellekteki seçicileri hacimlerin FacetsAnnotation'ına işler (dilimleme/kaydetme öncesi gerekmez:
/// her fırça darbesinden sonra zaten işlenir; güvenlik için).
void drop_stale_paint_caches(mc_session &s);

// --- multimaterial.cpp ---
/// Dilimleme yapılandırmasına çoklu filament değerlerini işler (filament vektörleri, filament_map,
/// temizleme matrisi; for_slicing ise kule konumu). Dönüş: filament sayısı. Dilimlemede sahne yuva sayısını
/// aşan atama/boyama içeriyorsa hata atar.
int apply_filaments(mc_session &s, Slic3r::DynamicPrintConfig &config, const Slic3r::Model &model, bool for_slicing);
/// Dilimden sonra kule tabla dışında ya da nesneyle çakışıyorsa gerçek boyutuyla başka köşeye taşır (config'e
/// yazar). Dönüş: taşındı mı (taşındıysa Print yeniden apply + process edilmeli).
bool relocate_wipe_tower(mc_session &s, const Slic3r::Print &print, const Slic3r::Model &model, Slic3r::DynamicPrintConfig &config);
/// Dilim sonucuna filament başına model/destek/temizleme/kule gramları, renk değişimi sayısı ve kule alanı.
void add_filament_stats(nlohmann::ordered_json &out, const Slic3r::Print &print, const Slic3r::GCodeProcessorResult &result,
                        const Slic3r::DynamicPrintConfig &config);
/// 3MF'den okunan çoklu filament yapılandırmasını yuvalara ayırır (yuva başına ad, renk ve değerler) ve
/// birleşik yapılandırmayı 1. yuvaya indirir.
nlohmann::ordered_json split_project_filaments(Slic3r::DynamicPrintConfig &config);
/// Yuva eşlemesi (SessionExt::slot_map) varsa dilimleme yapılandırmasını ve modelin kopyasını fiziksel yuva sırasına
/// çevirir: filament vektörleri en büyük yuvaya genişler (boş yuvalar kullanılmaz), filament numarası tutan ayarlar,
/// nesne/parça atamaları ve renk boyası eşlenir; temizleme matrisi yuvalara göre. apply_filaments'tan sonra çağrılır.
void apply_slot_map(mc_session &s, Slic3r::DynamicPrintConfig &config, Slic3r::Model &model);
/// Boyama verisindeki durumları yeniden numaralar (state_map[eski] = yeni; 0 dokunulmaz). Orca biçimiyle birebir:
/// kimlik eşlemesi girdiyi aynen döndürür.
Slic3r::TriangleSelector::TriangleSplittingData remap_paint_states(const Slic3r::TriangleSelector::TriangleSplittingData &data,
                                                                   const std::vector<int> &state_map);
/// Anycubic yazıcılarda G-code başlığına Anycubic Slicer Next'in `; paint_info` satırını ekler (kullanılan her
/// filament: tür, renk, 0'dan sıra = G-code'daki T numarası). Yazıcı USB baskısında ACE eşleştirmesi için okur.
void write_header_extras(const std::string &gcode_path, const Slic3r::DynamicPrintConfig &config, const nlohmann::ordered_json &filaments);

} // namespace monge

#endif
