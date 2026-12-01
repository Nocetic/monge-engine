// Monge Core — Orca dilimleme motorunun (libslic3r) üzerindeki platformdan bağımsız C arayüzü.
//
// Arayüz katmanları (macOS'ta SwiftUI, ileride Windows) motora yalnızca bu başlık üzerinden erişir.
// Değerler Orca'nın serileştirme biçimindedir (ör. "0.2", "15%", vektörler virgülle).
// JSON döndüren fonksiyonların sonucu mc_free ile serbest bırakılır.
//
// İş parçacığı: bir oturum aynı anda tek iş parçacığından kullanılır. Tek istisna mc_cancel'dır;
// mc_slice çalışırken başka bir iş parçacığından çağrılabilir.

#ifndef MONGE_CORE_H
#define MONGE_CORE_H

#if defined(_WIN32)
#define MC_API __declspec(dllexport)
#else
#define MC_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mc_session mc_session;

typedef enum mc_scope {
    MC_SCOPE_PRINTER = 0,
    MC_SCOPE_PRINT = 1,
    MC_SCOPE_FILAMENT = 2,
} mc_scope;

typedef enum mc_status {
    MC_OK = 0,
    MC_ERROR = 1,         // ayrıntı mc_last_error
    MC_UNKNOWN_KEY = 2,   // motor bu ayarı tanımıyor
    MC_INVALID_VALUE = 3, // değer ayarın tipine çevrilemedi; eski değer korunur
} mc_status;

// Süreç başında bir kez: Orca kaynak dizini (resources), veri ve geçici dosya dizinleri.
MC_API mc_status mc_init(const char *resources_dir, const char *data_dir, const char *temp_dir);

MC_API mc_session *mc_session_create(void);
MC_API void mc_session_destroy(mc_session *session);

// Kalıtımı çözülmüş Orca profil JSON'unu kapsamın temel değerleri olarak yükler (motorun kendi
// yükleyicisiyle; eski anahtar/değer dönüşümleri uygulanır). Önceki değişiklikleri siler.
MC_API mc_status mc_load_profile(mc_session *session, mc_scope scope, const char *path);

// Tek ayarı değiştirir veya value == NULL ise profil değerine döndürür.
MC_API mc_status mc_set_option(mc_session *session, mc_scope scope, const char *key, const char *value);

// Kapsamın geçerli (profil + değişiklik) değeri; yoksa NULL. Sonuç mc_free ile serbest bırakılır.
MC_API char *mc_get_option(mc_session *session, mc_scope scope, const char *key);

// Dilimlemede kullanılan birleşik değer (yazıcı + baskı + filament ve motorun türettikleri, ör. verilmemişse
// yazıcının varsayılan tabla tipi `curr_bed_type`); bilinmeyen anahtar için NULL. mc_free ile serbest bırakılır.
MC_API char *mc_resolved_option(mc_session *session, const char *key);

// Baskı ayarlarının bağımlılık durumu:
// {"<anahtar>": {"enabled": bool, "visible": bool, "reason": "..."}} — yalnızca varsayılandan
// (etkin + görünür) farklı olanlar listelenir.
MC_API char *mc_evaluate_dependencies(mc_session *session);

// Tip ve aralık denetimi: [{"scope": "...", "key": "...", "value": "...", "message": "..."}]
MC_API char *mc_validate(mc_session *session);

typedef void (*mc_progress_fn)(int percent, const char *message, void *user);

// Modeli (STL/3MF/OBJ/STEP) tablanın ortasına yerleştirip dilimler, G-code'u gcode_path'e yazar.
// Sonuç JSON: {"status": "ok"|"canceled"|"error", "message", "print_time_s", "print_time",
// "filament_g", "filament_mm", "layers", "gcode_path", "warnings": [...]}
MC_API char *mc_slice(mc_session *session, const char *model_path, const char *gcode_path,
               mc_progress_fn progress, void *user);

// Önizleme için takım yolu parçası. Konumlar mm, tabla koordinatlarında; z ekstrüzyonun üst yüzeyidir.
typedef struct mc_segment {
    float x0, y0, z0, x1, y1, z1;
    float width, height; // ekstrüzyon kesiti (mm); boş harekette 0
    unsigned int layer;  // 0'dan başlayan katman sırası
    unsigned char role;  // Orca ExtrusionRole (0 = erNone ... 19 = erMixed); boş harekette MC_ROLE_TRAVEL
    unsigned char reserved[3];
} mc_segment;

#define MC_ROLE_TRAVEL 255

// Son başarılı mc_slice'ın takım yolları, hareket sırasıyla. *out_segments mc_free_buffer ile
// serbest bırakılır. Dönüş: parça sayısı (dilim yoksa 0, hata için -1).
MC_API long mc_toolpaths(mc_session *session, mc_segment **out_segments);

// Modelin dilimlemedeki yerleşimiyle üçgenleri: üçgen başına 9 float (x,y,z × 3). *out_vertices
// mc_free_buffer ile serbest bırakılır. Dönüş: üçgen sayısı, hata için -1 (mc_last_error).
MC_API long mc_model_geometry(mc_session *session, const char *model_path, float **out_vertices);

MC_API void mc_free_buffer(void *buffer);

// --- Tabla sahnesi: birden fazla nesne ve dönüşümleri ---
// Nesne başına tek örnek. Konum (x, y) nesnenin geometri merkezinin tabla koordinatıdır; z her zaman
// tablaya oturtulur (girişte yok sayılır, çıkışta okunur). Döndürme derece (X, Y, Z Euler), ölçek çarpan.
typedef struct mc_transform {
    double x, y, z;
    double rx, ry, rz;
    double sx, sy, sz;
} mc_transform;

// Dosyadaki nesneleri tablaya ekler; yeni nesneler mevcutlarla çakışmayacak şekilde yerleştirilir.
// Sonuç JSON: {"ids": [...]} (dosya sırasıyla); hata için NULL (mc_last_error).
MC_API char *mc_scene_add(mc_session *session, const char *model_path);
// Kopya ekler ve boş yere yerleştirir. Dönüş: yeni kimlik, hata için -1.
MC_API long mc_scene_duplicate(mc_session *session, long id);
MC_API mc_status mc_scene_remove(mc_session *session, long id);
MC_API mc_status mc_scene_clear(mc_session *session);
MC_API mc_status mc_scene_set_transform(mc_session *session, long id, const mc_transform *transform);
// Nesneyi merkezi etrafında, dünya uzayındaki (ax, ay, az) ekseninde döndürür (tutamaklar için).
MC_API mc_status mc_scene_rotate(mc_session *session, long id, double ax, double ay, double az, double angle_deg);
// Dünya uzayındaki normale en yakın dışbükey zarf yüzünü tablaya (aşağı) çevirir.
MC_API mc_status mc_scene_lay_on_face(mc_session *session, long id, double nx, double ny, double nz);
// Orca otomatik yönlendirmesi (çıkıntı ve taban alanına göre).
MC_API mc_status mc_scene_auto_orient(mc_session *session, long id);
// matrix: 16 float, sütun öncelikli örnek matrisi (yerel → tabla). İkisi de NULL olabilir.
MC_API mc_status mc_scene_get_transform(mc_session *session, long id, mc_transform *transform, float *matrix);
// Yerel koordinatlarda üçgenler (örnek dönüşümü uygulanmamış), üçgen başına 9 float.
MC_API long mc_scene_mesh(mc_session *session, long id, float **out_vertices);
// [{"id", "name", "triangles", "min": [x,y,z], "max": [x,y,z], "outside": bool}]
MC_API char *mc_scene_info(mc_session *session);
// Orca yerleştiricisiyle tüm nesneleri tablaya dağıtır. Sığmayan varsa MC_ERROR.
MC_API mc_status mc_scene_arrange(mc_session *session);
// --- Nesne başına ayarlar ---
// Nesneye özel baskı ayarı (ör. "print_flow_ratio", "layer_height"); value NULL ise kaldırılır. Yalnızca
// nesne/bölge düzeyindeki baskı ayarları kabul edilir.
MC_API mc_status mc_scene_set_object_option(mc_session *session, long id, const char *key, const char *value);
// Nesneye özel ayarlar: {"anahtar": "değer"}.
MC_API char *mc_scene_object_options(mc_session *session, long id);

// --- Kalibrasyon ---
// Orca'nın G-code içinde katman katman değer değiştirdiği kalibrasyon kuleleri. Sonraki mc_slice_scene
// çağrılarına uygulanır; MC_CALIB_NONE ile kapatılır.
typedef enum {
    MC_CALIB_NONE = 0,
    MC_CALIB_TEMP_TOWER = 1,       // start→end °C, her blokta step azalır
    MC_CALIB_PA_TOWER = 2,         // start→end, mm başına step
    MC_CALIB_RETRACTION_TOWER = 3  // start→end mm geri çekme, mm başına step
} mc_calibration;
MC_API void mc_set_calibration(mc_session *session, mc_calibration mode, double start, double end, double step);

// --- Kesme ---
typedef enum { MC_KEEP_UPPER = 1, MC_KEEP_LOWER = 2, MC_KEEP_BOTH = 3 } mc_cut_keep;
typedef enum { MC_CONNECTOR_NONE = 0, MC_CONNECTOR_PLUG = 1, MC_CONNECTOR_DOWEL = 2 } mc_connector;
typedef struct {
    double px, py, pz;        // düzlem üzerindeki nokta (dünya, mm)
    double nx, ny, nz;        // düzlem normali (üst parça bu yönde)
    int keep;                 // mc_cut_keep
    int place_on_cut;         // parçaları kesik yüzü tablaya gelecek şekilde çevir
    int connector;            // mc_connector (bağlantı varken iki parça da tutulur)
    int connector_count;      // 1–8; kesitin içine yayılır
    double connector_radius;  // mm
    double connector_depth;   // mm (pim/dübel deliği derinliği)
    int keep_in_place;        // 1: parçalar yerinde kalır (yerleştirme yapılmaz; art arda kesimler için)
} mc_cut;
// Nesneyi düzlemle keser (Orca Cut). Pimler üst parçada delik, alt parçada çıkıntı; dübeller iki parçada
// delik ve ayrı dübel nesneleri olur. Yeni nesneler sahneye eklenip yerleştirilir ve her biri parts_dir
// altına tek nesneli 3MF olarak yazılır (yeniden kurulabilmeleri için; delikler negatif hacim olarak
// korunur). Kesit bağlantıya yetmeyecek kadar darsa bağlantısız kesilir ("connectors": 0).
// Sonuç: {"ids": [...], "files": [...], "connectors": n}. Hata için NULL (mc_last_error).
MC_API char *mc_scene_cut(mc_session *session, long id, const mc_cut *cut, const char *parts_dir);

// Tasarla: ayrı mesh dosyalarını (STL/3MF/OBJ) tek nesneli, çok parçalı bir 3MF'te birleştirir. Parçaların
// birbirine göre konumu korunur; nesne XY'de merkeze, tabanı z = 0'a alınır. parts_json:
// {"name": "nesne adı", "parts": [{"path": "...", "name": "parça adı", "extruder": 0..16}]} (0: nesnenin filamenti).
// Sonuç: {"triangles": n, "open_edges": n}; çıktı scene_add ile eklenir. Hata için NULL (mc_last_error).
MC_API char *mc_compose_parts(mc_session *session, const char *parts_json, const char *out_path);

// --- Proje (3MF, Orca/Bambu Studio biçimi) ---
// Sahneyi (nesneler ve dönüşümleri) ve birleşik ayarları 3MF olarak kaydeder. *_name: 3MF'ye yazılan
// etkin profil adları (NULL olabilir). Küçük resim isteğe bağlı: RGBA, satırlar alttan üste.
MC_API mc_status mc_project_save(mc_session *session, const char *path, const char *printer_name, const char *print_name,
                                 const char *filament_name, const unsigned char *thumbnail_rgba, int thumbnail_width,
                                 int thumbnail_height);
// 3MF projeyi açar ve sahneyi onunla değiştirir (yerleşim korunur; her örnek ayrı nesne). Ayarlar
// oturuma uygulanmaz; sonuçta döner: {"ids": [...], "config": {anahtar: değer}, "names": {"printer",
// "print", "filament"}, "same_as_profiles": [yüklü profillerin birleşik değeriyle aynı anahtarlar],
// "bambu_3mf": bool}. Hata için NULL (mc_last_error).
MC_API char *mc_project_open(mc_session *session, const char *path);
// Sahneyi dilimler (sonuç biçimi mc_slice ile aynı). Tabla dışında nesne varsa hata.
MC_API char *mc_slice_scene(mc_session *session, const char *gcode_path, mc_progress_fn progress, void *user);

// --- G-code küçük resimleri ---
// Yazıcı ekranında gösterilen önizleme. Arayüz, yazıcı profilinin "thumbnails" ayarındaki boyutlarda çizip
// verir (RGBA, satırlar alttan üste); sonraki dilimlemelerde G-code'a profilin biçimiyle gömülür. count 0: temizle.
typedef struct {
    int width, height;
    const unsigned char *rgba;
} mc_image;
MC_API mc_status mc_set_thumbnails(mc_session *session, const mc_image *images, int count);

// Artımlı dilim önbelleğini bırakır: sonraki mc_slice_scene sıfırdan (kesin) dilimler. Sahne dilimlemesi
// varsayılan olarak artımlıdır (yalnızca değişen adımlar yeniden hesaplanır); süre/filament tahminleri aynıdır
// ama Orca'nın geçersiz kılma tablosundaki eksikler yüzünden G-code birkaç satırda farklı olabilir. Kaydedilecek
// G-code için önce bu çağrılır. Sonuç JSON'unda "incremental": dilimin artımlı olup olmadığı.
MC_API void mc_reset_slice_cache(mc_session *session);

// Çalışan mc_slice'ı iptal eder; herhangi bir iş parçacığından çağrılabilir.
MC_API void mc_cancel(mc_session *session);

// Son hatanın metni; oturumla birlikte geçerlidir, serbest bırakılmaz.
MC_API const char *mc_last_error(mc_session *session);

MC_API const char *mc_engine_version(void);

MC_API void mc_free(char *ptr);


// --- Değişken katman yüksekliği (nesne başına katman profili) ---
// Profil, nesnenin tabanından ölçülen (z, katman kalınlığı) çiftleridir (mm): Orca'nın
// ModelObject::layer_height_profile'ı. Sahne dilimlemesinde kullanılır ve 3MF projeye
// (Metadata/layer_heights_profile.txt, Orca/Bambu biçimi) yazılıp okunur. Profil nesnenin yüksekliğine ve ilk katman
// yüksekliğine uymuyorsa (ör. ölçek ya da ilk katman değiştiyse) Orca gibi yok sayılır ve sabit katmanla dilimlenir;
// mc_scene_layer_profile bunu "valid" ile bildirir. Değerler 3MF'nin hassasiyetine (1e-6 mm) yuvarlanarak saklanır.
// Profil değişince sahne dilimi o nesneyi baştan dilimler (artımlı sonuç kesin dilimle aynıdır).

// Adaptif profil (Orca layer_height_profile_adaptive, yüzey eğimine göre): quality 0 = en hızlı (kalın katmanlar),
// 1 = en kaliteli (ince katmanlar); sınırlar yazıcının en az/en çok katman yüksekliğidir. Var olan profilin yerine geçer.
MC_API mc_status mc_scene_layer_profile_adaptive(mc_session *session, long id, double quality);
// Var olan profili yumuşatır (Orca smooth_height_profile): radius 1–10 katman, keep_min ≠ 0: ince katmanlar incelmez.
MC_API mc_status mc_scene_layer_profile_smooth(mc_session *session, long id, int radius, int keep_min);
// Profili doğrudan atar: values = z0, h0, z1, h1, … (count öğe sayısı, çift; z artan). count 0: temizler.
MC_API mc_status mc_scene_set_layer_profile(mc_session *session, long id, const double *values, int count);
// Profili kaldırır (nesne sabit katmanla dilimlenir).
MC_API mc_status mc_scene_clear_layer_profile(mc_session *session, long id);
// {"profile": [z, h, …] (boş: yok), "valid": bool, "layers": [katman üstleri, nesne tabanından mm], "layer_count",
//  "object_height", "layer_height", "first_layer_height", "min_layer_height", "max_layer_height",
//  "basis": "<profilin girdilerinin parmak izi; değişince adaptif profil yeniden üretilmeli>"}. Hata için NULL.
MC_API char *mc_scene_layer_profile(mc_session *session, long id);

// --- Proje üst verisi ---
// 3MF'nin model dosyasına <metadata name="key"> olarak yazılır (mc_project_save); mc_project_open sonucunda
// "metadata": {key: value} olarak döner. Anahtar "Monge" ile başlamalı (ör. "MongeVariableLayer"); value NULL: kaldır.
MC_API mc_status mc_project_set_metadata(mc_session *session, const char *key, const char *value);

// --- Yüzey boyama (Orca TriangleSelector / FacetsAnnotation; 3MF'de Orca/Bambu ile uyumlu) ---
// Boyama nesnenin model parçası hacimlerinin yüzeyindedir (paint_supports, paint_seam, paint_color). Dilimleme
// Orca'daki gibi etkilenir: destek zorlayıcı/engelleyici, dikiş zorlayıcı/engelleyici, renk = filament.
typedef enum { MC_PAINT_SUPPORT = 0, MC_PAINT_SEAM = 1, MC_PAINT_COLOR = 2 } mc_paint_kind;
// Durum: 0 boya yok (silgi). Destek/dikiş: 1 zorla, 2 engelle. Renk: 1..16 = filament numarası.
#define MC_PAINT_NONE 0
#define MC_PAINT_ENFORCER 1
#define MC_PAINT_BLOCKER 2
#define MC_PAINT_MAX_STATE 16
typedef enum {
    MC_BRUSH_CIRCLE = 0,     // ekrana dik daire (yalnızca görünen yüzler)
    MC_BRUSH_SPHERE = 1,     // küre (arkadaki yüzler de)
    MC_BRUSH_SMART_FILL = 2, // açı sınırlı yayılım (Orca "akıllı doldurma")
    MC_BRUSH_BUCKET = 3,     // açı sınırlı kova (Orca renk kovası; aynı renkli komşulara yayılır)
    MC_BRUSH_TRIANGLE = 4    // yalnızca tıklanan (bölünmemiş) üçgen
} mc_brush;
typedef struct {
    int kind;                // mc_paint_kind
    int state;               // yukarıdaki durumlar
    int brush;               // mc_brush
    double radius;           // fırça yarıçapı (mm, dünya); daire/küre
    double fill_angle;       // akıllı doldurma / kova açı sınırı (derece)
    double overhang_angle;   // 0: kapalı; >0: yalnızca bu eşikten dik çıkıntı yüzleri boyanır (destek)
    double camera[3];        // göz konumu (dünya)
    int continue_stroke;     // 1: önceki çağrının son noktasından itibaren kapsül (kesintisiz çizgi)
} mc_paint_brush;
typedef struct { double ox, oy, oz, dx, dy, dz; } mc_ray; // dünya ışını (yön birim olmak zorunda değil)
// Işınların nesneye çarptığı her noktada fırçayı uygular. Dönüş: isabet sayısı (0: nesneye değmedi), hata -1.
MC_API int mc_paint_stroke(mc_session *session, long id, const mc_paint_brush *brush, const mc_ray *rays, int count);
// Boyalı (durumu 0 olmayan) üçgenler, nesnenin yerel koordinatlarında (mc_scene_mesh ile aynı uzay).
typedef struct {
    float v[9];
    unsigned char state;
    unsigned char reserved[3];
} mc_paint_triangle; // 40 bayt
MC_API long mc_paint_mesh(mc_session *session, long id, int kind, mc_paint_triangle **out_triangles);
// Türün boyamasının taşınabilir ikili biçimi (core/PROTOCOL.md "Boyama verisi"). *out mc_free_buffer ile
// serbest bırakılır. Dönüş: bayt sayısı; boya yoksa yine geçerli (boş) bir kayıt döner. Hata -1.
MC_API long mc_paint_get(mc_session *session, long id, int kind, unsigned char **out);
// Kaydı yükler (bytes 0: temizle). Hacim/üçgen sayısı tutmazsa MC_INVALID_VALUE.
MC_API mc_status mc_paint_set(mc_session *session, long id, int kind, const unsigned char *data, long bytes);
// Özgün (bölünmemiş) üçgen başına durum; üçgen sırası mc_scene_mesh ile aynı (model parçaları art arda).
// get: bölünmüş ve karışık üçgen 255. set: count üçgen sayısına eşit olmalı; mevcut boyamanın yerini alır.
MC_API long mc_paint_get_states(mc_session *session, long id, int kind, unsigned char **out_states);
MC_API mc_status mc_paint_set_states(mc_session *session, long id, int kind, const unsigned char *states, long count);
// Özgün üçgenleri (model parçaları sırasıyla, `mc_scene_mesh` sırası) seçiciyi sıfırlamadan boyar: diğer boyalar ve
// fırçayla bölünmüş üçgenler korunur; listedeki üçgenin kendi bölünmesi kalkar.
MC_API mc_status mc_paint_facets(mc_session *session, long id, int kind, const int *facets, long count, int state);
// Dünya z aralığını [z_from, z_to] Orca'nın yükseklik imleciyle boyar (üçgenler sınırda bölünür: düz kenar). Bant içindeki
// bağlı bölgelerin hepsi boyanır. Dönüş: banda değen özgün üçgen sayısı (0: nesneye değmiyor), hata için -1.
MC_API long mc_paint_height_range(mc_session *session, long id, int kind, double z_from, double z_to, int state);
// Destek: eşikten dik çıkıntı yüzlerini (Orca support_threshold_angle tanımı) state ile boyar; mevcut boyalı
// yüzlere dokunmaz. Dönüş: boyanan üçgen sayısı, hata -1.
MC_API long mc_paint_fill_overhangs(mc_session *session, long id, double threshold_deg, int state);
// {"support": {"painted": bool, "states": [1,2]}, "seam": …, "color": …} — kullanılan durumlar.
MC_API char *mc_paint_info(mc_session *session, long id);
// Filament yuvası silinince renk boyasını yeniden eşler (Orca gibi): filament ile boyalı yüzler replace (0: nesnenin
// kendi filamenti) olur, daha büyük numaralar bir azalır.
MC_API mc_status mc_paint_remove_filament(mc_session *session, long id, int filament, int replace);

// --- Çoklu filament (tek nozul + renk değiştirici: Kobra X ACE, AMS, MMU) ---
// 1. yuva her zaman filament kapsamıdır (mc_load_profile / mc_set_option). Ek yuvalar (2..N, N ≤ 16) bununla
// verilir; count 0: tek filament. Her vektör filament ayarı Orca CLI gibi yuva sırasıyla birleşir.
typedef struct {
    const char *profile_path; // kalıtımı çözülmüş Orca filament JSON'u; NULL: 1. yuvanın profili
    const char *values_json;  // {"anahtar": "değer"} profil üzerine değişiklikler (yuvanın tek değeri); NULL olabilir
    const char *name;         // filament_settings_id (3MF'ye yazılır); NULL olabilir
    const char *colour;       // "#RRGGBB"; NULL: profilin rengi
} mc_filament_slot;
MC_API mc_status mc_set_filament_slots(mc_session *session, const mc_filament_slot *slots, int count);
MC_API int mc_filament_count(mc_session *session);
// Proje filamentlerini yazıcının fiziksel yuvalarına (ör. ACE) eşler: slots[k] = (k+1). filamentin yuvası (1..16,
// birbirinden farklı); count 0: eşleme yok (yuva = filament numarası). Dilimlemede filamentler yuva sırasına dizilir
// (boş yuvalar kullanılmaz), nesne/parça atamaları, renk boyası ve destek/kule filamenti eşlenir; G-code'daki T<n> ve
// Anycubic `; paint_info` yuvayı gösterir. count, dilimlemede filament sayısına eşit olmalı.
MC_API mc_status mc_set_filament_slot_map(mc_session *session, const int *slots, int count);
// Temizleme (flush) matrisi, n×n mm³ (satır: önceki, sütun: sonraki filament). count 0: renklerden Orca hesabı.
MC_API mc_status mc_set_flush_matrix(mc_session *session, const double *matrix, int count);
// {"filaments", "auto", "matrix", "multiplier", "colours", "purge_in_prime_tower", "single_extruder_multi_material",
//  "enable_prime_tower"}
MC_API char *mc_flush_info(mc_session *session);
// Parça (model parçası hacmi, nesnedeki sırayla) filament ataması; 0: nesnenin filamenti. Nesne ataması:
// mc_scene_set_object_option(id, "extruder", "2").
MC_API mc_status mc_scene_set_volume_extruder(mc_session *session, long id, int volume_index, int extruder);
// [{"name", "extruder" (0: nesneninki), "effective_extruder", "triangles"}]
MC_API char *mc_scene_parts(mc_session *session, long id);

#ifdef __cplusplus
}
#endif

#endif
