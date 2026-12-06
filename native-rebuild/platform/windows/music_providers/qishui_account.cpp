// Protocol port of qishui-music-api 0.2.2 (car ticket-guard protocol).
// MIT License
// Copyright (c) 2026 qishui-music-api contributors
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#include "platform/windows/music_provider_http.h"
#include "platform/windows/music_providers/catalog_requests.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace lume::music::auth {
namespace {
constexpr std::string_view QishuiUa = "LunaOpenSDK/1.0.10";
constexpr std::string_view QishuiPrefix = "/api/luna/v1/platform";
constexpr std::string_view QishuiClientKey = "aw4bbxfujo741d09";
constexpr std::string_view QishuiSignature = "cf9024ea72d9c71813238b13ea107a3d";
constexpr std::int64_t QrTtlMs = 300000;
constexpr std::int64_t RefreshMarginMs = 3600000;
constexpr std::int64_t DefaultExpiresMs = 6LL * 3600000;

struct Failure {
    std::string error;
    bool transient = false;
};

std::mutex ClientTokenMutex;
std::map<std::string, std::string> ClientTokens;

std::int64_t NowSec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string Text(const Json& j, const char* key, std::size_t max = 16384, bool allowNewlines = false) {
    if (!j.is_object()) return {};
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return {};
    if (!it->is_string()) return {};
    const auto s = it->get<std::string>();
    if (s.size() > max || std::any_of(s.begin(), s.end(),
        [allowNewlines](unsigned char c) {
            return (c < 32 && !(allowNewlines && (c == '\n' || c == '\r'))) || c == 127;
        })) return {};
    return s;
}

std::string IdString(const Json& j, const char* key, std::size_t max = 512) {
    if (!j.is_object()) return {};
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return {};
    std::string s;
    if (it->is_string()) s = it->get<std::string>();
    else if (it->is_number_unsigned()) s = std::to_string(it->get<std::uint64_t>());
    else if (it->is_number_integer()) s = std::to_string(it->get<std::int64_t>());
    else return {};
    if (s.empty() || s.size() > max || std::any_of(s.begin(), s.end(),
        [](unsigned char c) { return c <= 32 || c == 127; })) return {};
    return s;
}

std::int64_t Int64Field(const Json& j, const char* key, std::int64_t fallback = 0) {
    if (!j.is_object()) return fallback;
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return fallback;
    if (it->is_number_integer()) return it->get<std::int64_t>();
    if (it->is_number_unsigned()) {
        const auto v = it->get<std::uint64_t>();
        return v <= static_cast<std::uint64_t>(9007199254740991LL) ? static_cast<std::int64_t>(v) : fallback;
    }
    if (it->is_number_float()) return static_cast<std::int64_t>(it->get<double>());
    if (it->is_string()) {
        const auto& s = it->get_ref<const std::string&>();
        if (s.empty() || s.size() > 20 || s.find_first_not_of("0123456789") != s.npos) return fallback;
        return std::stoll(s);
    }
    return fallback;
}

bool ValidDeviceId(std::string_view value) {
    return value.size() == 19 && value.front() >= '1' && value.front() <= '9' &&
        value.find_first_not_of("0123456789") == value.npos;
}

std::uint64_t RandomU64() {
    const auto hex = RandomHex(8);
    return std::stoull(hex, nullptr, 16);
}

std::uint16_t RandomU16() {
    const auto hex = RandomHex(2);
    return static_cast<std::uint16_t>(std::stoul(hex, nullptr, 16));
}

std::string EnsureDevice(Json& secrets) {
    if (!secrets.is_object()) secrets = Json::object();
    const auto existing = Text(secrets, "deviceId", 32);
    if (ValidDeviceId(existing)) return existing;
    const std::uint64_t num = (RandomU64() % 9000000000000000000ULL) + 1000000000000000000ULL;
    const auto generated = std::to_string(num);
    secrets["deviceId"] = generated;
    return generated;
}

std::string QueryString(const std::vector<std::pair<std::string, std::string>>& params) {
    std::string out;
    for (const auto& [k, v] : params) {
        if (!out.empty()) out.push_back('&');
        out += UrlEncode(k) + "=" + UrlEncode(v);
    }
    return out;
}

std::string QishuiPlatformUrl(std::string_view base, std::string_view deviceId,
                              std::initializer_list<std::pair<std::string_view, std::string_view>> extras = {}) {
    std::vector<std::pair<std::string, std::string>> params{
        {"aid", "765213"},
        {"app_id", "765213"},
        {"app_name", "byte_autoservice_lite"},
        {"version_code", "100010"},
        {"version_name", "1.0.10"},
        {"channel", "bydSong"},
        {"sdk_aid", "753999"},
        {"caller_name", "luna_open_sdk"},
        {"sdk_version_code", "100000100"},
        {"sdk_version_name", "0.0.1"},
        {"sdk_channel", "Test"},
        {"vehicle_type", "BYD"},
        {"device_brand", "BYD"},
        {"device_type", "BYD"},
        {"device_platform", "android"},
        {"resolution", "1920x1080"},
        {"os_version", "13"},
        {"ac", "wifi"},
        {"device_id", std::string(deviceId)},
        {"did", std::string(deviceId)},
        {"iid", std::string(deviceId)},
        {"vehicle_id", std::string("qishui-") + std::string(deviceId)},
        {"_timestamp", std::to_string(NowSec())},
        {"_nonce", std::to_string(RandomU16())},
    };
    for (const auto& [ek, ev] : extras) {
        bool updated = false;
        for (auto& [k, v] : params) {
            if (k == ek) { v = std::string(ev); updated = true; break; }
        }
        if (!updated) params.emplace_back(std::string(ek), std::string(ev));
    }
    return std::string(base) + "?" + QueryString(params);
}

std::vector<std::pair<std::string, std::string>> QrBaseParams() {
    return {
        {"aid", "1128"},
        {"client_key", std::string(QishuiClientKey)},
        {"scope", "user_info,luna.openapi.platform.interaction,luna.openapi.platform.me_tab,luna.commerce.openapi_platform.vip_info"},
        {"state", ""},
        {"next", ""},
        {"jump_type", "native"},
        {"optional_scope_check", ""},
        {"optional_scope_uncheck", ""},
        {"customize_params", R"({"source":"pc_auth","not_skip_confirm":"true"})"},
        {"source_from", "native"},
        {"device_platform", "android"},
        {"app_identity", HashHex("com.luna.music.car", "MD5")},
        {"signature", std::string(QishuiSignature)},
    };
}

bool IsAuthCode(std::int64_t code) {
    return code == 28001003 || code == 28001007 || code == 28001008 || code == 10007;
}

std::int64_t UpstreamCode(const Json& data) {
    if (!data.is_object()) return 0;
    if (data.contains("err_no") && !data["err_no"].is_null()) {
        const auto v = Int64Field(data, "err_no", 0);
        if (v != 0) return v;
    }
    if (data.contains("data") && data["data"].is_object()) {
        const auto v = Int64Field(data["data"], "error_code", 0);
        if (v != 0) return v;
    }
    return 0;
}

struct JsonReply {
    Json body;
    HttpResponse response;
};

JsonReply SendJsonRequest(const HttpRequest& req, const Cancelled& cancelled, const Exchange& exchange,
                          std::int64_t* outCode = nullptr) {
    CheckCancelled(cancelled);
    HttpResponse resp;
    try {
        resp = exchange(req, cancelled);
    } catch (const std::runtime_error& err) {
        CheckCancelled(cancelled);
        if (std::string_view(err.what()) == "cancelled") throw Failure{"cancelled"};
        throw Failure{"network", true};
    } catch (...) {
        CheckCancelled(cancelled);
        throw Failure{"network", true};
    }
    CheckCancelled(cancelled);
    if (resp.status == 429) throw Failure{"rate-limited", true};
    if (resp.status == 401 || resp.status == 403) throw Failure{"expired", true};
    if (resp.status < 200 || resp.status >= 300) throw Failure{"service", true};
    if (resp.body.empty() || resp.body.size() > req.maxResponse) throw Failure{"invalid-response"};
    bool tooDeep = false;
    auto parsed = Json::parse(resp.body, [&](int depth, Json::parse_event_t, Json&) {
        if (depth > 32) { tooDeep = true; return false; }
        return true;
    }, false);
    if (tooDeep || !parsed.is_object()) throw Failure{"invalid-response"};
    const auto code = UpstreamCode(parsed);
    if (outCode) *outCode = code;
    if (code != 0) {
        if (IsAuthCode(code)) throw Failure{"expired"};
        throw Failure{"unavailable"};
    }
    return {std::move(parsed), std::move(resp)};
}

std::map<std::string, std::string> GuardHeaders(const Json& credential, std::string_view path) {
    const auto ticket = Text(credential, "ticket");
    const auto guardKey = Text(credential, "guardKey", 16384, true);
    const auto guardCert = Text(credential, "guardCert");
    const auto guardTsSign = Text(credential, "guardTsSign");
    if (ticket.empty() || guardKey.empty() || guardCert.empty() || guardTsSign.empty())
        throw Failure{"expired"};
    const auto timestamp = NowSec();
    const std::string content = "ticket=" + ticket + "&path=" + std::string(QishuiPrefix) +
        std::string(path) + "&timestamp=" + std::to_string(timestamp);
    std::string reqSign;
    try {
        reqSign = Base64(SignQishuiTicketGuard(guardKey, content));
    } catch (...) {
        throw Failure{"expired"};
    }
    const Json clientData{
        {"ts_sign", guardTsSign},
        {"req_content", "ticket,path,timestamp"},
        {"req_sign", std::move(reqSign)},
        {"timestamp", timestamp}
    };
    return {
        {"user-agent", std::string(QishuiUa)},
        {"content-type", "application/json"},
        {"access-token", ticket},
        {"bd-ticket-guard-version", "1"},
        {"bd-ticket-guard-client-cert", guardCert},
        {"bd-ticket-guard-client-data", Base64(clientData.dump())},
    };
}

void ReadServerGuardData(const HttpResponse& response, Json& credential) {
    const auto it = response.headers.find("bd-ticket-guard-server-data");
    if (it == response.headers.end() || it->second.empty() || it->second.size() > 65536)
        throw Failure{"invalid-response"};
    std::string padded = it->second;
    while (padded.size() % 4 != 0) padded.push_back('=');
    std::string rawJson;
    try { rawJson = Unbase64(padded); } catch (...) { throw Failure{"invalid-response"}; }
    bool tooDeep = false;
    const auto parsed = Json::parse(rawJson, [&](int depth, Json::parse_event_t, Json&) {
        if (depth > 8) { tooDeep = true; return false; }
        return true;
    }, false);
    if (tooDeep || !parsed.is_object()) throw Failure{"invalid-response"};
    const auto ticket = Text(parsed, "ticket");
    const auto tsSign = Text(parsed, "ts_sign");
    const auto cert = Text(parsed, "client_cert", 16384, true);
    if (ticket.empty() || tsSign.empty() || cert.empty()) throw Failure{"invalid-response"};
    credential["ticket"] = ticket;
    credential["guardTsSign"] = tsSign;
    credential["guardCert"] = cert.find("-----BEGIN") != std::string::npos ? Base64(cert) : cert;
}

std::int64_t CredentialExpiryMs(const Json& access) {
    const auto raw = Int64Field(access, "expires_time", 0);
    const auto now = NowMs();
    std::int64_t expires = 0;
    if (raw > 1000000000000LL) expires = raw;
    else if (raw > 1000000000LL) expires = raw * 1000;
    else if (raw > 0) expires = now + raw * 1000;
    else expires = now + DefaultExpiresMs;
    if (expires <= now) throw Failure{"expired"};
    return expires;
}

std::string AvatarUrl(const Json& user) {
    for (const char* key : {"medium_avatar_url", "avatar_url", "thumb_avatar_url"}) {
        if (!user.contains(key) || user[key].is_null()) continue;
        std::string candidate;
        if (user[key].is_string()) {
            candidate = user[key].get<std::string>();
        } else if (user[key].is_object()) {
            const auto& obj = user[key];
            if (obj.contains("urls") && obj["urls"].is_array()) {
                for (const auto& item : obj["urls"]) {
                    if (item.is_string() && !item.get_ref<const std::string&>().empty()) {
                        candidate = item.get<std::string>();
                        break;
                    }
                }
            }
            const auto uri = Text(obj, "uri", 512);
            const auto tpl = Text(obj, "template_prefix", 64);
            if (!candidate.empty() && !uri.empty() && candidate.back() == '/') {
                candidate += uri;
                if (!tpl.empty()) candidate += "~" + tpl + "-image.image";
            }
        }
        if (candidate.compare(0, 7, "http://") == 0) candidate.replace(0, 7, "https://");
        if (PublicImageUrl(candidate) && !candidate.empty()) return candidate;
    }
    return {};
}

Json PlatformCall(const char* path, const Json& body, bool authenticated, Json& secrets,
                  const Cancelled& cancelled, const Exchange& exchange, std::size_t maxResponse) {
    const auto deviceId = EnsureDevice(secrets);
    Json reqBody = body.is_object() ? body : Json::object();
    const auto userId = IdString(secrets, "userId");
    Json common = Json::object();
    if (!userId.empty()) common["user_id"] = userId;
    reqBody["common_params"] = std::move(common);
    const std::string payload = reqBody.dump();
    const std::string base = std::string("https://open.douyin.com") + std::string(QishuiPrefix) + path;

    if (authenticated) {
        const auto headers = GuardHeaders(secrets, path);
        const HttpRequest req{Provider::Qishui, "POST", QishuiPlatformUrl(base, deviceId), headers, payload, maxResponse};
        const auto reply = SendJsonRequest(req, cancelled, exchange);
        if (!reply.body.contains("data") || !reply.body["data"].is_object()) throw Failure{"invalid-response"};
        return reply.body["data"];
    }

    auto acquireClientToken = [&]() -> std::string {
        {
            std::lock_guard lock(ClientTokenMutex);
            const auto it = ClientTokens.find(deviceId);
            if (it != ClientTokens.end() && !it->second.empty()) return it->second;
        }
        const auto url = QishuiPlatformUrl(
            std::string("https://open.qishui.com") + std::string(QishuiPrefix) + "/client/token/get/",
            deviceId, {{"trigger_type", "cold_start"}});
        const auto res = SendJsonRequest(
            {Provider::Qishui, "GET", url, {{"user-agent", std::string(QishuiUa)}}, {}, 64 * 1024},
            cancelled, exchange);
        auto tok = Text(res.body, "client_token");
        if (tok.empty() && res.body.contains("data") && res.body["data"].is_object())
            tok = Text(res.body["data"], "client_token");
        if (tok.empty()) throw Failure{"invalid-response"};
        {
            std::lock_guard lock(ClientTokenMutex);
            if (ClientTokens.size() >= 32) ClientTokens.clear();
            ClientTokens[deviceId] = tok;
        }
        return tok;
    };

    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto tok = acquireClientToken();
        std::int64_t code = 0;
        try {
            const HttpRequest req{Provider::Qishui, "POST", QishuiPlatformUrl(base, deviceId),
                {{"user-agent", std::string(QishuiUa)},
                 {"content-type", "application/json"},
                 {"access-token", tok}},
                payload, maxResponse};
            const auto reply = SendJsonRequest(req, cancelled, exchange, &code);
            if (!reply.body.contains("data") || !reply.body["data"].is_object()) throw Failure{"invalid-response"};
            return reply.body["data"];
        } catch (const Failure&) {
            if (attempt == 0 && code == 28001008) {
                std::lock_guard lock(ClientTokenMutex);
                ClientTokens.erase(deviceId);
                continue;
            }
            throw;
        }
    }
    throw Failure{"unavailable"};
}

void ExchangeTicket(const Json& access, Json& candidate, const std::string& csrOrEmpty,
                    const Cancelled& cancelled, const Exchange& exchange) {
    const auto accessCode = Text(access, "access_code");
    if (accessCode.empty()) throw Failure{"invalid-response"};
    auto openId = IdString(access, "open_id");
    if (openId.empty()) openId = IdString(access, "open_uid");
    if (openId.empty()) openId = IdString(candidate, "openId");

    const auto url = std::string("https://open-client.douyin.com/passport/open/get_access_ticket/?") +
        QueryString({{"aid", "1128"}, {"client_key", std::string(QishuiClientKey)}, {"device_platform", "android"}});
    const std::string body = QueryString({{"access_code", accessCode}, {"open_id", openId}});
    std::map<std::string, std::string> headers{
        {"user-agent", std::string(QishuiUa)},
        {"content-type", "application/x-www-form-urlencoded"},
        {"bd-ticket-guard-version", "1"},
    };
    if (!csrOrEmpty.empty()) headers["bd-ticket-guard-client-csr"] = csrOrEmpty;
    else headers["bd-ticket-guard-client-cert"] = Text(candidate, "guardCert");

    const auto reply = SendJsonRequest(
        {Provider::Qishui, "POST", url, std::move(headers), body, 256 * 1024},
        cancelled, exchange);
    ReadServerGuardData(reply.response, candidate);
    candidate["accessCode"] = accessCode;
    candidate["openId"] = openId;
    candidate["expiresAt"] = CredentialExpiryMs(access);
}

Reply ReadMeInfo(Json& candidate, const Cancelled& cancelled, const Exchange& exchange) {
    const auto data = PlatformCall("/me/info/", Json::object(), true, candidate, cancelled, exchange, 256 * 1024);
    if (!data.contains("my_info") || !data["my_info"].is_object()) throw Failure{"invalid-response"};
    const auto& user = data["my_info"];
    const auto userId = IdString(user, "id");
    if (userId.empty()) throw Failure{"invalid-response"};
    auto nickname = Text(user, "nickname", 256);
    if (nickname.empty()) nickname = userId;

    const auto storedUserId = IdString(candidate, "userId");
    if (!storedUserId.empty() && storedUserId != userId) throw Failure{"expired"};
    candidate["userId"] = userId;

    Reply reply;
    reply.status = "signed-in";
    reply.userId = userId;
    reply.displayName = std::move(nickname);
    reply.avatarUrl = AvatarUrl(user);
    if (user.contains("is_vip") && user["is_vip"] == true) {
        reply.memberships.push_back({"qishui-vip", "VIP", 1, true, "", 0});
    }
    return reply;
}

void ClearQr(Json& secrets) {
    if (!secrets.is_object()) return;
    secrets.erase("qrToken");
    secrets.erase("qrExpiresAt");
}

void ClearAuth(Json& secrets) {
    if (!secrets.is_object()) return;
    ClearQr(secrets);
    for (const char* key : {"userId", "openId", "ticket", "guardKey", "guardCert", "guardTsSign", "accessCode", "expiresAt"})
        secrets.erase(key);
}

Reply StateReply(const char* status, std::string error = "", const char* phase = "") {
    Reply reply;
    reply.status = status;
    reply.error = std::move(error);
    reply.phase = phase;
    return reply;
}

void KeepDevice(Json& secrets, const Json& next) {
    if (secrets.is_object() && next.is_object() && next.contains("deviceId"))
        secrets["deviceId"] = next["deviceId"];
}
}  // namespace

bool HasQishuiAuth(const Json& secrets) {
    return secrets.is_object() &&
        !Text(secrets, "ticket").empty() &&
        !Text(secrets, "guardKey", 16384, true).empty() &&
        !Text(secrets, "guardCert").empty() &&
        !Text(secrets, "guardTsSign").empty() &&
        ValidDeviceId(Text(secrets, "deviceId", 32));
}

Json QishuiPlatformRequest(const char* path, const Json& body, bool requireAuth,
                           Json& secrets, const Cancelled& cancelled, const Exchange& exchange) {
    if (requireAuth && !HasQishuiAuth(secrets)) throw std::runtime_error("expired");
    const bool useAuth = requireAuth || HasQishuiAuth(secrets);
    try {
        return PlatformCall(path, body, useAuth, secrets, cancelled, exchange, kCatalogMaxResponse);
    } catch (const Failure& failure) {
        throw std::runtime_error(failure.error);
    }
}

Reply RunQishui(Operation operation, Json& secrets, const Cancelled& cancelled, const Exchange& exchange) {
    Json next = secrets.is_object() ? secrets : Json::object();
    try {
        CheckCancelled(cancelled);
        const auto deviceId = EnsureDevice(next);
        if (operation == Operation::Begin) {
            ClearQr(next);
            const auto url = std::string("https://open.douyin.com/oauth/get_qrcode/?") + QueryString(QrBaseParams());
            const auto res = SendJsonRequest(
                {Provider::Qishui, "GET", url, {{"user-agent", std::string(QishuiUa)}}, {}, 512 * 1024},
                cancelled, exchange);
            if (!res.body.contains("data") || !res.body["data"].is_object()) throw Failure{"invalid-response"};
            const auto& data = res.body["data"];
            const auto token = Text(data, "token", 512);
            const auto qrcode = Text(data, "qrcode", 340000);
            if (token.empty() || qrcode.empty() ||
                qrcode.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != qrcode.npos)
                throw Failure{"invalid-response"};
            next["qrToken"] = token;
            next["qrExpiresAt"] = NowMs() + QrTtlMs;
            CheckCancelled(cancelled);
            secrets = std::move(next);
            Reply reply = StateReply("authorizing", "", "waiting");
            reply.qrImage = "data:image/png;base64," + qrcode;
            return reply;
        }

        if (operation == Operation::Poll) {
            const auto token = Text(next, "qrToken", 512);
            const auto qrExpiresAt = Int64Field(next, "qrExpiresAt", 0);
            if (token.empty() || (qrExpiresAt > 0 && NowMs() >= qrExpiresAt)) {
                ClearQr(next);
                secrets = std::move(next);
                return StateReply("expired", "expired");
            }
            auto params = QrBaseParams();
            params.emplace_back("token", token);
            params.emplace_back("timestamp", std::to_string(NowMs()));
            const auto url = std::string("https://open.douyin.com/oauth/check_qrcode/?") + QueryString(params);
            const auto res = SendJsonRequest(
                {Provider::Qishui, "GET", url, {{"user-agent", std::string(QishuiUa)}}, {}, 256 * 1024},
                cancelled, exchange);
            if (!res.body.contains("data") || !res.body["data"].is_object()) throw Failure{"invalid-response"};
            const auto& data = res.body["data"];
            const auto status = Text(data, "status", 32);
            if (status == "new") return StateReply("authorizing", "", "waiting");
            if (status == "scanned") return StateReply("authorizing", "", "scanned");
            if (status == "expired") {
                ClearQr(next);
                secrets = std::move(next);
                return StateReply("expired", "expired");
            }
            if (status == "refused") {
                ClearQr(next);
                secrets = std::move(next);
                return StateReply("error", "access-denied");
            }
            if (status != "confirmed") throw Failure{"invalid-response"};

            auto code = Text(data, "code", 512);
            if (code.empty()) code = Text(data, "auth_code", 512);
            if (code.empty()) throw Failure{"invalid-response"};

            const auto accessUrl = QishuiPlatformUrl(
                std::string("https://open.qishui.com") + std::string(QishuiPrefix) + "/access/code/get/",
                deviceId, {{"auth_code", code}});
            const auto accessRes = SendJsonRequest(
                {Provider::Qishui, "GET", accessUrl, {{"user-agent", std::string(QishuiUa)}}, {}, 256 * 1024},
                cancelled, exchange);
            const Json& access = accessRes.body.contains("data") && accessRes.body["data"].is_object()
                ? accessRes.body["data"] : accessRes.body;

            const auto guard = CreateQishuiGuard();
            Json candidate = {{"deviceId", deviceId}, {"guardKey", guard.guardKey}};
            ExchangeTicket(access, candidate, guard.csr, cancelled, exchange);
            Reply reply = ReadMeInfo(candidate, cancelled, exchange);
            CheckCancelled(cancelled);
            secrets = std::move(candidate);
            return reply;
        }

        // Refresh
        if (!HasQishuiAuth(next)) {
            ClearAuth(next);
            secrets = std::move(next);
            return StateReply("signed-out");
        }
        const auto expiresAt = Int64Field(next, "expiresAt", 0);
        if (expiresAt == 0 || expiresAt < NowMs() + RefreshMarginMs) {
            const auto accessCode = Text(next, "accessCode");
            if (accessCode.empty()) throw Failure{"expired"};
            const auto refreshUrl = QishuiPlatformUrl(
                std::string("https://open.qishui.com") + std::string(QishuiPrefix) + "/access/code/refresh/",
                deviceId, {{"access_code", accessCode}});
            const auto accessRes = SendJsonRequest(
                {Provider::Qishui, "GET", refreshUrl, {{"user-agent", std::string(QishuiUa)}}, {}, 256 * 1024},
                cancelled, exchange);
            const Json& access = accessRes.body.contains("data") && accessRes.body["data"].is_object()
                ? accessRes.body["data"] : accessRes.body;
            ExchangeTicket(access, next, {}, cancelled, exchange);
        }
        Reply reply = ReadMeInfo(next, cancelled, exchange);
        CheckCancelled(cancelled);
        secrets = std::move(next);
        return reply;
    } catch (const Failure& failure) {
        if (cancelled && cancelled()) {
            if (secrets.is_object()) ClearQr(secrets);
            return StateReply("signed-out", "cancelled");
        }
        if (failure.error == "expired") {
            ClearAuth(next);
            secrets = std::move(next);
            return StateReply("expired", "expired");
        }
        KeepDevice(secrets, next);
        return StateReply("error", failure.error);
    } catch (...) {
        if (cancelled && cancelled()) {
            if (secrets.is_object()) ClearQr(secrets);
            return StateReply("signed-out", "cancelled");
        }
        KeepDevice(secrets, next);
        return StateReply("error", "invalid-response");
    }
}
}  // namespace lume::music::auth
