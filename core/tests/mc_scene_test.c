// Monge Core sahne testi: ekleme, otomatik yerleştirme, dönüşüm, tabla dışı tespiti, çoğaltma, silme,
// sahne dilimleme. Ayrıca son sahneyi dönüşümleri uygulanmış STL'ler olarak yazar (CLI karşılaştırması).
// Kullanım: mc_scene_test <profil_dizini> <küp.stl> <ikinci_model.stl> <çıktı_dizini>

#include "monge_core.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, ...)                                                              \
    do {                                                                              \
        if (cond) printf("  ok    " __VA_ARGS__); else { printf("  HATA  " __VA_ARGS__); failures++; } \
        printf("\n");                                                                 \
    } while (0)

static long first_id(char *json)
{
    long id = -1;
    if (json) sscanf(strstr(json, "[") + 1, "%ld", &id);
    mc_free(json);
    return id;
}

// info JSON'da kimliği verilen nesnenin min/max değerleri ve "outside" bayrağı.
static int object_box(mc_session *s, long id, double mn[3], double mx[3], int *outside)
{
    char *info = mc_scene_info(s), key[64];
    snprintf(key, sizeof key, "{\"id\":%ld,", id);
    char *p = strstr(info, key);
    int ok = p != NULL;
    if (ok) {
        sscanf(strstr(p, "\"min\":[") + 7, "%lf,%lf,%lf", &mn[0], &mn[1], &mn[2]);
        sscanf(strstr(p, "\"max\":[") + 7, "%lf,%lf,%lf", &mx[0], &mx[1], &mx[2]);
        *outside = strncmp(strstr(p, "\"outside\":") + 10, "true", 4) == 0;
    }
    mc_free(info);
    return ok;
}

static int overlap_xy(const double a0[3], const double a1[3], const double b0[3], const double b1[3])
{
    return a0[0] < b1[0] && b0[0] < a1[0] && a0[1] < b1[1] && b0[1] < a1[1];
}

// Nesnenin tabla üzerindeki ayak izinin dışbükey zarfı (monoton zincir). Dönüş: köşe sayısı.
typedef struct { double x, y; } pt;
static int cmp_pt(const void *a, const void *b)
{
    const pt *p = a, *q = b;
    return p->x < q->x ? -1 : p->x > q->x ? 1 : (p->y < q->y ? -1 : p->y > q->y);
}
static double cross3(pt o, pt a, pt b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }
static int footprint(mc_session *s, long id, pt **hull_out)
{
    float *v = NULL, m[16];
    long n = mc_scene_mesh(s, id, &v);
    mc_scene_get_transform(s, id, NULL, m);
    pt *p = malloc(sizeof(pt) * n * 3), *h = malloc(sizeof(pt) * (n * 3 + 1));
    for (long i = 0; i < n * 3; i++) {
        const float *q = v + i * 3;
        p[i].x = m[0] * q[0] + m[4] * q[1] + m[8] * q[2] + m[12];
        p[i].y = m[1] * q[0] + m[5] * q[1] + m[9] * q[2] + m[13];
    }
    qsort(p, n * 3, sizeof(pt), cmp_pt);
    int k = 0;
    for (long i = 0; i < n * 3; i++) { while (k >= 2 && cross3(h[k - 2], h[k - 1], p[i]) <= 0) k--; h[k++] = p[i]; }
    for (long i = n * 3 - 2, t = k + 1; i >= 0; i--) { while (k >= t && cross3(h[k - 2], h[k - 1], p[i]) <= 0) k--; h[k++] = p[i]; }
    free(p);
    mc_free_buffer(v);
    *hull_out = h;
    return k - 1;
}
// Ayrılan eksen teoremi: iki dışbükey çokgen kesişiyor mu?
static int hulls_overlap(const pt *a, int na, const pt *b, int nb)
{
    const pt *polys[2] = { a, b };
    const int counts[2] = { na, nb };
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < counts[s]; i++) {
            pt p = polys[s][i], q = polys[s][(i + 1) % counts[s]];
            double nx = q.y - p.y, ny = p.x - q.x, amin = 1e18, amax = -1e18, bmin = 1e18, bmax = -1e18;
            for (int j = 0; j < na; j++) { double d = nx * a[j].x + ny * a[j].y; if (d < amin) amin = d; if (d > amax) amax = d; }
            for (int j = 0; j < nb; j++) { double d = nx * b[j].x + ny * b[j].y; if (d < bmin) bmin = d; if (d > bmax) bmax = d; }
            if (amax < bmin || bmax < amin) return 0;
        }
    return 1;
}
static int objects_overlap(mc_session *s, long a, long b)
{
    pt *ha, *hb;
    int na = footprint(s, a, &ha), nb = footprint(s, b, &hb);
    int r = hulls_overlap(ha, na, hb, nb);
    free(ha); free(hb);
    return r;
}

static void write_world_stl(mc_session *s, long id, const char *path)
{
    float *v = NULL, m[16];
    long n = mc_scene_mesh(s, id, &v);
    mc_scene_get_transform(s, id, NULL, m);
    FILE *f = fopen(path, "wb");
    char header[80] = "Monge scene export";
    fwrite(header, 1, 80, f);
    uint32_t count = (uint32_t)n;
    fwrite(&count, 4, 1, f);
    for (long t = 0; t < n; t++) {
        float out[12] = { 0 };
        for (int k = 0; k < 3; k++) {
            const float *p = v + t * 9 + k * 3;
            for (int r = 0; r < 3; r++)
                out[3 + k * 3 + r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
        }
        uint16_t attr = 0;
        fwrite(out, 4, 12, f);
        fwrite(&attr, 2, 1, f);
    }
    fclose(f);
    mc_free_buffer(v);
}

int main(int argc, char **argv)
{
    if (argc != 5) { fprintf(stderr, "kullanım: %s profil_dizini küp.stl ikinci.stl çıktı_dizini\n", argv[0]); return 2; }
    char path[1024];
    mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", argv[4], argv[4]);
    mc_session *s = mc_session_create();
    const char *files[3] = { "machine.json", "process.json", "filament.json" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", argv[1], files[i]);
        mc_load_profile(s, (mc_scope)i, path);
    }

    long a = first_id(mc_scene_add(s, argv[2]));
    double a0[3], a1[3], b0[3], b1[3];
    int outside = 1;
    CHECK(a > 0 && object_box(s, a, a0, a1, &outside), "küp eklendi (kimlik %ld)", a);
    CHECK(fabs((a0[0] + a1[0]) / 2 - 130) < 0.01 && fabs((a0[1] + a1[1]) / 2 - 130) < 0.01 && a0[2] == 0 && !outside,
          "ilk nesne tabla ortasında ve tablada (%.1f,%.1f)", (a0[0] + a1[0]) / 2, (a0[1] + a1[1]) / 2);

    long b = first_id(mc_scene_add(s, argv[3]));
    object_box(s, a, a0, a1, &outside);
    object_box(s, b, b0, b1, &outside);
    CHECK(b > a && !objects_overlap(s, a, b) && !outside, "ikinci nesne çakışmadan yerleştirildi");

    mc_transform t = { 0 };
    mc_scene_get_transform(s, a, &t, NULL);
    t.rz = 30; t.sx = t.sy = t.sz = 1.5;
    CHECK(mc_scene_set_transform(s, a, &t) == MC_OK, "küp: Z 30°, ölçek %%150");
    object_box(s, a, a0, a1, &outside);
    double expected = 30 * (cos(M_PI / 6) + sin(M_PI / 6)); // 30 mm kenarın 30° döndürülmüş genişliği
    CHECK(fabs((a1[0] - a0[0]) - expected) < 0.05 && fabs(a1[2] - 30) < 0.01 && a0[2] == 0,
          "sınır kutusu %.2f mm (beklenen %.2f), yükseklik %.2f, tabanda", a1[0] - a0[0], expected, a1[2]);
    mc_transform back;
    mc_scene_get_transform(s, a, &back, NULL);
    CHECK(fabs(back.rz - 30) < 1e-6 && fabs(back.sx - 1.5) < 1e-9, "dönüşüm geri okunuyor (rz %.3f, s %.3f)", back.rz, back.sx);

    mc_transform away = back;
    away.x = -40;
    mc_scene_set_transform(s, a, &away);
    object_box(s, a, a0, a1, &outside);
    CHECK(outside, "tabla dışına taşınan nesne işaretlendi");
    snprintf(path, sizeof path, "%s/scene-outside.gcode", argv[4]);
    char *r = mc_slice_scene(s, path, NULL, NULL);
    CHECK(strstr(r, "\"status\":\"error\"") && strstr(r, "tablanın dışında"), "tabla dışındayken dilimleme reddedildi");
    mc_free(r);
    CHECK(mc_scene_arrange(s) == MC_OK, "otomatik yerleştirme");
    object_box(s, a, a0, a1, &outside);
    object_box(s, b, b0, b1, &outside);
    int outside_a = 0, outside_b = 0;
    object_box(s, a, a0, a1, &outside_a);
    object_box(s, b, b0, b1, &outside_b);
    printf("        a: (%.1f,%.1f)-(%.1f,%.1f) dış=%d  b: (%.1f,%.1f)-(%.1f,%.1f) dış=%d\n",
           a0[0], a0[1], a1[0], a1[1], outside_a, b0[0], b0[1], b1[0], b1[1], outside_b);
    printf("        sınır kutuları kesişiyor mu: %d (yerleştirici dışbükey zarf kullanır)\n", overlap_xy(a0, a1, b0, b1));
    CHECK(!outside_a && !outside_b && !objects_overlap(s, a, b), "yerleştirme sonrası tablada, ayak izleri çakışmıyor");

    long c = mc_scene_duplicate(s, b);
    double c0[3], c1[3];
    object_box(s, c, c0, c1, &outside);
    CHECK(c > b && !outside && !objects_overlap(s, b, c) && !objects_overlap(s, a, c), "çoğaltılan nesne boş yere kondu");
    CHECK(mc_scene_remove(s, c) == MC_OK && mc_scene_remove(s, c) != MC_OK, "silme (ikinci silme reddedildi)");

    // Dünya ekseninde döndürme ve yüzeye yatırma (çıkıntı modeli: 92 × 63 × 28 mm).
    CHECK(mc_scene_rotate(s, b, 1, 0, 0, 90) == MC_OK, "X ekseninde 90° döndürme");
    object_box(s, b, b0, b1, &outside);
    CHECK(fabs((b1[2] - b0[2]) - 63) < 0.1 && b0[2] == 0, "yükseklik %.2f mm (beklenen 63), tabanda", b1[2] - b0[2]);
    // Eski taban yüzü (−Z) şimdi +Y'ye bakıyor; onu tablaya yatırmak ilk yönelimi geri getirmeli.
    CHECK(mc_scene_lay_on_face(s, b, 0, 1, 0) == MC_OK, "+Y yüzü tablaya yatırıldı");
    object_box(s, b, b0, b1, &outside);
    CHECK(fabs((b1[2] - b0[2]) - 28) < 0.1 && fabs((b1[0] - b0[0]) - 92) < 0.1 && fabs((b1[1] - b0[1]) - 63) < 0.1,
          "ilk yönelime döndü: %.1f × %.1f × %.1f", b1[0] - b0[0], b1[1] - b0[1], b1[2] - b0[2]);
    CHECK(mc_scene_auto_orient(s, a) == MC_OK, "otomatik yönlendirme çalıştı");
    object_box(s, a, a0, a1, &outside);
    CHECK(a0[2] == 0 && a1[2] > 1, "yönlendirme sonrası tabanda (yükseklik %.2f)", a1[2] - a0[2]);
    mc_scene_arrange(s);

    snprintf(path, sizeof path, "%s/scene.gcode", argv[4]);
    r = mc_slice_scene(s, path, NULL, NULL);
    printf("        sonuç: %.300s\n", r);
    CHECK(strstr(r, "\"status\":\"ok\"") != NULL, "iki nesneli sahne dilimlendi");
    mc_free(r);

    // CLI karşılaştırması için dönüşümleri uygulanmış STL'ler.
    snprintf(path, sizeof path, "%s/scene-a.stl", argv[4]); write_world_stl(s, a, path);
    snprintf(path, sizeof path, "%s/scene-b.stl", argv[4]); write_world_stl(s, b, path);

    mc_session_destroy(s);
    printf(failures ? "\n%d kontrol başarısız\n" : "\ntüm kontroller geçti\n", failures);
    return failures ? 1 : 0;
}
