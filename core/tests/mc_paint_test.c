// Monge Core yüzey boyama testi: fırça (daire/küre, kesintisiz çizgi), silgi, akıllı doldurma, üçgen başına
// durum, ikili kayıt gidiş-dönüşü ve bozuk veri reddi, çıkıntı doldurma; boyamanın dilimlemeye etkisi
// (destek zorlayıcı/engelleyici, dikiş zorlayıcı), artımlı dilimin kesin dilimle aynılığı ve 3MF gidiş-dönüşü.
// Kullanım: mc_paint_test <profil_dizini> <küp.stl> <çıkıntı_modeli.stl> <çıktı_dizini>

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

// Yerel → dünya (sütun öncelikli 4×4).
static void to_world(const float *m, const double *p, double *out)
{
    for (int r = 0; r < 3; r++) out[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
}

static mc_paint_brush brush(int kind, int state, int type, double radius)
{
    mc_paint_brush b;
    memset(&b, 0, sizeof b);
    b.kind = kind;
    b.state = state;
    b.brush = type;
    b.radius = radius;
    b.fill_angle = 30;
    return b;
}

// Dünyadaki hedef noktaya, verilen yönden bakan ışın (göz 60 mm geride).
static mc_ray ray_to(const double *target, const double *dir, double *eye)
{
    mc_ray r;
    eye[0] = target[0] - dir[0] * 60; eye[1] = target[1] - dir[1] * 60; eye[2] = target[2] - dir[2] * 60;
    r.ox = eye[0]; r.oy = eye[1]; r.oz = eye[2];
    r.dx = dir[0]; r.dy = dir[1]; r.dz = dir[2];
    return r;
}

static int stroke_at(mc_session *s, long id, mc_paint_brush b, const float *m, double lx, double ly, double lz, const double *dir)
{
    double local[3] = { lx, ly, lz }, world[3], eye[3];
    to_world(m, local, world);
    mc_ray r = ray_to(world, dir, eye);
    memcpy(b.camera, eye, sizeof eye);
    return mc_paint_stroke(s, id, &b, &r, 1);
}

static long painted(mc_session *s, long id, int kind, mc_paint_triangle **tris)
{
    mc_paint_triangle *t = NULL;
    long n = mc_paint_mesh(s, id, kind, &t);
    if (tris) *tris = t; else mc_free_buffer(t);
    return n;
}

static long role_count(mc_session *s, int lo, int hi)
{
    mc_segment *seg = NULL;
    long n = mc_toolpaths(s, &seg), c = 0;
    for (long i = 0; i < n; i++)
        if (seg[i].role >= lo && seg[i].role <= hi) c++;
    mc_free_buffer(seg);
    return c;
}

static int slice_ok(mc_session *s, const char *gcode, char *metrics, size_t size)
{
    char *r = mc_slice_scene(s, gcode, NULL, NULL);
    int ok = r && strstr(r, "\"status\":\"ok\"");
    if (!ok) printf("    dilim: %s\n", r ? r : mc_last_error(s));
    if (metrics && r) {
        const char *t = strstr(r, "\"print_time_s\""), *g = strstr(r, "\"filament_g\"");
        snprintf(metrics, size, "%.28s %.26s", t ? t : "?", g ? g : "?");
    }
    mc_free(r);
    return ok;
}

// G-code komut satırları (yorumlar ve boş satırlar hariç) aynı mı?
static int same_commands(const char *a, const char *b, long *lines, long *first_diff)
{
    FILE *fa = fopen(a, "r"), *fb = fopen(b, "r");
    if (!fa || !fb) { if (fa) fclose(fa); if (fb) fclose(fb); return 0; }
    static char la[8192], lb[8192];
    long n = 0;
    int same = 1;
    *first_diff = -1;
    for (;;) {
        char *ra, *rb;
        do { ra = fgets(la, sizeof la, fa); } while (ra && (la[0] == ';' || la[0] == '\n'));
        do { rb = fgets(lb, sizeof lb, fb); } while (rb && (lb[0] == ';' || lb[0] == '\n'));
        if (!ra || !rb) { same = same && !ra && !rb; break; }
        char *ca = strchr(la, ';'), *cb = strchr(lb, ';');
        if (ca) *ca = 0;
        if (cb) *cb = 0;
        n++;
        if (strcmp(la, lb) != 0) { if (same) *first_diff = n; same = 0; }
    }
    fclose(fa);
    fclose(fb);
    *lines = n;
    return same;
}

// Dış duvar döngülerinin başlangıç noktaları (katman başına ilk dış duvar parçası) ile (px, py) arasındaki
// uzaklıkların ortancası ve eşik altındaki katman oranı.
static void seam_distance(mc_session *s, double px, double py, double near, double *median, double *share)
{
    mc_segment *seg = NULL;
    long n = mc_toolpaths(s, &seg);
    static double d[4096];
    int count = 0;
    unsigned int layer = 0xFFFFFFFF;
    int prev_outer = 0;
    for (long i = 0; i < n && count < 4096; i++) {
        const int outer = seg[i].role == 2;
        if (seg[i].layer != layer && seg[i].role != MC_ROLE_TRAVEL) { layer = seg[i].layer; prev_outer = 0; }
        if (outer && !prev_outer && seg[i].layer > 0) {
            d[count++] = hypot(seg[i].x0 - px, seg[i].y0 - py);
            layer = seg[i].layer;
            // katmanın yalnızca ilk dış döngüsü
            while (i + 1 < n && seg[i + 1].layer == layer) i++;
        }
        prev_outer = outer;
    }
    mc_free_buffer(seg);
    int nearby = 0;
    for (int i = 0; i < count; i++) nearby += d[i] < near;
    for (int i = 1; i < count; i++)
        for (int j = i; j > 0 && d[j - 1] > d[j]; j--) { double t = d[j]; d[j] = d[j - 1]; d[j - 1] = t; }
    *median = count ? d[count / 2] : 1e9;
    *share = count ? (double)nearby / count : 0;
}

static int file_contains(const char *zip, const char *needle)
{
    char cmd[2048];
    snprintf(cmd, sizeof cmd, "unzip -p '%s' '3D/*' 2>/dev/null | grep -c '%s'", zip, needle);
    FILE *p = popen(cmd, "r");
    int c = 0;
    if (p) { if (fscanf(p, "%d", &c) != 1) c = 0; pclose(p); }
    return c;
}

int main(int argc, char **argv)
{
    if (argc != 5) { fprintf(stderr, "kullanım: %s profil_dizini küp.stl çıkıntı.stl çıktı_dizini\n", argv[0]); return 2; }
    char gcode[1024], gcode2[1024], path[1024];
    mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", argv[4], argv[4]);
    const double from_x[3] = { -1, 0, 0 }, from_y[3] = { 0, 1, 0 }, from_top[3] = { 0, 0, -1 };

    // --- 1. Fırça, silgi, akıllı doldurma ---
    printf("fırça\n");
    mc_session *a = new_session(argv[1]);
    long cube = first_id(mc_scene_add(a, argv[2]));
    float m[16];
    mc_scene_get_transform(a, cube, NULL, m);
    CHECK(painted(a, cube, MC_PAINT_SUPPORT, NULL) == 0, "boş küpte boya yok");
    mc_paint_brush b = brush(MC_PAINT_SUPPORT, MC_PAINT_ENFORCER, MC_BRUSH_CIRCLE, 3.0);
    int hits = stroke_at(a, cube, b, m, 10, 0, 0, from_x);
    mc_paint_triangle *tris = NULL;
    long n = painted(a, cube, MC_PAINT_SUPPORT, &tris);
    int inside = 1;
    for (long i = 0; i < n; i++)
        for (int k = 0; k < 3; k++) {
            const float *v = &tris[i].v[k * 3];
            if (fabsf(v[0] - 10) > 1e-3f || hypotf(v[1], v[2]) > 3.0f + 0.6f || tris[i].state != MC_PAINT_ENFORCER) inside = 0;
        }
    mc_free_buffer(tris);
    CHECK(hits == 1 && n > 8, "+X yüzüne 3 mm daire: %d isabet, %ld alt üçgen (bölme)", hits, n);
    CHECK(inside, "boyalı üçgenler +X yüzünde ve fırça yarıçapı içinde");
    mc_ray miss = { 0, 0, 500, 0, 0, 1 };
    CHECK(mc_paint_stroke(a, cube, &b, &miss, 1) == 0, "nesneye değmeyen ışın boyamaz");

    // Kesintisiz çizgi: iki nokta arası kapsül, tek noktadan geniş alan.
    unsigned char *blob_before = NULL;
    long bytes_before = mc_paint_get(a, cube, MC_PAINT_SUPPORT, &blob_before);
    b.continue_stroke = 0;
    stroke_at(a, cube, b, m, 10, -5, -5, from_x);
    b.continue_stroke = 1;
    stroke_at(a, cube, b, m, 10, 5, 5, from_x);
    mc_paint_triangle *line = NULL;
    long ln = painted(a, cube, MC_PAINT_SUPPORT, &line);
    int center_line = 0;
    for (long i = 0; i < ln; i++) {
        const float *v = line[i].v;
        // (y, z) = (2.5, 2.5) bu üçgenin içinde mi (yüz düzleminde iki boyutlu)?
        const float py = 2.5f, pz = 2.5f;
        float sgn[3];
        for (int k = 0; k < 3; k++) {
            const float *p0 = &v[k * 3], *p1 = &v[((k + 1) % 3) * 3];
            sgn[k] = (p1[1] - p0[1]) * (pz - p0[2]) - (p1[2] - p0[2]) * (py - p0[1]);
        }
        if (fabsf(v[0] - 10) < 1e-3f && ((sgn[0] >= 0 && sgn[1] >= 0 && sgn[2] >= 0) || (sgn[0] <= 0 && sgn[1] <= 0 && sgn[2] <= 0)))
            center_line = 1;
    }
    mc_free_buffer(line);
    CHECK(center_line, "kesintisiz çizgi uçlar arasını (2.5, 2.5) da boyadı");

    // Silgi: aynı yerlerde durum 0.
    mc_paint_brush eraser = brush(MC_PAINT_SUPPORT, MC_PAINT_NONE, MC_BRUSH_SPHERE, 12.0);
    stroke_at(a, cube, eraser, m, 10, 0, 0, from_x);
    CHECK(painted(a, cube, MC_PAINT_SUPPORT, NULL) == 0, "küre silgi tüm boyayı sildi");

    // Akıllı doldurma: üst yüz (iki üçgen), yan yüzlere taşmaz.
    mc_paint_brush fill = brush(MC_PAINT_SEAM, MC_PAINT_BLOCKER, MC_BRUSH_SMART_FILL, 0);
    stroke_at(a, cube, fill, m, 2, 3, 10, from_top);
    long top = painted(a, cube, MC_PAINT_SEAM, &tris);
    int all_top = 1;
    for (long i = 0; i < top; i++)
        for (int k = 0; k < 3; k++) all_top &= fabsf(tris[i].v[k * 3 + 2] - 10) < 1e-3f;
    mc_free_buffer(tris);
    CHECK(top == 2 && all_top, "akıllı doldurma yalnızca üst yüz (%ld üçgen)", top);
    CHECK(painted(a, cube, MC_PAINT_SUPPORT, NULL) == 0, "türler ayrı: dikiş boyası desteğe geçmedi");
    char *info = mc_paint_info(a, cube);
    CHECK(info && strstr(info, "\"seam\":{\"painted\":true,\"states\":[2]}") && strstr(info, "\"support\":{\"painted\":false"),
          "mc_paint_info: %s", info ? info : "NULL");
    mc_free(info);

    // --- 2. İkili kayıt ve üçgen başına durum ---
    printf("kayıt biçimi\n");
    stroke_at(a, cube, b, m, 10, 0, 0, from_x);
    unsigned char *blob = NULL;
    long bytes = mc_paint_get(a, cube, MC_PAINT_SUPPORT, &blob);
    CHECK(bytes > 24 && memcmp(blob, "MPNT", 4) == 0, "kayıt %ld bayt, MPNT başlıklı", bytes);
    CHECK(bytes_before > 0, "boş olmayan önceki kayıt %ld bayt", bytes_before);
    mc_free_buffer(blob_before);
    CHECK(mc_paint_set(a, cube, MC_PAINT_SUPPORT, NULL, 0) == MC_OK && painted(a, cube, MC_PAINT_SUPPORT, NULL) == 0, "boş kayıt temizler");
    CHECK(mc_paint_set(a, cube, MC_PAINT_SUPPORT, blob, bytes) == MC_OK, "kayıt geri yüklendi");
    unsigned char *again = NULL;
    long bytes2 = mc_paint_get(a, cube, MC_PAINT_SUPPORT, &again);
    CHECK(bytes2 == bytes && memcmp(again, blob, (size_t)bytes) == 0, "gidiş-dönüş bayt bayt aynı");
    mc_free_buffer(again);
    // Bozuk kayıtlar: kesik, yanlış tür, bit sayısı taşması, rastgele bayt. Hepsi reddedilir, boya korunur.
    CHECK(mc_paint_set(a, cube, MC_PAINT_SUPPORT, blob, bytes - 3) == MC_INVALID_VALUE, "kesik kayıt reddedildi");
    CHECK(mc_paint_set(a, cube, MC_PAINT_SEAM, blob, bytes) == MC_INVALID_VALUE, "başka türün kaydı reddedildi");
    unsigned char *broken = malloc((size_t)bytes);
    memcpy(broken, blob, (size_t)bytes);
    // İlk bölme kaydının bit başlangıcını dev bir değere çek (başlık 16 + üçgen 4 + kayıt sayısı 4 → ilk kayıt 24'te).
    broken[28] = 0xFF; broken[29] = 0xFF; broken[30] = 0xFF; broken[31] = 0x0F;
    CHECK(mc_paint_set(a, cube, MC_PAINT_SUPPORT, broken, bytes) == MC_INVALID_VALUE, "taşan bit başlangıcı reddedildi");
    srand(7);
    int rejected = 1;
    for (int t = 0; t < 3000; t++) {
        memcpy(broken, blob, (size_t)bytes);
        for (int k = 0; k < 4; k++) broken[16 + rand() % (bytes - 16)] ^= (unsigned char)(1 + rand() % 255);
        // Ya reddedilmeli ya da geçerliyse sorunsuz yüklenip okunabilmeli (çökme yok).
        if (mc_paint_set(a, cube, MC_PAINT_SUPPORT, broken, bytes) == MC_OK) {
            unsigned char *x = NULL;
            if (mc_paint_get(a, cube, MC_PAINT_SUPPORT, &x) < 0) rejected = 0;
            mc_free_buffer(x);
            painted(a, cube, MC_PAINT_SUPPORT, NULL);
        }
    }
    free(broken);
    CHECK(rejected, "3000 rastgele bozulmuş kayıt: çökme yok");
    mc_paint_set(a, cube, MC_PAINT_SUPPORT, blob, bytes);
    unsigned char *states = NULL;
    long ns = mc_paint_get_states(a, cube, MC_PAINT_SUPPORT, &states);
    int mixed = 0;
    for (long i = 0; i < ns; i++) mixed += states[i] == 255;
    mc_free_buffer(states);
    CHECK(ns == 12 && mixed >= 1, "üçgen başına durum: %ld üçgen, %d bölünmüş (255)", ns, mixed);
    unsigned char set[12] = { 0 };
    set[0] = 1; set[5] = 2;
    CHECK(mc_paint_set_states(a, cube, MC_PAINT_SUPPORT, set, 12) == MC_OK, "üçgen başına durum yazıldı");
    mc_paint_get_states(a, cube, MC_PAINT_SUPPORT, &states);
    CHECK(memcmp(states, set, 12) == 0, "üçgen başına durum geri okundu");
    mc_free_buffer(states);
    CHECK(mc_paint_set_states(a, cube, MC_PAINT_SUPPORT, set, 11) == MC_INVALID_VALUE, "yanlış sayıda durum reddedildi");
    set[3] = 3;
    CHECK(mc_paint_set_states(a, cube, MC_PAINT_SUPPORT, set, 12) == MC_INVALID_VALUE, "destekte geçersiz durum (3) reddedildi");
    mc_free_buffer(blob);
    mc_session_destroy(a);

    // --- 3. Destek: zorlayıcı / engelleyici dilimlemeyi değiştirir ---
    printf("destek\n");
    mc_session *d = new_session(argv[1]);
    long over = first_id(mc_scene_add(d, argv[3]));
    mc_set_option(d, MC_SCOPE_PRINT, "enable_support", "1");
    mc_set_option(d, MC_SCOPE_PRINT, "support_type", "normal(manual)");
    snprintf(gcode, sizeof gcode, "%s/paint-support.gcode", argv[4]);
    CHECK(slice_ok(d, gcode, NULL, 0), "elle destek, boyasız dilim");
    const long support_none = role_count(d, 14, 16);
    long filled = mc_paint_fill_overhangs(d, over, 30, MC_PAINT_ENFORCER);
    CHECK(filled > 0, "çıkıntı doldurma (30°): %ld üçgen zorlayıcı", filled);
    CHECK(slice_ok(d, gcode, NULL, 0), "zorlayıcılı dilim (artımlı)");
    const long support_enforced = role_count(d, 14, 16);
    CHECK(support_none == 0 && support_enforced > 0, "elle destekte yalnızca boyalı yerde destek: %ld → %ld parça", support_none, support_enforced);
    // Artımlı = kesin: aynı oturumda önbellek bırakılıp sıfırdan dilim.
    snprintf(gcode2, sizeof gcode2, "%s/paint-support-exact.gcode", argv[4]);
    mc_reset_slice_cache(d);
    CHECK(slice_ok(d, gcode2, NULL, 0), "kesin dilim");
    long lines = 0, diff = 0;
    CHECK(same_commands(gcode, gcode2, &lines, &diff), "boyama sonrası artımlı G-code kesin dilimle aynı (%ld komut, ilk fark %ld)", lines, diff);
    // Otomatik destek + her yer engelleyici: destek kalkar.
    mc_set_option(d, MC_SCOPE_PRINT, "support_type", "normal(auto)");
    mc_paint_set(d, over, MC_PAINT_SUPPORT, NULL, 0);
    CHECK(slice_ok(d, gcode, NULL, 0), "otomatik destek, boyasız");
    const long support_auto = role_count(d, 14, 16);
    unsigned char *all = NULL;
    long tri = mc_paint_get_states(d, over, MC_PAINT_SUPPORT, &all);
    memset(all, MC_PAINT_BLOCKER, (size_t)tri);
    mc_paint_set_states(d, over, MC_PAINT_SUPPORT, all, tri);
    mc_free_buffer(all);
    CHECK(slice_ok(d, gcode, NULL, 0), "her yer engelleyici");
    const long support_blocked = role_count(d, 14, 16);
    CHECK(support_auto > 0 && support_blocked < support_auto / 10, "engelleyici otomatik desteği kaldırdı: %ld → %ld parça", support_auto, support_blocked);
    mc_session_destroy(d);

    // --- 4. Dikiş: zorlayıcı dikişi boyalı yere taşır ---
    printf("dikiş\n");
    mc_session *e = new_session(argv[1]);
    long sc = first_id(mc_scene_add(e, argv[2]));
    mc_scene_get_transform(e, sc, NULL, m);
    snprintf(gcode, sizeof gcode, "%s/paint-seam.gcode", argv[4]);
    CHECK(slice_ok(e, gcode, NULL, 0), "boyasız küp");
    // Aday yüz ortaları (yerel): -Y, +X, +Y, -X. Boyasızken dikişin uzak olduğu ilk yüz seçilir.
    const double faces[4][3] = { { 0, -10, 0 }, { 10, 0, 0 }, { 0, 10, 0 }, { -10, 0, 0 } };
    const double dirs[4][3] = { { 0, 1, 0 }, { -1, 0, 0 }, { 0, -1, 0 }, { 1, 0, 0 } };
    int face = -1;
    double base_median = 0, share = 0, world[3];
    for (int f = 0; f < 4 && face < 0; f++) {
        to_world(m, faces[f], world);
        seam_distance(e, world[0], world[1], 1.5, &base_median, &share);
        if (base_median > 4) face = f;
    }
    CHECK(face >= 0, "boyasız dikiş yüz ortasında değil (ortanca uzaklık %.1f mm)", base_median);
    if (face >= 0) {
        // Yüz ortasında dikey şerit: alttan üste kesintisiz küre fırçası.
        mc_paint_brush seam = brush(MC_PAINT_SEAM, MC_PAINT_ENFORCER, MC_BRUSH_SPHERE, 1.0);
        for (int k = 0; k <= 40; k++) {
            seam.continue_stroke = k > 0;
            stroke_at(e, sc, seam, m, faces[face][0], faces[face][1], -9.8 + k * 0.49, dirs[face]);
        }
        CHECK(slice_ok(e, gcode, NULL, 0), "dikiş boyalı dilim (artımlı)");
        double median = 0;
        to_world(m, faces[face], world);
        seam_distance(e, world[0], world[1], 1.5, &median, &share);
        CHECK(median < 1.0 && share > 0.9, "dikiş boyalı şeride taşındı: ortanca %.2f mm, katmanların %%%.0f'i 1.5 mm içinde (önce %.1f mm)",
              median, share * 100, base_median);
        // Not: Orca aynı Print'i ikinci kez dışa aktarınca (değişiklik olmasa da) G-code birkaç satır farklı
        // çıkar (dışa aktarma iç durumu değiştirir); dikiş boyası yalnızca dışa aktarmayı geçersiz kıldığı için
        // artımlı sonuç da böyle olabilir. Kaydedilen G-code her zaman kesin dilimdir: kesin dilim, boyamanın
        // kayıtla taşındığı yeni oturumdaki dilimle birebir olmalı.
        snprintf(gcode2, sizeof gcode2, "%s/paint-seam-exact.gcode", argv[4]);
        mc_reset_slice_cache(e);
        CHECK(slice_ok(e, gcode2, NULL, 0), "kesin dilim");
        unsigned char *seam_blob = NULL;
        long seam_bytes = mc_paint_get(e, sc, MC_PAINT_SEAM, &seam_blob);
        mc_session *g = new_session(argv[1]);
        long gc = first_id(mc_scene_add(g, argv[2]));
        CHECK(mc_paint_set(g, gc, MC_PAINT_SEAM, seam_blob, seam_bytes) == MC_OK, "dikiş boyası yeni oturuma kayıtla taşındı");
        mc_free_buffer(seam_blob);
        char gcode3[1024];
        snprintf(gcode3, sizeof gcode3, "%s/paint-seam-fresh.gcode", argv[4]);
        CHECK(slice_ok(g, gcode3, NULL, 0), "yeni oturumda dilim");
        CHECK(same_commands(gcode2, gcode3, &lines, &diff), "kesin dilim yeni oturumdakiyle birebir (%ld komut, ilk fark %ld)", lines, diff);
        mc_session_destroy(g);
    }
    (void)from_y;

    // --- 5. 3MF gidiş-dönüşü (Orca/Bambu öznitelikleri) ---
    printf("3MF\n");
    mc_paint_brush blocker = brush(MC_PAINT_SUPPORT, MC_PAINT_BLOCKER, MC_BRUSH_CIRCLE, 4.0);
    stroke_at(e, sc, blocker, m, 10, 0, 0, from_x);
    unsigned char *sup = NULL, *seamb = NULL;
    long sup_n = mc_paint_get(e, sc, MC_PAINT_SUPPORT, &sup), seam_n = mc_paint_get(e, sc, MC_PAINT_SEAM, &seamb);
    snprintf(path, sizeof path, "%s/paint-project.3mf", argv[4]);
    CHECK(mc_project_save(e, path, "Kobra X", "0.20", "PLA", NULL, 0, 0) == MC_OK, "proje kaydedildi");
    CHECK(file_contains(path, "paint_supports=") > 0 && file_contains(path, "paint_seam=") > 0, "3MF'de Orca öznitelikleri: paint_supports, paint_seam");
    char metrics_a[160], metrics_b[160];
    mc_reset_slice_cache(e);
    snprintf(gcode, sizeof gcode, "%s/paint-project.gcode", argv[4]);
    slice_ok(e, gcode, metrics_a, sizeof metrics_a);
    mc_session *f = new_session(argv[1]);
    char *opened = mc_project_open(f, path);
    long reopened = -1;
    if (opened) sscanf(strstr(opened, "\"ids\":[") + 7, "%ld", &reopened);
    mc_free(opened);
    unsigned char *sup2 = NULL, *seam2 = NULL;
    long sup2_n = mc_paint_get(f, reopened, MC_PAINT_SUPPORT, &sup2), seam2_n = mc_paint_get(f, reopened, MC_PAINT_SEAM, &seam2);
    CHECK(sup2_n == sup_n && memcmp(sup, sup2, (size_t)sup_n) == 0, "destek boyası 3MF'den birebir (%ld bayt)", sup2_n);
    CHECK(seam2_n == seam_n && memcmp(seamb, seam2, (size_t)seam_n) == 0, "dikiş boyası 3MF'den birebir (%ld bayt)", seam2_n);
    snprintf(gcode2, sizeof gcode2, "%s/paint-project-reopened.gcode", argv[4]);
    slice_ok(f, gcode2, metrics_b, sizeof metrics_b);
    CHECK(same_commands(gcode, gcode2, &lines, &diff), "açılan projenin G-code'u aynı (%ld komut, ilk fark %ld)", lines, diff);
    mc_free_buffer(sup); mc_free_buffer(seamb); mc_free_buffer(sup2); mc_free_buffer(seam2);
    // Parça sayısı uymayan nesneye kayıt: reddedilir.
    long other = first_id(mc_scene_add(f, argv[3]));
    unsigned char *cube_blob = NULL;
    long cube_bytes = mc_paint_get(f, reopened, MC_PAINT_SUPPORT, &cube_blob);
    CHECK(mc_paint_set(f, other, MC_PAINT_SUPPORT, cube_blob, cube_bytes) == MC_INVALID_VALUE, "başka ağın kaydı reddedildi: %s", mc_last_error(f));
    mc_free_buffer(cube_blob);
    // Silinen nesne: önbellek bırakılır, kimlik hata verir.
    mc_scene_remove(f, reopened);
    CHECK(mc_paint_stroke(f, reopened, &b, &miss, 1) == -1, "silinen nesne: %s", mc_last_error(f));
    mc_session_destroy(f);
    mc_session_destroy(e);

    // --- 7. Üçgen listesiyle boyama ve yükseklik aralığı (asistanın boya kuralları) ---
    printf("üçgen listesi ve yükseklik aralığı\n");
    mc_session *h = new_session(argv[1]);
    long hc = first_id(mc_scene_add(h, argv[2]));
    float hm[16];
    mc_scene_get_transform(h, hc, NULL, hm);
    double z0 = 0;
    char *hinfo = mc_scene_info(h);
    if (hinfo && strstr(hinfo, "\"min\":[")) sscanf(strstr(hinfo, "\"min\":[") + 7, "%*f,%*f,%lf", &z0);
    mc_free(hinfo);
    // Fırça +X yüzünde bölünmüş renk boyası bırakır; üçgen listesiyle başka bir üçgen boyanınca fırça boyası korunur.
    mc_paint_brush cb = brush(MC_PAINT_COLOR, 3, MC_BRUSH_CIRCLE, 3.0);
    stroke_at(h, hc, cb, hm, 10, 0, 0, from_x);
    unsigned char *hs = NULL;
    long hn = mc_paint_get_states(h, hc, MC_PAINT_COLOR, &hs);
    int untouched = -1, mixed_before = 0;
    for (long i = 0; i < hn; i++) {
        if (hs[i] == 255) mixed_before++;
        if (hs[i] == 0 && untouched < 0) untouched = (int)i;
    }
    mc_free_buffer(hs);
    const int one[1] = { untouched };
    CHECK(untouched >= 0 && mixed_before > 0 && mc_paint_facets(h, hc, MC_PAINT_COLOR, one, 1, 2) == MC_OK,
          "üçgen listesiyle boyandı (%d karışık üçgen vardı)", mixed_before);
    hn = mc_paint_get_states(h, hc, MC_PAINT_COLOR, &hs);
    int mixed_after = 0;
    for (long i = 0; i < hn; i++) if (hs[i] == 255) mixed_after++;
    CHECK(hn > untouched && hs[untouched] == 2 && mixed_after == mixed_before, "listedeki üçgen 2, fırça ayrıntısı korundu (%d/%d)", mixed_after, mixed_before);
    mc_free_buffer(hs);
    const int bad[1] = { 99999 };
    CHECK(mc_paint_facets(h, hc, MC_PAINT_COLOR, bad, 1, 2) != MC_OK, "geçersiz üçgen numarası reddedilir: %s", mc_last_error(h));
    mc_session_destroy(h);

    // Yükseklik aralığı: küpün yan yüzlerinde tabandan 5–10 mm bant; üçgenler sınırda bölünür (düz kenar), bant dışına taşmaz.
    mc_session *r = new_session(argv[1]);
    long rc = first_id(mc_scene_add(r, argv[2]));
    float rm[16];
    mc_scene_get_transform(r, rc, NULL, rm);
    char *rinfo = mc_scene_info(r);
    if (rinfo && strstr(rinfo, "\"min\":[")) sscanf(strstr(rinfo, "\"min\":[") + 7, "%*f,%*f,%lf", &z0);
    mc_free(rinfo);
    long band = mc_paint_height_range(r, rc, MC_PAINT_COLOR, z0 + 5, z0 + 10, 2);
    mc_paint_triangle *bt = NULL;
    long bn = mc_paint_mesh(r, rc, MC_PAINT_COLOR, &bt);
    int within = 1, cut = 0;
    double area = 0;
    for (long i = 0; i < bn; i++) {
        if (bt[i].state != 2) continue;
        double w[3][3];
        for (int k = 0; k < 3; k++) {
            const double p[3] = { bt[i].v[k * 3], bt[i].v[k * 3 + 1], bt[i].v[k * 3 + 2] };
            to_world(rm, p, w[k]);
            if (w[k][2] < z0 + 5 - 0.05 || w[k][2] > z0 + 10 + 0.05) within = 0;
            if (fabs(w[k][2] - (z0 + 5)) < 0.05 || fabs(w[k][2] - (z0 + 10)) < 0.05) cut = 1;
        }
        const double ux = w[1][0] - w[0][0], uy = w[1][1] - w[0][1], uz = w[1][2] - w[0][2];
        const double vx = w[2][0] - w[0][0], vy = w[2][1] - w[0][1], vz = w[2][2] - w[0][2];
        const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
        area += sqrt(cx * cx + cy * cy + cz * cz) / 2;
    }
    mc_free_buffer(bt);
    CHECK(band > 0 && bn > 0, "yükseklik aralığı boyadı (%ld)", band);
    CHECK(within, "boyalı üçgenler 5–10 mm bandının içinde");
    CHECK(cut, "üçgenler bant sınırında bölündü (düz kenar)");
    CHECK(fabs(area - 400) < 8, "bant alanı yan yüzlerde 4 × 20 × 5 = 400 mm² (%.1f)", area);
    CHECK(mc_paint_height_range(r, rc, MC_PAINT_COLOR, z0 + 30, z0 + 40, 2) == 0, "nesneye değmeyen bant boyamaz");
    CHECK(mc_paint_height_range(r, rc, MC_PAINT_COLOR, z0 + 5, z0 + 10, 99) < 0, "geçersiz durum reddedilir");
    mc_session_destroy(r);

    printf(failures ? "\n%d kontrol başarısız\n" : "\ntüm kontroller geçti\n", failures);
    return failures ? 1 : 0;
}
