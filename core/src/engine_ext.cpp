// monge-engine protokolünün ek yöntemleri: yüzey boyama ve çoklu filament. Yalnızca C arayüzünü kullanır
// (engine_main.cpp gibi); büyük ikili veriler istekte verilen dosyaya yazılır / dosyadan okunur.

#include "engine_ext.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

using json = nlohmann::json;

namespace monge {
namespace {

std::string last_error(mc_session *s) { return mc_last_error(s); }

json check(mc_session *s, mc_status status)
{
    switch (status) {
    case MC_OK: return true;
    case MC_UNKNOWN_KEY: throw ProtocolError("unknown_key", last_error(s));
    case MC_INVALID_VALUE: throw ProtocolError("invalid_value", last_error(s));
    default: throw ProtocolError("error", last_error(s));
    }
}

json take(mc_session *s, char *raw)
{
    if (!raw) throw ProtocolError("error", last_error(s));
    json value = json::parse(raw, nullptr, false);
    mc_free(raw);
    if (value.is_discarded()) throw ProtocolError("error", "Motor geçersiz JSON üretti");
    return value;
}

std::string str(const json &params, const char *key)
{
    if (!params.contains(key) || !params[key].is_string()) throw ProtocolError("bad_request", std::string("Eksik alan: ") + key);
    return params[key].get<std::string>();
}

long id_of(const json &params)
{
    if (!params.contains("id") || !params["id"].is_number_integer()) throw ProtocolError("bad_request", "Eksik alan: id");
    return params["id"].get<long>();
}

int kind_of(const json &params)
{
    const std::string k = params.value("kind", "");
    if (k == "support") return MC_PAINT_SUPPORT;
    if (k == "seam") return MC_PAINT_SEAM;
    if (k == "color") return MC_PAINT_COLOR;
    throw ProtocolError("bad_request", "Bilinmeyen boyama türü: " + k);
}

int brush_of(const std::string &b)
{
    if (b == "circle") return MC_BRUSH_CIRCLE;
    if (b == "sphere") return MC_BRUSH_SPHERE;
    if (b == "smart_fill") return MC_BRUSH_SMART_FILL;
    if (b == "bucket") return MC_BRUSH_BUCKET;
    if (b == "triangle") return MC_BRUSH_TRIANGLE;
    throw ProtocolError("bad_request", "Bilinmeyen fırça: " + b);
}

void write_file(const std::string &path, const void *data, size_t bytes)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) throw ProtocolError("error", "Dosya yazılamadı: " + path);
    const size_t written = bytes ? fwrite(data, 1, bytes, f) : 0;
    fclose(f);
    if (written != bytes) throw ProtocolError("error", "Dosya eksik yazıldı: " + path);
}

std::vector<unsigned char> read_file(const std::string &path)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) throw ProtocolError("error", "Dosya okunamadı: " + path);
    std::vector<unsigned char> out;
    unsigned char buffer[65536];
    size_t got;
    while ((got = fread(buffer, 1, sizeof buffer, f)) > 0) out.insert(out.end(), buffer, buffer + got);
    fclose(f);
    return out;
}

/// Boyalı üçgenleri dosyaya yazar; üçgen sayısı.
long write_paint_mesh(mc_session *s, long id, int kind, const std::string &out)
{
    mc_paint_triangle *triangles = nullptr;
    const long count = mc_paint_mesh(s, id, kind, &triangles);
    if (count < 0) throw ProtocolError("error", last_error(s));
    write_file(out, triangles, size_t(count) * sizeof(mc_paint_triangle));
    if (triangles) mc_free_buffer(triangles);
    return count;
}

} // namespace

std::optional<json> handle_extension(mc_session *s, const std::string &method, const json &params)
{
    // --- Yüzey boyama ---
    if (method == "paint_stroke") {
        mc_paint_brush b{};
        b.kind = kind_of(params);
        b.state = params.value("state", 0);
        b.brush = brush_of(params.value("brush", "circle"));
        b.radius = params.value("radius", 2.0);
        b.fill_angle = params.value("fill_angle", 30.0);
        b.overhang_angle = params.value("overhang_angle", 0.0);
        b.continue_stroke = params.value("continue", false) ? 1 : 0;
        if (params.contains("camera")) {
            const json &c = params["camera"];
            for (int k = 0; k < 3; ++k) b.camera[k] = c.at(k).get<double>();
        }
        std::vector<mc_ray> rays;
        if (params.contains("rays") && params["rays"].is_array())
            for (const json &r : params["rays"]) {
                if (!r.is_array() || r.size() != 6) throw ProtocolError("bad_request", "Işın 6 sayı olmalı: [ox, oy, oz, dx, dy, dz]");
                rays.push_back({r[0].get<double>(), r[1].get<double>(), r[2].get<double>(), r[3].get<double>(), r[4].get<double>(), r[5].get<double>()});
            }
        const long id = id_of(params);
        const int hits = mc_paint_stroke(s, id, &b, rays.data(), int(rays.size()));
        if (hits < 0) throw ProtocolError("error", last_error(s));
        json result = {{"hits", hits}};
        // İsteğe bağlı: boyalı üçgenler aynı yanıtta (fırça sürüklenirken tek gidiş-dönüş).
        if (params.contains("out") && params["out"].is_string()) result["triangles"] = write_paint_mesh(s, id, b.kind, params["out"].get<std::string>());
        return result;
    }
    if (method == "paint_mesh") {
        const long count = write_paint_mesh(s, id_of(params), kind_of(params), str(params, "out"));
        return json{{"triangles", count}, {"record_bytes", sizeof(mc_paint_triangle)}};
    }
    if (method == "paint_get") {
        unsigned char *data = nullptr;
        const long bytes = mc_paint_get(s, id_of(params), kind_of(params), &data);
        if (bytes < 0) throw ProtocolError("error", last_error(s));
        write_file(str(params, "out"), data, size_t(bytes));
        mc_free_buffer(data);
        // painted: türde boyalı yüz var mı (yoksa kayıt yalnızca boş başlıklardır; istemci boş sayabilir).
        const json info = take(s, mc_paint_info(s, id_of(params)));
        static const char *names[] = {"support", "seam", "color"};
        return json{{"bytes", bytes}, {"painted", info[names[kind_of(params)]].value("painted", false)}};
    }
    if (method == "paint_set") {
        // path yok ya da boş: temizle.
        const std::string path = params.value("path", "");
        const std::vector<unsigned char> data = path.empty() ? std::vector<unsigned char>{} : read_file(path);
        return check(s, mc_paint_set(s, id_of(params), kind_of(params), data.empty() ? nullptr : data.data(), long(data.size())));
    }
    if (method == "paint_get_states") {
        unsigned char *states = nullptr;
        const long count = mc_paint_get_states(s, id_of(params), kind_of(params), &states);
        if (count < 0) throw ProtocolError("error", last_error(s));
        write_file(str(params, "out"), states, size_t(count));
        mc_free_buffer(states);
        return json{{"count", count}};
    }
    if (method == "paint_set_states") {
        const std::vector<unsigned char> states = read_file(str(params, "path"));
        return check(s, mc_paint_set_states(s, id_of(params), kind_of(params), states.data(), long(states.size())));
    }
    if (method == "paint_facets") {
        // Üçgen numaraları dosyada int32 (küçük uç) olarak gelir (büyük seçimler JSON'a sığmasın).
        const std::vector<unsigned char> bytes = read_file(str(params, "path"));
        if (bytes.size() % 4 != 0) throw ProtocolError("error", "Üçgen listesi bozuk");
        std::vector<int> facets(bytes.size() / 4);
        if (!facets.empty()) std::memcpy(facets.data(), bytes.data(), bytes.size());
        return check(s, mc_paint_facets(s, id_of(params), kind_of(params), facets.data(), long(facets.size()), params.value("state", 0)));
    }
    if (method == "paint_height_range") {
        const long count = mc_paint_height_range(s, id_of(params), kind_of(params), params.value("from", 0.0), params.value("to", 0.0),
                                                 params.value("state", 0));
        if (count < 0) throw ProtocolError("error", last_error(s));
        return json{{"painted", count}};
    }
    if (method == "paint_fill_overhangs") {
        const long count = mc_paint_fill_overhangs(s, id_of(params), params.value("angle", 30.0), params.value("state", int(MC_PAINT_ENFORCER)));
        if (count < 0) throw ProtocolError("error", last_error(s));
        return json{{"painted", count}};
    }
    if (method == "paint_info") return take(s, mc_paint_info(s, id_of(params)));
    if (method == "paint_remove_filament")
        return check(s, mc_paint_remove_filament(s, id_of(params), params.value("filament", 0), params.value("replace", 0)));

    // --- Çoklu filament ---
    if (method == "set_filaments") {
        // slots: 2. ve sonraki yuvalar [{path?, values?, name?, colour?}]; boş liste: tek filament.
        std::vector<std::string> paths, values, names, colours;
        const json slots = params.contains("slots") && params["slots"].is_array() ? params["slots"] : json::array();
        for (const json &slot : slots) {
            paths.push_back(slot.value("path", ""));
            values.push_back(slot.contains("values") && slot["values"].is_object() ? slot["values"].dump() : "");
            names.push_back(slot.value("name", ""));
            colours.push_back(slot.value("colour", ""));
        }
        std::vector<mc_filament_slot> c(slots.size());
        for (size_t i = 0; i < slots.size(); ++i)
            c[i] = {paths[i].empty() ? nullptr : paths[i].c_str(), values[i].empty() ? nullptr : values[i].c_str(),
                    names[i].empty() ? nullptr : names[i].c_str(), colours[i].empty() ? nullptr : colours[i].c_str()};
        return check(s, mc_set_filament_slots(s, c.data(), int(c.size())));
    }
    if (method == "set_flush_matrix") {
        const std::vector<double> m = params.contains("matrix") && params["matrix"].is_array() ? params["matrix"].get<std::vector<double>>() : std::vector<double>{};
        return check(s, mc_set_flush_matrix(s, m.empty() ? nullptr : m.data(), int(m.size())));
    }
    if (method == "flush_info") return take(s, mc_flush_info(s));
    if (method == "set_filament_slot_map") {
        const std::vector<int> slots = params.contains("slots") && params["slots"].is_array() ? params["slots"].get<std::vector<int>>() : std::vector<int>{};
        return check(s, mc_set_filament_slot_map(s, slots.empty() ? nullptr : slots.data(), int(slots.size())));
    }
    if (method == "scene_set_volume_extruder")
        return check(s, mc_scene_set_volume_extruder(s, id_of(params), params.value("volume", 0), params.value("extruder", 0)));
    if (method == "scene_parts") return take(s, mc_scene_parts(s, id_of(params)));
    return std::nullopt;
}

} // namespace monge
