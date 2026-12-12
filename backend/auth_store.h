#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace wave {

class PanelDatabase;

class AuthStore {
  public:
    enum class Method { password, pattern };
    enum class PatternState { unavailable, available, locked };

    struct Credential {
        Method method;
        std::string_view value;
    };

    struct SignInOptions {
        PatternState pattern_state = PatternState::unavailable;
        bool password_configured = false;
    };

    struct Changes {
        std::string_view password;
        // An omitted pattern preserves the hash. An empty value removes it.
        std::optional<std::string_view> pattern;
    };

    struct Session {
        std::string username;
        std::int64_t expires_at;
        std::string id;
        SignInOptions options;
    };

    struct IssuedSession {
        std::string token;
        int lifetime_seconds = 0;
    };

    enum class SetupResult {
        created,
        closed,
        forbidden,
        invalid_credential,
        weak_password
    };
    enum class SignInResult {
        accepted,
        invalid,
        busy,
        pattern_unavailable
    };
    enum class UpdateResult {
        updated,
        invalid,
        invalid_credential,
        weak_password,
        unauthorized,
        busy
    };
    enum class BasePathResult {
        saved,
        stale,
        unauthorized,
        setup_forbidden
    };

    explicit AuthStore(std::shared_ptr<PanelDatabase> database);
    ~AuthStore();

    bool installed() const;
    bool setup_token_required() const;
    SignInOptions sign_in_options() const;
    static bool valid_username(std::string_view username);
    SetupResult setup(std::string_view username, std::string_view password, std::optional<std::string_view> pattern,
                      std::string_view setup_token);
    SignInResult sign_in_password(std::string_view username, std::string_view password, IssuedSession& session);
    SignInResult sign_in_pattern(std::string_view pattern, IssuedSession& session, std::int64_t& retry_after);
    std::optional<Session> session(std::string_view token) const;
    std::optional<std::string> monitored_panel_path(std::string_view token, std::string_view session_id,
                                                   std::string_view connected_path) const;
    void sign_out(std::string_view token);
    UpdateResult update_admin(std::string_view token, std::string_view username, Credential current,
                              Changes changes, std::int64_t& retry_after);
    BasePathResult update_panel_base_path(std::string_view token, std::string_view previous,
                                         std::string_view path, std::string_view setup_token);
    static void validate_admin_backup(const nlohmann::json& admins);
    static void validate_database(const nlohmann::json& database);
    bool restore_admin(const nlohmann::json& admins, std::string_view session_id, std::string_view restored_base_path,
                       const std::function<void(const nlohmann::json& local_auth_state)>& commit);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace wave
