// Tabla tipi testi: verilmemişse yazıcının varsayılanı (Orca Preset::get_default_bed_type), verilmişse o tip;
// G-code'daki tabla sıcaklığı tipe göre (Kobra X PLA: pürüzsüz PEI 60 °C, Cool Plate 35 °C).
// Kullanım: mc_bed_test <profil_dizini> <küp.stl> <çıktı_dizini>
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

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *data = malloc((size_t)size + 1);
    size_t got = fread(data, 1, (size_t)size, f);
    data[got] = '\0';
    fclose(f);
    return data;
}

static int contains(const char *haystack, const char *needle) { return haystack && strstr(haystack, needle) != NULL; }

// Çözülmüş değer `expected` mı.
static int resolved_is(mc_session *s, const char *key, const char *expected)
{
    char *v = mc_resolved_option(s, key);
    int ok = v && strcmp(v, expected) == 0;
    if (!ok) printf("        %s = %s (beklenen %s)\n", key, v ? v : "(yok)", expected);
    mc_free(v);
    return ok;
}

// Dilimler ve G-code'u döndürür (çağıran free eder).
static char *slice(mc_session *s, const char *model, const char *out_dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.gcode", out_dir, name);
    char *result = mc_slice(s, model, path, NULL, NULL);
    int ok = contains(result, "\"status\":\"ok\"");
    if (!ok) printf("        dilim: %s\n", result ? result : mc_last_error(s));
    mc_free(result);
    return ok ? read_file(path) : NULL;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "kullanım: %s profil_dizini küp.stl çıktı_dizini\n", argv[0]);
        return 2;
    }
    const char *dir = argv[1], *cube = argv[2], *out_dir = argv[3];
    char path[1024];

    CHECK(mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", out_dir, out_dir) == MC_OK, "mc_init");
    mc_session *s = mc_session_create();
    const char *files[3] = { "machine.json", "process.json", "filament.json" };
    const mc_scope scopes[3] = { MC_SCOPE_PRINTER, MC_SCOPE_PRINT, MC_SCOPE_FILAMENT };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, files[i]);
        CHECK(mc_load_profile(s, scopes[i], path) == MC_OK, "%s yüklendi: %s", files[i], mc_last_error(s));
    }

    // 1) Kobra X: profillerde tabla tipi yok, support_multi_bed_types = 1, default_bed_type yok → High Temp Plate.
    char *raw = mc_get_option(s, MC_SCOPE_PRINTER, "curr_bed_type");
    CHECK(raw == NULL, "profillerde tabla tipi yok");
    mc_free(raw);
    CHECK(resolved_is(s, "curr_bed_type", "High Temp Plate"), "varsayılan: High Temp Plate (Orca arayüzüyle aynı)");
    CHECK(resolved_is(s, "hot_plate_temp_initial_layer", "60"), "filamentin pürüzsüz PEI ilk katman sıcaklığı 60");
    char *g = slice(s, cube, out_dir, "bed-default");
    CHECK(contains(g, "; curr_bed_type = High Temp Plate"), "G-code: curr_bed_type = High Temp Plate");
    CHECK(contains(g, "; first_layer_bed_temperature = 60"), "G-code: ilk katman tabla 60 °C");
    CHECK(contains(g, "G9111 bedTemp=60 "), "başlangıç komutu: G9111 bedTemp=60");
    free(g);

    // 2) Kullanıcı seçimi: Cool Plate → 35 °C; Textured PEI → 60 °C; seçim kaldırılınca varsayılana döner.
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "curr_bed_type", "Cool Plate") == MC_OK, "seçim: Cool Plate");
    CHECK(resolved_is(s, "curr_bed_type", "Cool Plate"), "çözülmüş: Cool Plate");
    g = slice(s, cube, out_dir, "bed-cool");
    CHECK(contains(g, "; first_layer_bed_temperature = 35") && contains(g, "G9111 bedTemp=35 "), "Cool Plate: tabla 35 °C");
    free(g);
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "curr_bed_type", "Textured PEI Plate") == MC_OK, "seçim: Textured PEI Plate");
    g = slice(s, cube, out_dir, "bed-textured");
    CHECK(contains(g, "; curr_bed_type = Textured PEI Plate") && contains(g, "G9111 bedTemp=60 "), "Textured PEI: tabla 60 °C");
    free(g);
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "curr_bed_type", "Bogus Plate") == MC_INVALID_VALUE, "geçersiz tabla tipi reddedildi");
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "curr_bed_type", NULL) == MC_OK, "seçim kaldırıldı");
    CHECK(resolved_is(s, "curr_bed_type", "High Temp Plate"), "seçim yokken yine varsayılan");

    // 3) Orca kuralının diğer kolları: makine profilinde default_bed_type (sayı) ve Bambu X1 ailesi.
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "default_bed_type", "4") == MC_OK, "default_bed_type = 4");
    CHECK(resolved_is(s, "curr_bed_type", "Textured PEI Plate"), "default_bed_type 4 → Textured PEI Plate");
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "default_bed_type", "Textured PEI Plate") == MC_OK, "default_bed_type metin");
    CHECK(resolved_is(s, "curr_bed_type", "High Temp Plate"), "metin default_bed_type → High Temp (Orca 2.4.2 gibi)");
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "default_bed_type", NULL) == MC_OK, "default_bed_type kaldırıldı");
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "printer_model", "Bambu Lab X1 Carbon") == MC_OK, "printer_model = X1 Carbon");
    CHECK(resolved_is(s, "curr_bed_type", "Cool Plate"), "Bambu X1 Carbon → Cool Plate");
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "printer_model", "Bambu Lab P1P") == MC_OK, "printer_model = P1P");
    CHECK(resolved_is(s, "curr_bed_type", "High Temp Plate"), "Bambu P1P → High Temp Plate");
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "printer_model", NULL) == MC_OK, "printer_model profile döndü");

    // 4) Proje: kaydedilen 3MF'de tabla tipi; varsayılanla aynıysa "profillerle aynı" sayılır.
    char *added = mc_scene_add(s, cube);
    CHECK(contains(added, "\"ids\""), "sahneye küp: %s", added ? added : mc_last_error(s));
    mc_free(added);
    snprintf(path, sizeof path, "%s/bed.3mf", out_dir);
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "curr_bed_type", "Textured PEI Plate") == MC_OK, "projede Textured PEI");
    CHECK(mc_project_save(s, path, NULL, NULL, NULL, NULL, 0, 0) == MC_OK, "proje kaydedildi: %s", mc_last_error(s));
    CHECK(mc_set_option(s, MC_SCOPE_PRINTER, "curr_bed_type", NULL) == MC_OK, "seçim kaldırıldı");
    char *opened = mc_project_open(s, path);
    CHECK(contains(opened, "\"curr_bed_type\":\"Textured PEI Plate\""), "açılan projede curr_bed_type = Textured PEI Plate");
    mc_free(opened);
    CHECK(mc_project_save(s, path, NULL, NULL, NULL, NULL, 0, 0) == MC_OK, "varsayılanla yeniden kaydedildi");
    opened = mc_project_open(s, path);
    CHECK(contains(opened, "\"curr_bed_type\":\"High Temp Plate\""), "varsayılan tip projeye yazılıyor");
    const char *same = opened ? strstr(opened, "\"same_as_profiles\"") : NULL;
    CHECK(same && contains(same, "\"curr_bed_type\""), "varsayılan tip 'profillerle aynı' listesinde");
    mc_free(opened);

    mc_session_destroy(s);
    printf("%s (%d hata)\n", failures ? "BAŞARISIZ" : "GEÇTİ", failures);
    return failures ? 1 : 0;
}
