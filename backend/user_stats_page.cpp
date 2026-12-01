#include "user_stats_page.h"

#include "user_stats_markup.h"
#include "waterwall_users.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <openssl/rand.h>

#include <array>
#include <string>

namespace wave {
namespace {

using Json = nlohmann::json;

const Json& field(const Json& object, std::string_view key)
{
    static const Json missing = nullptr;
    const auto value = object.find(key);
    return value == object.end() ? missing : *value;
}

Json counter(const Json& object, std::string_view key)
{
    const auto& value = field(object, key);
    const auto* text = value.get_ptr<const std::string*>();
    return text && (*text == "0" || valid_waterwall_user_id(*text)) ? value : Json(nullptr);
}

constexpr std::string_view nonce_placeholder = "WAVE_USER_STATS_CSP_NONCE";
constexpr std::string_view content_security_policy = "default-src 'none'; frame-ancestors 'none'; "
                                                     "base-uri 'none'; form-action 'none'";

std::string random_nonce()
{
    std::array<unsigned char, 16> bytes;
    if (RAND_bytes(bytes.data(), bytes.size()) != 1) {
        return {};
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string nonce;
    nonce.reserve(2 * bytes.size());
    for (const auto byte : bytes) {
        nonce.push_back(hex[byte >> 4]);
        nonce.push_back(hex[byte & 15]);
    }
    return nonce;
}

void replace_header(httplib::Response& response, const char* name, const std::string& value)
{
    response.headers.erase(name);
    response.set_header(name, value);
}

} // namespace

void set_user_stats_headers(httplib::Response& response)
{
    replace_header(response, "Cache-Control", "private, no-store");
    replace_header(response, "Referrer-Policy", "no-referrer");
    replace_header(response, "X-Content-Type-Options", "nosniff");
    replace_header(response, "X-Robots-Tag", "noindex, nofollow");
    replace_header(response, "Content-Security-Policy", std::string(content_security_policy));
}

void set_user_stats_page(httplib::Response& response)
{
    set_user_stats_headers(response);
    const auto nonce = random_nonce();
    if (nonce.empty()) {
        response.status = 503;
        response.set_content("User Stats is temporarily unavailable.", "text/plain; charset=utf-8");
        return;
    }

    std::string page(user_stats_markup);
    for (auto position = page.find(nonce_placeholder); position != page.npos;
         position = page.find(nonce_placeholder, position + nonce.size())) {
        page.replace(position, nonce_placeholder.size(), nonce);
    }
    replace_header(response, "Content-Security-Policy",
                   std::string(content_security_policy) + "; script-src 'nonce-" + nonce +
                       "'; style-src 'nonce-" + nonce + "'; connect-src 'self'");
    response.set_content(std::move(page), "text/html; charset=utf-8");
}

Json user_stats_data(const Json& account, std::string_view user_id, bool live)
{
    if (!valid_waterwall_user_id(user_id) || field(account, "id") != user_id) {
        return nullptr;
    }
    const auto& usage = field(field(account, "stats"), "traffic");
    const auto& quota = field(field(account, "limit"), "traffic");
    const auto& enabled = field(account, "enabled");
    // WaterWall's usage counters have no calendar period, even when read live.
    return {{"source", live ? "live" : "saved"},
            {"enabled", enabled.is_boolean() ? enabled : Json(nullptr)},
            {"current_month", nullptr},
            {"traffic", {{"upload", counter(usage, "up")}, {"download", counter(usage, "down")}}},
            {"quota",
             {{"upload", counter(quota, "up")},
              {"download", counter(quota, "down")},
              {"total", counter(quota, "total")}}}};
}

} // namespace wave
