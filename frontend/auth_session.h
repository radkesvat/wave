#pragma once

#include "panel_theme.h"

#include <nlohmann/json_fwd.hpp>

#include <string>

namespace wave {

inline constexpr char new_password_requirements[] =
    "Use at least 6 characters, including a letter A–Z or a–z and a digit 0–9. Symbols are optional.";
inline constexpr char base_path_format_error[] =
    "Enter a path such as /panel with a leading slash and no trailing slash.";
inline constexpr char pattern_locked_message[] = "Pattern sign-in is locked. Use your username and password.";

enum class PatternState {
    unavailable,
    available,
    locked
};

class AuthSession {
  public:
    enum class Page {
        checking,
        setup,
        sign_in,
        panel,
        base_path
    };
    enum class Action {
        setup,
        sign_in,
        sign_out,
        update_administrator,
        base_path
    };

    void start();
    void submit(Action action, const nlohmann::json& input);
    void request_failed(int status, int retry_seconds);
    void set_sign_in_options(PatternState pattern, bool password_configured,
                             theme::Preset preset = theme::Preset::standard);
    void set_identity(const char* username, const char* session_id, PatternState pattern,
                      bool password_configured);

    Page page() const
    {
        return page_;
    }
    bool pending() const
    {
        return pending_;
    }
    const std::string& error() const
    {
        return error_;
    }
    Action action() const
    {
        return action_;
    }
    void clear_error()
    {
        error_.clear();
    }
    const std::string& username() const
    {
        return username_;
    }
    const std::string& session_id() const
    {
        return session_id_;
    }
    const std::string& base_path() const
    {
        return base_path_;
    }
    bool checking_sign_in_options() const
    {
        return checking_sign_in_options_;
    }
    PatternState pattern_state() const
    {
        return pattern_state_;
    }
    bool password_configured() const
    {
        return password_configured_;
    }
    theme::Preset sign_in_theme() const
    {
        return sign_in_theme_;
    }

  private:
    Page page_ = Page::checking;
    Action action_ = Action::sign_in;
    PatternState pattern_state_ = PatternState::unavailable;
    theme::Preset sign_in_theme_ = theme::Preset::standard;
    bool password_configured_ = true;
    bool checking_sign_in_options_ = false;
    bool pending_ = false;
    bool submitted_pattern_ = false;
    bool submitted_current_pattern_ = false;
    std::string error_;
    std::string username_;
    std::string session_id_;
    std::string base_path_;
};

} // namespace wave
