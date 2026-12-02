#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace wave {

struct UserShareQr {
    int size = 0;
    std::vector<std::uint8_t> modules;
};

std::optional<UserShareQr> encode_user_share_qr(std::string_view text);
float user_share_qr_side(const UserShareQr& qr, float available_width);
void render_user_share_qr(const UserShareQr& qr, float side);
void download_user_share_qr(const UserShareQr& qr);
int copy_user_share_qr(const UserShareQr& qr);

} // namespace wave
