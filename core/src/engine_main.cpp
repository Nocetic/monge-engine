// monge-engine — Monge Core'u (Orca dilimleme motoru üzerinde) ayrı bir süreç olarak sunar.
//
// Lisans: AGPL-3.0 (Orca/libslic3r ile birlikte). Arayüz uygulamaları motoru kütüphane olarak bağlamaz;
// bu programı başlatıp aşağıdaki protokolle konuşur. Protokolün tam açıklaması: core/PROTOCOL.md.
//
// Protokol: stdin/stdout üzerinde satır başına bir JSON nesnesi (UTF-8).
//   İstek:   {"id": 7, "method": "set_option", "params": {...}}
//   Yanıt:   {"id": 7, "result": ...}  ya da  {"id": 7, "error": {"code": "invalid_value", "message": "..."}}
//   Olay:    {"event": "progress", "id": 7, "percent": 42, "message": "..."}   (uzun işlerde)
// Büyük ikili çıktılar (takım yolları, üçgenler) istekte verilen dosyaya yazılır; biçim PROTOCOL.md'de.
// İstekler sırayla işlenir; tek istisna "cancel": okunur okunmaz çalışan dilimlemeyi iptal eder.
//
// Komut satırı: monge-engine serve  |  monge-engine version  |  monge-engine slice --machine m.json
//   --process p.json --filament f.json --resources DIR model.stl -o out.gcode

#include "monge_core.h"
#include "engine_ext.hpp"

#include <nlohmann/json.hpp>

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include <climits>
#include <cstdlib>

using json = nlohmann::json;

namespace {

std::mutex out_mutex;
// Protokol kanalı: stdout'un kopyası. Gerçek stdout (fd 1) stderr'e yönlendirilir; libslic3r'ın dilimleme
// sırasında yazdığı satırlar (ağaç destek, Arachne günlükleri) böylece protokole karışmaz.
FILE *protocol_out = stdout;

void isolate_protocol_channel()
{
    int fd = dup(STDOUT_FILENO);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return; }
    fflush(stdout);
    dup2(STDERR_FILENO, STDOUT_FILENO);
    protocol_out = f;
}

void emit(const json &message)
{
    std::lock_guard<std::mutex> lock(out_mutex);
    std::string line = message.dump(-1, ' ', false, json::error_handler_t::replace);
    line.push_back('\n');
    fwrite(line.data(), 1, line.size(), protocol_out);
    fflush(protocol_out);
}

struct Failure {
    std::string code;
    std::string message;
};

mc_session *session = nullptr;

/// Programın bulunduğu klasör.
std::string executable_dir()
{
#if defined(__APPLE__)
    char raw[PATH_MAX];
    uint32_t size = sizeof(raw);
    if (_NSGetExecutablePath(raw, &size) == 0) {
        char resolved[PATH_MAX];
        if (realpath(raw, resolved)) {
            std::string path = resolved;
            return path.substr(0, path.find_last_of('/'));
        }
    }
#endif
    return ".";
}

/// Motor verileri: paket düzeninde Contents/Resources (MacOS/../Resources), düz düzende ./Resources.
std::string resources_dir_of_package()
{
    const std::string exe = executable_dir();
    const std::string bundled = exe + "/../Resources";
    FILE *probe = fopen((bundled + "/engine.json").c_str(), "r");
    if (probe) { fclose(probe); return bundled; }
    return exe + "/Resources";
}

mc_scope scope_of(const json &params)
{
    const std::string s = params.value("scope", "print");
    if (s == "printer") return MC_SCOPE_PRINTER;
    if (s == "filament") return MC_SCOPE_FILAMENT;
    if (s == "print") return MC_SCOPE_PRINT;
    throw Failure{"bad_request", "Bilinmeyen kapsam: " + s};
}

std::string last_error() { return session ? mc_last_error(session) : "Oturum yok"; }

json check(mc_status status)
{
    switch (status) {
    case MC_OK: return true;
    case MC_UNKNOWN_KEY: throw Failure{"unknown_key", last_error()};
    case MC_INVALID_VALUE: throw Failure{"invalid_value", last_error()};
    default: throw Failure{"error", last_error()};
    }
}

/// mc_* JSON dönüşünü ayrıştırır ve serbest bırakır; NULL hata sayılır.
json take(char *raw)
{
    if (!raw) throw Failure{"error", last_error()};
    json value = json::parse(raw, nullptr, false);
    mc_free(raw);
    if (value.is_discarded()) throw Failure{"error", "Motor geçersiz JSON üretti"};
    return value;
}

std::string str(const json &params, const char *key)
{
    if (!params.contains(key) || !params[key].is_string()) throw Failure{"bad_request", std::string("Eksik alan: ") + key};
    return params[key].get<std::string>();
}

long id_of(const json &params)
{
    if (!params.contains("id") || !params["id"].is_number_integer()) throw Failure{"bad_request", "Eksik alan: id"};
    return params["id"].get<long>();
}

/// Ham bellek bloğunu dosyaya yazar (küçük-endian, sıkıştırmasız).
void write_file(const std::string &path, const void *data, size_t bytes)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) throw Failure{"error", "Dosya yazılamadı: " + path};
    size_t written = bytes ? fwrite(data, 1, bytes, f) : 0;
    fclose(f);
    if (written != bytes) throw Failure{"error", "Dosya eksik yazıldı: " + path};
}

void progress_cb(int percent, const char *message, void *user)
{
    long request_id = *static_cast<long *>(user);
    emit({{"event", "progress"}, {"id", request_id}, {"percent", percent}, {"message", message ? message : ""}});
}

json transform_json(const mc_transform &t)
{
    return {{"x", t.x}, {"y", t.y}, {"z", t.z}, {"rx", t.rx}, {"ry", t.ry}, {"rz", t.rz}, {"sx", t.sx}, {"sy", t.sy}, {"sz", t.sz}};
}

json handle(long request_id, const std::string &method, const json &params)
{
    if (method == "hello")
        return {{"engine", mc_engine_version()}, {"protocol", 1}, {"resources", resources_dir_of_package()}};
    if (method == "init") {
        // Orca kaynakları verilmezse paketin kendi alt kümesi kullanılır.
        const std::string resources = params.contains("resources") ? str(params, "resources") : resources_dir_of_package() + "/orca";
        if (mc_init(resources.c_str(), str(params, "data").c_str(), str(params, "temp").c_str()) != MC_OK)
            throw Failure{"error", "Monge Core başlatılamadı"};
        if (!session) session = mc_session_create();
        return true;
    }
    if (!session) throw Failure{"not_initialized", "Önce init çağrılmalı"};

    // --- Ayarlar ---
    if (method == "load_profile") return check(mc_load_profile(session, scope_of(params), str(params, "path").c_str()));
    if (method == "set_option") {
        const json &value = params.contains("value") ? params["value"] : json();
        if (!value.is_null() && !value.is_string()) throw Failure{"bad_request", "value metin ya da null olmalı"};
        return check(mc_set_option(session, scope_of(params), str(params, "key").c_str(),
                                   value.is_null() ? nullptr : value.get_ref<const std::string &>().c_str()));
    }
    if (method == "get_option") {
        char *raw = mc_get_option(session, scope_of(params), str(params, "key").c_str());
        if (!raw) return nullptr;
        std::string value = raw;
        mc_free(raw);
        return value;
    }
    if (method == "resolved_option") {
        char *raw = mc_resolved_option(session, str(params, "key").c_str());
        if (!raw) return nullptr;
        std::string value = raw;
        mc_free(raw);
        return value;
    }
    if (method == "dependencies") return take(mc_evaluate_dependencies(session));
    if (method == "validate") return take(mc_validate(session));

    // --- Dilimleme ---
    if (method == "slice")
        return take(mc_slice(session, str(params, "model").c_str(), str(params, "gcode").c_str(), progress_cb, &request_id));
    if (method == "slice_scene") {
        // exact: artımlı önbelleği bırakıp sıfırdan, kesin dilim (kaydedilecek G-code için).
        if (params.value("exact", false)) mc_reset_slice_cache(session);
        return take(mc_slice_scene(session, str(params, "gcode").c_str(), progress_cb, &request_id));
    }
    if (method == "toolpaths") {
        mc_segment *segments = nullptr;
        long count = mc_toolpaths(session, &segments);
        if (count < 0) throw Failure{"error", last_error()};
        write_file(str(params, "out"), segments, size_t(count) * sizeof(mc_segment));
        if (segments) mc_free_buffer(segments);
        return {{"count", count}, {"record_bytes", sizeof(mc_segment)}};
    }
    if (method == "model_geometry") {
        float *vertices = nullptr;
        long count = mc_model_geometry(session, str(params, "model").c_str(), &vertices);
        if (count < 0) throw Failure{"error", last_error()};
        write_file(str(params, "out"), vertices, size_t(count) * 9 * sizeof(float));
        if (vertices) mc_free_buffer(vertices);
        return {{"triangles", count}};
    }
    if (method == "set_calibration") {
        const std::string mode = params.value("mode", "none");
        mc_calibration m = MC_CALIB_NONE;
        if (mode == "temperature_tower") m = MC_CALIB_TEMP_TOWER;
        else if (mode == "pressure_advance_tower") m = MC_CALIB_PA_TOWER;
        else if (mode == "retraction_tower") m = MC_CALIB_RETRACTION_TOWER;
        else if (mode != "none") throw Failure{"bad_request", "Bilinmeyen kalibrasyon: " + mode};
        mc_set_calibration(session, m, params.value("start", 0.0), params.value("end", 0.0), params.value("step", 0.0));
        return true;
    }

    if (method == "set_thumbnails") {
        // [{path, width, height}] RGBA dosyaları; boş liste temizler.
        std::vector<std::vector<unsigned char>> buffers;
        std::vector<mc_image> images;
        if (params.contains("images") && params["images"].is_array())
            for (const json &item : params["images"]) {
                const int width = item.value("width", 0), height = item.value("height", 0);
                const std::string path = item.value("path", "");
                if (width <= 0 || height <= 0 || path.empty()) throw Failure{"bad_request", "Geçersiz küçük resim"};
                std::vector<unsigned char> pixels(size_t(width) * size_t(height) * 4);
                FILE *f = fopen(path.c_str(), "rb");
                size_t got = f ? fread(pixels.data(), 1, pixels.size(), f) : 0;
                if (f) fclose(f);
                if (got != pixels.size()) throw Failure{"error", "Küçük resim okunamadı: " + path};
                buffers.push_back(std::move(pixels));
                images.push_back({width, height, nullptr});
            }
        for (size_t i = 0; i < images.size(); ++i) images[i].rgba = buffers[i].data();
        return check(mc_set_thumbnails(session, images.data(), int(images.size())));
    }

    // --- Sahne ---
    if (method == "scene_add") return take(mc_scene_add(session, str(params, "path").c_str()));
    if (method == "compose_parts")
        return take(mc_compose_parts(session, json({ { "name", params.value("name", std::string("Tasarım")) }, { "parts", params.at("parts") } }).dump().c_str(),
                                     str(params, "out").c_str()));
    if (method == "scene_duplicate") {
        long id = mc_scene_duplicate(session, id_of(params));
        if (id < 0) throw Failure{"error", last_error()};
        return id;
    }
    if (method == "scene_remove") return check(mc_scene_remove(session, id_of(params)));
    if (method == "scene_clear") return check(mc_scene_clear(session));
    if (method == "scene_set_transform") {
        const json &t = params.at("transform");
        mc_transform c{t.value("x", 0.0), t.value("y", 0.0), t.value("z", 0.0), t.value("rx", 0.0), t.value("ry", 0.0),
                       t.value("rz", 0.0), t.value("sx", 1.0), t.value("sy", 1.0), t.value("sz", 1.0)};
        return check(mc_scene_set_transform(session, id_of(params), &c));
    }
    if (method == "scene_get_transform") {
        mc_transform t{};
        float m[16];
        check(mc_scene_get_transform(session, id_of(params), &t, m));
        return {{"transform", transform_json(t)}, {"matrix", std::vector<float>(m, m + 16)}};
    }
    if (method == "scene_rotate") {
        const json &a = params.at("axis");
        return check(mc_scene_rotate(session, id_of(params), a.at(0).get<double>(), a.at(1).get<double>(), a.at(2).get<double>(),
                                     params.value("degrees", 0.0)));
    }
    if (method == "scene_lay_on_face") {
        const json &n = params.at("normal");
        return check(mc_scene_lay_on_face(session, id_of(params), n.at(0).get<double>(), n.at(1).get<double>(), n.at(2).get<double>()));
    }
    if (method == "scene_auto_orient") return check(mc_scene_auto_orient(session, id_of(params)));
    if (method == "scene_mesh") {
        float *vertices = nullptr;
        long count = mc_scene_mesh(session, id_of(params), &vertices);
        if (count < 0) throw Failure{"error", last_error()};
        write_file(str(params, "out"), vertices, size_t(count > 0 ? count : 0) * 9 * sizeof(float));
        if (vertices) mc_free_buffer(vertices);
        return {{"triangles", count > 0 ? count : 0}};
    }
    if (method == "scene_info") return take(mc_scene_info(session));
    if (method == "scene_arrange") return check(mc_scene_arrange(session));
    if (method == "scene_set_object_option") {
        const json &value = params.contains("value") ? params["value"] : json();
        return check(mc_scene_set_object_option(session, id_of(params), str(params, "key").c_str(),
                                                value.is_string() ? value.get_ref<const std::string &>().c_str() : nullptr));
    }
    if (method == "scene_object_options") return take(mc_scene_object_options(session, id_of(params)));
    if (method == "scene_cut") {
        const json &c = params.at("cut");
        mc_cut cut{};
        cut.px = c.value("px", 0.0); cut.py = c.value("py", 0.0); cut.pz = c.value("pz", 0.0);
        cut.nx = c.value("nx", 0.0); cut.ny = c.value("ny", 0.0); cut.nz = c.value("nz", 1.0);
        cut.keep = c.value("keep", 3);
        cut.place_on_cut = c.value("place_on_cut", 1);
        cut.connector = c.value("connector", 0);
        cut.connector_count = c.value("connector_count", 2);
        cut.connector_radius = c.value("connector_radius", 2.5);
        cut.connector_depth = c.value("connector_depth", 6.0);
        cut.keep_in_place = c.value("keep_in_place", 0);
        return take(mc_scene_cut(session, id_of(params), &cut, str(params, "parts_dir").c_str()));
    }

    // --- Değişken katman yüksekliği ---
    if (method == "scene_layer_profile") return take(mc_scene_layer_profile(session, id_of(params)));
    if (method == "scene_layer_profile_adaptive")
        return check(mc_scene_layer_profile_adaptive(session, id_of(params), params.value("quality", 0.5)));
    if (method == "scene_layer_profile_smooth")
        return check(mc_scene_layer_profile_smooth(session, id_of(params), params.value("radius", 5), params.value("keep_min", false) ? 1 : 0));
    if (method == "scene_set_layer_profile") {
        if (!params.contains("profile") || !params["profile"].is_array()) throw Failure{"bad_request", "profile dizi olmalı"};
        std::vector<double> values;
        for (const json &v : params["profile"]) {
            if (!v.is_number()) throw Failure{"bad_request", "profile yalnızca sayı içermeli"};
            values.push_back(v.get<double>());
        }
        return check(mc_scene_set_layer_profile(session, id_of(params), values.data(), int(values.size())));
    }
    if (method == "scene_clear_layer_profile") return check(mc_scene_clear_layer_profile(session, id_of(params)));
    if (method == "project_set_metadata") {
        const json &value = params.contains("value") ? params["value"] : json();
        if (!value.is_null() && !value.is_string()) throw Failure{"bad_request", "value metin ya da null olmalı"};
        return check(mc_project_set_metadata(session, str(params, "key").c_str(),
                                             value.is_null() ? nullptr : value.get_ref<const std::string &>().c_str()));
    }

    // --- Proje ---
    if (method == "project_save") {
        std::string printer = params.value("printer", ""), print = params.value("print", ""), filament = params.value("filament", "");
        std::vector<unsigned char> pixels;
        int width = 0, height = 0;
        if (params.contains("thumbnail") && params["thumbnail"].is_object()) {
            const json &t = params["thumbnail"];
            width = t.value("width", 0);
            height = t.value("height", 0);
            const std::string path = t.value("path", "");
            FILE *f = fopen(path.c_str(), "rb");
            if (f && width > 0 && height > 0) {
                pixels.resize(size_t(width) * size_t(height) * 4);
                size_t got = fread(pixels.data(), 1, pixels.size(), f);
                if (got != pixels.size()) { pixels.clear(); width = height = 0; }
            }
            if (f) fclose(f);
        }
        return check(mc_project_save(session, str(params, "path").c_str(), printer.c_str(), print.c_str(), filament.c_str(),
                                     pixels.empty() ? nullptr : pixels.data(), width, height));
    }
    if (method == "project_open") return take(mc_project_open(session, str(params, "path").c_str()));

    // Yüzey boyama ve çoklu filament yöntemleri (engine_ext.cpp).
    try {
        if (std::optional<json> result = monge::handle_extension(session, method, params)) return *result;
    } catch (const monge::ProtocolError &e) {
        throw Failure{e.code, e.what()};
    }
    throw Failure{"unknown_method", "Bilinmeyen yöntem: " + method};
}

// İstekler bu kuyrukta sırayla işlenir; okuyucu iş parçacığı yalnızca "cancel"ı kendisi çalıştırır.
std::mutex queue_mutex;
std::condition_variable queue_cv;
std::deque<json> queue;
bool input_closed = false;

void worker()
{
    for (;;) {
        json request;
        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            queue_cv.wait(lock, [] { return !queue.empty() || input_closed; });
            if (queue.empty()) return;
            request = std::move(queue.front());
            queue.pop_front();
        }
        const long request_id = request.value("id", 0L);
        const std::string method = request.value("method", "");
        const json params = request.contains("params") && request["params"].is_object() ? request["params"] : json::object();
        try {
            emit({{"id", request_id}, {"result", handle(request_id, method, params)}});
        } catch (const Failure &f) {
            emit({{"id", request_id}, {"error", {{"code", f.code}, {"message", f.message}}}});
        } catch (const std::exception &e) {
            emit({{"id", request_id}, {"error", {{"code", "error"}, {"message", e.what()}}}});
        }
    }
}

int serve()
{
    isolate_protocol_channel();
    std::thread thread(worker);
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        json request = json::parse(line, nullptr, false);
        if (request.is_discarded() || !request.is_object()) {
            emit({{"id", 0}, {"error", {{"code", "bad_request"}, {"message", "Geçersiz JSON satırı"}}}});
            continue;
        }
        if (request.value("method", "") == "cancel") {
            if (session) mc_cancel(session);
            emit({{"id", request.value("id", 0L)}, {"result", true}});
            continue;
        }
        std::lock_guard<std::mutex> lock(queue_mutex);
        queue.push_back(std::move(request));
        queue_cv.notify_one();
    }
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        input_closed = true;
        queue_cv.notify_one();
    }
    if (session) mc_cancel(session);
    thread.join();
    if (session) mc_session_destroy(session);
    return 0;
}

/// Tek seferlik dilimleme (arayüzsüz kullanım): profiller + model → G-code.
int slice_cli(int argc, char **argv)
{
    std::string machine, process, filament, resources, model, output, temp = "/tmp/monge-engine";
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&](std::string &dst) { if (i + 1 < argc) dst = argv[++i]; };
        if (a == "--machine") next(machine);
        else if (a == "--process") next(process);
        else if (a == "--filament") next(filament);
        else if (a == "--resources") next(resources);
        else if (a == "--temp") next(temp);
        else if (a == "-o" || a == "--output") next(output);
        else model = a;
    }
    if (machine.empty() || process.empty() || filament.empty() || resources.empty() || model.empty() || output.empty()) {
        fprintf(stderr, "kullanım: monge-engine slice --machine m.json --process p.json --filament f.json --resources DIR model.stl -o out.gcode\n");
        return 2;
    }
    std::string data = temp + "/data";
    std::string mk = "mkdir -p '" + data + "'";
    if (system(mk.c_str()) != 0) return 1;
    if (mc_init(resources.c_str(), data.c_str(), (temp + "/").c_str()) != MC_OK) { fprintf(stderr, "başlatılamadı\n"); return 1; }
    session = mc_session_create();
    const std::pair<mc_scope, std::string> profiles[] = {{MC_SCOPE_PRINTER, machine}, {MC_SCOPE_PRINT, process}, {MC_SCOPE_FILAMENT, filament}};
    for (const auto &[scope, path] : profiles)
        if (mc_load_profile(session, scope, path.c_str()) != MC_OK) { fprintf(stderr, "%s\n", mc_last_error(session)); return 1; }
    long id = 0;
    char *raw = mc_slice(session, model.c_str(), output.c_str(), [](int p, const char *m, void *) { fprintf(stderr, "%3d%% %s\n", p, m ? m : ""); }, &id);
    if (!raw) { fprintf(stderr, "%s\n", mc_last_error(session)); return 1; }
    printf("%s\n", raw);
    bool ok = json::parse(raw, nullptr, false).value("status", "") == "ok";
    mc_free(raw);
    mc_session_destroy(session);
    return ok ? 0 : 1;
}

} // namespace

int main(int argc, char **argv)
{
    const std::string command = argc > 1 ? argv[1] : "serve";
    if (command == "serve") return serve();
    if (command == "version") { printf("%s\n", mc_engine_version()); return 0; }
    if (command == "slice") return slice_cli(argc, argv);
    fprintf(stderr, "kullanım: monge-engine [serve|version|slice ...]\n");
    return 2;
}
