// Monge Core proje testi: 3MF kaydet → yeni oturumda aç → nesneler, dönüşümler, ayarlar ve dilimleme aynı mı?
// Kullanım: mc_project_test <profil_dizini> <küp.stl> <ikinci_model.stl> <çıktı_dizini>

#include "monge_core.h"

#include <math.h>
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

static int transform_equal(const mc_transform *a, const mc_transform *b)
{
    const double v[9][2] = { { a->x, b->x }, { a->y, b->y }, { a->z, b->z }, { a->rx, b->rx }, { a->ry, b->ry },
                             { a->rz, b->rz }, { a->sx, b->sx }, { a->sy, b->sy }, { a->sz, b->sz } };
    for (int i = 0; i < 9; i++)
        if (fabs(v[i][0] - v[i][1]) > 1e-4) return 0;
    return 1;
}

static void metrics(const char *result, char *out, size_t size)
{
    const char *t = strstr(result, "\"print_time\""), *g = strstr(result, "\"filament_g\""), *l = strstr(result, "\"layers\"");
    snprintf(out, size, "%.24s %.24s %.14s", t ? t : "?", g ? g : "?", l ? l : "?");
}

int main(int argc, char **argv)
{
    if (argc != 5) { fprintf(stderr, "kullanım: %s profil_dizini küp.stl ikinci.stl çıktı_dizini\n", argv[0]); return 2; }
    char path[1024], gcode[1024];
    mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", argv[4], argv[4]);

    // 1. Sahne ve ayarlar.
    mc_session *a = new_session(argv[1]);
    long cube = first_id(mc_scene_add(a, argv[2]));
    long other = first_id(mc_scene_add(a, argv[3]));
    mc_transform t;
    mc_scene_get_transform(a, cube, &t, NULL);
    t.rz = 30; t.sx = t.sy = t.sz = 1.5;
    mc_scene_set_transform(a, cube, &t);
    mc_scene_rotate(a, other, 0, 0, 1, 90);
    mc_scene_arrange(a);
    mc_set_option(a, MC_SCOPE_PRINT, "layer_height", "0.28");
    mc_set_option(a, MC_SCOPE_FILAMENT, "nozzle_temperature", "222");

    unsigned char thumb[64 * 64 * 4];
    for (int i = 0; i < 64 * 64; i++) { thumb[i * 4] = 200; thumb[i * 4 + 1] = 120; thumb[i * 4 + 2] = 60; thumb[i * 4 + 3] = 255; }
    snprintf(path, sizeof path, "%s/project.3mf", argv[4]);
    CHECK(mc_project_save(a, path, "Anycubic Kobra X 0.4 nozzle", "Hızlı 0.28", "PLA 222", thumb, 64, 64) == MC_OK,
          "proje kaydedildi: %s", mc_last_error(a));

    mc_transform ta[2];
    mc_scene_get_transform(a, cube, &ta[0], NULL);
    mc_scene_get_transform(a, other, &ta[1], NULL);
    snprintf(gcode, sizeof gcode, "%s/project-a.gcode", argv[4]);
    char *ra = mc_slice_scene(a, gcode, NULL, NULL);

    // 2. Yeni oturumda aç.
    mc_session *b = new_session(argv[1]);
    char *opened = mc_project_open(b, path);
    CHECK(opened != NULL, "proje açıldı: %s", opened ? "" : mc_last_error(b));
    if (!opened) return 1;
    long ids[8];
    int n = ids_from(opened, ids, 8);
    CHECK(n == 2, "iki nesne geri geldi (%d)", n);
    mc_transform tb;
    for (int i = 0; i < n && i < 2; i++) {
        mc_scene_get_transform(b, ids[i], &tb, NULL);
        CHECK(transform_equal(&ta[i], &tb), "nesne %d dönüşümü aynı (x %.3f/%.3f, rz %.2f/%.2f, s %.3f/%.3f)", i + 1,
              ta[i].x, tb.x, ta[i].rz, tb.rz, ta[i].sx, tb.sx);
    }
    CHECK(strstr(opened, "\"layer_height\":\"0.28\"") != NULL, "baskı ayarı projeden geldi (layer_height 0.28)");
    CHECK(strstr(opened, "\"nozzle_temperature\":\"222\"") != NULL, "filament ayarı projeden geldi (nozzle_temperature 222)");
    CHECK(strstr(opened, "\"print\":\"Hızlı 0.28\"") && strstr(opened, "\"filament\":\"PLA 222\""), "profil adları projede");

    // 3. Aynı ayarlarla dilimleme aynı sonucu vermeli.
    mc_set_option(b, MC_SCOPE_PRINT, "layer_height", "0.28");
    mc_set_option(b, MC_SCOPE_FILAMENT, "nozzle_temperature", "222");
    snprintf(gcode, sizeof gcode, "%s/project-b.gcode", argv[4]);
    char *rb = mc_slice_scene(b, gcode, NULL, NULL);
    char ma[128], mb[128];
    metrics(ra, ma, sizeof ma);
    metrics(rb, mb, sizeof mb);
    printf("        A: %s\n        B: %s\n", ma, mb);
    CHECK(strstr(ra, "\"status\":\"ok\"") && strcmp(ma, mb) == 0, "açılan projenin dilim sonucu kaydedilenle aynı");

    mc_free(opened); mc_free(ra); mc_free(rb);
    mc_session_destroy(a);
    mc_session_destroy(b);
    printf(failures ? "\n%d kontrol başarısız\n" : "\ntüm kontroller geçti\n", failures);
    return failures ? 1 : 0;
}
