#include "entry_view.h"

#include "auth_session.h"
#include "browser_ui.h"
#include "dialog.h"
#include "panel_base_path.h"
#include "view_helpers.h"

#include <emscripten.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string_view>

namespace wave {
namespace {

using theme::Color;

constexpr char entry_popup[] = "###Entry dialog";
constexpr char checking_message[] = "Checking the session…";
constexpr char checking_sign_in_message[] = "Checking sign-in methods…";
constexpr float entry_dialog_width = 500.0f;
constexpr float pattern_sign_in_scale = 1.3f;
constexpr char setup_username_help[] =
    "Use up to 64 letters, digits, dots, underscores, or hyphens for the username. "
    "Use this username with your password. Usernames are case-sensitive.";
const std::string setup_password_help = std::string(new_password_requirements) +
                                        " Wave checks for common passwords. A longer passphrase can help.";

EM_JS(bool, prefers_reduced_motion, (), {
    if (!Module['entryMotionPreference']) {
        Module['entryMotionPreference'] = matchMedia('(prefers-reduced-motion: reduce)');
    }
    return Module['entryMotionPreference'].matches;
});

struct WaveBand {
    float center;
    float amplitude;
    float frequency;
    float slope;
    float phase;
    float speed;
    ImU32 left_color;
    ImU32 right_color;
};

void draw_sign_in_background(float top)
{
    const auto viewport = ImGui::GetIO().DisplaySize;
    const float height = viewport.y - top;
    if (viewport.x < 1 || height < 1) {
        return;
    }

    constexpr std::array bands{
        WaveBand{0.35f, 0.115f, 0.91f, 0.16f, 0.55f, 0.29f, IM_COL32(105, 83, 220, 255),
                 IM_COL32(176, 128, 232, 255)},
        WaveBand{0.56f, 0.16f, 1.02f, -0.19f, 2.30f, -0.23f, IM_COL32(86, 133, 248, 255),
                 IM_COL32(86, 216, 224, 255)},
        WaveBand{0.73f, 0.10f, 0.83f, -0.09f, 4.10f, 0.19f, IM_COL32(107, 80, 192, 255),
                 IM_COL32(238, 140, 126, 255)},
    };
    const float time = prefers_reduced_motion() ? 0.0f : static_cast<float>(ImGui::GetTime());
    const float scale = std::clamp(viewport.x / 700.0f, 0.55f, 1.0f);
    const float spacing = std::clamp(height * 0.023f, 6.0f, 18.0f);
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect({0, top}, viewport, true);
    draw->AddRectFilledMultiColor({0, top}, viewport, IM_COL32(33, 20, 63, 32), IM_COL32(21, 34, 69, 44),
                                  IM_COL32(44, 28, 58, 72), IM_COL32(18, 32, 66, 76));

    std::array<ImVec2, 113> points;
    for (const auto& band : bands) {
        const float phase = band.phase + time * band.speed;
        const auto stroke = [&](float width, int opacity) {
            const int first = draw->VtxBuffer.Size;
            draw->AddPolyline(points.data(), static_cast<int>(points.size()),
                              IM_COL32(255, 255, 255, opacity), width);
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, first, draw->VtxBuffer.Size, {0, top},
                                                          {viewport.x, top}, band.left_color,
                                                          band.right_color);
        };
        for (int strand = -2; strand <= 2; ++strand) {
            for (std::size_t i = 0; i < points.size(); ++i) {
                const float x = static_cast<float>(i) / (points.size() - 1);
                const float angle = x * 2 * IM_PI * band.frequency;
                const float wave = std::sin(angle + phase + strand * 0.12f) +
                                   0.22f * std::sin(angle * 1.65f - phase * 0.66f + strand * 0.15f);
                const float y = band.center + band.slope * (x - 0.5f) + band.amplitude * scale * wave;
                points[i] = {x * viewport.x, top + height * y + spacing * strand};
            }
            if (strand == 0) {
                stroke(24.0f * scale, 7);
                stroke(9.0f * scale, 15);
                stroke(1.8f, 120);
            } else {
                stroke(1.0f, strand == -1 || strand == 1 ? 58 : 34);
            }
        }
    }
    draw->PopClipRect();
}

const char* title(EntryPage page)
{
    switch (page) {
    case EntryPage::base_path:
        return "Panel base path";
    case EntryPage::setup:
        return "Set up administrator";
    default:
        return "Sign in to Wave";
    }
}

void change_setup_step(EntryViewState& state, EntryViewState::SetupStep step)
{
    state.setup_step = step;
    state.enrollment.reset();
    state.scroll_to_form_top = true;
}

void change_sign_in_mode(EntryViewState& state, AuthSession& session, bool use_password)
{
    state.use_password = use_password;
    state.pattern_sign_in = !use_password;
    state.password.fill('\0');
    state.pattern.reset();
    state.scroll_to_form_top = true;
    session.clear_error();
}

} // namespace

void render_entry(EntryViewState& state, AuthSession& session, float entry_top)
{
    using SetupStep = EntryViewState::SetupStep;
    const bool signing_in = state.page == EntryPage::sign_in;
    state.checking_sign_in = signing_in && session.checking_sign_in_options();
    if (state.page == EntryPage::checking || state.checking_sign_in) {
        const char* message = state.checking_sign_in ? checking_sign_in_message : checking_message;
        const auto viewport = visible_canvas();
        const auto size = ImGui::CalcTextSize(message);
        const float top = std::max(viewport.top, entry_top);
        ImGui::GetWindowDrawList()->AddText(
            {viewport.left + std::max(0.0f, (viewport.width - size.x) * 0.5f),
             top + std::max(0.0f, (viewport.top + viewport.height - top - size.y) * 0.5f)},
            theme::packed(Color::secondary_text), message);
        return;
    }
    if (signing_in) {
        draw_sign_in_background(entry_top);
    }

    if (!ImGui::IsPopupOpen(entry_popup)) {
        ImGui::OpenPopup(entry_popup);
    }
    const bool setup = state.page == EntryPage::setup;
    const bool choosing_path = state.page == EntryPage::base_path;
    const bool offer = setup && state.setup_step == SetupStep::pattern_offer;
    const bool enrolling = setup && state.setup_step == SetupStep::pattern_enrollment;
    const bool pattern_available = signing_in && session.pattern_state() == PatternState::available;
    const bool sign_in_with_pattern = pattern_available && !state.use_password;
    const bool password_fallback = sign_in_with_pattern && session.password_configured();
    const bool pattern_fallback = pattern_available && state.use_password;
    state.pattern_sign_in = sign_in_with_pattern;
    const std::string caption = std::string(title(state.page)) + entry_popup;
    const bool pending = session.pending();
    const auto ready = [&] {
        if (choosing_path) {
            return !state.base_path.empty();
        }
        return state.username.front() && state.password.front() &&
               (!enrolling || state.enrollment.confirmed());
    };
    std::string feedback = pending ? std::string{} : session.error();
    if (!pending && signing_in && feedback.empty() && session.pattern_state() == PatternState::locked) {
        feedback = pattern_locked_message;
    }
    const bool new_error = !feedback.empty() && feedback != state.message;
    const char* action_label = choosing_path ? "Save base path" : setup ? "Continue" : "Sign in";
    std::array<DialogAction, 3> actions{{{action_label, pending || !ready()}}};
    std::size_t action_count = 1;
    if (offer) {
        actions = {{{"Back", pending}, {"Skip for now", pending}, {"Set up pattern", pending}}};
        action_count = 3;
    } else if (enrolling) {
        actions = {{{"Back", pending},
                    {"Reset", pending || !state.enrollment.can_reset()},
                    {"Create administrator", pending || !ready()}}};
        action_count = 3;
    } else if (sign_in_with_pattern) {
        actions[0] = {"Use username and password", pending};
        action_count = password_fallback ? 1 : 0;
    } else if (pattern_fallback) {
        actions[1] = actions[0];
        actions[0] = {"Use pattern", pending};
        action_count = 2;
    }
    const float dialog_width =
        sign_in_with_pattern ? entry_dialog_width * pattern_sign_in_scale : entry_dialog_width;
    Dialog dialog(caption.c_str(), dialog_width, std::span(actions).first(action_count),
                  {.entry_top = entry_top,
                   .busy = pending,
                   .footer_error = setup ? std::string_view{} : feedback,
                   .reveal_footer_error = !setup && new_error});
    if (!dialog) {
        return;
    }

    if (state.scroll_to_form_top) {
        ImGui::SetScrollY(0);
        state.scroll_to_form_top = false;
    }
    constexpr auto enter_submits = ImGuiInputTextFlags_EnterReturnsTrue;
    ImGui::BeginDisabled(pending);
    bool enter = false;
    if (choosing_path) {
        ImGui::TextUnformatted("Base path");
        view::help_marker("Use a path such as /panel or /admin/wave. Segments can contain letters, digits, "
                          "hyphens, and underscores.");
        ImGui::SetNextItemWidth(-1);
        enter = ImGui::InputText("##base path", &state.base_path, enter_submits);
    } else if (offer) {
        ImGui::TextUnformatted("Enable pattern sign-in?");
        view::wrapped(view::pattern_sign_in_help, Color::secondary_text);
        view::wrapped(view::pattern_confirmation_help, Color::secondary_text);
    } else if (enrolling) {
        view::render_pattern_enrollment(state.enrollment, dialog.body_height_limit());
    } else if (sign_in_with_pattern) {
        ImGui::TextUnformatted("Draw your pattern");
        // Leave room for the label and hint when the viewport is short.
        const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
        const float hint_height =
            ImGui::CalcTextSize(view::pattern_minimum_prompt.c_str(), nullptr, false, width).y;
        const float board_height = dialog.body_height_limit() - ImGui::GetTextLineHeightWithSpacing() -
                                   hint_height - ImGui::GetStyle().ItemSpacing.y;
        const float board_size = std::clamp(board_height, 160.0f, view::large_pattern_board_size);
        view::pattern_input("##Sign-in pattern", state.pattern,
                            {.max_size = board_size, .feedback = view::PatternInputFeedback::sign_in});
        if (!password_fallback) {
            view::wrapped("Add a password in Settings after signing in to enable password fallback.",
                          Color::secondary_text);
        }
    } else {
        const bool username_enter =
            view::edit("Username", state.username, "", enter_submits, setup ? setup_username_help : "");
        const bool password_enter =
            view::edit("Password", state.password, "", enter_submits | ImGuiInputTextFlags_Password,
                       setup ? std::string_view(setup_password_help) : std::string_view{});
        enter = username_enter || password_enter;
    }
    ImGui::EndDisabled();

    if (setup && !feedback.empty()) {
        view::wrapped(feedback, Color::error);
        if (new_error) {
            ImGui::SetScrollHereY(1);
        }
    }
    const int action = dialog.footer();
    if (!pending) {
        if (setup) {
            if ((offer || enrolling) && action == 0) {
                change_setup_step(state, offer ? SetupStep::credentials : SetupStep::pattern_offer);
            } else if (offer && action == 2) {
                change_setup_step(state, SetupStep::pattern_enrollment);
            } else if (enrolling && action == 1) {
                state.enrollment.reset();
                state.scroll_to_form_top = true;
            } else if (!offer && !enrolling && ready() && (action == 0 || enter)) {
                session.clear_error();
                change_setup_step(state, SetupStep::pattern_offer);
            } else if ((offer && action == 1) || (enrolling && action == 2 && ready())) {
                view::Json request{{"username", state.username.data()}, {"password", state.password.data()}};
                if (enrolling) {
                    request["pattern"] = state.enrollment.input.pattern();
                }
                session.submit(AuthSession::Action::setup, request);
                state.password.fill('\0');
                change_setup_step(state, SetupStep::credentials);
            }
        } else if (sign_in_with_pattern) {
            if (password_fallback && action == 0) {
                change_sign_in_mode(state, session, true);
            } else if (state.pattern.ready()) {
                session.submit(AuthSession::Action::sign_in, {{"pattern", state.pattern.pattern()}});
                state.pattern.reset();
            }
        } else if (pattern_fallback && action == 0) {
            change_sign_in_mode(state, session, false);
        } else if (ready() && (action == (pattern_fallback ? 1 : 0) || enter)) {
            if (choosing_path) {
                session.submit(AuthSession::Action::base_path, {{panel_base_path_key, state.base_path}});
            } else {
                session.submit(AuthSession::Action::sign_in,
                               {{"username", state.username.data()}, {"password", state.password.data()}});
                state.password.fill('\0');
            }
        }
    }
    state.message = session.pending() ? busy_description : session.error();
    if (state.message.empty() && signing_in && session.pattern_state() == PatternState::locked) {
        state.message = pattern_locked_message;
    }
}

std::string describe_entry(const EntryViewState& state)
{
    if (state.page == EntryPage::checking) {
        return checking_message;
    }
    if (state.checking_sign_in) {
        return checking_sign_in_message;
    }
    std::string result = title(state.page);
    result += '.';
    if (state.page == EntryPage::setup && state.setup_step == EntryViewState::SetupStep::pattern_offer) {
        result += " Pattern sign-in offer.";
        result += ' ';
        result += view::pattern_sign_in_help;
        result += ' ';
        result += view::pattern_confirmation_help;
    }
    if (state.pattern_sign_in || (state.page == EntryPage::setup &&
                                  state.setup_step == EntryViewState::SetupStep::pattern_enrollment)) {
        result += " Pattern sign-in.";
        if (state.page == EntryPage::setup) {
            result += ' ';
            result += state.enrollment.description();
        }
    }
    if (!state.message.empty()) {
        result += ' ' + state.message;
    }
    return result;
}

} // namespace wave
