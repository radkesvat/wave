#include "user_share_qr.h"

#include "imgui.h"
#include "qrcodegen.hpp"

#include <algorithm>
#include <cmath>
#include <emscripten.h>

namespace wave {
namespace {

constexpr int quiet_zone = 4;
constexpr std::size_t max_qr_bytes = 2331; // Version 40, byte mode, medium error correction.

// clang-format off
EM_JS(int, export_qr_png, (const std::uint8_t* modules, int size, int border, bool copy), {
    const scale = 6;
    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = (size + 2 * border) * scale;
    const context = canvas.getContext('2d');
    if (!context) return 0;
    context.fillStyle = '#fff';
    context.fillRect(0, 0, canvas.width, canvas.height);
    context.fillStyle = '#000';
    for (let y = 0; y < size; ++y) {
        for (let x = 0; x < size; ++x) {
            if (HEAPU8[modules + y * size + x]) {
                context.fillRect((x + border) * scale, (y + border) * scale, scale, scale);
            }
        }
    }
    if (copy) return Module['requestClipboardPictureCopy'](canvas);
    const link = document.createElement('a');
    link.download = 'user-qr.png';
    link.href = canvas.toDataURL('image/png');
    link.click();
    return 0;
});
// clang-format on

} // namespace

std::optional<UserShareQr> encode_user_share_qr(std::string_view text)
{
    using qrcodegen::QrCode;
    using qrcodegen::QrSegment;
    if (text.empty() || text.size() > max_qr_bytes) {
        return std::nullopt;
    }
    try {
        // UTF-8 ECI preserves non-ASCII text in readers that implement the QR byte-mode default.
        std::vector<QrSegment> segments;
        if (std::ranges::any_of(text, [](unsigned char ch) { return ch >= 128; })) {
            segments.push_back(QrSegment::makeEci(26));
        }
        segments.push_back(QrSegment::makeBytes({text.begin(), text.end()}));
        const auto code = QrCode::encodeSegments(segments, QrCode::Ecc::MEDIUM);
        UserShareQr qr{code.getSize(), {}};
        qr.modules.reserve(qr.size * qr.size);
        for (int y = 0; y < qr.size; ++y) {
            for (int x = 0; x < qr.size; ++x) {
                qr.modules.push_back(code.getModule(x, y));
            }
        }
        return qr;
    } catch (const qrcodegen::data_too_long&) {
        return std::nullopt;
    }
}

float user_share_qr_side(const UserShareQr& qr, float available_width)
{
    const int modules_wide = qr.size + 2 * quiet_zone;
    const float limit = std::clamp(available_width, 0.0f, 270.0f);
    return limit >= modules_wide ? modules_wide * std::floor(limit / modules_wide) : limit;
}

void render_user_share_qr(const UserShareQr& qr, float side)
{
    if (side <= 0) {
        return;
    }
    const float available = ImGui::GetContentRegionAvail().x;
    const float scale = side / (qr.size + 2 * quiet_zone);
    const auto cursor = ImGui::GetCursorScreenPos();
    const ImVec2 origin{std::floor(cursor.x + (available - side) / 2), std::floor(cursor.y)};
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, {origin.x + side, origin.y + side}, IM_COL32_WHITE);
    for (int y = 0; y < qr.size; ++y) {
        const float top = origin.y + (y + quiet_zone) * scale;
        for (int x = 0; x < qr.size;) {
            if (!qr.modules[y * qr.size + x]) {
                ++x;
                continue;
            }
            const float left = origin.x + (x + quiet_zone) * scale;
            do {
                ++x;
            } while (x < qr.size && qr.modules[y * qr.size + x]);
            draw->AddRectFilled({left, top}, {origin.x + (x + quiet_zone) * scale, top + scale},
                                IM_COL32_BLACK);
        }
    }
    ImGui::Dummy({side, side});
}

void download_user_share_qr(const UserShareQr& qr)
{
    export_qr_png(qr.modules.data(), qr.size, quiet_zone, false);
}

int copy_user_share_qr(const UserShareQr& qr)
{
    return export_qr_png(qr.modules.data(), qr.size, quiet_zone, true);
}

} // namespace wave
