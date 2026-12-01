// Monge Core kesme, nesne ayarı ve kalibrasyon testi.
// Kullanım: mc_cut_test <profil_dizini> <test_modelleri> <orca_resources> <çıktı_dizini>
#include "monge_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, ...)                                                              \
    do {                                                                              \
        if (cond) printf("  ok    " __VA_ARGS__); else { printf("  HATA  " __VA_ARGS__); failures++; } \
        printf("\n");                                                                 \
    } while (0)

static mc_session *new_session(const char *profiles)
{
    char path[1024];
    mc_session *s = mc_session_create();
    const char *files[3] = { "machine.json", "process.json", "filament.json" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", profiles, files[i]);
        mc_load_profile(s, (mc_scope)i, path);
    }
    return s;
}

static long first_id(char *json)
{
    long id = -1;
    if (json) sscanf(strstr(json, "[") + 1, "%ld", &id);
    mc_free(json);
    return id;
}

static int count_of(const char *json, const char *needle)
{
    int n = 0;
    for (const char *p = json; (p = strstr(p, needle)); p += strlen(needle)) n++;
    return n;
}

static int ids_from(const char *json, long *out, int max)
{
    const char *p = strstr(json, "\"ids\":[");
    int n = 0;
    if (!p) return 0;
    p += 7;
    while (*p && *p != ']' && n < max) {
        out[n++] = strtol(p, (char **)&p, 10);
        if (*p == ',') p++;
    }
    return n;
}

// Dosyadaki ilk "files" girdisini döndürür.
static int file_at(const char *json, int index, char *out, size_t size)
{
    const char *p = strstr(json, "\"files\":[");
    if (!p) return 0;
    p += 9;
    for (int i = 0; i <= index; i++) {
        p = strchr(p, '"');
        if (!p) return 0;
        const char *e = strchr(p + 1, '"');
        if (i == index) {
            size_t n = (size_t)(e - p - 1) < size - 1 ? (size_t)(e - p - 1) : size - 1;
            memcpy(out, p + 1, n);
            out[n] = 0;
            return 1;
        }
        p = e + 1;
    }
    return 0;
}

static int sliced_ok(mc_session *s, const char *gcode)
{
    char *r = mc_slice_scene(s, gcode, NULL, NULL);
    int ok = r && strstr(r, "\"status\":\"ok\"") != NULL;
    if (!ok) printf("        dilim: %s\n", r ? r : mc_last_error(s));
    mc_free(r);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 5) { fprintf(stderr, "kullanım: %s profil_dizini test_modelleri orca_resources çıktı\n", argv[0]); return 2; }
    char path[1024], parts[1024], gcode[1024], file[1024];
    mc_init(argv[3], argv[4], argv[4]);
    snprintf(parts, sizeof parts, "%s/parts", argv[4]);

    // 1. Dübelli kesme
    mc_session *a = new_session(argv[1]);
    snprintf(path, sizeof path, "%s/tower.stl", argv[2]);
    long tower = first_id(mc_scene_add(a, path));
    mc_cut cut = { 0 };
    mc_transform t;
    mc_scene_get_transform(a, tower, &t, NULL);
    cut.px = t.x; cut.py = t.y; cut.pz = 40; cut.nz = 1;
    cut.keep = MC_KEEP_BOTH; cut.place_on_cut = 1;
    cut.connector = MC_CONNECTOR_DOWEL; cut.connector_count = 2; cut.connector_radius = 2; cut.connector_depth = 6;
    char *r = mc_scene_cut(a, tower, &cut, parts);
    CHECK(r != NULL, "dübelli kesme: %s", r ? r : mc_last_error(a));
    if (!r) return 1;
    long ids[16];
    int n = ids_from(r, ids, 16);
    CHECK(n == 4 && count_of(r, ".3mf") == 4 && strstr(r, "\"connectors\":2"), "2 parça + 2 dübel nesnesi, 4 dosya (%d)", n);
    char *info = mc_scene_info(a);
    CHECK(count_of(info, "\"negative_volumes\":2") == 2, "iki parçada da 2 dübel deliği (negatif hacim)");
    CHECK(strstr(info, "\"outside\":true") == NULL, "parçalar tabla içinde yerleşti");
    mc_free(info);
    snprintf(gcode, sizeof gcode, "%s/cut-dowel.gcode", argv[4]);
    CHECK(sliced_ok(a, gcode), "kesilmiş sahne dilimlendi");

    // 2. Dışa yazılan parça yeniden yüklenince delikler korunur
    mc_session *b = new_session(argv[1]);
    file_at(r, 0, file, sizeof file);
    long reloaded = first_id(mc_scene_add(b, file));
    info = mc_scene_info(b);
    CHECK(reloaded > 0 && strstr(info, "\"negative_volumes\":2"), "parça 3MF'den yeniden yüklendi, delikler korundu");
    mc_free(info);
    mc_free(r);

    // 3. Pimli kesme: üstte delik, altta çıkıntı (ek hacim)
    mc_session *c = new_session(argv[1]);
    long tower2 = first_id(mc_scene_add(c, path));
    mc_scene_get_transform(c, tower2, &t, NULL);
    cut.px = t.x; cut.py = t.y; cut.connector = MC_CONNECTOR_PLUG; cut.connector_count = 1;
    r = mc_scene_cut(c, tower2, &cut, parts);
    n = r ? ids_from(r, ids, 16) : 0;
    info = mc_scene_info(c);
    CHECK(n == 2 && count_of(info, "\"negative_volumes\":1") == 1 && count_of(info, "\"volumes\":2") >= 1, "pim: 2 parça, birinde delik birinde çıkıntı");
    mc_free(info);
    mc_free(r);

    // 4. Yalnızca alt parça (kalibrasyon kuleleri için)
    mc_session *d = new_session(argv[1]);
    long tower3 = first_id(mc_scene_add(d, path));
    mc_scene_get_transform(d, tower3, &t, NULL);
    mc_cut lower = { 0 };
    lower.px = t.x; lower.py = t.y; lower.pz = 30; lower.nz = 1; lower.keep = MC_KEEP_LOWER;
    r = mc_scene_cut(d, tower3, &lower, parts);
    n = r ? ids_from(r, ids, 16) : 0;
    info = mc_scene_info(d);
    CHECK(n == 1 && strstr(info, "\"max\":[") && strstr(info, ",30"), "yalnızca alt parça, 30 mm yükseklik: %s", info);
    mc_free(info);
    mc_free(r);

    // 5. Nesne ayarları
    CHECK(mc_scene_set_object_option(d, ids[0], "print_flow_ratio", "1.05") == MC_OK, "nesneye akış oranı atandı");
    char *opts = mc_scene_object_options(d, ids[0]);
    CHECK(opts && strstr(opts, "\"print_flow_ratio\":\"1.05\""), "nesne ayarı okundu: %s", opts ? opts : "");
    mc_free(opts);
    CHECK(mc_scene_set_object_option(d, ids[0], "nozzle_diameter", "0.6") != MC_OK, "yazıcı ayarı nesneye atanamaz: %s", mc_last_error(d));
    CHECK(mc_scene_set_object_option(d, ids[0], "print_flow_ratio", NULL) == MC_OK, "nesne ayarı kaldırıldı");

    // 6. Sıcaklık kulesi: G-code'da blok başına sıcaklık değişir
    mc_session *e = new_session(argv[1]);
    snprintf(path, sizeof path, "%s/calib/temperature_tower/temperature_tower.drc", argv[3]);
    long temp = first_id(mc_scene_add(e, path));
    CHECK(temp > 0, "sıcaklık kulesi modeli yüklendi (drc): %s", temp > 0 ? "" : mc_last_error(e));
    if (temp > 0) {
        mc_scene_get_transform(e, temp, &t, NULL);
        mc_cut top = { 0 };
        top.px = t.x; top.py = t.y; top.pz = 63 * 10 - 0.001; top.nz = 1; top.keep = MC_KEEP_LOWER; // 190 °C'ye kadar
        r = mc_scene_cut(e, temp, &top, parts); n = r ? ids_from(r, ids, 16) : 0; mc_free(r);
        mc_cut bottom = top; bottom.pz = 54 * 10 + 0.001; bottom.keep = MC_KEEP_UPPER;     // 230 °C'den
        r = n == 1 ? mc_scene_cut(e, ids[0], &bottom, parts) : NULL; n = r ? ids_from(r, ids, 16) : 0; mc_free(r);
        CHECK(n == 1, "kule 230→190 °C aralığına kesildi");
        mc_set_option(e, MC_SCOPE_FILAMENT, "nozzle_temperature", "230");
        mc_set_option(e, MC_SCOPE_FILAMENT, "nozzle_temperature_initial_layer", "230");
        mc_scene_set_object_option(e, ids[0], "layer_height", "0.2");
        mc_set_calibration(e, MC_CALIB_TEMP_TOWER, 230, 190, 5);
        snprintf(gcode, sizeof gcode, "%s/temp-tower.gcode", argv[4]);
        CHECK(sliced_ok(e, gcode), "sıcaklık kulesi dilimlendi");
        FILE *f = fopen(gcode, "r");
        int temps[64] = { 0 }, distinct = 0;
        char line[512];
        while (f && fgets(line, sizeof line, f)) {
            int v;
            if (sscanf(line, "M104 S%d", &v) == 1) {
                int seen = 0;
                for (int i = 0; i < distinct; i++) seen |= temps[i] == v;
                if (!seen && distinct < 64) temps[distinct++] = v;
            }
        }
        if (f) fclose(f);
        printf("        M104 sıcaklıkları:");
        for (int i = 0; i < distinct; i++) printf(" %d", temps[i]);
        printf("\n");
        CHECK(distinct >= 8, "G-code'da en az 8 farklı nozul sıcaklığı (%d)", distinct);
        mc_set_calibration(e, MC_CALIB_NONE, 0, 0, 0);
    }

    mc_session_destroy(a); mc_session_destroy(b); mc_session_destroy(c); mc_session_destroy(d); mc_session_destroy(e);
    printf(failures ? "\n%d kontrol başarısız\n" : "\ntüm kontroller geçti\n", failures);
    return failures ? 1 : 0;
}
