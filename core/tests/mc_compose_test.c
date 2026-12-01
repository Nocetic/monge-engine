// Parçaları tek nesnede birleştirme (Tasarla): ayrı STL'ler tek nesneli, çok parçalı bir 3MF olur; parçaların
// birbirine göre konumu korunur, taban z = 0'a iner; parça adları ve filamentleri sahnede görünür; nesne dilimlenir;
// hatalı girdi açık hatayla reddedilir.
// Kullanım: mc_compose_test <kobra_x_profil_dizini> <çıktı_dizini>

#include "monge_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, ...)                                                                                  \
    do {                                                                                                  \
        if (cond) printf("  ok    " __VA_ARGS__); else { printf("  HATA  " __VA_ARGS__); failures++; }     \
        printf("\n");                                                                                     \
    } while (0)

// Eksenlere hizalı kutu, ASCII STL (12 üçgen).
static void write_box(const char *path, double x0, double y0, double z0, double x1, double y1, double z1)
{
    const double v[8][3] = { { x0, y0, z0 }, { x1, y0, z0 }, { x1, y1, z0 }, { x0, y1, z0 },
                             { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 } };
    const int f[12][3] = { { 0, 2, 1 }, { 0, 3, 2 }, { 4, 5, 6 }, { 4, 6, 7 }, { 0, 1, 5 }, { 0, 5, 4 },
                           { 1, 2, 6 }, { 1, 6, 5 }, { 2, 3, 7 }, { 2, 7, 6 }, { 3, 0, 4 }, { 3, 4, 7 } };
    FILE *out = fopen(path, "w");
    fprintf(out, "solid box\n");
    for (int i = 0; i < 12; i++) {
        fprintf(out, " facet normal 0 0 0\n  outer loop\n");
        for (int k = 0; k < 3; k++) fprintf(out, "   vertex %g %g %g\n", v[f[i][k]][0], v[f[i][k]][1], v[f[i][k]][2]);
        fprintf(out, "  endloop\n endfacet\n");
    }
    fprintf(out, "endsolid box\n");
    fclose(out);
}

static long first_id(char *json)
{
    long id = -1;
    if (json && strstr(json, "[")) sscanf(strstr(json, "[") + 1, "%ld", &id);
    mc_free(json);
    return id;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "kullanım: %s <profil_dizini> <çıktı_dizini>\n", argv[0]);
        return 2;
    }
    const char *dir = argv[1], *out = argv[2];
    char path[1024], base[1024], top[1024], composed[1024], gcode[1024], json[4096];
    snprintf(path, sizeof path, "mkdir -p '%s'", out);
    if (system(path) != 0) return 2;

    mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", out, out);
    mc_session *s = mc_session_create();
    const char *files[3] = { "machine.json", "process.json", "filament.json" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, files[i]);
        mc_load_profile(s, (mc_scope)i, path);
    }
    mc_filament_slot second = { NULL, NULL, "PLA", "#FFFFFF" };
    mc_set_filament_slots(s, &second, 1);

    // OpenSCAD çıktısı gibi: parçalar kendi konumlarında, model tabladan yukarıda ve merkezden uzakta.
    snprintf(base, sizeof base, "%s/taban.stl", out);
    snprintf(top, sizeof top, "%s/yazi.stl", out);
    write_box(base, 100, 100, 5, 130, 110, 7);
    write_box(top, 102, 102, 7, 107, 107, 8);
    snprintf(composed, sizeof composed, "%s/tasarim.3mf", out);

    printf("compose_parts\n");
    snprintf(json, sizeof json,
             "{\"name\":\"Anahtarlık\",\"parts\":[{\"path\":\"%s\",\"name\":\"taban\",\"extruder\":1},"
             "{\"path\":\"%s\",\"name\":\"yazi\",\"extruder\":2}]}", base, top);
    char *result = mc_compose_parts(s, json, composed);
    CHECK(result && strstr(result, "\"triangles\":24"), "24 üçgen: %s", result ? result : mc_last_error(s));
    CHECK(result && strstr(result, "\"open_edges\":0"), "açık kenar yok");
    mc_free(result);

    long id = first_id(mc_scene_add(s, composed));
    CHECK(id >= 0, "sahneye tek nesne olarak eklendi");
    char *parts = mc_scene_parts(s, id);
    CHECK(parts && strstr(parts, "\"name\":\"taban\"") && strstr(parts, "\"name\":\"yazi\""), "parça adları korunur: %s",
          parts ? parts : "");
    CHECK(parts && strstr(parts, "\"extruder\":1") && strstr(parts, "\"extruder\":2"), "parça filamentleri 1 ve 2");
    mc_free(parts);

    char *info = mc_scene_info(s);
    // Boyut: 30 × 10 × 3 mm (taban 2 mm + yazı 1 mm); parçalar birbirine göre kaymadan.
    CHECK(info && strstr(info, "\"name\":\"Anahtarlık\""), "nesne adı tasarım başlığı");
    double x0 = 0, y0 = 0, z0 = -1, x1 = 0, y1 = 0, z1 = 0;
    if (info && strstr(info, "\"min\":[")) sscanf(strstr(info, "\"min\":[") + 7, "%lf,%lf,%lf", &x0, &y0, &z0);
    if (info && strstr(info, "\"max\":[")) sscanf(strstr(info, "\"max\":[") + 7, "%lf,%lf,%lf", &x1, &y1, &z1);
    CHECK(z0 == 0.0 && x1 - x0 == 30.0 && y1 - y0 == 10.0 && z1 == 3.0, "taban z = 0, boyut 30 × 10 × 3 (parçalar kaymadan)");
    printf("        %s\n", info ? info : "");
    mc_free(info);

    snprintf(gcode, sizeof gcode, "%s/tasarim.gcode", out);
    char *slice = mc_slice_scene(s, gcode, NULL, NULL);
    CHECK(slice && strstr(slice, "\"status\":\"ok\""), "dilimlenir");
    mc_free(slice);
    FILE *g = fopen(gcode, "r");
    int t0 = 0, t1 = 0;
    char line[512];
    while (g && fgets(line, sizeof line, g)) {
        if (strncmp(line, "T0", 2) == 0) t0 = 1;
        if (strncmp(line, "T1", 2) == 0) t1 = 1;
    }
    if (g) fclose(g);
    CHECK(t0 && t1, "G-code'da iki takım (T0, T1)");

    printf("hatalı girdi\n");
    snprintf(json, sizeof json, "{\"parts\":[{\"path\":\"%s/yok.stl\",\"name\":\"x\",\"extruder\":1}]}", out);
    CHECK(mc_compose_parts(s, json, composed) == NULL && strlen(mc_last_error(s)) > 0, "olmayan dosya: %s", mc_last_error(s));
    CHECK(mc_compose_parts(s, "{\"parts\":[]}", composed) == NULL, "boş parça listesi");
    CHECK(mc_compose_parts(s, "bozuk", composed) == NULL, "bozuk JSON");
    snprintf(json, sizeof json, "{\"parts\":[{\"path\":\"%s\",\"name\":\"x\",\"extruder\":99}]}", base);
    CHECK(mc_compose_parts(s, json, composed) == NULL, "geçersiz filament numarası");

    mc_session_destroy(s);
    printf("%s (%d hata)\n", failures ? "BAŞARISIZ" : "TAMAM", failures);
    return failures ? 1 : 0;
}
