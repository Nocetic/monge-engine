// monge-engine protokolünün ek yöntemleri (yüzey boyama, çoklu filament). engine_main.cpp bilinmeyen yöntemi
// önce buraya sorar. Protokol açıklaması: core/PROTOCOL.md.

#ifndef MONGE_ENGINE_EXT_HPP
#define MONGE_ENGINE_EXT_HPP

#include "monge_core.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>

namespace monge {

struct ProtocolError : std::runtime_error {
    std::string code;
    ProtocolError(std::string c, const std::string &message) : std::runtime_error(message), code(std::move(c)) {}
};

/// Yöntem burada tanımlıysa sonucu, değilse nullopt. Hata: ProtocolError.
std::optional<nlohmann::json> handle_extension(mc_session *session, const std::string &method, const nlohmann::json &params);

} // namespace monge

#endif
