#pragma once

#include "pattern_enrollment.h"

#include <array>
#include <string>

namespace wave {

class AuthSession;

enum class EntryPage {
    checking,
    workspace,
    sign_in,
    setup,
    base_path
};

struct EntryViewState {
    enum class SetupStep {
        credentials,
        pattern_offer,
        pattern_enrollment
    };

    EntryPage page = EntryPage::checking;
    SetupStep setup_step = SetupStep::credentials;
    std::string message;
    std::array<char, 65> username{};
    std::array<char, 257> password{};
    bool checking_sign_in = false;
    bool use_password = false;
    bool pattern_sign_in = false;
    bool scroll_to_form_top = false;
    view::PatternInput pattern;
    view::PatternEnrollment enrollment;
    std::string base_path = "/panel";
};

void render_entry(EntryViewState& state, AuthSession& session, float entry_top);
std::string describe_entry(const EntryViewState& state);

} // namespace wave
