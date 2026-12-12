#include "auth.h"

#include "auth_store.h"
#include "backup_archive.h"
#include "panel_base_path.h"
#include "panel_settings.h"
#include "user_stats_config.h"
#include "user_stats_page.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <ctime>
#include <iomanip>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <arpa/inet.h>

namespace wave {
namespace {

using Json = nlohmann::json;
using httplib::Request;
using httplib::Response;
using httplib::Server;
using Decision = Server::HandlerResponse;

constexpr std::string_view panel_socket = "/ws/panel";
constexpr std::string_view page_routes[] = {"/", "/index.html", "/setup", "/sign-in", "/base-path"};
constexpr std::string_view websocket_routes[] = {"/ws", panel_socket, "/ws/console", "/ws/overview",
                                                  "/ws/workspace"};
constexpr std::string_view sign_in_route = "/api/auth/sign-in";
constexpr std::string_view base_path_route = "/api/auth/base-path";
constexpr char user_stats_post_route[] = R"((?:/[a-z0-9_-]+)+)";

struct SiteAsset {
    std::string_view path;
    std::string_view content_type;
    bool public_file = false;
};

constexpr SiteAsset site_assets[] = {
    {"/index.js", "text/javascript; charset=utf-8", true},
    {"/index.wasm", "application/wasm", true},
    {"/console.js", "text/javascript; charset=utf-8"},
    {"/terminal/xterm.js", "text/javascript; charset=utf-8"},
    {"/terminal/addon-fit.js", "text/javascript; charset=utf-8"},
    {"/terminal/xterm.css", "text/css; charset=utf-8"},
    {"/json-editor.js", "text/javascript; charset=utf-8"},
    {"/json-editor/vanilla-jsoneditor.js", "text/javascript; charset=utf-8"},
    {"/json-editor/jse-theme-dark.css", "text/css; charset=utf-8"},
    {"/json-editor/lossless-json.js", "text/javascript; charset=utf-8"},
    {"/licenses/wave.txt", "text/plain; charset=utf-8"},
    {"/licenses/dear-imgui.txt", "text/plain; charset=utf-8"},
    {"/licenses/poppins.txt", "text/plain; charset=utf-8"},
    {"/licenses/nlohmann-json.txt", "text/plain; charset=utf-8"},
    {"/licenses/nlohmann-json-third-party.txt", "text/plain; charset=utf-8"},
    {"/licenses/utf8proc.txt", "text/plain; charset=utf-8"},
    {"/licenses/brotli.txt", "text/plain; charset=utf-8"},
    {"/licenses/implot.txt", "text/plain; charset=utf-8"},
    {"/licenses/qrcodegen.txt", "text/plain; charset=utf-8"},
    {"/licenses/xterm.txt", "text/plain; charset=utf-8"},
    {"/licenses/xterm-addon-fit.txt", "text/plain; charset=utf-8"},
    {"/licenses/vanilla-jsoneditor.txt", "text/plain; charset=utf-8"},
    {"/licenses/vanilla-jsoneditor-third-party.txt", "text/plain; charset=utf-8"},
    {"/licenses/lossless-json.txt", "text/plain; charset=utf-8"},
};

enum class Access { missing, entry, authenticated, websocket, base_path_setup };
enum class RequestRoute { panel, user_stats };
constexpr char request_route_key[] = "wave.request-route";

Access route_access(std::string_view route, std::string_view method, bool bootstrap)
{
    if (method == "POST") {
        if (route == sign_in_route) {
            return Access::entry;
        }
        if (bootstrap) {
            return route == base_path_route ? Access::base_path_setup : Access::missing;
        }
        if (route == "/api/auth/setup" || route == "/api/auth/sign-out") {
            return Access::entry;
        }
        return route == "/api/auth/admin" || route == base_path_route || route == backup_prepare_route ||
                       route == backup_apply_route || route == workspace_http_route
                   ? Access::authenticated
                   : Access::missing;
    }
    if (method != "GET" && method != "HEAD") {
        return Access::missing;
    }
    if (route == sign_in_route) {
        return Access::entry;
    }
    if (std::ranges::find(page_routes, route) != std::end(page_routes)) {
        if ((bootstrap && (route == "/index.html" || route == "/setup")) ||
            (!bootstrap && route == "/base-path")) {
            return Access::missing;
        }
        return Access::entry;
    }
    if (const auto asset = std::ranges::find(site_assets, route, &SiteAsset::path); asset != std::end(site_assets)) {
        return asset->public_file ? Access::entry : bootstrap ? Access::missing : Access::authenticated;
    }
    if (bootstrap) {
        return Access::missing;
    }
    if (std::ranges::find(websocket_routes, route) != std::end(websocket_routes)) {
        return Access::websocket;
    }
    return route == "/api/session" || route == backup_download_route || route == workspace_http_route ||
                   route == metrics_history_route || route == metrics_minutes_route
               ? Access::authenticated
               : Access::missing;
}

std::string_view setup_page(bool installed, bool authenticated)
{
    return installed && !authenticated ? "/sign-in" : "/base-path";
}

bool secure_transport(const Request& request)
{
#ifdef CPPHTTPLIB_SSL_ENABLED
    return request.ssl != nullptr;
#else
    static_cast<void>(request);
    return false;
#endif
}

bool loopback_address(const std::string& address)
{
    in_addr ipv4{};
    if (::inet_pton(AF_INET, address.c_str(), &ipv4) == 1) {
        return (::ntohl(ipv4.s_addr) >> 24) == 127;
    }
    in6_addr ipv6{};
    return ::inet_pton(AF_INET6, address.c_str(), &ipv6) == 1 &&
           (IN6_IS_ADDR_LOOPBACK(&ipv6) || (IN6_IS_ADDR_V4MAPPED(&ipv6) && ipv6.s6_addr[12] == 127));
}

bool loopback_authority(const Request& request)
{
    if (request.get_header_value_count("Host") != 1) {
        return false;
    }
    const auto host = request.get_header_value("Host");
    const auto end = host.starts_with('[') ? host.find(']') : host.find(':');
    const bool bracketed = host.starts_with('[');
    if (bracketed && end == host.npos) {
        return false;
    }
    const auto address = bracketed ? host.substr(1, end - 1) : host.substr(0, end);
    const auto suffix = end == host.npos ? std::string{} : host.substr(end + static_cast<int>(bracketed));
    const bool valid_address = bracketed ? address.find(':') != address.npos && loopback_address(address)
                                         : address == "localhost" || loopback_address(address);
    return valid_address && ((suffix.empty() && request.local_port == 80) ||
                             suffix == ':' + std::to_string(request.local_port));
}

std::string_view cookie_name(bool secure)
{
    return secure ? "__Host-wave_session=" : "wave_session=";
}

bool exact_header(const Request& request, const char* name, std::string_view value)
{
    return request.get_header_value_count(name) == 1 && request.get_header_value(name) == value;
}

std::string setup_token(const Request& request)
{
    constexpr char header[] = "X-Wave-Setup-Token";
    return request.get_header_value_count(header) == 1 ? request.get_header_value(header) : std::string{};
}

std::string session_cookie(const Request& request)
{
    if (request.get_header_value_count("Cookie") != 1) {
        return {};
    }
    const auto header = request.get_header_value("Cookie");
    std::string_view cookies = header;
    const auto name = cookie_name(secure_transport(request));
    std::string_view token;
    bool found = false;
    while (!cookies.empty()) {
        const auto delimiter = cookies.find(';');
        auto cookie = cookies.substr(0, delimiter);
        const auto first = cookie.find_first_not_of(" \t");
        if (first != cookie.npos) {
            cookie.remove_prefix(first);
            if (cookie.starts_with(name)) {
                if (found) {
                    return {};
                }
                found = true;
                token = cookie.substr(name.size());
            }
        }
        if (delimiter == cookies.npos) {
            break;
        }
        cookies.remove_prefix(delimiter + 1);
    }
    return token.size() <= 1024 ? std::string(token) : std::string{};
}

void set_cookie(Response& response, bool secure, std::string_view token, int lifetime_seconds = 0)
{
    auto value = std::string(cookie_name(secure)) + std::string(token) + "; Path=/";
    if (secure) {
        value += "; Secure";
    }
    value += "; HttpOnly; SameSite=Strict; Max-Age=";
    value += token.empty() ? "0; Expires=Thu, 01 Jan 1970 00:00:00 GMT"
                           : std::to_string(lifetime_seconds);
    response.set_header("Set-Cookie", value);
}

Decision reject(Response& response, int status)
{
    response.status = status;
    return Decision::Handled;
}

void set_date_header(Response& response)
{
    const auto now = std::time(nullptr);
    if (now == static_cast<std::time_t>(-1)) {
        return;
    }

    std::tm utc{};
#ifdef _WIN32
    const bool converted = gmtime_s(&utc, &now) == 0;
#else
    const bool converted = gmtime_r(&now, &utc) != nullptr;
#endif
    if (!converted) {
        return;
    }

    std::ostringstream date;
    date.imbue(std::locale::classic());
    date << std::put_time(&utc, "%a, %d %b %Y %H:%M:%S GMT");
    if (date) {
        response.set_header("Date", date.str());
    }
}

Decision not_found(Response& response)
{
    response.set_header("Server", "nginx");
    set_date_header(response);
    response.set_content("<html>\r\n"
                         "<head><title>404 Not Found</title></head>\r\n"
                         "<body>\r\n"
                         "<center><h1>404 Not Found</h1></center>\r\n"
                         "<hr><center>nginx</center>\r\n"
                         "</body>\r\n"
                         "</html>\r\n",
                         "text/html");
    return reject(response, 404);
}

std::string_view text_field(const Json& input, const char* name)
{
    const auto field = input.find(name);
    return field != input.end() && field->is_string() ? field->get_ref<const std::string&>()
                                                     : std::string_view{};
}

std::optional<AuthStore::Credential> current_credential(const Json& input)
{
    const auto password = input.find("current_password");
    const auto pattern = input.find("current_pattern");
    const bool has_password = password != input.end();
    const bool has_pattern = pattern != input.end();
    if (has_password == has_pattern) {
        return std::nullopt;
    }
    const auto& value = has_password ? *password : *pattern;
    if (!value.is_string()) {
        return std::nullopt;
    }
    return AuthStore::Credential{has_password ? AuthStore::Method::password : AuthStore::Method::pattern,
                                 value.get_ref<const std::string&>()};
}

std::string_view pattern_state_name(AuthStore::PatternState state)
{
    switch (state) {
    case AuthStore::PatternState::available:
        return "available";
    case AuthStore::PatternState::locked:
        return "locked";
    case AuthStore::PatternState::unavailable:
        return "unavailable";
    }
    return "unavailable";
}

Json sign_in_options_data(AuthStore::SignInOptions options)
{
    return {{"pattern_state", pattern_state_name(options.pattern_state)},
            {"password_configured", options.password_configured}};
}

Json session_data(const AuthStore::Session& session)
{
    Json data = sign_in_options_data(session.options);
    data["type"] = "session";
    data["username"] = session.username;
    data["expires_at"] = session.expires_at;
    data["session_id"] = session.id;
    data["sign_in_method"] = session.options.pattern_state == AuthStore::PatternState::available ? "pattern" : "password";
    return data;
}

} // namespace

std::string panel_route(std::string_view suffix)
{
    if (suffix != "/" && !reserved_panel_route_path(suffix)) {
        throw std::logic_error("Reserve each panel route before registering it.");
    }
    std::string pattern = "((?:/[A-Za-z0-9_-]+)+)";
    for (const auto character : suffix) {
        if (std::string_view(R"(.^$|()[]{}*+?\)").find(character) != std::string_view::npos) {
            pattern += '\\';
        }
        pattern += character;
    }
    return pattern;
}

std::string user_stats_listener_origin(const PanelSettings& settings, int bound_port)
{
    if (bound_port < 1) {
        return {};
    }
    if (settings.tls) {
        return "https://" + tls_authority(settings.tls->domain, bound_port);
    }
    if (!loopback_address(settings.listen_host)) {
        return {};
    }
    const auto& address = settings.listen_host;
    const auto authority = address.find(':') == address.npos ? address : '[' + address + ']';
    return "http://" + authority + (bound_port == 80 ? std::string{} : ':' + std::to_string(bound_port));
}

bool user_stats_transport_allowed(const Request& request, const std::string& listen_host)
{
    if (request.has_header("Forwarded") || request.has_header("X-Forwarded-For") ||
        request.has_header("X-Forwarded-Host") || request.has_header("X-Forwarded-Proto") ||
        request.has_header("X-Forwarded-Port")) {
        return false;
    }
    // The plaintext exception checks the configured bind and both socket endpoints.
    return secure_transport(request) ||
           (loopback_address(listen_host) && loopback_address(request.local_addr) &&
            loopback_address(request.remote_addr) && loopback_authority(request));
}

std::function<bool()> websocket_session(const std::shared_ptr<AuthStore>& store,
                                        const std::shared_ptr<PanelDatabase>& database, const Request& request)
{
    return [store, database, token = session_cookie(request), prefix = request.matches[1].str()] {
        return prefix == database->panel_base_path() && store->session(token).has_value();
    };
}

std::string authenticated_session_id(const std::shared_ptr<AuthStore>& store, const Request& request)
{
    const auto session = store->session(session_cookie(request));
    return session ? session->id : std::string{};
}

void post_panel_json(Server& server, const std::string& route, PanelJsonHandler handler, std::size_t body_limit)
{
    server.Post(route, [handler = std::move(handler), body_limit](const Request& req, Response& res,
                                                                 const httplib::ContentReader& read) {
        std::string body;
        bool too_large = false;
        if (!read([&](const char* data, std::size_t size) {
                if (size > body_limit - body.size()) {
                    too_large = true;
                    return false;
                }
                body.append(data, size);
                return true;
            })) {
            if (too_large) {
                res.status = 413;
            }
            return;
        }
        handler(req, res, body);
    });
}

void configure_user_stats_post(Server& server, int bound_port, const UserStatsRoutes& user_stats)
{
    // Broad matcher registered after the panel POST handlers. The routing gates
    // admit only exact configured User Stats paths to this handler.
    post_panel_json(server, user_stats_post_route,
                    [read = user_stats.read, bound_port](const Request& req, Response& res, std::string_view body) {
        std::string error;
        const auto input = parse_plain_core_config_json(body, "Invalid User Stats request.", error);
        const auto token = text_field(input, "token");
        if (!error.empty() || !input.is_object() || input.size() != 1 || token.size() < 69 || token.size() > 88) {
            not_found(res);
            return;
        }
        try {
            const auto data = read(bound_port, req.path, token);
            if (data.is_null()) {
                not_found(res);
            } else {
                res.set_content(data.dump(), "application/json");
            }
        } catch (const std::exception&) {
            res.status = 503;
            res.set_content(R"({"error":"Statistics are temporarily unavailable."})", "application/json");
        }
    });
}

void configure_authenticated_routes(Server& server, const std::filesystem::path& site_dir,
                                    std::shared_ptr<AuthStore> store, std::shared_ptr<PanelDatabase> database, bool secure,
                                    const std::string& authority, const std::string& listen_host, int bound_port,
                                    const UserStatsRoutes& user_stats, bool admin)
{
    server.set_default_headers({{"Cache-Control", "no-store"},
                                {"Referrer-Policy", "same-origin"},
                                {"X-Content-Type-Options", "nosniff"},
                                {"Content-Security-Policy", "frame-ancestors 'none'; base-uri 'none'"}});
    server.set_payload_max_length(max_backup_archive_bytes);
    // Allow compression for the larger debug WebAssembly build.
    server.set_compress(false);
    server.set_static_file_compression(true);
    server.set_static_file_compression_max_length(64 * 1024 * 1024);

    // The pre-routing hook checks the configured prefix before HTTP dispatch and WebSocket upgrades.
    server.set_pre_routing_handler([store, database, secure, authority, listen_host, bound_port, user_stats, admin](
                                       const Request& req, Response& res) {
        const auto raw_path = std::string_view(req.target).substr(0, req.target.find('?'));
        if (raw_path != req.path) {
            return not_found(res);
        }
        const auto base_path = database->panel_base_path();
        const bool bootstrap = base_path.empty();
        const auto prefix = bootstrap ? panel_setup_prefix : std::string_view(base_path);
        const bool read = req.method == "GET" || req.method == "HEAD";
        const bool bootstrap_redirect = bootstrap && read && (raw_path == "/" || raw_path == "/panel");
        const bool resume_setup = !bootstrap && read && raw_path == "/" && store->setup_token_required();
        const bool entry_redirect = admin && (bootstrap_redirect || resume_setup);
        if (!admin || (!entry_redirect && !has_panel_prefix(raw_path, prefix))) {
            if (!user_stats_route_base(raw_path) || !user_stats.matches(bound_port, raw_path)) {
                return not_found(res);
            }
            set_user_stats_headers(res);
            if (req.target != raw_path || req.has_header("Upgrade") || (!read && req.method != "POST")) {
                return not_found(res);
            }
            const auto host = req.get_header_value("Host");
            if (!user_stats_transport_allowed(req, listen_host) || secure_transport(req) != secure ||
                req.get_header_value_count("Host") != 1 ||
                (secure && host != authority)) {
                return reject(res, 403);
            }
            if (read) {
                if (req.has_header("Transfer-Encoding") || req.get_header_value_u64("Content-Length") != 0) {
                    return reject(res, 413);
                }
                set_user_stats_page(res);
                return Decision::Handled;
            }
            const auto origin = (secure ? "https://" : "http://") + host;
            if (!exact_header(req, "Origin", origin) || !exact_header(req, "Content-Type", "application/json")) {
                return reject(res, 403);
            }
            if (req.get_header_value_u64("Content-Length") > max_panel_json_bytes) {
                return reject(res, 413);
            }
            res.user_data.set(request_route_key, RequestRoute::user_stats);
            return Decision::Unhandled;
        }
        const auto suffix = entry_redirect ? std::string_view{} : raw_path.substr(prefix.size());
        const bool redirect = entry_redirect || (!bootstrap && read && suffix.empty());
        const auto access = route_access(suffix, req.method, bootstrap);
        if (!redirect && access == Access::missing) {
            return not_found(res);
        }

        const auto host = req.get_header_value("Host");
        if (secure_transport(req) != secure || req.get_header_value_count("Host") != 1 ||
            (secure && host != authority)) {
            return reject(res, 403);
        }
        if (redirect) {
            auto destination = resume_setup ? std::string_view("/setup") : std::string_view("/");
            if (bootstrap_redirect) {
                destination = setup_page(store->installed(), store->session(session_cookie(req)).has_value());
            }
            res.set_redirect(std::string(prefix).append(destination), 303);
            return Decision::Handled;
        }
        const auto origin = (secure ? "https://" : "http://") + host;
        if (access == Access::websocket && !exact_header(req, "Origin", origin)) {
            return reject(res, 403);
        }
        const auto content_type = suffix == backup_prepare_route ? "application/zip" : "application/json";
        if (!read && (!exact_header(req, "Origin", origin) || !exact_header(req, "X-Wave-CSRF", "1") ||
                      !exact_header(req, "Content-Type", content_type))) {
            return reject(res, 403);
        }
        if (access != Access::entry && !(access == Access::base_path_setup && !store->installed()) &&
            !store->session(session_cookie(req))) {
            return reject(res, 401);
        }
        // JSON routes also enforce their limit while reading chunked bodies.
        const auto body_limit = suffix == backup_prepare_route    ? max_backup_archive_bytes
                                : suffix == workspace_http_route ? max_workspace_action_bytes
                                                                 : max_panel_json_bytes;
        if (req.get_header_value_u64("Content-Length") > body_limit ||
            (read && req.has_header("Transfer-Encoding"))) {
            return reject(res, 413);
        }
        if (read && suffix == sign_in_route) {
            auto options = sign_in_options_data(store->sign_in_options());
            options["theme"] = theme::preset_key(database->theme_preset());
            res.set_content(options.dump(), "application/json");
            return Decision::Handled;
        }
        res.user_data.set(request_route_key, RequestRoute::panel);
        return Decision::Unhandled;
    });

    // A handler must match the route class permitted by pre-routing. In
    // particular, no wildcard panel handler may run under a different prefix.
    server.set_pre_request_handler([database, user_stats, listen_host, bound_port, admin](const Request& req, Response& res) {
        const auto* route = res.user_data.get<RequestRoute>(request_route_key);
        if (!route) {
            return not_found(res);
        }
        const auto base = database->panel_base_path();
        const auto prefix = base.empty() ? panel_setup_prefix : std::string_view(base);
        if (*route == RequestRoute::user_stats) {
            return req.matched_route == user_stats_post_route && (!admin || !has_panel_prefix(req.path, prefix)) &&
                           user_stats.matches(bound_port, req.path) &&
                           user_stats_transport_allowed(req, listen_host)
                       ? Decision::Unhandled
                       : not_found(res);
        }
        return admin && req.matched_route != user_stats_post_route && req.matches.size() > 1 &&
                       req.matches[1].str() == prefix
                   ? Decision::Unhandled
                   : not_found(res);
    });

    if (!admin) {
        return;
    }

    const auto page = [store, secure, index = (site_dir / "index.html").string()](const Request& req, Response& res) {
        const auto prefix = req.matches[1].str();
        const auto token = session_cookie(req);
        const auto session = store->session(token);
        const bool installed = store->installed();
        const auto suffix = prefix == panel_setup_prefix ? setup_page(installed, session.has_value())
                                                       : session ? "/" : installed ? "/sign-in" : "/setup";
        const auto current = prefix + std::string(suffix);
        if (!session && !token.empty()) {
            set_cookie(res, secure, {});
        }
        if (req.target != current) {
            res.set_redirect(current, 303);
            return;
        }
        res.set_file_content(index, "text/html; charset=utf-8");
    };
    for (const auto route : page_routes) {
        server.Get(panel_route(route), page);
    }
    for (const auto& asset : site_assets) {
        server.Get(panel_route(asset.path), [file = (site_dir / asset.path.substr(1)).string(),
                                           type = std::string(asset.content_type)](const Request&, Response& res) {
            res.set_file_content(file, type);
        });
    }

    post_panel_json(server, panel_route(base_path_route),
                    [store, guard = user_stats.guard_panel_path](const Request& req, Response& res, std::string_view body) {
        const auto prefix = req.matches[1].str();
        const bool bootstrap = prefix == panel_setup_prefix;
        const auto input = Json::parse(body, nullptr, false);
        const auto value = input.find(panel_base_path_key);
        if (value == input.end() || !value->is_string() || !valid_panel_base_path(value->get_ref<const std::string&>())) {
            res.status = 400;
            return;
        }
        const auto& path = value->get_ref<const std::string&>();
        try {
            AuthStore::BasePathResult result;
            if (!guard(path, [&] {
                    result = store->update_panel_base_path(session_cookie(req),
                                                           bootstrap ? std::string_view{} : std::string_view(prefix),
                                                           path, setup_token(req));
                })) {
                res.status = 409;
                return;
            }
            switch (result) {
            case AuthStore::BasePathResult::saved:
                break;
            case AuthStore::BasePathResult::stale:
                not_found(res);
                return;
            case AuthStore::BasePathResult::unauthorized:
                res.status = 401;
                return;
            case AuthStore::BasePathResult::setup_forbidden:
                res.status = 403;
                return;
            }
        } catch (const std::runtime_error&) {
            res.status = 500;
            return;
        }
        res.set_header("Location", path + '/');
        res.status = 201;
    });

    post_panel_json(server, panel_route("/api/auth/setup"), [store](const Request& req, Response& res, std::string_view body) {
        if (store->installed()) {
            res.status = 409;
            return;
        }
        const auto input = Json::parse(body, nullptr, false);
        const auto username = text_field(input, "username");
        if (!AuthStore::valid_username(username)) {
            res.status = 400;
            return;
        }
        std::optional<std::string_view> pattern;
        if (input.contains("pattern")) {
            pattern = text_field(input, "pattern");
        }
        switch (store->setup(username, text_field(input, "password"), pattern, setup_token(req))) {
        case AuthStore::SetupResult::created:
            res.status = 201;
            break;
        case AuthStore::SetupResult::closed:
            res.status = 409;
            break;
        case AuthStore::SetupResult::forbidden:
            res.status = 403;
            break;
        case AuthStore::SetupResult::invalid_credential:
            res.status = 400;
            break;
        case AuthStore::SetupResult::weak_password:
            res.status = 422;
            break;
        }
    });

    post_panel_json(server, panel_route(sign_in_route), [store, secure](const Request&, Response& res, std::string_view body) {
        const auto input = Json::parse(body, nullptr, false);
        AuthStore::IssuedSession session;
        std::int64_t retry_after = 1;
        AuthStore::SignInResult result = AuthStore::SignInResult::invalid;
        if (const auto pattern = input.find("pattern"); pattern != input.end()) {
            if (input.size() == 1 && pattern->is_string()) {
                result = store->sign_in_pattern(pattern->get_ref<const std::string&>(), session, retry_after);
            }
        } else if (const auto username = text_field(input, "username"); AuthStore::valid_username(username)) {
            result = store->sign_in_password(username, text_field(input, "password"), session);
        }
        switch (result) {
        case AuthStore::SignInResult::accepted:
            set_cookie(res, secure, session.token, session.lifetime_seconds);
            res.status = 204;
            break;
        case AuthStore::SignInResult::invalid:
            res.status = 401;
            break;
        case AuthStore::SignInResult::busy:
            res.set_header("Retry-After", std::to_string(retry_after));
            res.status = 429;
            break;
        case AuthStore::SignInResult::pattern_unavailable:
            res.status = 423;
            break;
        }
    });

    post_panel_json(server, panel_route("/api/auth/sign-out"), [store, secure](const Request& req, Response& res, std::string_view) {
        store->sign_out(session_cookie(req));
        set_cookie(res, secure, {});
        res.status = 204;
    });

    post_panel_json(server, panel_route("/api/auth/admin"), [store, secure](const Request& req, Response& res, std::string_view body) {
        const auto input = Json::parse(body, nullptr, false);
        const auto username = text_field(input, "username");
        const auto current = current_credential(input);
        const auto password = input.find("password");
        const auto pattern = input.find("pattern");
        if (!AuthStore::valid_username(username) || !current || (password != input.end() && !password->is_string()) ||
            (pattern != input.end() && !pattern->is_null() &&
             (!pattern->is_string() || pattern->get_ref<const std::string&>().empty()))) {
            res.status = 400;
            return;
        }
        AuthStore::Changes changes{text_field(input, "password"), std::nullopt};
        if (pattern != input.end()) {
            changes.pattern = text_field(input, "pattern");
        }
        std::int64_t retry_after = 1;
        switch (store->update_admin(session_cookie(req), username, *current, changes, retry_after)) {
        case AuthStore::UpdateResult::updated:
            set_cookie(res, secure, {});
            res.status = 204;
            break;
        case AuthStore::UpdateResult::unauthorized:
            res.status = 401;
            break;
        case AuthStore::UpdateResult::invalid:
            res.status = 403;
            break;
        case AuthStore::UpdateResult::invalid_credential:
            res.status = 400;
            break;
        case AuthStore::UpdateResult::weak_password:
            res.status = 422;
            break;
        case AuthStore::UpdateResult::busy:
            res.set_header("Retry-After", std::to_string(retry_after));
            res.status = 429;
            break;
        }
    });

    server.Get(panel_route("/api/session"), [store](const Request& req, Response& res) {
        if (const auto session = store->session(session_cookie(req))) {
            res.set_content(session_data(*session).dump(), "application/json");
        } else {
            res.status = 401;
        }
    });

    server.WebSocket(panel_route(panel_socket), [store](const Request& req, httplib::ws::WebSocket& socket) {
        const auto prefix = req.matches[1].str();
        const auto token = session_cookie(req);
        const auto session = store->session(token);
        if (!session) {
            socket.close(httplib::ws::CloseStatus::PolicyViolation, "Session ended.");
            return;
        }
        if (!socket.send(session_data(*session).dump())) {
            return;
        }
        socket.set_read_timeout(1);
        std::string message;
        while (const auto path = store->monitored_panel_path(token, session->id, prefix)) {
            if (*path != prefix) {
                if (socket.send(Json{{"type", "base_path"}, {"path", *path}}.dump())) {
                    socket.close();
                }
                return;
            }
            const auto result = socket.read(message);
            if (result == httplib::ws::Text || result == httplib::ws::Binary) {
                socket.close(httplib::ws::CloseStatus::PolicyViolation, "This socket is read-only.");
                return;
            }
            if (result != httplib::ws::Timeout) {
                return;
            }
        }
        socket.close(httplib::ws::CloseStatus::PolicyViolation, "Session ended.");
    });
}

} // namespace wave
