#pragma once

#include <libslic3r/PrintConfig.hpp>

#include <map>
#include <string>

namespace monge {

struct OptionState {
    bool enabled = true;
    bool visible = true;
    std::string reason; // pasif olduğunda kullanıcıya gösterilecek neden
};

using DependencyStates = std::map<std::string, OptionState>;

// Orca'nın baskı ayarı bağımlılıklarını (ConfigManipulation::toggle_print_fff_options) birleşik
// yapılandırma üzerinde değerlendirir. config: yazıcı + baskı + filament değerlerinin birleşimi.
DependencyStates evaluate_print_dependencies(const Slic3r::DynamicPrintConfig &config);

} // namespace monge
