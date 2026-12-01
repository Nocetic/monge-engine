// Monge: Orca'nın ayar tanımlarını (PrintConfigDef) ve profil kapsamlarını JSON olarak döker.
// Orca kaynağını değiştirmez; derlenmiş libslic3r'a bağlanır. Çıktı stdout'a yazılır.
//
//   monge-orca-schema-dump                 → ayar şeması
//   monge-orca-schema-dump --load <profil> → profili motorun kendi JSON yükleyicisiyle okur;
//                                             eski anahtar/değer dönüşümleri ve ikameler uygulanmış halini verir

#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Preset.hpp>
#include "libslic3r_version.h"
#include <nlohmann/json.hpp>

#include <cfloat>
#include <iostream>
#include <set>

using namespace Slic3r;
using json = nlohmann::ordered_json;

static const char *type_name(ConfigOptionType t)
{
    switch (t) {
    case coNone: return "none";
    case coFloat: return "float";
    case coFloats: return "floats";
    case coInt: return "int";
    case coInts: return "ints";
    case coString: return "string";
    case coStrings: return "strings";
    case coPercent: return "percent";
    case coPercents: return "percents";
    case coFloatOrPercent: return "float_or_percent";
    case coFloatsOrPercents: return "floats_or_percents";
    case coPoint: return "point";
    case coPoints: return "points";
    case coPoint3: return "point3";
    case coBool: return "bool";
    case coBools: return "bools";
    case coEnum: return "enum";
    case coEnums: return "enums";
    case coPointsGroups: return "points_groups";
    case coIntsGroups: return "ints_groups";
    }
    return "unknown";
}

static const char *mode_name(ConfigOptionMode m)
{
    switch (m) {
    case comSimple: return "simple";
    case comAdvanced: return "advanced";
    case comExpert: return "expert";
    case comDevelop: return "develop";
    }
    return "unknown";
}

static const char *gui_type_name(ConfigOptionDef::GUIType g)
{
    using G = ConfigOptionDef::GUIType;
    switch (g) {
    case G::undefined: return nullptr;
    case G::i_enum_open: return "i_enum_open";
    case G::f_enum_open: return "f_enum_open";
    case G::color: return "color";
    case G::select_open: return "select_open";
    case G::slider: return "slider";
    case G::legend: return "legend";
    case G::one_string: return "one_string";
    }
    return "unknown";
}

static const char *technology_name(PrinterTechnology t)
{
    switch (t) {
    case ptFFF: return "fff";
    case ptSLA: return "sla";
    case ptUnknown: return "unknown";
    case ptAny: return "any";
    }
    return "unknown";
}

static int load_profile(const std::string &path)
{
    DynamicPrintConfig config;
    ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Enable);
    std::map<std::string, std::string> key_values;
    std::string reason;
    int rc = config.load_from_json(path, context, true, key_values, reason);

    json out;
    out["file"] = path;
    out["load_result"] = rc;
    if (!reason.empty()) out["reason"] = reason;
    out["metadata"] = key_values;
    json values = json::object();
    for (const std::string &key : config.keys())
        values[key] = config.option(key)->serialize();
    out["values"] = values;
    json substitutions = json::array();
    for (const ConfigSubstitution &s : context.substitutions)
        substitutions.push_back({{"key", s.opt_def ? s.opt_def->opt_key : ""},
                                 {"old_value", s.old_value},
                                 {"new_value", s.new_value ? s.new_value->serialize() : ""}});
    out["substitutions"] = substitutions;
    out["unrecognized_keys"] = context.unrecogized_keys;
    std::cout << out.dump(2) << std::endl;
    return rc == 0 ? 0 : 2;
}

int main(int argc, char **argv)
{
    if (argc == 3 && std::string(argv[1]) == "--load")
        return load_profile(argv[2]);
    std::map<std::string, std::vector<std::string>> scopes {
        {"print", Preset::print_options()},
        {"filament", Preset::filament_options()},
        {"printer", Preset::printer_options()},
        {"machine_limits", Preset::machine_limits_options()},
    };
    std::map<std::string, std::set<std::string>> scope_sets;
    for (const auto &[name, keys] : scopes)
        scope_sets[name] = std::set<std::string>(keys.begin(), keys.end());

    json options = json::object();
    for (const auto &[key, def] : print_config_def.options) {
        json o;
        o["type"] = type_name(def.type);
        o["vector"] = !def.is_scalar();
        o["nullable"] = def.nullable;
        o["label"] = def.label;
        if (!def.full_label.empty()) o["full_label"] = def.full_label;
        o["category"] = def.category;
        o["tooltip"] = def.tooltip;
        if (!def.sidetext.empty()) o["unit"] = def.sidetext;
        o["mode"] = mode_name(def.mode);
        o["technology"] = technology_name(def.printer_technology);
        if (def.min != -FLT_MAX) o["min"] = def.min;
        if (def.max != FLT_MAX) o["max"] = def.max;
        if (def.type == coFloatOrPercent || def.type == coFloatsOrPercents) o["max_literal"] = def.max_literal;
        if (!def.ratio_over.empty()) o["ratio_over"] = def.ratio_over;
        if (const char *g = gui_type_name(def.gui_type)) o["gui_type"] = g;
        if (!def.gui_flags.empty()) o["gui_flags"] = def.gui_flags;
        if (def.multiline) o["multiline"] = true;
        if (def.is_code) o["is_code"] = true;
        if (def.readonly) o["readonly"] = true;
        if (!def.aliases.empty()) o["aliases"] = def.aliases;
        if (!def.enum_values.empty()) {
            json values = json::array();
            for (size_t i = 0; i < def.enum_values.size(); ++i) {
                json v;
                v["value"] = def.enum_values[i];
                if (i < def.enum_labels.size()) v["label"] = def.enum_labels[i];
                values.push_back(v);
            }
            o["enum"] = values;
        }
        if (def.default_value)
            o["default"] = def.default_value->serialize();
        json in_scopes = json::array();
        for (const auto &[name, set] : scope_sets)
            if (set.count(key)) in_scopes.push_back(name);
        o["preset_scopes"] = in_scopes;
        options[key] = o;
    }

    json out;
    out["generator"] = "monge/tools/orca-schema/dump_schema.cpp";
    out["engine"] = {{"name", "OrcaSlicer"}, {"version", SoftFever_VERSION}, {"internal_version", SLIC3R_VERSION}, {"commit", GIT_COMMIT_HASH}};
    json scope_json = json::object();
    for (const auto &[name, keys] : scopes) scope_json[name] = keys;
    out["preset_scopes"] = scope_json;
    out["options"] = options;
    std::cout << out.dump(2) << std::endl;
    return 0;
}
