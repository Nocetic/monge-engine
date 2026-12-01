// Orca'nın baskı ayarı bağımlılık kurallarının arayüzden bağımsız kopyası.
//
// Kaynak: OrcaSlicer v2.4.2 (8500fcdc) src/slic3r/GUI/ConfigManipulation.cpp,
// ConfigManipulation::toggle_print_fff_options. Kurallar aynı sırayla aktarıldı; aynı ayar birden
// fazla kez değerlendirildiğinde Orca'daki gibi son karar geçerlidir. Farklar:
//  - wxWidgets/PresetBundle yerine yazıcı değerleri birleşik yapılandırmadan okunur.
//  - Orca'nın kullanıcıya sormadan değer değiştirdiği yan etkiler (ör. enable_arc_fitting'i kapatma)
//    uygulanmaz; yalnızca etkin/görünür durumu hesaplanır.
//  - Bambu yazıcılara özgü dallar Monge için kapalıdır (is_BBL_Printer = false).
//  - Her pasifleşmeye Türkçe bir neden eklendi.
// Orca sürümü güncellendiğinde bu dosya kaynakla yeniden karşılaştırılmalıdır.
// Lisans: AGPL-3.0 (Orca türevi kod).

#include "print_dependencies.hpp"

namespace monge {

using namespace Slic3r;

namespace {

struct Rules {
    DependencyStates states;

    void field(const std::string &key, bool enabled, const char *reason = "")
    {
        OptionState &s = states[key];
        s.enabled = enabled;
        s.reason = enabled ? std::string() : std::string(reason);
    }

    void line(const std::string &key, bool visible) { states[key].visible = visible; }
};

} // namespace

DependencyStates evaluate_print_dependencies(const DynamicPrintConfig &source)
{
    DynamicPrintConfig copy = source;
    DynamicPrintConfig *config = &copy;
    Rules r;
    const bool is_BBL_Printer = false;

    const GCodeFlavor gcflavor = config->option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor")->value;
    const bool gcf_is_marlin_firmware = gcflavor == GCodeFlavor::gcfMarlinFirmware;
    const bool gcf_is_klipper = gcflavor == GCodeFlavor::gcfKlipper;

    bool have_volumetric_extrusion_rate_slope = config->option<ConfigOptionFloat>("max_volumetric_extrusion_rate_slope")->value > 0;
    r.field("enable_arc_fitting", !have_volumetric_extrusion_rate_slope, "Ekstrüzyon hızı yumuşatma açıkken yay uydurma kullanılamaz");
    r.line("max_volumetric_extrusion_rate_slope_segment_length", have_volumetric_extrusion_rate_slope);
    r.line("extrusion_rate_smoothing_external_perimeter_only", have_volumetric_extrusion_rate_slope);

    bool have_perimeters = config->opt_int("wall_loops") > 0;
    for (auto el : { "extra_perimeters_on_overhangs", "ensure_vertical_shell_thickness", "detect_thin_wall", "detect_overhang_wall",
        "seam_position", "staggered_inner_seams", "wall_sequence", "outer_wall_line_width",
        "inner_wall_speed", "outer_wall_speed", "small_perimeter_speed", "small_perimeter_threshold" })
        r.field(el, have_perimeters, "Duvar sayısı 0");

    bool have_infill = config->option<ConfigOptionPercent>("sparse_infill_density")->value > 0;
    for (auto el : { "sparse_infill_pattern", "infill_combination", "fill_multiline", "infill_direction",
        "minimum_sparse_infill_area", "sparse_infill_filament_id", "infill_anchor", "infill_anchor_max", "infill_shift_step",
        "sparse_infill_rotate_template", "symmetric_infill_y_axis" })
        r.line(el, have_infill);

    bool have_combined_infill = config->opt_bool("infill_combination") && have_infill;
    r.line("infill_combination_max_layer_height", have_combined_infill);

    InfillPattern pattern = config->opt_enum<InfillPattern>("sparse_infill_pattern");
    bool have_multiline_infill_pattern = pattern == ipGyroid || pattern == ipGrid || pattern == ipRectilinear || pattern == ipTpmsD ||
        pattern == ipTpmsFK || pattern == ipCrossHatch || pattern == ipHoneycomb || pattern == ipLateralLattice ||
        pattern == ipLateralHoneycomb || pattern == ipConcentric || pattern == ipCubic || pattern == ipStars ||
        pattern == ipAlignedRectilinear || pattern == ipLightning || pattern == ip3DHoneycomb || pattern == ipAdaptiveCubic ||
        pattern == ipSupportCubic || pattern == ipTriangles || pattern == ipQuarterCubic || pattern == ipArchimedeanChords ||
        pattern == ipHilbertCurve || pattern == ipOctagramSpiral;

    r.line("gyroid_optimized", have_infill && pattern == ipGyroid);

    if (have_infill) {
        r.field("fill_multiline", have_multiline_infill_pattern, "Seçili dolgu deseni çok çizgili dolguyu desteklemiyor");
        bool infill_anchor = config->opt_enum<InfillPattern>("sparse_infill_pattern") != ipLine;
        r.field("infill_anchor_max", infill_anchor, "Çizgi deseninde dolgu çapası kullanılmaz");
        bool has_infill_anchors = infill_anchor && config->option<ConfigOptionFloatOrPercent>("infill_anchor_max")->value > 0;
        r.field("infill_anchor", has_infill_anchors, "Dolgu çapası uzunluğu 0");
    }

    bool is_cross_zag = pattern == InfillPattern::ipCrossZag;
    bool is_locked_zig = pattern == InfillPattern::ipLockedZag;
    r.line("infill_shift_step", is_cross_zag || is_locked_zig);
    for (auto el : { "skeleton_infill_density", "skin_infill_density", "infill_lock_depth", "skin_infill_depth", "skin_infill_line_width", "skeleton_infill_line_width" })
        r.line(el, is_locked_zig);
    bool is_zig_zag = pattern == InfillPattern::ipZigZag;
    r.line("symmetric_infill_y_axis", is_zig_zag || is_cross_zag || is_locked_zig);

    bool has_spiral_vase = config->opt_bool("spiral_mode");
    r.line("spiral_mode_smooth", has_spiral_vase);
    r.line("spiral_mode_max_xy_smoothing", has_spiral_vase && config->opt_bool("spiral_mode_smooth"));
    r.line("spiral_starting_flow_ratio", has_spiral_vase);
    r.line("spiral_finishing_flow_ratio", has_spiral_vase);
    bool has_top_shell = config->opt_int("top_shell_layers") > 0 || (has_spiral_vase && config->opt_int("bottom_shell_layers") > 1);
    bool has_bottom_shell = config->opt_int("bottom_shell_layers") > 0;
    bool has_solid_infill = has_top_shell || has_bottom_shell;
    r.field("top_surface_pattern", has_top_shell, "Üst kabuk katmanı yok");
    r.field("bottom_surface_pattern", has_bottom_shell, "Alt kabuk katmanı yok");
    r.field("top_surface_density", has_top_shell, "Üst kabuk katmanı yok");
    r.field("bottom_surface_density", has_bottom_shell, "Alt kabuk katmanı yok");

    for (auto el : { "infill_direction", "sparse_infill_line_width", "gap_fill_target", "filter_out_gap_fill", "infill_wall_overlap",
        "sparse_infill_speed", "bridge_speed", "internal_bridge_speed", "bridge_angle", "internal_bridge_angle", "relative_bridge_angle",
        "solid_infill_direction", "solid_infill_rotate_template", "internal_solid_infill_pattern", "internal_solid_filament_id",
        "top_surface_filament_id", "bottom_surface_filament_id" })
        r.field(el, have_infill || has_solid_infill, "Dolgu da katı katman da yok");

    r.field("top_shell_thickness", !has_spiral_vase && has_top_shell, has_spiral_vase ? "Spiral vazo modunda kullanılmaz" : "Üst kabuk katmanı yok");
    r.field("bottom_shell_thickness", !has_spiral_vase && has_bottom_shell, has_spiral_vase ? "Spiral vazo modunda kullanılmaz" : "Alt kabuk katmanı yok");

    r.field("gap_infill_speed", have_perimeters, "Duvar sayısı 0");

    for (auto el : { "top_surface_line_width", "top_surface_speed" })
        r.field(el, has_top_shell, "Üst kabuk katmanı yok");

    bool have_default_acceleration = config->opt_float("default_acceleration") > 0;
    for (auto el : { "outer_wall_acceleration", "inner_wall_acceleration", "initial_layer_acceleration", "initial_layer_travel_acceleration",
        "top_surface_acceleration", "travel_acceleration", "bridge_acceleration", "sparse_infill_acceleration", "internal_solid_infill_acceleration" })
        r.field(el, have_default_acceleration, "Varsayılan ivme 0; ivme kontrolü kapalı");

    const bool junction_deviation_enabled = gcf_is_marlin_firmware && [&]() {
        const auto *machine_jd = config->option<ConfigOptionFloats>("machine_max_junction_deviation");
        return machine_jd && !machine_jd->values.empty() && machine_jd->values.front() > 0.0;
    }();

    r.line("default_junction_deviation", gcf_is_marlin_firmware);
    r.field("default_junction_deviation", junction_deviation_enabled, "Yazıcıda junction deviation sınırı tanımlı değil");
    r.field("default_jerk", !junction_deviation_enabled, "Junction deviation kullanılıyor");

    const std::initializer_list<const char *> jerk_options = {
        "outer_wall_jerk", "inner_wall_jerk", "initial_layer_jerk",
        "initial_layer_travel_jerk", "top_surface_jerk", "travel_jerk", "infill_jerk"
    };
    if (junction_deviation_enabled) {
        for (auto el : jerk_options)
            r.line(el, false);
    } else {
        const bool have_default_jerk = config->has("default_jerk") && config->opt_float("default_jerk") > 0;
        for (auto el : jerk_options) {
            r.line(el, true);
            r.field(el, have_default_jerk, "Varsayılan jerk 0; jerk kontrolü kapalı");
        }
    }

    bool have_skirt = config->opt_int("skirt_loops") > 0;
    r.field("skirt_height", have_skirt && config->opt_enum<DraftShield>("draft_shield") != dsEnabled,
            have_skirt ? "Taslak kalkanı açıkken etek yüksekliği kullanılmaz" : "Etek döngüsü 0");
    r.line("single_loop_draft_shield", have_skirt);
    for (auto el : { "skirt_type", "min_skirt_length", "skirt_distance", "skirt_start_angle", "skirt_speed", "draft_shield" })
        r.field(el, have_skirt, "Etek döngüsü 0");

    bool have_brim = config->opt_enum<BrimType>("brim_type") != btNoBrim;
    r.field("brim_object_gap", have_brim, "Kenar (brim) kapalı");
    r.field("brim_use_efc_outline", have_brim, "Kenar (brim) kapalı");
    r.field("combine_brims", have_brim, "Kenar (brim) kapalı");
    bool have_brim_width = have_brim && config->opt_enum<BrimType>("brim_type") != btAutoBrim &&
                           config->opt_enum<BrimType>("brim_type") != btPainted;
    r.field("brim_width", have_brim_width, have_brim ? "Otomatik veya boyanmış kenarda genişlik kullanılmaz" : "Kenar (brim) kapalı");
    r.field("brim_flow_ratio", have_brim, "Kenar (brim) kapalı");
    r.field("outer_wall_filament_id", have_perimeters || have_brim, "Duvar ve kenar yok");
    r.field("inner_wall_filament_id", have_perimeters || have_brim, "Duvar ve kenar yok");

    bool have_brim_ear = config->opt_enum<BrimType>("brim_type") == btEar;
    const auto brim_width = config->opt_float("brim_width");
    r.field("brim_ears_max_angle", brim_width > 0.0f, "Kenar genişliği 0");
    r.field("brim_ears_detection_length", brim_width > 0.0f, "Kenar genişliği 0");
    r.line("brim_ears_max_angle", have_brim_ear);
    r.line("brim_ears_detection_length", have_brim_ear);

    r.line("elefant_foot_compensation_layers", config->opt_float("elefant_foot_compensation") > 0 ||
        config->option<ConfigOptionPercent>("elefant_foot_layers_density")->get_abs_value(1.0f) < 1.0f);

    bool have_raft = config->opt_int("raft_layers") > 0;
    bool have_support_material = config->opt_bool("enable_support") || have_raft;

    SupportType support_type = config->opt_enum<SupportType>("support_type");
    bool have_support_interface = config->opt_int("support_interface_top_layers") > 0 || config->opt_int("support_interface_bottom_layers") > 0;
    bool have_support_soluble = have_support_material && config->opt_float("support_top_z_distance") == 0;
    auto support_style = config->opt_enum<SupportMaterialStyle>("support_style");
    for (auto el : { "support_style", "support_base_pattern",
        "support_base_pattern_spacing", "support_expansion", "support_angle",
        "support_interface_pattern", "support_interface_top_layers", "support_interface_bottom_layers",
        "bridge_no_support", "max_bridge_length", "support_top_z_distance", "support_bottom_z_distance",
        "support_type", "support_on_build_plate_only", "support_critical_regions_only", "support_interface_not_for_body",
        "support_object_xy_distance", "support_object_first_layer_gap", "independent_support_layer_height" })
        r.field(el, have_support_material, "Destek ve raft kapalı");
    r.field("support_threshold_angle", have_support_material && is_auto(support_type),
            have_support_material ? "Destek türü otomatik değil" : "Destek ve raft kapalı");
    r.field("support_threshold_overlap", config->opt_int("support_threshold_angle") == 0 && have_support_material && is_auto(support_type),
            "Yalnızca otomatik destekte ve eşik açısı 0 iken kullanılır");

    bool support_is_tree = config->opt_bool("enable_support") && is_tree(support_type);
    bool support_is_organic = support_is_tree && (support_style == smsTreeOrganic || support_style == smsDefault);
    bool support_is_normal_tree = support_is_tree && !support_is_organic;

    r.line("support_threshold_overlap", !support_is_tree);
    for (auto el : { "tree_support_branch_angle", "tree_support_branch_distance", "tree_support_branch_diameter", "tree_support_auto_brim", "tree_support_brim_width" })
        r.line(el, support_is_normal_tree);
    for (auto el : { "tree_support_branch_angle_organic", "tree_support_branch_distance_organic", "tree_support_branch_diameter_organic",
        "tree_support_angle_slow", "tree_support_tip_diameter", "tree_support_top_rate", "tree_support_branch_diameter_angle" })
        r.line(el, support_is_organic);
    r.line("independent_support_layer_height", have_support_material && !support_is_organic);

    r.field("tree_support_brim_width", support_is_tree && !config->opt_bool("tree_support_auto_brim"), "Otomatik ağaç kenarı açık");
    r.line("max_bridge_length", support_is_tree);
    r.line("bridge_no_support", !support_is_tree);
    r.line("support_critical_regions_only", is_auto(support_type) && support_is_tree);

    for (auto el : { "support_interface_filament", "support_interface_loop_pattern", "support_bottom_interface_spacing" })
        r.field(el, have_support_material && have_support_interface,
                have_support_material ? "Destek arayüz katmanı yok" : "Destek ve raft kapalı");

    bool can_ironing_support = have_raft || (have_support_material && config->opt_int("support_interface_top_layers") > 0);
    r.field("support_ironing", can_ironing_support, "Raft veya üst destek arayüz katmanı yok");
    bool has_support_ironing = can_ironing_support && config->opt_bool("support_ironing");
    for (auto el : { "support_ironing_pattern", "support_ironing_flow", "support_ironing_spacing" })
        r.line(el, has_support_ironing);
    r.field("support_interface_spacing", have_support_material && have_support_interface && !has_support_ironing,
            has_support_ironing ? "Destek ütüleme açıkken arayüz katıdır" : "Destek arayüz katmanı yok");

    r.field("inner_wall_line_width", have_perimeters || have_skirt || have_brim, "Duvar, etek ve kenar yok");
    r.field("support_filament", have_support_material || have_skirt, "Destek ve etek yok");

    r.line("raft_contact_distance", have_raft && !have_support_soluble);

    r.field("raft_first_layer_density", have_support_material, "Destek ve raft kapalı");
    r.field("raft_first_layer_expansion",
            have_support_material && ((!support_is_normal_tree || support_style == smsTreeHybrid) || have_raft),
            have_support_material ? "Raftsız normal ağaç desteğinde kullanılmaz" : "Destek ve raft kapalı");

    bool has_ironing = config->opt_enum<IroningType>("ironing_type") != IroningType::NoIroning;
    for (auto el : { "ironing_pattern", "ironing_flow", "ironing_spacing", "ironing_angle", "ironing_inset", "ironing_angle_fixed" })
        r.line(el, has_ironing);
    bool has_rectilinear_ironing = config->opt_enum<InfillPattern>("ironing_pattern") == InfillPattern::ipRectilinear;
    for (auto el : { "ironing_angle", "ironing_angle_fixed" })
        r.field(el, has_ironing && has_rectilinear_ironing, "Yalnızca doğrusal ütüleme deseninde kullanılır");
    r.line("ironing_speed", has_ironing || has_support_ironing);

    bool has_zaa = config->opt_bool("zaa_enabled");
    for (auto el : { "zaa_minimize_perimeter_height", "zaa_min_z", "zaa_dont_alternate_fill_direction", "ironing_expansion" })
        r.line(el, has_zaa);

    bool have_sequential_printing = config->opt_enum<PrintSequence>("print_sequence") == PrintSequence::ByObject;
    r.field("print_order", !have_sequential_printing, "Nesne nesne baskıda kullanılmaz");

    r.field("single_extruder_multi_material", !is_BBL_Printer);

    auto bSEMM = config->opt_bool("single_extruder_multi_material");
    const bool supports_wipe_tower_2 = !is_BBL_Printer && config->opt_enum<WipeTowerType>("wipe_tower_type") == WipeTowerType::Type2;

    r.field("ooze_prevention", !bSEMM, "Tek ekstrüderli çoklu malzeme açık");
    bool have_ooze_prevention = config->opt_bool("ooze_prevention");
    r.line("standby_temperature_delta", have_ooze_prevention);
    r.line("preheat_time", have_ooze_prevention);
    int preheat_steps = config->opt_int("preheat_steps");
    r.line("preheat_steps", have_ooze_prevention && (preheat_steps > 0));

    bool have_prime_tower = config->opt_bool("enable_prime_tower");
    for (auto el : { "prime_tower_width", "prime_tower_brim_width", "prime_tower_skip_points", "wipe_tower_wall_type", "prime_tower_infill_gap",
        "prime_tower_enable_framework", "enable_tower_interface_features" })
        r.line(el, have_prime_tower);
    r.line("enable_tower_interface_cooldown_during_tower", have_prime_tower && config->opt_bool("enable_tower_interface_features"));

    bool purge_in_primetower = config->opt_bool("purge_in_prime_tower");
    for (auto el : { "wipe_tower_rotation_angle", "wipe_tower_cone_angle", "wipe_tower_extra_spacing", "wipe_tower_max_purge_speed",
        "wipe_tower_bridging", "wipe_tower_extra_flow", "wipe_tower_no_sparse_layers" })
        r.line(el, have_prime_tower && supports_wipe_tower_2);

    WipeTowerWallType wipe_tower_wall_type = config->opt_enum<WipeTowerWallType>("wipe_tower_wall_type");
    bool have_rib_wall = wipe_tower_wall_type == WipeTowerWallType::wtwRib && have_prime_tower;
    r.line("wipe_tower_cone_angle", have_prime_tower && supports_wipe_tower_2 && wipe_tower_wall_type == WipeTowerWallType::wtwCone);
    r.line("wipe_tower_extra_rib_length", have_rib_wall);
    r.line("wipe_tower_rib_width", have_rib_wall);
    r.line("wipe_tower_fillet_wall", have_rib_wall);
    r.field("prime_tower_width", have_prime_tower && (supports_wipe_tower_2 || have_rib_wall), "Bu prime tower türünde genişlik sabit");

    r.line("single_extruder_multi_material_priming", !bSEMM && have_prime_tower && supports_wipe_tower_2);
    r.line("prime_volume", have_prime_tower && (!purge_in_primetower || !bSEMM));

    for (auto el : { "flush_into_infill", "flush_into_support", "flush_into_objects" })
        r.field(el, have_prime_tower, "Prime tower kapalı");

    r.line("max_travel_detour_distance", config->opt_bool("reduce_crossing_wall"));

    bool has_set_other_flow_ratios = config->opt_bool("set_other_flow_ratios");
    for (auto el : { "first_layer_flow_ratio", "outer_wall_flow_ratio", "inner_wall_flow_ratio", "overhang_flow_ratio", "sparse_infill_flow_ratio",
        "internal_solid_infill_flow_ratio", "gap_fill_flow_ratio", "support_flow_ratio", "support_interface_flow_ratio" })
        r.line(el, has_set_other_flow_ratios);

    bool has_overhang_speed = config->opt_bool("enable_overhang_speed");
    for (auto el : { "overhang_1_4_speed", "overhang_2_4_speed", "overhang_3_4_speed", "overhang_4_4_speed" })
        r.line(el, has_overhang_speed);
    r.line("slowdown_for_curled_perimeters", has_overhang_speed);

    // Global (profil) düzeyinde değerlendiriliyor.
    r.line("flush_into_objects", false);

    r.line("support_interface_not_for_body", config->opt_int("support_interface_filament") && !config->opt_int("support_filament"));

    bool has_fuzzy_skin = config->opt_enum<FuzzySkinType>("fuzzy_skin") != FuzzySkinType::Disabled_fuzzy;
    for (auto el : { "fuzzy_skin_mode", "fuzzy_skin_noise_type", "fuzzy_skin_point_distance", "fuzzy_skin_thickness", "fuzzy_skin_first_layer" })
        r.line(el, has_fuzzy_skin);
    NoiseType fuzzy_skin_noise_type = config->opt_enum<NoiseType>("fuzzy_skin_noise_type");
    const bool is_ripple = fuzzy_skin_noise_type == NoiseType::Ripple;
    r.line("fuzzy_skin_scale", fuzzy_skin_noise_type != NoiseType::Classic && has_fuzzy_skin && !is_ripple);
    r.line("fuzzy_skin_octaves", fuzzy_skin_noise_type != NoiseType::Classic && fuzzy_skin_noise_type != NoiseType::Voronoi && has_fuzzy_skin && !is_ripple);
    r.line("fuzzy_skin_persistence", (fuzzy_skin_noise_type == NoiseType::Perlin || fuzzy_skin_noise_type == NoiseType::Billow) && has_fuzzy_skin && !is_ripple);
    r.line("fuzzy_skin_ripples_per_layer", is_ripple && has_fuzzy_skin);
    r.line("fuzzy_skin_ripple_offset", is_ripple && has_fuzzy_skin);
    r.line("fuzzy_skin_layers_between_ripple_offset", is_ripple && has_fuzzy_skin);

    bool have_arachne = config->opt_enum<PerimeterGeneratorType>("wall_generator") == PerimeterGeneratorType::Arachne;
    for (auto el : { "wall_transition_length", "wall_transition_filter_deviation", "wall_transition_angle", "min_feature_size", "min_length_factor",
        "min_bead_width", "wall_distribution_count", "initial_layer_min_bead_width", "wall_maximum_resolution", "wall_maximum_deviation" })
        r.line(el, have_arachne);
    r.field("detect_thin_wall", !have_arachne, "Arachne duvar üreticisi ince duvarları kendisi ele alır");

    r.field("wipe_speed", !config->opt_bool("role_based_wipe_speed"), "Role göre silme hızı açık");

    for (auto el : { "accel_to_decel_enable", "accel_to_decel_factor" })
        r.line(el, gcf_is_klipper);
    if (gcf_is_klipper)
        r.field("accel_to_decel_factor", config->opt_bool("accel_to_decel_enable"), "Hızlanma/yavaşlama sınırı kapalı");

    bool have_make_overhang_printable = config->opt_bool("make_overhang_printable");
    r.line("make_overhang_printable_angle", have_make_overhang_printable);
    r.line("make_overhang_printable_hole_size", have_make_overhang_printable);

    r.line("min_width_top_surface", config->opt_bool("only_one_wall_top") || ((config->opt_float("min_length_factor") > 0.5f) && have_arachne));

    for (auto el : { "hole_to_polyhole_threshold", "hole_to_polyhole_twisted" })
        r.line(el, config->opt_bool("hole_to_polyhole"));

    bool has_detect_overhang_wall = config->opt_bool("detect_overhang_wall");
    bool has_overhang_reverse = config->opt_bool("overhang_reverse");
    bool allow_overhang_reverse = !has_spiral_vase;
    r.line("overhang_reverse", allow_overhang_reverse);
    r.line("overhang_reverse_internal_only", allow_overhang_reverse && has_overhang_reverse);
    bool has_overhang_reverse_internal_only = config->opt_bool("overhang_reverse_internal_only");
    r.line("overhang_reverse_threshold", has_detect_overhang_wall && allow_overhang_reverse && has_overhang_reverse && !has_overhang_reverse_internal_only);
    r.line("timelapse_type", is_BBL_Printer);

    r.line("small_area_infill_flow_compensation_model", config->opt_bool("small_area_infill_flow_compensation"));

    r.field("seam_slope_type", !has_spiral_vase, "Spiral vazo modunda kullanılmaz");
    bool has_seam_slope = !has_spiral_vase && config->opt_enum<SeamScarfType>("seam_slope_type") != SeamScarfType::None;
    for (auto el : { "seam_slope_conditional", "seam_slope_start_height", "seam_slope_entire_loop", "seam_slope_min_length",
        "seam_slope_steps", "seam_slope_inner_walls", "scarf_joint_speed", "scarf_joint_flow_ratio" })
        r.line(el, has_seam_slope);
    r.field("seam_slope_min_length", !config->opt_bool("seam_slope_entire_loop"), "Atkı dikişi tüm döngüye uygulanıyor");
    r.line("scarf_angle_threshold", has_seam_slope && config->opt_bool("seam_slope_conditional"));
    r.line("scarf_overhang_threshold", has_seam_slope && config->opt_bool("seam_slope_conditional"));

    bool use_beam_interlocking = config->opt_bool("interlocking_beam");
    r.line("mmu_segmented_region_interlocking_depth", !use_beam_interlocking);
    for (auto el : { "interlocking_beam_width", "interlocking_orientation", "interlocking_beam_layer_count", "interlocking_depth", "interlocking_boundary_avoidance" })
        r.line(el, use_beam_interlocking);

    for (auto el : { "lateral_lattice_angle_1", "lateral_lattice_angle_2" })
        r.line(el, pattern == InfillPattern::ipLateralLattice);
    for (auto el : { "lightning_overhang_angle", "lightning_prune_angle", "lightning_straightening_angle" })
        r.line(el, pattern == InfillPattern::ipLightning);

    bool FillAdaptive = pattern == InfillPattern::ipAdaptiveCubic || pattern == InfillPattern::ipSupportCubic;
    r.field("sparse_infill_rotate_template", !FillAdaptive, "Bu dolgu deseni döndürmeyi desteklemiyor");
    r.field("infill_direction", config->opt_string("sparse_infill_rotate_template") == "" && !FillAdaptive,
            FillAdaptive ? "Bu dolgu deseni döndürmeyi desteklemiyor" : "Dolgu döndürme şablonu kullanılıyor");
    r.field("solid_infill_direction", config->opt_string("solid_infill_rotate_template") == "", "Katı dolgu döndürme şablonu kullanılıyor");

    r.line("infill_overhang_angle", pattern == InfillPattern::ipLateralHoneycomb);

    // Sarılma algılama yalnızca belirli Bambu yazıcılarında var.
    r.line("enable_wrapping_detection", false);

    return r.states;
}

} // namespace monge
