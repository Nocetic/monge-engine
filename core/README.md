# Monge Core

Orca dilimleme motorunun (libslic3r, OrcaSlicer v2.4.2 / 8500fcdc) üzerindeki platformdan bağımsız C arayüzü ve onu ayrı süreç olarak sunan `monge-engine` programı. Orca kaynağı değiştirilmez. Lisans: AGPL-3.0 (Orca türevi).

**Sınır (17 Ekim 2026):** Arayüz uygulamaları (macOS'ta Monge) motoru kütüphane olarak bağlamaz ve `monge_core.h`'yi içe aktarmaz; `monge-engine serve` sürecini başlatıp [PROTOCOL.md](PROTOCOL.md)'deki JSON satır protokolüyle konuşur. C API (`libMongeCore.dylib`) yalnızca motorun kendi iç katmanıdır ve testlerde kullanılır.

## İçerik

| Dosya | Görev |
| --- | --- |
| `include/monge_core.h` | C API: oturum, profil yükleme, ayar değiştirme, bağımlılıklar, doğrulama, dilimleme (ilerleme/iptal), önizleme verisi (`mc_toolpaths`, `mc_model_geometry`) |
| `src/monge_core.cpp` | Uygulama. Dilimleme Orca CLI'nin tek tabla akışını izler |
| `src/print_dependencies.cpp` | Orca `ConfigManipulation::toggle_print_fff_options` kurallarının arayüzden bağımsız kopyası; Türkçe pasiflik nedenleri |
| `src/painting.cpp` | Yüzey boyama: Orca TriangleSelector/FacetsAnnotation üzerinde fırça, akıllı doldurma, kova, üçgen başına durum, taşınabilir ikili kayıt (doğrulamalı), çıkıntı doldurma |
| `src/multimaterial.cpp` | Çoklu filament: yuvalar, Orca CLI birleştirmesi, renk tabanlı temizleme matrisi, kule yerleşimi, filament başına istatistik, 3MF yuva ayrıştırma |
| `src/session_ext.hpp` | Ek özelliklerin oturum durumu ve `monge_core.cpp`'nin bunlara açtığı iç erişimler |
| `src/engine_ext.cpp` | Boyama ve çoklu filament protokol yöntemleri |
| `src/colorspace_impl.cpp` | Orca'nın temizleme hesabının kullandığı, arayüz kodunda derlenen `RGB2HSV` (birebir) |
| `tests/mc_paint_test.c`, `tests/mc_multimaterial_test.c` | Boyama ve çoklu filament testleri; hepsi `python3 core/tests/run_tests.py <derleme_dizini>` |
| `src/engine_main.cpp` | `monge-engine`: protokol sunucusu (`serve`), `version`, tek seferlik `slice` komutu; istekler sırayla, `cancel` anında |
| `PROTOCOL.md` | Protokol ve ikili dosya biçimleri (sürüm 1) |
| `src/nanosvg_impl.cpp` | libslic3r'ın ihtiyaç duyduğu, Orca'da arayüz kodunda derlenen nanosvg uygulaması |
| `tests/mc_smoke.c` | Duman testi |
| `tests/mc_scene_test.c` | Sahne testi: ekleme, yerleştirme (dışbükey zarf çakışma denetimi), dönüşüm, tabla dışı, çoğaltma, silme, sahne dilimleme; dönüşümü uygulanmış STL'leri CLI karşılaştırması için yazar |
| `tests/mc_bench.c` | Ölçüm: geometri/dilimleme/takım yolu süreleri, parça ve rol sayıları, tepe bellek (`mc_bench <profil_dizini> <model> <çıktı> [kapsam:anahtar=değer ...]`) |
| `tests/mc_project_test.c` | Proje testi: 3MF kaydet → yeni oturumda aç → nesne sayısı, dönüşümler, ayarlar, profil adları, dilim sonucu (`mc_project_test <profil_dizini> <küp.stl> <ikinci.stl> <çıktı>`) |
| `tests/mc_cut_test.c` | Kesme, nesne ayarı ve kalibrasyon testi (`mc_cut_test <profil_dizini> <test_modelleri> <orca_resources> <çıktı>`) |
| `build.py` | `libMongeCore.dylib` + `mc_smoke`; bayraklar `tools/orcabuild.py` ile Orca build.ninja'dan |

## Derleme ve test

```sh
python3 scripts/dev.py run python3 core/build.py            # → /Volumes/MongeDev/build/monge-core/
I=work/engine-smoke/input
/Volumes/MongeDev/build/monge-core/mc_smoke $I/machine.json $I/process.json $I/filament.json $I/cube-20mm.stl $PWD/work/core-smoke
```

Dylib ~50 MB; yalnızca 13 `mc_*` sembolü dışa açık.

## Doğrulanan

- Kobra X/PLA, 20 mm küp: 0.20 mm → 100 katman, 14m58s, 3.50 g, 1171.83 mm; 0.28 mm → 72 katman, 11m2s, 3.66 g. Orca CLI sonuçlarıyla aynı; G-code komut satırları (yorumlar hariç) CLI çıktısıyla birebir aynı.
- Destekli çıkıntı modelinde (normal destek) G-code CLI ile birebir aynı (79.680 komut satırı).
- Önizleme verisi: küpte (sadeleştirmeden önce) 11.936 takım yolu parçası, 100 katman, z 0.20–20.00; model geometrisi 12 üçgen, dilimlemedeki yerleşimle aynı (x 120–140).
- Bağımlılıklar (dolgu %0 → desen gizli; duvar 0 → dikiş konumu pasif + neden), geçersiz değer/bilinmeyen anahtar reddi, aralık denetimi, iptal ve iptal sonrası yeniden dilimleme.

## Tabla sahnesi

`mc_scene_*` fonksiyonları birden fazla nesneyi tutar (nesne başına tek örnek). Ekleme sırasında geometri yerel orijine (`center_around_origin`) taşınır; konum, örnek ofsetidir. Dönüşüm: konum (x, y; z her zaman tablaya oturtulur), X/Y/Z Euler döndürme (derece), eksen başına ölçek. Yeni nesneler ve `mc_scene_arrange`, Orca yerleştiricisini (`arrangement::arrange`, 6 mm aralık, dışbükey zarf) kullanır. `mc_slice_scene`, tabla dışında nesne varsa dilimlemez. Arayüz, dilimleme oturumunda sahneyi aynı dosyalar ve dönüşümlerle yeniden kurar.

Ek fonksiyonlar: `mc_scene_rotate` (nesne merkezi etrafında dünya ekseninde döndürme; tutamaklar için), `mc_scene_lay_on_face` (verilen dünya normaline en yakın dışbükey zarf yüzünü tablaya çevirir; Orca "yüzeye yatır" yaklaşımı), `mc_scene_auto_orient` (Orca `orientation::orient`; stdout'a maliyet tablosu basar).

Doğrulama: `mc_scene_test` geçti (X ekseninde 90° döndürme yüksekliği 63 mm yapar; eski taban yüzünü yatırmak 92 × 63 × 28 mm'ye geri döndürür). İki nesneli sahne (döndürülmüş + ölçeklenmiş küp ve çıkıntı modeli), dönüşümleri gömülü STL'lerle CLI'ye verildiğinde aynı katman sayısı (150) ve filamenti (22.99 g) verdi; süre 50m46s'ye karşı 50m38s (%0.26). Gömülü koordinatlarla örnek dönüşümü arasındaki float yuvarlaması ve nesne sırası yüzünden komut satırları birebir değil.

## Önemli uygulama notları

- `Print` yığında oluşturulur; Orca kurucusu `m_origin` ve `m_isBBLPrinter` üyelerini başlatmaz. İkisi de `apply` öncesinde atanmalı (aksi halde sonuç bellekteki rastgele değere bağlı olur).
- Orca durum geri çağrısı iş parçacıklarından eşzamanlı gelebilir; geri çağrı kilit altında.
- Önizleme parçaları 0.01 mm toleransla sadeleştirilir (`simplify_segments`); G-code etkilenmez.
- Ayrıntılı ölçümler: `outputs/PERFORMANCE_REPORT.md`.

## Bilinen sınırlar

- Bağımlılık kuralları yalnızca baskı ayarları için; filament ve yazıcı sekmelerinin kuralları (Tab.cpp `toggle_options`) taşınmadı. Orca'nın kuralla birlikte değer değiştirdiği yan etkiler uygulanmaz.
- Tek ekstrüder / tek filament / tek tabla; model tablanın ortasına konur, otomatik yerleştirme (arrange) ve çoklu nesne düzeni yok.
- G-code'daki yorum ayar bloğunda bazı enum vektörleri (`z_hop_types`, `nozzle_type`…) boş yazılıyor ve blok başta da tekrar ediyor; komutları etkilemiyor, nedeni araştırılacak.
- Tabla tipi motor varsayılanı (Cool Plate); Kobra X için fiziksel olarak doğrulanmadı. Fiziksel baskı testi yok.
- `print_dependencies.cpp` Orca güncellemelerinde kaynakla yeniden karşılaştırılmalı.

## Proje (3MF)

`mc_project_save` sahneyi ve birleşik ayarları Orca/Bambu 3MF biçiminde (`store_bbs_3mf`; tek tabla, `printer/print/filament_settings_id`, isteğe bağlı küçük resim) yazar. `mc_project_open` dosyayı `load_bbs_3mf` ile okur, sahneyi onunla değiştirir (yerleşim korunur, her örnek ayrı nesne) ve ayarları oturuma uygulamadan döndürür; `same_as_profiles`, yüklü profillerin birleşik değeriyle aynı anahtarlardır (arayüz bunları fark saymaz). Orca'nın statik varsayılan yapılandırmasındaki genel enum seçenekleri anahtar tablosu taşımadığı için `merged()` bunları geri yükler (`restore_enum_keys`); aksi halde 3MF'de `[""]` çıkar ve Orca açarken çöker.

Doğrulama: `mc_project_test` geçti; Orca CLI Monge 3MF'sini Monge ile aynı sonuçla dilimledi (35m54s, 18.40 g, 100 katman). Kobra X'in `retraction_distances_when_cut=0` değeri Orca aralığı dışında; Orca CLI bu değeri içeren 3MF'yi reddedebilir (`mc_validate` bunu bildirir).

## Nesne ayarları, kalibrasyon ve kesme

`mc_scene_set_object_option` / `mc_scene_object_options`: Orca nesne ayarları (yalnızca PrintObjectConfig ve PrintRegionConfig anahtarları). `mc_set_calibration`: sıcaklık, pressure advance ve geri çekme kuleleri için `Print::set_calib_params` (G-code içinde katman katman değer değişimi). `mc_scene_cut`: Orca `Cut::perform_with_plane`; örnek dönüşümü önce hacimlere işlenir; pim/dübel bağlantıları Orca'daki gibi negatif hacim olarak eklenir; bağlantı noktaları kesitin (yarıçap + 1.5 mm) küçültülmüş içinden seçilir; sığmazsa bağlantısız kesilir. Kesilen her parça tek nesneli 3MF olarak yazılır (`store_bbs_3mf` proje ayarı ister; verilmezse çöker). Çok nesneli dosya eklenince dosyadaki yerleşim korunur.

Doğrulama: `mc_cut_test` geçti (dübelli/pimli kesme, deliklerin 3MF'den yeniden yüklenmesi, kesilmiş sahnenin dilimlenmesi, nesne ayarları, sıcaklık kulesinde 230→190 °C blok başına M104).
