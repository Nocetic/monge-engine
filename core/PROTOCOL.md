# monge-engine protokolü (sürüm 1)

`monge-engine`, Monge Core'u (OrcaSlicer 2.4.2 motoru, libslic3r üzerinde) **ayrı bir süreç** olarak sunar. Lisansı AGPL-3.0'dır ve kaynağı açıktır. Arayüz uygulamaları motoru kütüphane olarak bağlamaz: programı başlatır ve bu belgede tanımlanan genel protokolle konuşur. Aynı protokolü herhangi bir arayüz ya da betik de kullanabilir.

## Başlatma

```
monge-engine serve                       # protokol: stdin/stdout
monge-engine version                     # motor sürümü
monge-engine slice --machine m.json --process p.json --filament f.json \
    --resources <Orca resources> model.stl -o out.gcode   # tek seferlik dilimleme
```

## Paket

`core/package.py` motoru ve Orca'dan türeyen tüm verileri tek klasörde toplar: `monge-engine`, `libMongeCore.dylib`, `LICENSE` (AGPL-3.0), `NOTICE.md`, `Resources/orca` (Orca kaynaklarının motorun kullandığı alt kümesi), `Resources/schema` (ayar şeması, yerleşim, Türkçe metinler), `Resources/printers` (yazıcı kataloğu, profiller, ürün görselleri), `Resources/profiles/default`. Arayüzler bu verileri paketten okur.

## Biçim

- Satır başına bir JSON nesnesi, UTF-8, `\n` ile biter. stdout yalnızca protokol içindir (motor, kütüphanenin kendi çıktılarını stderr'e yönlendirir); stderr serbest günlüktür.
- İstek: `{"id": <tamsayı>, "method": "<ad>", "params": {…}}`
- Başarılı yanıt: `{"id": <aynı>, "result": <değer>}`
- Hata: `{"id": <aynı>, "error": {"code": "<kod>", "message": "<metin>"}}`
  - Kodlar: `bad_request`, `unknown_method`, `not_initialized`, `unknown_key`, `invalid_value`, `error`.
- Olay: `{"event": "progress", "id": <isteğin id'si>, "percent": 0–100, "message": "…"}`. Yalnızca dilimleme sırasında gelir.
- İstekler sırayla işlenir. Tek istisna `cancel`: okunur okunmaz çalışan dilimlemeyi iptal eder ve hemen yanıtlanır.
- stdin kapanınca motor süren işi iptal eder ve çıkar.
- Ayar değerleri Orca'nın serileştirme biçimindedir: `"0.2"`, `"15%"`, vektörler virgülle (`"0x0,260x0,260x260,0x260"`).

## Yöntemler

| Yöntem | Parametreler | Sonuç |
|---|---|---|
| `hello` | — | `{"engine": "OrcaSlicer 2.4.2 (…)", "protocol": 1, "resources": "<paket>/Resources"}` |
| `init` | `data`, `temp`, isteğe bağlı `resources` (verilmezse paketin `Resources/orca` alt kümesi) | `true`; diğer yöntemlerden önce bir kez çağrılır |
| `load_profile` | `scope` (`printer`/`print`/`filament`), `path` (kalıtımı çözülmüş Orca profil JSON'u) | `true`; kapsamın düzenlemeleri silinir |
| `set_option` | `scope`, `key`, `value` (metin ya da `null` = profil değerine dön) | `true` / `unknown_key` / `invalid_value` |
| `get_option` | `scope`, `key` | metin ya da `null` |
| `resolved_option` | `key` | dilimlemede kullanılan birleşik değer (ör. verilmemişse yazıcının varsayılan `curr_bed_type`'ı) ya da `null` |
| `dependencies` | — | `{"<anahtar>": {"enabled", "visible", "reason"}}` (baskı ayarları) |
| `validate` | — | `[{"scope", "key", "value", "message"}]` |
| `slice` | `model` (STL/3MF/OBJ/STEP), `gcode` | dilim sonucu (aşağıda); `progress` olayları |
| `slice_scene` | `gcode`, isteğe bağlı `exact` | dilim sonucu (+ `incremental`); sahnedeki tüm nesneler. Varsayılan artımlı: yalnızca değişen adımlar yeniden hesaplanır (süre/filament aynı, G-code birkaç satırda farklı olabilir). `exact: true` sıfırdan kesin dilim — kaydedilecek G-code için |
| `cancel` | — | `true` |
| `toolpaths` | `out` (dosya yolu) | `{"count", "record_bytes": 40}`; kayıtlar `out`'a yazılır |
| `model_geometry` | `model`, `out` | `{"triangles"}`; üçgenler `out`'a yazılır |
| `set_thumbnails` | `images`: `[{path, width, height}]` (RGBA dosyaları, satırlar alttan üste; boş liste temizler) | `true`; sonraki dilimlemelerde G-code'a profilin `thumbnails` biçimiyle gömülür (eşleşmeyen boyutlar en büyük resimden ölçeklenir) |
| `set_calibration` | `mode` (`none`, `temperature_tower`, `pressure_advance_tower`, `retraction_tower`), `start`, `end`, `step` | `true` |
| `scene_add` | `path` | `{"ids": [...]}` |
| `compose_parts` | `parts` (`[{"path", "name", "extruder"}]`, extruder 0: nesnenin), `name` (nesne adı), `out` (3MF yolu) | `{"triangles", "open_edges"}`; parçalar tek nesnede, birbirine göre konumları korunarak birleşir, nesne XY merkezine ve z = 0'a alınır; sonra `scene_add` (Tasarla) |
| `scene_duplicate` | `id` | yeni kimlik |
| `scene_remove` / `scene_auto_orient` / `scene_object_options` | `id` | `true` / `true` / `{"anahtar": "değer"}` |
| `scene_clear` / `scene_arrange` / `scene_info` | — | `true` / `true` / `[{"id", "name", "triangles", "min", "max", "outside", "volumes", "negative_volumes", "options"}]` |
| `scene_set_transform` | `id`, `transform` (`x y z rx ry rz sx sy sz`) | `true` |
| `scene_get_transform` | `id` | `{"transform": {…}, "matrix": [16 float, sütun öncelikli]}` |
| `scene_rotate` | `id`, `axis` `[x,y,z]`, `degrees` | `true` |
| `scene_lay_on_face` | `id`, `normal` `[x,y,z]` | `true` |
| `scene_mesh` | `id`, `out` | `{"triangles"}`; yerel koordinatlarda üçgenler |
| `scene_set_object_option` | `id`, `key`, `value` (`null` = kaldır) | `true` |
| `scene_cut` | `id`, `parts_dir`, `cut` (aşağıda) | `{"ids", "files", "connectors"}` |
| `project_save` | `path`, `printer`, `print`, `filament`, isteğe bağlı `thumbnail` `{path, width, height}` | `true` |
| `project_open` | `path` | `{"ids", "config", "names", "same_as_profiles", "bambu_3mf", "metadata"}`; `metadata`: 3MF'deki `Monge` önekli üst veri öğeleri `{anahtar: değer}` |
| `project_set_metadata` | `key` (`Monge` ile başlar, boşluk/işaret yok), `value` (metin ya da `null` = kaldır) | `true`; sonraki `project_save` 3MF model dosyasına `<metadata name="key">` olarak yazar |
| `scene_layer_profile` | `id` | katman profili (aşağıda) |
| `scene_layer_profile_adaptive` | `id`, `quality` (0 en hızlı – 1 en kaliteli, varsayılan 0.5) | `true`; yüzey eğimine göre adaptif profil (Orca `layer_height_profile_adaptive`) |
| `scene_layer_profile_smooth` | `id`, `radius` (1–10, varsayılan 5), `keep_min` (bool) | `true`; var olan profili yumuşatır (Orca `smooth_height_profile`); profil yoksa ya da geçersizse hata |
| `scene_set_layer_profile` | `id`, `profile` `[z0, h0, z1, h1, …]` (boş dizi = kaldır) | `true`; z artan, h > 0 |
| `scene_clear_layer_profile` | `id` | `true`; nesne sabit katmanla dilimlenir |

### Yüzey boyama

Boyama nesnenin model parçası hacimlerinin yüzeyindedir (Orca `supported_facets`, `seam_facets`, `mmu_segmentation_facets`); `kind`: `support`, `seam`, `color`. Durum (`state`): 0 boya yok (silgi); destek/dikiş 1 zorla, 2 engelle; renk 1–16 filament numarası. Dilimleme Orca'daki gibi etkilenir (destek boyası yalnızca `enable_support` açıkken; elle destek türünde yalnızca zorlayıcılar). 3MF'ye Orca/Bambu öznitelikleriyle (`paint_supports`, `paint_seam`, `paint_color`) yazılır ve okunur.

| Yöntem | Parametreler | Sonuç |
|---|---|---|
| `paint_stroke` | `id`, `kind`, `state`, `brush` (`circle` ekrana dik daire, `sphere`, `smart_fill` açı sınırlı yayılım, `bucket` aynı durumdaki komşulara açı sınırlı kova, `triangle` tek alt üçgen), `radius` (mm), `fill_angle` (°, varsayılan 30), `overhang_angle` (°, 0 kapalı: yalnızca bu eşikten dik çıkıntılar), `camera` `[x,y,z]` göz (dünya), `rays` `[[ox,oy,oz,dx,dy,dz], …]` dünya ışınları, `continue` (önceki çağrının son noktasından kesintisiz kapsül), isteğe bağlı `out` | `{"hits"}` (+ `out` verildiyse boyalı üçgenler dosyaya, `"triangles"`) |
| `paint_mesh` | `id`, `kind`, `out` | `{"triangles", "record_bytes": 40}` |
| `paint_get` | `id`, `kind`, `out` | `{"bytes", "painted"}`; boyama kaydı `out`'a (`painted` false: boyalı yüz yok) |
| `paint_set` | `id`, `kind`, `path` (boş/yok: temizle) | `true` / `invalid_value` (başka nesnenin ya da bozuk kayıt) |
| `paint_get_states` / `paint_set_states` | `id`, `kind`, `out` / `path` | özgün üçgen başına 1 bayt durum (sıra `scene_mesh` ile aynı; get'te bölünmüş-karışık 255) |
| `paint_fill_overhangs` | `id`, `angle` (Orca `support_threshold_angle` anlamı), `state` (1/2) | `{"painted"}`; boyalı yüzlere dokunmaz |
| `paint_info` | `id` | `{"support": {"painted", "states"}, "seam": …, "color": …}` |
| `paint_remove_filament` | `id`, `filament`, `replace` (0: nesnenin filamenti) | `true`; yuva silinince renk boyası Orca gibi yeniden eşlenir (büyük numaralar bir azalır) |

### Çoklu filament

Tek nozul + renk değiştirici (Kobra X ACE, AMS, MMU). 1. yuva her zaman filament kapsamıdır (`load_profile`/`set_option`); ek yuvalar `set_filaments` ile. Dilimlemede Orca CLI'nin birleştirmesi uygulanır: her vektör filament ayarı yuva sırasıyla, `filament_map` hepsi 1, `flush_volumes_matrix` n×n (elle verilmediyse renklerden Orca `FlushVolCalculator`), `flush_multiplier` profil/kullanıcı vermediyse 1. Kule (`enable_prime_tower`) konumu kullanıcı/proje vermediyse tablada nesnelerle çakışmayan köşeye (kenardan 15 mm) konur; dilimden sonra gerçek boyutla denetlenir. Nesne ataması `scene_set_object_option` ile `extruder` anahtarı (0/yok: varsayılan 1). Atanmış ya da boyanmış filament yuva sayısını aşarsa dilimleme açık hatayla durur.

| Yöntem | Parametreler | Sonuç |
|---|---|---|
| `set_filaments` | `slots`: 2. ve sonraki yuvalar `[{path?, values?, name?, colour?}]` (`path` kalıtımı çözülmüş Orca filament JSON'u, yoksa 1. yuvanın profili; `values` yuvanın tek değerleri `{anahtar: değer}`; `colour` `#RRGGBB`); boş liste tek filament | `true` |
| `set_flush_matrix` | `matrix` n×n mm³ (satır önceki, sütun sonraki); boş: otomatik | `true` / `invalid_value` |
| `set_filament_slot_map` | `slots`: proje filamenti başına yazıcının fiziksel yuvası (1..16, farklı); boş: eşleme yok | `true` / `invalid_value`; dilimde filamentler yuva sırasına dizilir, atamalar/boya/destek filamenti eşlenir, `T<n>` = yuva |
| `flush_info` | — | `{"filaments", "auto", "matrix", "multiplier", "colours", "purge_in_prime_tower", "single_extruder_multi_material", "enable_prime_tower"}` |
| `scene_set_volume_extruder` | `id`, `volume` (model parçası sırası), `extruder` (0: nesneninki) | `true` |
| `paint_facets` | `id`, `kind`, `path` (int32 üçgen numaraları), `state` | `true`; seçici sıfırlanmaz, diğer boyalar korunur |
| `paint_height_range` | `id`, `kind`, `from`, `to` (dünya z, mm), `state` | `{"painted"}`: banda değen özgün üçgen sayısı; yükseklik imleciyle, sınırda bölünerek |
| `scene_parts` | `id` | `[{"name", "extruder", "effective_extruder", "triangles"}]` |

`project_open` çoklu filament projesinde ayrıca `"filaments": [{"name", "colour", "values"}]` döndürür (yuva başına; `config` 1. yuvaya indirilmiştir).

### Dilim sonucu

```json
{"status": "ok" | "canceled" | "error", "message": "…", "print_time_s": 901.3, "print_time": "15m1s",
 "filament_g": 4.1, "filament_mm": 1373.1, "layers": 100, "gcode_path": "…", "warnings": ["…"],
 "filaments": [{"index": 1, "colour": "#2E7DFF", "model_g", "support_g", "flush_g", "tower_g", "total_g", "total_mm"}],
 "model_g": 7.0, "support_g": 0, "flush_g": 0, "tower_g": 3.9, "filament_changes": 100, "purge_in_printer": true,
 "wipe_tower": {"x0", "y0", "x1", "y1", "height"} | null}
```

Filament başına gramlar Orca'nın G-code işlemcisinin sütunlarıdır (model, destek, temizleme = `FLUSH_START/END` arasındaki itme hacmi, kule); filament yoğunluğuyla grama çevrilir; satır ve genel toplam Orca'daki gibi sütunların toplamıdır. `purge_in_printer`: tek nozul, renk değişimi var ama Orca G-code'unda temizleme hacmi yok — renk değiştirici temizlemeyi kendisi yapar (Kobra X ACE); bu miktar dilimleyicide bilinmez.

### Anycubic G-code başlığı (`paint_info`)

`printer_model` "Anycubic" ile başlıyorsa dilimden sonra başlık bloğuna (`; HEADER_BLOCK_END`'ten önce) Anycubic Slicer
Next 2.0 biçiminde satır eklenir: `; paint_info = [{"material_type":"PLA","paint_color":[r,g,b],"paint_index":0}]`. Kullanılan
her filament için bir öğe; `paint_index` G-code'daki `T` numarasıdır (yuva eşlemesi varsa fiziksel yuva − 1). Yazıcı USB
baskısında ACE eşleştirme ekranı için okur (Anycubic Slicer Next'in tek renkli çıktısından alınan biçim; çok renkli biçim
gerçek bir Anycubic Slicer Next çıktısıyla henüz karşılaştırılmadı).

### Tabla tipi (`curr_bed_type`)

Filamentin tabla sıcaklığı plakaya göre seçilir (`hot_plate_temp`, `cool_plate_temp`, `textured_plate_temp`, …). Tip
profillerde değil projededir; Orca arayüzü yazıcı seçilince yazıcının varsayılanını projeye yazar. Motor da hiçbir kapsamda
verilmemişse aynı kuralı uygular (Orca 2.4.2 `Preset::get_default_bed_type`): makine profilinde `default_bed_type` sayıysa
(> 0) o tip, geçersizse High Temp; Bambu X1 Carbon / X1 / X1E Cool Plate; diğer her yazıcı High Temp Plate. İstemci başka
bir tip isterse `set_option` ile (ör. `printer` kapsamında) verir; `resolved_option` dilimde kullanılacak tipi döndürür.

### Katman profili (değişken katman yüksekliği)

Nesne başına `(z, kalınlık)` çiftleri (mm, z nesnenin tabanından): Orca'nın `ModelObject::layer_height_profile`'ı. Sahne
dilimlemesinde kullanılır, 3MF'ye Orca/Bambu biçiminde (`Metadata/layer_heights_profile.txt`) yazılır ve okunur; değerler bu
biçimin hassasiyetine (1e-6 mm) yuvarlanarak saklandığı için kaydedilip açılan proje aynı G-code'u üretir. Profil değişince
sahne dilimi o nesneyi baştan dilimler; artımlı sonuç kesin dilimle aynıdır. Organik ağaç destekle değişken katman Orca'da
desteklenmez (dilimleme hatası).

```json
{"profile": [0, 0.2, 0.2, 0.2, 0.36, 0.1244, …], "valid": true, "layers": [0.2, 0.3244, …], "layer_count": 398,
 "object_height": 99.996, "layer_height": 0.2, "first_layer_height": 0.2, "min_layer_height": 0.08,
 "max_layer_height": 0.28, "basis": "301d14e75c320702"}
```

- `valid`: profil nesnenin yüksekliğine (son z, 1e-3 içinde) ve ilk katman yüksekliğine uyuyor mu. Uymuyorsa (ör. nesne Z'de
  ölçeklendi, ilk katman değişti) Orca gibi yok sayılır ve nesne sabit katmanla dilimlenir.
- `layers`: dilimlemede oluşacak katmanların üst yüzeyleri (nesne tabanından, raft hariç); geçersiz ya da boş profilde sabit
  katmanlar.
- `basis`: profilin girdilerinin parmak izi (katman sınırları, ilk katman, raft, nesne yüksekliği, döndürme/ölçek; tabla
  üzerinde taşıma hariç). Değişince adaptif profil yeniden üretilmelidir.

### Kesme (`cut`)

`px py pz`: düzlem noktası (mm); `nx ny nz`: normal (üst parça bu yönde). Diğer alanlar:
- `keep`: 1 üst, 2 alt, 3 ikisi.
- `place_on_cut`: 0/1.
- `connector`: 0 yok, 1 pim, 2 dübel.
- `connector_count`: 1–8.
- `connector_radius`, `connector_depth`: mm.
- `keep_in_place`: 0/1.

## İkili dosyalar

Hepsi küçük-endian ve sıkıştırmasızdır. Dosyayı isteyen taraf okur ve siler.

- **Üçgenler** (`model_geometry`, `scene_mesh`): üçgen başına 9 × float32 (x, y, z × 3 köşe).
- **Boyalı üçgenler** (`paint_mesh`, `paint_stroke.out`): kayıt başına 40 bayt: 9 × float32 (nesnenin yerel koordinatlarında üç köşe; `scene_mesh` ile aynı uzay), uint8 durum, 3 bayt ayrılmış.
- **Boyama kaydı** (`paint_get`/`paint_set`; Orca `TriangleSelector::TriangleSplittingData` ile birebir): `"MPNT"`, uint32 sürüm (1), uint32 tür (0 destek, 1 dikiş, 2 renk), uint32 hacim sayısı; her model parçası hacmi için (nesnedeki sırayla): uint32 üçgen sayısı (doğrulama), uint32 kayıt sayısı n, n × (int32 üçgen, int32 bit başlangıcı), uint32 bit sayısı b, ⌈b/8⌉ bayt (bit i → bayt i/8'in i%8. biti). Yüklenirken üçgen sayıları, sıralar ve bit dizisinin Orca kod çözümüyle tutarlılığı denetlenir; bozuk kayıt reddedilir.
- **Takım yolları** (`toolpaths`): kayıt başına 40 bayt.

  | Bayt | Alan | Tür |
  |---|---|---|
  | 0–23 | x0, y0, z0, x1, y1, z1 (mm; z ekstrüzyonun üst yüzeyi) | 6 × float32 |
  | 24–31 | width, height (mm; boş harekette 0) | 2 × float32 |
  | 32–35 | layer (0'dan) | uint32 |
  | 36 | role (Orca ExtrusionRole 0–19; boş hareket 255) | uint8 |
  | 37 | filament (0'dan; çoklu filament önizlemesi) | uint8 |
  | 38–39 | ayrılmış | 2 × uint8 |

- **Küçük resim** (`project_save.thumbnail`, `set_thumbnails`): RGBA8 (alfa ön çarpımsız), satırlar alttan üste.
