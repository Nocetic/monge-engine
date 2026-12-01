// Monge Core ölçüm aracı: model geometrisi, dilimleme ve takım yolu sürelerini, parça/rol sayılarını
// ve en yüksek bellek kullanımını ölçer. Sonucu tek satır JSON olarak yazar.
// Kullanım: mc_bench <profil_dizini> <model> <çıktı.gcode> [kapsam:anahtar=değer ...]
//   kapsam: printer | print | filament (ör. print:enable_support=1)

#include "monge_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static double peak_rss_mb(void)
{
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_maxrss / (1024.0 * 1024.0); // macOS: bayt
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "kullanım: %s profil_dizini model çıktı.gcode [kapsam:anahtar=değer ...]\n", argv[0]);
        return 2;
    }
    char path[1024];
    mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", "/Volumes/MongeDev/tmp/monge-core-data", "/Volumes/MongeDev/tmp/");
    mc_session *s = mc_session_create();
    const char *files[3] = { "machine.json", "process.json", "filament.json" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof(path), "%s/%s", argv[1], files[i]);
        if (mc_load_profile(s, (mc_scope)i, path) != MC_OK) {
            fprintf(stderr, "profil yüklenemedi: %s\n", mc_last_error(s));
            return 1;
        }
    }
    for (int i = 4; i < argc; i++) {
        char buf[512];
        strncpy(buf, argv[i], sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        char *colon = strchr(buf, ':'), *eq = strchr(buf, '=');
        if (!colon || !eq || eq < colon) { fprintf(stderr, "geçersiz ayar: %s\n", argv[i]); return 2; }
        *colon = 0; *eq = 0;
        mc_scope scope = strcmp(buf, "printer") == 0 ? MC_SCOPE_PRINTER : strcmp(buf, "filament") == 0 ? MC_SCOPE_FILAMENT : MC_SCOPE_PRINT;
        if (mc_set_option(s, scope, colon + 1, eq + 1) != MC_OK) {
            fprintf(stderr, "ayar reddedildi: %s (%s)\n", argv[i], mc_last_error(s));
            return 1;
        }
    }

    double t0 = now_ms();
    float *vertices = NULL;
    long triangles = mc_model_geometry(s, argv[2], &vertices);
    double t_geometry = now_ms() - t0;
    mc_free_buffer(vertices);
    if (triangles < 0) { fprintf(stderr, "model: %s\n", mc_last_error(s)); return 1; }

    t0 = now_ms();
    char *result = mc_slice(s, argv[2], argv[3], NULL, NULL);
    double t_slice = now_ms() - t0;

    t0 = now_ms();
    mc_segment *segments = NULL;
    long count = mc_toolpaths(s, &segments);
    double t_toolpaths = now_ms() - t0;

    long roles[256] = { 0 };
    unsigned int layers = 0;
    for (long i = 0; i < count; i++) {
        roles[segments[i].role]++;
        if (segments[i].role != MC_ROLE_TRAVEL && segments[i].layer + 1 > layers) layers = segments[i].layer + 1;
    }
    mc_free_buffer(segments);

    printf("{\"model\":\"%s\",\"triangles\":%ld,\"geometry_ms\":%.1f,\"slice_ms\":%.1f,\"toolpaths_ms\":%.1f,"
           "\"segments\":%ld,\"segment_mb\":%.1f,\"layers\":%u,\"peak_rss_mb\":%.0f,\"roles\":{",
           argv[2], triangles, t_geometry, t_slice, t_toolpaths, count, count * sizeof(mc_segment) / 1048576.0, layers, peak_rss_mb());
    int first = 1;
    for (int r = 0; r < 256; r++) {
        if (!roles[r]) continue;
        printf("%s\"%d\":%ld", first ? "" : ",", r, roles[r]);
        first = 0;
    }
    printf("},\"result\":%s}\n", result ? result : "null");
    mc_free(result);
    mc_session_destroy(s);
    return 0;
}
