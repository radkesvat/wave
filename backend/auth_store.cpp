#include "auth_store.h"

#include "auth_pattern.h"
#include "panel_settings.h"

#include <argon2.h>
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <zxcvbn.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace wave {
namespace {

using Json = nlohmann::json;
using Method = AuthStore::Method;
using PatternState = AuthStore::PatternState;
using namespace std::chrono_literals;

constexpr std::size_t max_sessions = 16;
constexpr std::size_t secret_size = 64;
constexpr std::size_t session_id_size = 32;
constexpr double minimum_password_strength_bits = 20.0;
constexpr std::size_t max_pattern_attempts = 5;
constexpr int max_pattern_failures = 30;
constexpr auto pattern_window = 60s;
constexpr auto pattern_window_ms = std::chrono::duration_cast<std::chrono::milliseconds>(pattern_window).count();

bool valid_password_input(std::string_view password)
{
    if (password.size() > 256 || password.find_first_not_of(' ') == password.npos) {
        return false;
    }
    return std::ranges::none_of(password, [](unsigned char byte) { return byte < 0x20 || byte == 0x7f; });
}

bool valid_new_password_shape(std::string_view password)
{
    if (!valid_password_input(password)) {
        return false;
    }
    // The JSON parser validates UTF-8. Each byte outside the continuation
    // range starts one code point.
    const auto characters = std::ranges::count_if(password, [](unsigned char byte) {
        return (byte & 0xc0) != 0x80;
    });
    return characters >= 6 &&
           password.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != password.npos &&
           password.find_first_of("0123456789") != password.npos;
}

bool strong_password(std::string_view username, std::string_view password)
{
    const std::string account(username);
    const std::string candidate(password);
    const char* dictionary[] = {account.c_str(), "wave", "waterwall", nullptr};
    return ZxcvbnMatch(candidate.c_str(), dictionary, nullptr) >= minimum_password_strength_bits;
}

std::string hex(const unsigned char* data, std::size_t size)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(2 * size);
    for (std::size_t i = 0; i < size; ++i) {
        result += digits[data[i] >> 4];
        result += digits[data[i] & 15];
    }
    return result;
}

std::string random_hex(std::size_t byte_count)
{
    std::array<unsigned char, 32> buffer{};
    if (RAND_bytes(buffer.data(), static_cast<int>(byte_count)) != 1) {
        throw std::runtime_error("Cannot generate authentication secrets.");
    }
    return hex(buffer.data(), byte_count);
}

bool is_hex(std::string_view value, std::size_t size)
{
    return value.size() == size && value.find_first_not_of("0123456789abcdef") == value.npos;
}

bool secret_equal(std::string_view left, std::string_view right)
{
    return left.size() == right.size() && CRYPTO_memcmp(left.data(), right.data(), left.size()) == 0;
}

std::int64_t unix_time()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::int64_t unix_milliseconds()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string hash_credential(std::string_view value)
{
    constexpr std::uint32_t memory_kib = 64 * 1024;
    constexpr std::uint32_t passes = 3;
    constexpr std::uint32_t lanes = 4;
    constexpr std::uint32_t hash_bytes = 32;
    std::array<unsigned char, 16> salt{};
    if (RAND_bytes(salt.data(), salt.size()) != 1) {
        throw std::runtime_error("Cannot generate a credential salt.");
    }
    std::string encoded(argon2_encodedlen(passes, memory_kib, lanes, salt.size(), hash_bytes, Argon2_id),
                        '\0');
    if (argon2id_hash_encoded(passes, memory_kib, lanes, value.data(), value.size(), salt.data(),
                              salt.size(), hash_bytes, encoded.data(), encoded.size()) != ARGON2_OK) {
        throw std::runtime_error("Cannot hash the administrator credential.");
    }
    encoded.resize(encoded.find('\0'));
    return encoded;
}

bool valid_credential_hash(std::string_view encoded)
{
    constexpr std::string_view prefix = "$argon2id$v=19$m=";
    if (!encoded.starts_with(prefix)) {
        return false;
    }
    encoded.remove_prefix(prefix.size());
    const auto read_parameter = [&](std::string_view delimiter) {
        const auto separator = encoded.find(delimiter);
        if (separator == encoded.npos || separator == 0 || encoded.front() == '0') {
            return 0u;
        }
        unsigned int value = 0;
        const auto end = encoded.data() + separator;
        const auto parsed = std::from_chars(encoded.data(), end, value);
        encoded.remove_prefix(separator + delimiter.size());
        return parsed.ec == std::errc{} && parsed.ptr == end ? value : 0u;
    };
    const auto memory = read_parameter(",t=");
    const auto passes = read_parameter(",p=");
    const auto lanes = read_parameter("$");
    if (lanes == 0 || lanes > 16 || memory < 8 * lanes || memory > 256 * 1024 || passes == 0 || passes > 10) {
        return false;
    }
    const auto separator = encoded.find('$');
    if (separator == encoded.npos) {
        return false;
    }
    const auto salt = encoded.substr(0, separator);
    const auto digest = encoded.substr(separator + 1);
    const auto base64 = [](std::string_view value, std::size_t minimum) {
        constexpr std::string_view alphabet =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        if (value.size() < minimum || value.size() > 86 || value.find_first_not_of(alphabet) != value.npos) {
            return false;
        }
        const auto tail = alphabet.find(value.back());
        switch (value.size() % 4) {
        case 1:
            return false;
        case 2:
            return tail % 16 == 0;
        case 3:
            return tail % 4 == 0;
        default:
            return true;
        }
    };
    return base64(salt, 11) && base64(digest, 22);
}

bool verify_credential(std::string_view value, const std::string& hash)
{
    return argon2id_verify(hash.c_str(), value.data(), value.size()) == ARGON2_OK;
}

std::string base64url(std::string_view value)
{
    std::string result(4 * ((value.size() + 2) / 3) + 1, '\0');
    const auto size =
        EVP_EncodeBlock(reinterpret_cast<unsigned char*>(result.data()),
                        reinterpret_cast<const unsigned char*>(value.data()), static_cast<int>(value.size()));
    result.resize(static_cast<std::size_t>(size));
    std::ranges::replace(result, '+', '-');
    std::ranges::replace(result, '/', '_');
    result.erase(result.find_last_not_of('=') + 1);
    return result;
}

std::string make_jwt(std::string_view key, std::string_view username, std::string_view id,
                     std::int64_t expiry)
{
    const Json claims{{"exp", expiry}, {"iss", "wave"}, {"jti", id}, {"sub", username}};
    auto token = base64url(R"({"alg":"HS256","typ":"JWT"})") + '.' + base64url(claims.dump());
    std::array<unsigned char, EVP_MAX_MD_SIZE> signature{};
    unsigned int size = 0;
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
              reinterpret_cast<const unsigned char*>(token.data()), token.size(), signature.data(), &size)) {
        throw std::runtime_error("Cannot sign authentication session.");
    }
    token += '.' + base64url({reinterpret_cast<const char*>(signature.data()), size});
    return token;
}

std::string text(const Json& value, std::string_view key)
{
    const auto item = value.find(key);
    return item != value.end() && item->is_string() ? item->get<std::string>() : std::string{};
}

std::int64_t number(const Json& value, const char* key)
{
    const auto item = value.find(key);
    return item != value.end() && item->is_number_integer() ? item->get<std::int64_t>() : 0;
}

struct SessionRecord {
    std::string id;
    std::int64_t expires_at;
    std::string token;
};

struct Admin {
    std::string username;
    std::string password_hash;
    std::string pattern_hash;
    std::string jwt_key;
    std::vector<SessionRecord> sessions;
    std::vector<std::int64_t> pattern_attempts;
    int pattern_failures = 0;

    AuthStore::SignInOptions sign_in_options() const
    {
        const bool password_configured = !password_hash.empty();
        if (pattern_hash.empty()) {
            return {PatternState::unavailable, password_configured};
        }
        return {password_configured && pattern_failures >= max_pattern_failures ? PatternState::locked
                                                                               : PatternState::available,
                password_configured};
    }

    SessionRecord record(std::string id, std::int64_t expiry) const
    {
        auto token = make_jwt(jwt_key, username, id, expiry);
        return {std::move(id), expiry, std::move(token)};
    }

    auto find_session(std::string_view token) const
    {
        const auto now = unix_time();
        // Accept only an exact match to a JWT signed from a persisted, unexpired
        // session record.
        return std::ranges::find_if(sessions, [&](const auto& record) {
            return record.expires_at > now && secret_equal(record.token, token);
        });
    }

    Json credential() const
    {
        Json fields = {{"username", username}};
        if (!password_hash.empty()) {
            fields["password"] = password_hash;
        }
        if (!pattern_hash.empty()) {
            fields["pattern"] = pattern_hash;
        }
        return fields;
    }

    Json state() const
    {
        auto records = Json::array();
        for (const auto& entry : sessions) {
            records.push_back({{"id", entry.id}, {"expires_at", entry.expires_at}});
        }
        Json state = {{"jwt_key", jwt_key}, {"sessions", std::move(records)}};
        if (!pattern_hash.empty()) {
            state["pattern_attempts"] = pattern_attempts;
            state["pattern_failures"] = pattern_failures;
        }
        return state;
    }
};

Admin read_admin_identity(const Json& entry, const char* error)
{
    const bool has_password = entry.contains("password");
    const bool has_pattern = entry.contains("pattern");
    Admin admin;
    admin.username = text(entry, "username");
    admin.password_hash = text(entry, "password");
    admin.pattern_hash = text(entry, "pattern");
    if ((!has_password && !has_pattern) || !AuthStore::valid_username(admin.username) ||
        (has_password && !valid_credential_hash(admin.password_hash)) ||
        (has_pattern && !valid_credential_hash(admin.pattern_hash))) {
        throw std::runtime_error(error);
    }
    return admin;
}

Admin read_backup_admin(const Json& admins)
{
    constexpr auto error =
        "A Wave panel backup requires one administrator with a username and Argon2id credential hashes.";
    if (!admins.is_array() || admins.size() != 1 || !admins.front().is_object() ||
        admins.front().size() != 1u + admins.front().contains("password") + admins.front().contains("pattern")) {
        throw std::runtime_error(error);
    }
    return read_admin_identity(admins.front(), error);
}

std::optional<Admin> load_admin(const Json& database)
{
    const auto& admins = database.at("admin");
    if (admins.empty()) {
        return std::nullopt;
    }
    auto admin = read_admin_identity(admins.front(), "An administrator in wave-db.json requires a "
                                                   "username and an Argon2id credential hash.");
    const auto state = database.find("auth");
    if (state == database.end()) {
        admin.jwt_key = random_hex(32);
        return admin;
    }
    const auto invalid = [] { throw std::runtime_error("Authentication state in wave-db.json is invalid."); };
    const auto sessions = state->find("sessions");
    admin.jwt_key = text(*state, "jwt_key");
    if (!is_hex(admin.jwt_key, secret_size) || sessions == state->end() || !sessions->is_array() ||
        sessions->size() > max_sessions) {
        invalid();
    }
    for (const auto& record : *sessions) {
        auto id = text(record, "id");
        const auto expiry = number(record, "expires_at");
        if (!is_hex(id, session_id_size) || expiry <= 0 ||
            std::ranges::find(admin.sessions, id, &SessionRecord::id) != admin.sessions.end()) {
            invalid();
        }
        admin.sessions.push_back(admin.record(std::move(id), expiry));
    }
    if (const auto attempts = state->find("pattern_attempts"); attempts != state->end()) {
        if (!attempts->is_array() || attempts->size() > max_pattern_attempts) {
            invalid();
        }
        for (const auto& entry : *attempts) {
            using Limits = std::numeric_limits<std::int64_t>;
            if (!entry.is_number_integer() || entry.get<std::int64_t>() <= 0 ||
                entry.get<std::uint64_t>() > Limits::max() - pattern_window_ms) {
                invalid();
            }
            admin.pattern_attempts.push_back(entry.get<std::int64_t>());
        }
    }
    if (const auto failures = state->find("pattern_failures"); failures != state->end()) {
        if (!failures->is_number_integer() || failures->get<std::uint64_t>() > max_pattern_failures) {
            invalid();
        }
        admin.pattern_failures = failures->get<int>();
    }
    return admin;
}

std::string load_setup_token(const Json& database)
{
    const auto value = database.find(setup_token_key);
    if (value == database.end()) {
        return {};
    }
    const auto* token = value->get_ptr<const std::string*>();
    if (!token || !is_hex(*token, secret_size)) {
        throw std::runtime_error("Invalid setup_token in wave-db.json.");
    }
    return *token;
}

struct RestoredPanelPath {
    struct RevokedSession {
        std::string id;
        std::int64_t expires_at;
    };
    std::string path;
    std::vector<RevokedSession> sessions;
    std::chrono::steady_clock::time_point expires_at;
};

} // namespace

struct AuthStore::Impl {
    struct PatternCheck {
        SignInResult result;
        std::optional<Admin> next;
    };

    explicit Impl(std::shared_ptr<PanelDatabase> input)
        : database(std::move(input)), admin(load_admin(database->initial_contents())),
          setup_token(load_setup_token(database->initial_contents()))
    {
    }

    void check_available() const
    {
        if (storage_failed) {
            throw std::runtime_error("Authentication storage is unavailable.");
        }
    }

    void commit(Admin next)
    {
        try {
            database->save_auth(Json::array({next.credential()}), next.state());
        } catch (...) {
            storage_failed = true;
            throw;
        }
        admin = std::move(next);
        setup_token.clear();
    }

    void issue_session(Admin next, IssuedSession& session)
    {
        const auto now = unix_time();
        std::erase_if(next.sessions, [now](const auto& record) { return record.expires_at <= now; });
        if (next.sessions.size() == max_sessions) {
            next.sessions.erase(next.sessions.begin());
        }
        const auto lifetime = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::days(database->session_expiry_days()));
        next.sessions.push_back(next.record(random_hex(16), now + lifetime.count()));
        commit(std::move(next));
        session = {admin->sessions.back().token, static_cast<int>(lifetime.count())};
    }

    // The pattern mutex serializes attempts. Release the state mutex during Argon2id so password sign-in can proceed.
    PatternCheck check_pattern(std::string_view value, std::unique_lock<std::mutex>& state_lock,
                               std::int64_t& retry_after)
    {
        if (!admin || admin->sign_in_options().pattern_state != PatternState::available) {
            return {SignInResult::pattern_unavailable, std::nullopt};
        }
        const auto now = unix_milliseconds();
        auto attempts = admin->pattern_attempts;
        std::erase_if(attempts, [now](auto attempt) { return attempt <= now - pattern_window_ms; });
        if (attempts.size() >= max_pattern_attempts) {
            const auto delay = std::chrono::milliseconds(std::ranges::min(attempts) + pattern_window_ms - now);
            retry_after = std::chrono::ceil<std::chrono::seconds>(delay).count();
            return {SignInResult::busy, std::nullopt};
        }
        const auto hash = admin->pattern_hash;
        const auto key = admin->jwt_key;
        state_lock.unlock();
        const bool accepted = auth_pattern::valid(value) && verify_credential(value, hash);
        state_lock.lock();
        check_available();
        if (!secret_equal(admin->jwt_key, key)) {
            const auto state = admin->sign_in_options().pattern_state;
            return {state == PatternState::available ? SignInResult::invalid : SignInResult::pattern_unavailable,
                    std::nullopt};
        }
        auto next = *admin;
        attempts.push_back(now);
        next.pattern_attempts = std::move(attempts);
        if (accepted) {
            next.pattern_failures = 0;
        } else if (next.pattern_failures < max_pattern_failures) {
            ++next.pattern_failures;
        }
        const auto result = next.sign_in_options().pattern_state == PatternState::locked
                                ? SignInResult::pattern_unavailable
                                : accepted ? SignInResult::accepted : SignInResult::invalid;
        return {result, std::move(next)};
    }

    std::shared_ptr<PanelDatabase> database;
    mutable std::mutex mutex;
    bool storage_failed = false;
    std::optional<Admin> admin;
    std::string setup_token;
    std::optional<RestoredPanelPath> restored_panel_path;
    std::mutex password_mutex;
    std::mutex pattern_mutex;
    std::chrono::steady_clock::time_point retry_after{};
};

AuthStore::AuthStore(std::shared_ptr<PanelDatabase> database)
    : impl_(std::make_unique<Impl>(std::move(database)))
{
}

AuthStore::~AuthStore() = default;

bool AuthStore::installed() const
{
    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    return impl_->admin.has_value();
}

bool AuthStore::setup_token_required() const
{
    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    return !impl_->admin && !impl_->setup_token.empty();
}

AuthStore::SignInOptions AuthStore::sign_in_options() const
{
    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    return impl_->admin ? impl_->admin->sign_in_options() : SignInOptions{};
}

bool AuthStore::valid_username(std::string_view username)
{
    return !username.empty() && username.size() <= 64 &&
           username.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOP"
                                      "QRSTUVWXYZ0123456789._-") == username.npos;
}

AuthStore::SetupResult AuthStore::setup(std::string_view username, std::string_view password,
                                       std::optional<std::string_view> pattern, std::string_view setup_token)
{
    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    if (impl_->admin) {
        return SetupResult::closed;
    }
    if (!impl_->setup_token.empty() && !secret_equal(impl_->setup_token, setup_token)) {
        return SetupResult::forbidden;
    }
    if (!valid_new_password_shape(password) || (pattern && !auth_pattern::valid(*pattern))) {
        return SetupResult::invalid_credential;
    }
    if (!strong_password(username, password)) {
        return SetupResult::weak_password;
    }
    Admin next;
    next.username = username;
    next.password_hash = hash_credential(password);
    if (pattern) {
        next.pattern_hash = hash_credential(*pattern);
    }
    next.jwt_key = random_hex(32);
    impl_->commit(std::move(next));
    return SetupResult::created;
}

AuthStore::SignInResult AuthStore::sign_in_password(std::string_view username, std::string_view password,
                                                   IssuedSession& session)
{
    if (!valid_password_input(password)) {
        return SignInResult::invalid;
    }
    // Allow one memory-hard credential check at a time and back off after a failed attempt.
    std::unique_lock attempt(impl_->password_mutex, std::try_to_lock);
    if (!attempt || std::chrono::steady_clock::now() < impl_->retry_after) {
        return SignInResult::busy;
    }
    std::string stored_username;
    std::string stored_hash;
    std::string stored_key;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->check_available();
        if (!impl_->admin || impl_->admin->password_hash.empty()) {
            return SignInResult::invalid;
        }
        stored_username = impl_->admin->username;
        stored_hash = impl_->admin->password_hash;
        stored_key = impl_->admin->jwt_key;
    }
    if (!verify_credential(password, stored_hash) || username != stored_username) {
        impl_->retry_after = std::chrono::steady_clock::now() + 1s;
        return SignInResult::invalid;
    }

    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    if (!secret_equal(impl_->admin->jwt_key, stored_key)) {
        return SignInResult::invalid;
    }
    impl_->issue_session(*impl_->admin, session);
    return SignInResult::accepted;
}

AuthStore::SignInResult AuthStore::sign_in_pattern(std::string_view pattern, IssuedSession& session,
                                                  std::int64_t& retry_after)
{
    std::unique_lock attempt(impl_->pattern_mutex, std::try_to_lock);
    if (!attempt) {
        return SignInResult::busy;
    }
    std::unique_lock lock(impl_->mutex);
    impl_->check_available();
    auto checked = impl_->check_pattern(pattern, lock, retry_after);
    if (checked.result == SignInResult::accepted) {
        impl_->issue_session(std::move(*checked.next), session);
    } else if (checked.next) {
        impl_->commit(std::move(*checked.next));
    }
    return checked.result;
}

std::optional<AuthStore::Session> AuthStore::session(std::string_view token) const
{
    if (token.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(impl_->mutex);
    if (impl_->storage_failed || !impl_->admin) {
        return std::nullopt;
    }
    const auto match = impl_->admin->find_session(token);
    if (match == impl_->admin->sessions.end()) {
        return std::nullopt;
    }
    return Session{impl_->admin->username, match->expires_at, match->id, impl_->admin->sign_in_options()};
}

std::optional<std::string> AuthStore::monitored_panel_path(std::string_view token, std::string_view session_id,
                                                          std::string_view connected_path) const
{
    std::lock_guard lock(impl_->mutex);
    if (impl_->storage_failed || !impl_->admin) {
        return std::nullopt;
    }
    if (impl_->admin->find_session(token) != impl_->admin->sessions.end()) {
        return impl_->database->panel_base_path();
    }

    // Only an already connected monitor gets this notice. The old cookie cannot authenticate again.
    const auto& restored = impl_->restored_panel_path;
    if (!restored || restored->path == connected_path || restored->expires_at <= std::chrono::steady_clock::now()) {
        return std::nullopt;
    }
    const auto active = std::ranges::find(restored->sessions, session_id, &RestoredPanelPath::RevokedSession::id);
    if (active == restored->sessions.end() || active->expires_at <= unix_time() ||
        restored->path != impl_->database->panel_base_path()) {
        return std::nullopt;
    }
    return restored->path;
}

void AuthStore::sign_out(std::string_view token)
{
    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    if (!impl_->admin || token.empty()) {
        return;
    }
    const auto match = impl_->admin->find_session(token);
    if (match != impl_->admin->sessions.end()) {
        auto next = *impl_->admin;
        next.sessions.erase(next.sessions.begin() + (match - impl_->admin->sessions.begin()));
        impl_->commit(std::move(next));
    }
}

AuthStore::UpdateResult AuthStore::update_admin(std::string_view token, std::string_view username, Credential current,
                                                Changes changes, std::int64_t& retry_after)
{
    const bool migration = current.method == Method::pattern;
    const bool replace_password = !changes.password.empty();
    const bool replace_pattern = changes.pattern && !changes.pattern->empty();
    if ((migration ? !replace_password || !auth_pattern::valid(current.value) : !valid_password_input(current.value)) ||
        (replace_password && !valid_new_password_shape(changes.password)) ||
        (replace_pattern && !auth_pattern::valid(*changes.pattern))) {
        return UpdateResult::invalid_credential;
    }
    std::unique_lock attempt(migration ? impl_->pattern_mutex : impl_->password_mutex, std::try_to_lock);
    if (!attempt || (!migration && std::chrono::steady_clock::now() < impl_->retry_after)) {
        return UpdateResult::busy;
    }
    std::unique_lock lock(impl_->mutex);
    impl_->check_available();
    if (!impl_->admin || impl_->admin->find_session(token) == impl_->admin->sessions.end()) {
        return UpdateResult::unauthorized;
    }
    if (migration) {
        if (!impl_->admin->password_hash.empty()) {
            return UpdateResult::invalid;
        }
        auto checked = impl_->check_pattern(current.value, lock, retry_after);
        if (checked.next) {
            impl_->commit(std::move(*checked.next));
        }
        if (checked.result != SignInResult::accepted) {
            return checked.result == SignInResult::busy ? UpdateResult::busy : UpdateResult::invalid;
        }
        lock.unlock();
    } else {
        auto stored_hash = impl_->admin->password_hash;
        lock.unlock();
        if (stored_hash.empty() || !verify_credential(current.value, stored_hash)) {
            impl_->retry_after = std::chrono::steady_clock::now() + 1s;
            return UpdateResult::invalid;
        }
    }
    if (replace_password && !strong_password(username, changes.password)) {
        return UpdateResult::weak_password;
    }
    auto password_hash = replace_password ? hash_credential(changes.password) : std::string{};
    auto pattern_hash = replace_pattern ? hash_credential(*changes.pattern) : std::string{};
    lock.lock();
    impl_->check_available();
    if (impl_->admin->find_session(token) == impl_->admin->sessions.end()) {
        return UpdateResult::unauthorized;
    }
    auto next = *impl_->admin;
    next.username = username;
    if (replace_password) {
        next.password_hash = std::move(password_hash);
    }
    if (changes.pattern) {
        next.pattern_hash = std::move(pattern_hash);
        next.pattern_attempts.clear();
        next.pattern_failures = 0;
    }
    next.jwt_key = random_hex(32);
    next.sessions.clear();
    impl_->commit(std::move(next));
    return UpdateResult::updated;
}

AuthStore::BasePathResult AuthStore::update_panel_base_path(std::string_view token, std::string_view previous,
                                                           std::string_view path, std::string_view setup_token)
{
    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    if ((!previous.empty() || impl_->admin) &&
        (!impl_->admin || impl_->admin->find_session(token) == impl_->admin->sessions.end())) {
        return BasePathResult::unauthorized;
    }
    if (!impl_->admin && !impl_->setup_token.empty() && !secret_equal(impl_->setup_token, setup_token)) {
        return BasePathResult::setup_forbidden;
    }
    return impl_->database->save_panel_base_path(previous, path) ? BasePathResult::saved : BasePathResult::stale;
}

void AuthStore::validate_admin_backup(const Json& admins)
{
    read_backup_admin(admins);
}

void AuthStore::validate_database(const Json& database)
{
    load_admin(database);
    load_setup_token(database);
}

bool AuthStore::restore_admin(const Json& admins, std::string_view session_id, std::string_view restored_base_path,
                              const std::function<void(const Json& local_auth_state)>& commit)
{
    auto next = read_backup_admin(admins);
    std::lock_guard lock(impl_->mutex);
    impl_->check_available();
    const auto now = unix_time();
    if (!impl_->admin || std::ranges::none_of(impl_->admin->sessions, [&](const auto& record) {
            return record.expires_at > now && record.id == session_id;
        })) {
        return false;
    }

    // Applying a backup of this same pattern must not clear its local limits.
    if (!next.pattern_hash.empty() && next.pattern_hash == impl_->admin->pattern_hash) {
        next.pattern_attempts = impl_->admin->pattern_attempts;
        next.pattern_failures = impl_->admin->pattern_failures;
    }
    next.jwt_key = random_hex(32);
    RestoredPanelPath notice{std::string(restored_base_path), {}, {}};
    for (const auto& record : impl_->admin->sessions) {
        if (record.expires_at > now) {
            notice.sessions.emplace_back(record.id, record.expires_at);
        }
    }
    commit(next.state());
    notice.expires_at = std::chrono::steady_clock::now() + 1min;
    impl_->restored_panel_path = std::move(notice);
    impl_->admin = std::move(next);
    return true;
}

} // namespace wave
