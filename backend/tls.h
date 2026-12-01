#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace httplib {
class Server;
}

namespace wave {

struct TlsSettings {
    std::string domain;
    std::filesystem::path certificate_chain;
    std::filesystem::path private_key;
};

inline std::string tls_authority(const std::string& domain, int port)
{
    return port == 443 ? domain : domain + ':' + std::to_string(port);
}

void validate_tls_settings(const TlsSettings& settings, int port);
std::unique_ptr<httplib::Server> make_tls_server(const TlsSettings& settings,
                                              const std::filesystem::path& site_dir, int port);
std::unique_ptr<httplib::Server> clone_tls_listener(const httplib::Server& listener);

} // namespace wave
