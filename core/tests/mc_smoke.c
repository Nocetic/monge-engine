// Monge Core C API duman testi: profil yükleme, bağımlılıklar, doğrulama, dilimleme ve iptal.
// Kullanım: mc_smoke <machine.json> <process.json> <filament.json> <model.stl> <çıktı_dizini>
// Çıkış kodu 0 = tüm kontroller geçti.

#include "monge_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (cond) {                                         \
            printf("  ok    " __VA_ARGS__);                 \
        } else {                                            \
            printf("  HATA  " __VA_ARGS__);                 \
            failures++;                                     \
        }                                                   \
        printf("\n");                                       \
    } while (0)

static int last_percent = -1;
static int progress_calls = 0;

static void on_progress(int percent, const char *message, void *user)
{
    progress_calls++;
    // user verilmişse: ilk ilerlemede iptal et (iptal yolunun zamanlamadan bağımsız testi).
    if (user && percent > 0) mc_cancel((mc_session *)user);
    if (percent != last_percent && percent % 10 == 0) printf("        %3d%% %s\n", percent, message);
    last_percent = percent;
}

static int contains(const char *haystack, const char *needle) { return haystack && strstr(haystack, needle) != NULL; }

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "kullanım: %s machine.json process.json filament.json model.stl çıktı_dizini\n", argv[0]);
        return 2;
    }
    const char *out_dir = argv[5];
    char path[1024];

    printf("motor: %s\n", mc_engine_version());
    CHECK(mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", out_dir, out_dir) == MC_OK, "mc_init");

    mc_session *s = mc_session_create();
    CHECK(mc_load_profile(s, MC_SCOPE_PRINTER, argv[1]) == MC_OK, "yazıcı profili: %s", mc_last_error(s));
    CHECK(mc_load_profile(s, MC_SCOPE_PRINT, argv[2]) == MC_OK, "baskı profili: %s", mc_last_error(s));
    CHECK(mc_load_profile(s, MC_SCOPE_FILAMENT, argv[3]) == MC_OK, "filament profili: %s", mc_last_error(s));

    char *v = mc_get_option(s, MC_SCOPE_PRINT, "layer_height");
    CHECK(v && strcmp(v, "0.2") == 0, "layer_height profilden = %s", v ? v : "(yok)");
    mc_free(v);

    // Bağımlılıklar: profil durumunda dolgu ayarları etkin; yoğunluk %0 olunca desen gizlenir.
    char *deps = mc_evaluate_dependencies(s);
    CHECK(deps && !contains(deps, "\"sparse_infill_pattern\""), "dolgu %%15'te desen etkin");
    mc_free(deps);
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "sparse_infill_density", "0%") == MC_OK, "sparse_infill_density = 0%%");
    deps = mc_evaluate_dependencies(s);
    CHECK(contains(deps, "\"sparse_infill_pattern\":{\"enabled\":true,\"visible\":false}"), "dolgu %%0'da desen gizli");
    CHECK(contains(deps, "\"sparse_infill_speed\":{\"enabled\":true") == 0 && contains(deps, "\"sparse_infill_speed\"") == 0,
          "üst/alt kabuk varken dolgu hızı etkin kalır");
    mc_free(deps);
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "wall_loops", "0") == MC_OK, "wall_loops = 0");
    deps = mc_evaluate_dependencies(s);
    CHECK(contains(deps, "\"seam_position\":{\"enabled\":false,\"visible\":true,\"reason\":\"Duvar sayısı 0\"}"),
          "duvar 0'da dikiş konumu pasif ve nedeni var");
    mc_free(deps);
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "sparse_infill_density", NULL) == MC_OK, "dolgu profile döndü");
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "wall_loops", NULL) == MC_OK, "duvar profile döndü");

    // Değer çevirme ve bilinmeyen anahtar.
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "layer_height", "abc") == MC_INVALID_VALUE, "geçersiz sayı reddedildi");
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "no_such_key", "1") == MC_UNKNOWN_KEY, "bilinmeyen anahtar reddedildi");

    // Doğrulama: Kobra X profilindeki bilinen aralık ihlali.
    char *problems = mc_validate(s);
    CHECK(contains(problems, "retraction_distances_when_cut"), "bilinen aralık ihlali raporlandı: %s", problems);
    mc_free(problems);

    // Gerçek dilimleme: önceki CLI sonucuyla karşılaştırma için profil değerleri.
    snprintf(path, sizeof(path), "%s/cube-020.gcode", out_dir);
    char *result = mc_slice(s, argv[4], path, on_progress, NULL);
    printf("        sonuç: %s\n", result);
    CHECK(contains(result, "\"status\":\"ok\""), "0.20 mm dilimleme tamamlandı");
    CHECK(contains(result, "\"layers\":100"), "100 katman");
    CHECK(progress_calls > 3, "ilerleme bildirimi alındı (%d)", progress_calls);
    mc_free(result);

    // Önizleme verisi: takım yolları ve model geometrisi.
    mc_segment *segments = NULL;
    long segment_count = mc_toolpaths(s, &segments);
    unsigned int max_layer = 0;
    long extrusions = 0;
    float min_z = 1e9f, max_z = 0.f;
    for (long i = 0; i < segment_count; i++) {
        if (segments[i].role == MC_ROLE_TRAVEL) continue;
        extrusions++;
        if (segments[i].layer > max_layer) max_layer = segments[i].layer;
        if (segments[i].z1 < min_z) min_z = segments[i].z1;
        if (segments[i].z1 > max_z) max_z = segments[i].z1;
    }
    printf("        takım yolu: %ld parça, %ld ekstrüzyon, z %.2f–%.2f\n", segment_count, extrusions, min_z, max_z);
    CHECK(segment_count > 1000 && max_layer == 99, "takım yolları 100 katmanda (son katman %u)", max_layer);
    CHECK(max_z > 19.9f && max_z < 20.1f, "son katman z ≈ 20 mm");
    mc_free_buffer(segments);

    float *vertices = NULL;
    long triangles = mc_model_geometry(s, argv[4], &vertices);
    float gx0 = 1e9f, gx1 = -1e9f, gz0 = 1e9f, gz1 = -1e9f;
    for (long i = 0; i < triangles * 3; i++) {
        float x = vertices[i * 3], z = vertices[i * 3 + 2];
        if (x < gx0) gx0 = x;
        if (x > gx1) gx1 = x;
        if (z < gz0) gz0 = z;
        if (z > gz1) gz1 = z;
    }
    printf("        model: %ld üçgen, x %.1f–%.1f, z %.1f–%.1f\n", triangles, gx0, gx1, gz0, gz1);
    CHECK(triangles == 12 && gz0 == 0.f && gx1 - gx0 > 19.9f && gx1 - gx0 < 20.1f, "küp geometrisi tablada, 20 mm");
    mc_free_buffer(vertices);

    // Ayar değişikliği gerçekten dilimlemeye yansıyor mu?
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "layer_height", "0.28") == MC_OK, "layer_height = 0.28");
    snprintf(path, sizeof(path), "%s/cube-028.gcode", out_dir);
    result = mc_slice(s, argv[4], path, NULL, NULL);
    printf("        sonuç: %s\n", result);
    CHECK(contains(result, "\"status\":\"ok\"") && contains(result, "\"layers\":72"), "0.28 mm: 72 katman");
    mc_free(result);

    // İptal: dilimleme sürerken mc_cancel çağrılır.
    snprintf(path, sizeof(path), "%s/canceled.gcode", out_dir);
    char *canceled = mc_slice(s, argv[4], path, on_progress, s);
    printf("        sonuç: %s\n", canceled);
    CHECK(contains(canceled, "\"status\":\"canceled\""), "dilimleme iptal edildi");
    mc_free(canceled);

    // İptalden sonra oturum yeniden kullanılabilir.
    snprintf(path, sizeof(path), "%s/after-cancel.gcode", out_dir);
    result = mc_slice(s, argv[4], path, NULL, NULL);
    CHECK(contains(result, "\"status\":\"ok\""), "iptal sonrası yeniden dilimleme");
    mc_free(result);

    mc_session_destroy(s);
    printf(failures ? "\n%d kontrol başarısız\n" : "\ntüm kontroller geçti\n", failures);
    return failures ? 1 : 0;
}
