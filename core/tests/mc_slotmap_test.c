// Yuva eşlemesi (ACE) ve Anycubic `paint_info` başlığı testi: proje filamentleri yazıcının fiziksel yuvalarına
// eşlenince G-code'daki T numaraları, filament vektörleri, nesne ataması ve fırçayla (bölünmüş üçgenlerle) yapılmış
// renk boyası yuvalara geçer; hareketler eşlemesiz dilimle aynıdır; sahne ve boya verisi değişmez; geçersiz eşleme
// reddedilir; Anycubic dışı yazıcıda başlık yazılmaz.
// Kullanım: mc_slotmap_test <kobra_x_profil_dizini> <başka_yazıcı_profil_dizini> <küp.stl> <çıktı_dizini>

#include "monge_core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, ...)                                                                                  \
    do {                                                                                                  \
        if (cond) printf("  ok    " __VA_ARGS__); else { printf("  HATA  " __VA_ARGS__); failures++; }     \
        printf("\n");                                                                                     \
    } while (0)

static mc_session *new_session(const char *dir)
{
    char path[1024];
    mc_session *s = mc_session_create();
    const char *files[3] = { "machine.json", "process.json", "filament.json" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, files[i]);
        mc_load_profile(s, (mc_scope)i, path);
    }
    return s;
}

static long first_id(char *json)
{
    long id = -1;
    if (json && strstr(json, "[")) sscanf(strstr(json, "[") + 1, "%ld", &id);
    mc_free(json);
    return id;
}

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

// Satır başındaki "T<n>" komutlarının sayısı, n'e göre (0..15).
static void tool_counts(const char *gcode, int counts[16])
{
    memset(counts, 0, sizeof(int) * 16);
    for (const char *p = gcode; p && *p;) {
        if (p[0] == 'T' && p[1] >= '0' && p[1] <= '9') {
            int n = atoi(p + 1);
            if (n >= 0 && n < 16) counts[n]++;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
}

// Yorumsuz komut satırları; T numaraları `map` ile çevrilir (map NULL: olduğu gibi). Sonuç tek metin.
static char *commands(const char *gcode, const int *map, int n)
{
    size_t cap = strlen(gcode) + 1, len = 0;
    char *out = malloc(cap);
    for (const char *p = gcode; p && *p;) {
        const char *end = strchr(p, '\n');
        size_t line = end ? (size_t)(end - p) : strlen(p);
        size_t code = 0;
        while (code < line && p[code] != ';') code++;
        while (code > 0 && (p[code - 1] == ' ' || p[code - 1] == '\t' || p[code - 1] == '\r')) code--;
        if (code > 0) {
            if (map && p[0] == 'T' && code > 1 && p[1] >= '0' && p[1] <= '9') {
                int t = atoi(p + 1);
                len += (size_t)snprintf(out + len, cap - len, "T%d\n", t < n ? map[t] - 1 : t);
            } else {
                memcpy(out + len, p, code);
                len += code;
                out[len++] = '\n';
            }
        }
        p = end ? end + 1 : NULL;
    }
    out[len] = '\0';
    return out;
}

// Göreli ekstrüzyonda (M83) pozitif E toplamı (mm).
static double extrusion(const char *gcode)
{
    double total = 0;
    for (const char *p = gcode; p && *p;) {
        if (p[0] == 'G' && (p[1] == '1' || p[1] == '0') && p[2] == ' ') {
            const char *end = strchr(p, '\n'), *e = strstr(p, " E");
            const char *comment = strchr(p, ';');
            if (e && (!end || e < end) && (!comment || e < comment)) {
                double v = atof(e + 2);
                if (v > 0) total += v;
            }
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return total;
}

// Önizlemedeki filament başına parça sayısı (kule hariç).
static void segment_counts(mc_session *s, long counts[16])
{
    memset(counts, 0, sizeof(long) * 16);
    mc_segment *seg = NULL;
    long n = mc_toolpaths(s, &seg);
    for (long i = 0; i < n; i++)
        if (seg[i].role != MC_ROLE_TRAVEL && seg[i].role != 17 && seg[i].reserved[0] < 16) counts[seg[i].reserved[0]]++;
    mc_free_buffer(seg);
}

static char *slice(mc_session *s, const char *dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.gcode", dir, name);
    mc_reset_slice_cache(s);
    char *r = mc_slice_scene(s, path, NULL, NULL);
    int ok = r && strstr(r, "\"status\":\"ok\"");
    if (!ok) printf("        dilim: %s\n", r ? r : mc_last_error(s));
    mc_free(r);
    return ok ? read_file(path) : NULL;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "kullanım: %s kobra_x_dizini başka_yazıcı_dizini küp.stl çıktı_dizini\n", argv[0]);
        return 2;
    }
    const char *kobra = argv[1], *other = argv[2], *cube = argv[3], *out = argv[4];
    char path[1024];
    CHECK(mc_init("/Volumes/MongeDev/sources/OrcaSlicer/resources", out, out) == MC_OK, "mc_init");

    // İki küp, iki filament (1 mavi, 2 kırmızı): A atamasız (1) ve üstünde fırçayla 2. renk; B filament 2.
    mc_session *s = new_session(kobra);
    snprintf(path, sizeof path, "%s/filament.json", kobra);
    mc_set_option(s, MC_SCOPE_FILAMENT, "filament_colour", "#2E7DFF");
    mc_filament_slot red = { path, NULL, "Anycubic PLA @Anycubic Kobra X 0.4 nozzle", "#E53935" };
    CHECK(mc_set_filament_slots(s, &red, 1) == MC_OK && mc_filament_count(s) == 2, "iki filament");
    long a = first_id(mc_scene_add(s, cube));
    long b = first_id(mc_scene_add(s, cube));
    CHECK(a > 0 && b > 0 && mc_scene_set_object_option(s, b, "extruder", "2") == MC_OK, "B filament 2'ye atandı");
    float m[16];
    mc_scene_get_transform(s, a, NULL, m);
    mc_paint_brush brush;
    memset(&brush, 0, sizeof brush);
    brush.kind = MC_PAINT_COLOR;
    brush.state = 2;
    brush.brush = MC_BRUSH_CIRCLE;
    brush.radius = 4;
    brush.camera[0] = m[12]; brush.camera[1] = m[13]; brush.camera[2] = 200;
    mc_ray ray = { m[12] + 2, m[13] + 3, 200, 0, 0, -1 };
    CHECK(mc_paint_stroke(s, a, &brush, &ray, 1) > 0, "A'nın üstüne fırçayla 2. renk (bölünmüş üçgenler)");
    unsigned char *paint_before = NULL;
    long paint_bytes = mc_paint_get(s, a, MC_PAINT_COLOR, &paint_before);

    // 1) Eşlemesiz: T0/T1, paint_info 0 ve 1 (mavi, kırmızı).
    char *plain = slice(s, out, "slot-plain");
    int tc[16];
    tool_counts(plain, tc);
    CHECK(plain && tc[0] > 0 && tc[1] > 0, "eşlemesiz: T0 %d, T1 %d", tc[0], tc[1]);
    CHECK(plain && strstr(plain, "; paint_info = [{\"material_type\":\"PLA\",\"paint_color\":[46,125,255],\"paint_index\":0},"
                                 "{\"material_type\":\"PLA\",\"paint_color\":[229,57,53],\"paint_index\":1}]\n; HEADER_BLOCK_END"),
          "paint_info başlık bloğunda (Anycubic Slicer Next biçimi)");
    long seg_plain[16];
    segment_counts(s, seg_plain);

    // 2) Kimlik eşlemesi: aynı G-code.
    int ident[2] = { 1, 2 };
    CHECK(mc_set_filament_slot_map(s, ident, 2) == MC_OK, "kimlik eşlemesi");
    char *same = slice(s, out, "slot-identity");
    char *c_plain = plain ? commands(plain, NULL, 0) : NULL, *c_same = same ? commands(same, NULL, 0) : NULL;
    CHECK(c_plain && c_same && strcmp(c_plain, c_same) == 0, "kimlik eşlemesinde komutlar aynı");
    free(c_same);
    free(same);

    // 3) Filament 1 → yuva 3, filament 2 → yuva 1.
    int map[2] = { 3, 1 };
    CHECK(mc_set_filament_slot_map(s, map, 2) == MC_OK, "eşleme [3, 1]");
    char *mapped = slice(s, out, "slot-mapped");
    tool_counts(mapped, tc);
    CHECK(mapped && tc[2] > 0 && tc[0] > 0 && tc[1] == 0, "eşlemede T2 %d, T0 %d, T1 %d (boş yuva kullanılmadı)", tc[2], tc[0], tc[1]);
    CHECK(mapped && strstr(mapped, "; paint_info = [{\"material_type\":\"PLA\",\"paint_color\":[229,57,53],\"paint_index\":0},"
                                   "{\"material_type\":\"PLA\",\"paint_color\":[46,125,255],\"paint_index\":2}]"),
          "paint_info yuvaları gösteriyor (kırmızı 0, mavi 2)");
    CHECK(mapped && strstr(mapped, "; filament_colour = #E53935;#808080;#2E7DFF"), "filament renkleri yuva sırasında, boş yuva gri");
    // Orca katman içinde filamentleri numara sırasıyla basar; numaralar değişince renklerin katmandaki sırası değişir
    // (kullanıcı filamentleri o sırayla atamış gibi). Basılan miktar aynı kalmalı.
    double e_plain = plain ? extrusion(plain) : 0, e_mapped = mapped ? extrusion(mapped) : -1;
    CHECK(e_plain > 0 && fabs(e_plain - e_mapped) < 0.5, "toplam ekstrüzyon aynı (%.2f / %.2f mm)", e_mapped, e_plain);
    long seg_mapped[16];
    segment_counts(s, seg_mapped);
    CHECK(seg_mapped[2] == seg_plain[0] && seg_mapped[0] == seg_plain[1] && seg_mapped[1] == 0 && seg_plain[1] > 0,
          "önizleme: fırça boyası ve atamalar yuvalara geçti (%ld/%ld, %ld/%ld)", seg_mapped[2], seg_plain[0], seg_mapped[0], seg_plain[1]);
    free(c_plain);

    // 4) Sahne ve boya verisi değişmedi.
    unsigned char *paint_after = NULL;
    long after_bytes = mc_paint_get(s, a, MC_PAINT_COLOR, &paint_after);
    CHECK(paint_bytes > 0 && paint_bytes == after_bytes && memcmp(paint_before, paint_after, (size_t)paint_bytes) == 0,
          "sahnedeki boya verisi aynı (%ld bayt)", paint_bytes);
    mc_free_buffer(paint_before);
    mc_free_buffer(paint_after);
    char *parts = mc_scene_parts(s, b);
    CHECK(parts && strstr(parts, "\"effective_extruder\":2"), "B'nin ataması projede hâlâ 2");
    mc_free(parts);

    // 5) Destek filamenti de eşlenir; geçersiz eşlemeler.
    CHECK(mc_set_option(s, MC_SCOPE_PRINT, "support_filament", "2") == MC_OK, "destek filamenti 2");
    char *sup = slice(s, out, "slot-support");
    CHECK(sup && strstr(sup, "; support_filament = 1\n"), "destek filamenti yuva 1'e eşlendi");
    free(sup);
    mc_set_option(s, MC_SCOPE_PRINT, "support_filament", NULL);
    int dup[2] = { 2, 2 }, zero[2] = { 0, 1 }, big[2] = { 1, 17 };
    CHECK(mc_set_filament_slot_map(s, dup, 2) == MC_INVALID_VALUE, "aynı yuva iki kez reddedildi");
    CHECK(mc_set_filament_slot_map(s, zero, 2) == MC_INVALID_VALUE, "yuva 0 reddedildi");
    CHECK(mc_set_filament_slot_map(s, big, 2) == MC_INVALID_VALUE, "yuva 17 reddedildi");
    int three[3] = { 1, 2, 3 };
    CHECK(mc_set_filament_slot_map(s, three, 3) == MC_OK, "3 öğeli eşleme kabul (dilimde denetlenir)");
    snprintf(path, sizeof path, "%s/slot-bad.gcode", out);
    char *bad = mc_slice_scene(s, path, NULL, NULL);
    CHECK(bad && strstr(bad, "\"status\":\"error\"") && strstr(bad, "Yuva eşlemesi"), "filament sayısıyla uyuşmayan eşleme dilimde hata");
    mc_free(bad);
    CHECK(mc_set_filament_slot_map(s, NULL, 0) == MC_OK, "eşleme kaldırıldı");
    char *back = slice(s, out, "slot-cleared");
    tool_counts(back, tc);
    CHECK(back && tc[0] > 0 && tc[1] > 0 && tc[2] == 0, "eşleme kalkınca yine T0/T1");
    free(back);
    free(mapped);
    free(plain);
    mc_session_destroy(s);

    // 6) Tek renk Kobra X: paint_info tek öğe; Anycubic dışı yazıcıda başlık yok.
    mc_session *one = new_session(kobra);
    first_id(mc_scene_add(one, cube));
    char *single = slice(one, out, "slot-single");
    CHECK(single && strstr(single, "; paint_info = [{\"material_type\":\"PLA\",\"paint_color\":["), "tek renk: paint_info var");
    CHECK(single && strstr(single, "\"paint_index\":0}]\n"), "tek renk: tek öğe, sıra 0");
    free(single);
    mc_session_destroy(one);
    mc_session *prusa = new_session(other);
    first_id(mc_scene_add(prusa, cube));
    char *pg = slice(prusa, out, "slot-other");
    CHECK(pg && !strstr(pg, "paint_info"), "Anycubic dışı yazıcıda paint_info yok");
    free(pg);
    mc_session_destroy(prusa);

    printf("%s (%d hata)\n", failures ? "BAŞARISIZ" : "GEÇTİ", failures);
    return failures ? 1 : 0;
}
