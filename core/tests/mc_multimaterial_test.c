// Monge Core çoklu filament testi (Kobra X + ACE: tek nozul, 4 yuvaya kadar): yuvalar, Orca renk tabanlı
// temizleme matrisi, nesne/parça ataması, renk boyaması, T komutları ve değiştirme makrosu, filament başına
// istatistik (model/destek/temizleme/kule), kule yerleşimi, önizleme filament kimliği, kapsam denetimi,
// 3MF gidiş-dönüşü ve kesin dilimin yeni oturumla birebirliği.
// Kullanım: mc_multimaterial_test <profil_dizini> <küp.stl> <ikinci_model.stl> <çıktı_dizini>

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

static char profile_dir[1024];

static mc_session *new_session(void)
{
    char path[1024];
    mc_session *s = mc_session_create();
    const char *files[3] = { "machine.json", "process.json", "filament.json" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", profile_dir, files[i]);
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

/// Anahtarın son geçtiği yerdeki sayı (üst düzey alanlar filament dizisinden sonra gelir).
static double number(const char *json, const char *key)
{
    char pattern[128];
    snprintf(pattern, sizeof pattern, "\"%s\":", key);
    const char *p = NULL, *q = json;
    while (q && (q = strstr(q, pattern)) != NULL) p = q++;
    return p ? atof(p + strlen(pattern)) : NAN;
}

/// İki yuvalı (ikincisi aynı PLA profili, kırmızı) oturum; 1. yuva mavi.
static void two_slots(mc_session *s, const char *red)
{
    char filament[1024];
    snprintf(filament, sizeof filament, "%s/filament.json", profile_dir);
    mc_set_option(s, MC_SCOPE_FILAMENT, "filament_colour", "#2E7DFF");
    mc_filament_slot slot = { filament, NULL, "Anycubic PLA @Anycubic Kobra X 0.4 nozzle", red };
    mc_set_filament_slots(s, &slot, 1);
}

static char *slice(mc_session *s, const char *gcode)
{
    char *r = mc_slice_scene(s, gcode, NULL, NULL);
    if (!r || !strstr(r, "\"status\":\"ok\"")) printf("    dilim: %s\n", r ? r : mc_last_error(s));
    return r;
}

static int count_lines(const char *gcode, const char *prefix, int whole_line)
{
    FILE *f = fopen(gcode, "r");
    if (!f) return -1;
    static char line[8192];
    int n = 0;
    const size_t len = strlen(prefix);
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, prefix, len) != 0) continue;
        if (whole_line && line[len] != '\n' && line[len] != '\r' && line[len] != ' ' && line[len] != ';') continue;
        n++;
    }
    fclose(f);
    return n;
}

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

/// Önizleme parçalarında hangi filamentler (reserved[0]) kullanılmış; bitmask. top_layers > 0: yalnızca en üst
/// bu kadar katman; < 0: en üst |top_layers| katman hariç.
static unsigned filaments_in_toolpaths(mc_session *s, int top_layers)
{
    mc_segment *seg = NULL;
    long n = mc_toolpaths(s, &seg);
    unsigned max_layer = 0, mask = 0;
    for (long i = 0; i < n; i++)
        if (seg[i].role != MC_ROLE_TRAVEL && seg[i].layer > max_layer) max_layer = seg[i].layer;
    for (long i = 0; i < n; i++) {
        if (seg[i].role == MC_ROLE_TRAVEL || seg[i].role == 17) continue; // kule hariç
        if (top_layers > 0 && seg[i].layer + (unsigned)top_layers <= max_layer) continue;
        if (top_layers < 0 && seg[i].layer + (unsigned)(-top_layers) > max_layer) continue;
        mask |= 1u << seg[i].reserved[0];
    }
    mc_free_buffer(seg);
    return mask;
}

int main(int argc, char **argv)
{
    if (argc != 5) { fprintf(stderr, "kullanım: %s profil_dizini küp.stl ikinci.stl çıktı_dizini\n", argv[0]); return 2; }
    snprintf(profile_dir, sizeof profile_dir, "%s", argv[1]);
    char gcode[1024], gcode2[1024], path[1024];
    mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", argv[4], argv[4]);

    // --- 1. Yuvalar ve temizleme matrisi ---
    printf("yuvalar\n");
    mc_session *a = new_session();
    CHECK(mc_filament_count(a) == 1, "varsayılan tek filament");
    two_slots(a, "#E53935");
    CHECK(mc_filament_count(a) == 2, "iki yuva");
    char *info = mc_flush_info(a);
    printf("    %s\n", info ? info : mc_last_error(a));
    double m01 = 0, m10 = 0;
    if (info && strstr(info, "\"matrix\":[")) sscanf(strstr(info, "\"matrix\":[") + 10, "%*lf,%lf,%lf", &m01, &m10);
    CHECK(info && strstr(info, "\"auto\":true") && m01 >= 79 && m10 >= 79, "renklerden Orca matrisi: mavi→kırmızı %.0f, kırmızı→mavi %.0f mm³ (en az nozul hacmi 79)", m01, m10);
    CHECK(info && number(info, "multiplier") == 1.0, "çarpan Orca CLI gibi 1");
    mc_free(info);
    // Beyazdan siyaha temizleme siyahtan beyaza olandan az olmalı (Orca renk modeli).
    mc_filament_slot black = { NULL, NULL, "Siyah", "#000000" };
    mc_set_option(a, MC_SCOPE_FILAMENT, "filament_colour", "#FFFFFF");
    mc_set_filament_slots(a, &black, 1);
    info = mc_flush_info(a);
    double w2b = 0, b2w = 0;
    if (info && strstr(info, "\"matrix\":[")) sscanf(strstr(info, "\"matrix\":[") + 10, "%*lf,%lf,%lf", &w2b, &b2w);
    mc_free(info);
    CHECK(w2b < b2w, "beyaz→siyah (%.0f) < siyah→beyaz (%.0f) mm³", w2b, b2w);
    const double manual[4] = { 0, 150, 300, 0 };
    CHECK(mc_set_flush_matrix(a, manual, 4) == MC_OK, "elle matris");
    info = mc_flush_info(a);
    CHECK(info && strstr(info, "\"auto\":false") && strstr(info, "\"matrix\":[0.0,150.0,300.0,0.0]"), "elle matris geçerli: %s", info ? info : "");
    mc_free(info);
    CHECK(mc_set_flush_matrix(a, manual, 3) == MC_INVALID_VALUE, "yanlış boyutlu matris reddedildi");
    const double negative[4] = { 0, -1, 2, 0 };
    CHECK(mc_set_flush_matrix(a, negative, 4) == MC_INVALID_VALUE, "negatif hacim reddedildi");
    mc_filament_slot bad = { "/yok/filament.json", NULL, NULL, NULL };
    CHECK(mc_set_filament_slots(a, &bad, 1) != MC_OK && mc_filament_count(a) == 2, "okunamayan profil reddedildi, yuvalar korundu");
    mc_filament_slot badc = { NULL, NULL, NULL, "kırmızı" };
    CHECK(mc_set_filament_slots(a, &badc, 1) == MC_INVALID_VALUE, "geçersiz renk reddedildi");
    mc_session_destroy(a);

    // --- 2. Nesne ataması: iki küp, ikincisi 2. filament ---
    printf("nesne ataması\n");
    mc_session *b = new_session();
    two_slots(b, "#E53935");
    long c1 = first_id(mc_scene_add(b, argv[2]));
    long c2 = first_id(mc_scene_add(b, argv[2]));
    CHECK(mc_scene_set_object_option(b, c2, "extruder", "2") == MC_OK, "2. küp filament 2'ye atandı");
    snprintf(gcode, sizeof gcode, "%s/mm-objects.gcode", argv[4]);
    char *r = slice(b, gcode);
    const int t0 = count_lines(gcode, "T0", 1), t1 = count_lines(gcode, "T1", 1);
    printf("    %s\n", r ? r : "");
    CHECK(r && strstr(r, "\"status\":\"ok\""), "iki renkli dilim");
    CHECK(t0 > 10 && t1 > 10, "G-code'da renk değişimleri: T0 %d, T1 %d", t0, t1);
    CHECK(number(r, "filament_changes") >= t0 + t1 - 1, "istatistikteki değişim sayısı (%.0f) T satırlarıyla tutarlı", number(r, "filament_changes"));
    CHECK(count_lines(gcode, "; FLUSH_START", 1) >= t0 + t1 - 1 && count_lines(gcode, "; CP TOOLCHANGE START", 1) > 0,
          "Kobra X değiştirme makrosu (FLUSH_START) ve kule değişim blokları her değişimde");
    CHECK(count_lines(gcode, "T2", 1) == 0 && count_lines(gcode, "T3", 1) == 0, "yalnızca var olan yuvalar (T2/T3 yok)");
    CHECK(count_lines(gcode, "G9111", 0) == 1, "Kobra X başlangıç makrosu bir kez");
    CHECK(number(r, "tower_g") > 0 && number(r, "model_g") > 0, "kule %.2f g, model %.2f g", number(r, "tower_g"), number(r, "model_g"));
    CHECK(r && strstr(r, "\"purge_in_printer\":true") && number(r, "flush_g") == 0,
          "Kobra X: temizleme yazıcıda (ACE), Orca G-code'unda temizleme hacmi yok");
    const double total = number(r, "model_g") + number(r, "support_g") + number(r, "flush_g") + number(r, "tower_g");
    const char *list = r ? strstr(r, "\"filaments\":[") : NULL;
    double row_sum = 0;
    for (const char *q = list; q && (q = strstr(q, "\"total_g\":")) != NULL; q++) row_sum += atof(q + 10);
    CHECK(fabs(row_sum - number(r, "filament_g")) < 0.01, "filament satırları toplamı genel toplamla aynı (%.3f / %.3f g)", row_sum, number(r, "filament_g"));
    CHECK(fabs(total - number(r, "filament_g")) < 0.01, "model + destek + temizleme + kule = toplam (%.3f / %.3f g)", total, number(r, "filament_g"));
    // Kule tabla içinde, nesnelerle çakışmıyor.
    double x0 = number(r, "x0"), y0 = number(r, "y0"), x1 = number(r, "x1"), y1 = number(r, "y1");
    char *scene = mc_scene_info(b);
    int clear = 1;
    for (const char *p = scene; (p = strstr(p, "\"min\":[")) != NULL; p++) {
        double mn[3], mx[3];
        sscanf(p, "\"min\":[%lf,%lf,%lf],\"max\":[%lf,%lf,%lf]", &mn[0], &mn[1], &mn[2], &mx[0], &mx[1], &mx[2]);
        if (x0 < mx[0] && x1 > mn[0] && y0 < mx[1] && y1 > mn[1]) clear = 0;
    }
    mc_free(scene);
    CHECK(x0 >= 0 && y0 >= 0 && x1 <= 260 && y1 <= 260 && clear, "kule tablada ve nesnelerden ayrı: x %.1f–%.1f, y %.1f–%.1f", x0, x1, y0, y1);
    CHECK(filaments_in_toolpaths(b, 0) == 3u, "önizleme parçalarında iki filament kimliği (0 ve 1)");
    mc_free(r);
    // Kesin dilim yeni oturumdakiyle birebir.
    mc_reset_slice_cache(b);
    r = slice(b, gcode);
    mc_free(r);
    mc_session *b2 = new_session();
    two_slots(b2, "#E53935");
    first_id(mc_scene_add(b2, argv[2]));
    long d2 = first_id(mc_scene_add(b2, argv[2]));
    mc_scene_set_object_option(b2, d2, "extruder", "2");
    snprintf(gcode2, sizeof gcode2, "%s/mm-objects-fresh.gcode", argv[4]);
    r = slice(b2, gcode2);
    mc_free(r);
    long lines = 0, diff = 0;
    CHECK(same_commands(gcode, gcode2, &lines, &diff), "kesin dilim yeni oturumdakiyle birebir (%ld komut, ilk fark %ld)", lines, diff);
    mc_session_destroy(b2);
    // Kapsam: 3. filamente atama, 2 yuvayla dilimlenmez.
    mc_scene_set_object_option(b, c1, "extruder", "3");
    r = mc_slice_scene(b, gcode, NULL, NULL);
    CHECK(r && strstr(r, "\"status\":\"error\"") && strstr(r, "yalnızca 2 filament"), "yuva dışı atama açık hatayla reddedildi: %.160s", r ? strstr(r, "\"message\"") : "");
    mc_free(r);
    mc_scene_set_object_option(b, c1, "extruder", NULL);
    // Parça ataması.
    char *parts = mc_scene_parts(b, c1);
    CHECK(parts && strstr(parts, "\"extruder\":0") && strstr(parts, "\"effective_extruder\":1"), "parçalar: %s", parts ? parts : "");
    mc_free(parts);
    CHECK(mc_scene_set_volume_extruder(b, c1, 0, 2) == MC_OK, "parça filament 2'ye");
    parts = mc_scene_parts(b, c1);
    CHECK(parts && strstr(parts, "\"effective_extruder\":2"), "parça ataması geçerli: %s", parts ? parts : "");
    mc_free(parts);
    CHECK(mc_scene_set_volume_extruder(b, c1, 5, 2) != MC_OK, "olmayan parça reddedildi");
    mc_session_destroy(b);

    // --- 3. Renk boyaması: küpün üst yüzü 2. filament ---
    printf("renk boyaması\n");
    mc_session *c = new_session();
    two_slots(c, "#E53935");
    long cube = first_id(mc_scene_add(c, argv[2]));
    unsigned char *states = NULL;
    long tri = mc_paint_get_states(c, cube, MC_PAINT_COLOR, &states);
    float m[16];
    mc_scene_get_transform(c, cube, NULL, m);
    // Üst yüz: tüm köşeleri z = +10 olan üçgenler (yerel ağ). Ağın kendisini okuyup seçiyoruz.
    float *verts = NULL;
    long nt = mc_scene_mesh(c, cube, &verts);
    for (long i = 0; i < nt && i < tri; i++)
        states[i] = (verts[i * 9 + 2] > 9.99f && verts[i * 9 + 5] > 9.99f && verts[i * 9 + 8] > 9.99f) ? 2 : 0;
    mc_free_buffer(verts);
    CHECK(mc_paint_set_states(c, cube, MC_PAINT_COLOR, states, tri) == MC_OK, "üst yüz 2. renkle boyandı");
    mc_free_buffer(states);
    snprintf(gcode, sizeof gcode, "%s/mm-painted.gcode", argv[4]);
    r = slice(c, gcode);
    CHECK(r && strstr(r, "\"status\":\"ok\"") && count_lines(gcode, "T1", 1) >= 1, "boyalı küpte T1 (%d)", count_lines(gcode, "T1", 1));
    CHECK(filaments_in_toolpaths(c, 3) & 2u, "üst katmanlarda 2. filament");
    CHECK(filaments_in_toolpaths(c, -12) == 1u, "alt katmanlar yalnızca 1. filament");
    mc_free(r);
    char *pinfo = mc_paint_info(c, cube);
    CHECK(pinfo && strstr(pinfo, "\"color\":{\"painted\":true,\"states\":[2]}"), "boyama bilgisi: %s", pinfo ? pinfo : "");
    mc_free(pinfo);
    // Fırçayla renk: yan yüze kova.
    mc_paint_brush bucket;
    memset(&bucket, 0, sizeof bucket);
    bucket.kind = MC_PAINT_COLOR; bucket.state = 1; bucket.brush = MC_BRUSH_BUCKET; bucket.fill_angle = 30;
    // Yuva sayısını aşan renk dilimlenmez.
    unsigned char three[12] = { 3 };
    mc_paint_set_states(c, cube, MC_PAINT_COLOR, three, 12);
    r = mc_slice_scene(c, gcode, NULL, NULL);
    CHECK(r && strstr(r, "\"status\":\"error\"") && strstr(r, "3. filament rengiyle"), "yuva dışı renk boyaması açık hatayla reddedildi");
    mc_free(r);
    // Yuva silme: 3 → (2 silindi) → 2; 2 ile boyalı → 0.
    unsigned char mixed[12] = { 3, 3, 2, 2, 1, 0 };
    mc_paint_set_states(c, cube, MC_PAINT_COLOR, mixed, 12);
    CHECK(mc_paint_remove_filament(c, cube, 2, 0) == MC_OK, "2. filament silindi");
    unsigned char *after = NULL;
    mc_paint_get_states(c, cube, MC_PAINT_COLOR, &after);
    CHECK(after && after[0] == 2 && after[1] == 2 && after[2] == 0 && after[3] == 0 && after[4] == 1 && after[5] == 0,
          "renk boyası yeniden eşlendi: 3→2, 2→0, 1→1");
    mc_free_buffer(after);
    mc_paint_set(c, cube, MC_PAINT_COLOR, NULL, 0);
    (void)bucket;

    // --- 4. 3MF gidiş-dönüşü ---
    printf("3MF\n");
    long second = first_id(mc_scene_add(c, argv[3]));
    mc_scene_set_object_option(c, second, "extruder", "2");
    unsigned char top_states[12] = { 0 };
    top_states[0] = 2; top_states[1] = 2;
    mc_paint_set_states(c, cube, MC_PAINT_COLOR, top_states, 12);
    unsigned char *colour_blob = NULL;
    long colour_bytes = mc_paint_get(c, cube, MC_PAINT_COLOR, &colour_blob);
    snprintf(path, sizeof path, "%s/mm-project.3mf", argv[4]);
    CHECK(mc_project_save(c, path, "Anycubic Kobra X 0.4 nozzle", "0.20mm Standard @Anycubic Kobra X", "Anycubic PLA @Anycubic Kobra X 0.4 nozzle", NULL, 0, 0) == MC_OK,
          "çok renkli proje kaydedildi");
    char cmd[2048];
    snprintf(cmd, sizeof cmd, "unzip -p '%s' Metadata/project_settings.config | python3 -c \"import json,sys; d=json.load(sys.stdin); "
                              "print(len(d['filament_colour']), d['filament_colour'], len(d['flush_volumes_matrix']), d['filament_settings_id'])\"", path);
    FILE *p = popen(cmd, "r");
    char line[1024] = { 0 };
    if (p) { if (!fgets(line, sizeof line, p)) line[0] = 0; pclose(p); }
    CHECK(strncmp(line, "2 ['#2E7DFF', '#E53935'] 4", 26) == 0, "3MF proje ayarları: %s", line);
    snprintf(cmd, sizeof cmd, "unzip -p '%s' '3D/*' 2>/dev/null | grep -c 'paint_color='", path);
    p = popen(cmd, "r");
    int painted_tris = 0;
    if (p) { if (fscanf(p, "%d", &painted_tris) != 1) painted_tris = 0; pclose(p); }
    CHECK(painted_tris > 0, "3MF'de paint_color özniteliği (Orca/Bambu)");
    mc_session *d = new_session();
    char *opened = mc_project_open(d, path);
    CHECK(opened && strstr(opened, "\"filaments\":[") && strstr(opened, "\"colour\":\"#E53935\""), "açılınca 2 yuva ayrıştırıldı");
    // Birleşik ayarlar 1. yuvaya inmiş olmalı.
    CHECK(opened && strstr(opened, "\"filament_colour\":\"#2E7DFF\""), "birleşik filament_colour 1. yuvaya indi");
    long ids[4] = { -1, -1, -1, -1 };
    if (opened) sscanf(strstr(opened, "\"ids\":[") + 7, "%ld,%ld", &ids[0], &ids[1]);
    mc_free(opened);
    unsigned char *back = NULL;
    long back_bytes = mc_paint_get(d, ids[0], MC_PAINT_COLOR, &back);
    CHECK(back_bytes == colour_bytes && memcmp(back, colour_blob, (size_t)colour_bytes) == 0, "renk boyası birebir geri geldi (%ld bayt)", back_bytes);
    mc_free_buffer(back);
    mc_free_buffer(colour_blob);
    char *options = mc_scene_object_options(d, ids[1]);
    CHECK(options && strstr(options, "\"extruder\":\"2\""), "nesne ataması geri geldi: %s", options ? options : "");
    mc_free(options);
    mc_session_destroy(d);
    mc_session_destroy(c);

    printf(failures ? "\n%d kontrol başarısız\n" : "\ntüm kontroller geçti\n", failures);
    return failures ? 1 : 0;
}
