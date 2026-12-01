#pragma once

#include <nlohmann/json_fwd.hpp>

#include <string_view>

namespace httplib {
struct Response;
}

namespace wave {

void set_user_stats_headers(httplib::Response& response);
void set_user_stats_page(httplib::Response& response);
nlohmann::json user_stats_data(const nlohmann::json& account, std::string_view user_id, bool live);

} // namespace wave
