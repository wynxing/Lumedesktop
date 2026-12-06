#include "platform/windows/music_provider_http.h"

#include <windows.h>
#include <bcrypt.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace lume::music::auth;

void Expect(bool ok, const char* label) {
    if (!ok) {
        std::cerr << "FAIL: " << label << '\n';
        std::exit(1);
    }
}

bool Contains(std::string_view s, std::string_view needle) {
    return s.find(needle) != s.npos;
}

std::string DerTagAt(std::string_view& cursor, unsigned char expectedTag) {
    Expect(cursor.size() >= 2 && static_cast<unsigned char>(cursor[0]) == expectedTag, "der tag");
    const unsigned char lenByte = static_cast<unsigned char>(cursor[1]);
    std::size_t off = 2, len = 0;
    if (lenByte < 0x80) len = lenByte;
    else {
        const std::size_t n = lenByte & 0x7f;
        Expect(n >= 1 && n <= 2 && cursor.size() >= off + n, "der length bytes");
        for (std::size_t i = 0; i < n; ++i) len = (len << 8) | static_cast<unsigned char>(cursor[off++]);
    }
    Expect(cursor.size() >= off + len, "der bounds");
    std::string val(cursor.substr(off, len));
    cursor.remove_prefix(off + len);
    return val;
}

std::string Pad32(std::string v) {
    if (v.size() == 33 && v.front() == '\0') v.erase(0, 1);
    Expect(v.size() <= 32, "ecdsa coordinate <= 32 bytes");
    if (v.size() < 32) v.insert(0, 32 - v.size(), '\0');
    return v;
}

void VerifyEcdsaP256Signature(std::string_view spkiDer, std::string_view message, std::string_view derSig) {
    // Parse SPKI -> uncompressed point X(32) || Y(32)
    std::string_view spki(spkiDer);
    std::string root = DerTagAt(spki, 0x30);
    Expect(spki.empty(), "spki exact");
    std::string_view rv(root);
    (void)DerTagAt(rv, 0x30);  // AlgorithmIdentifier
    std::string bitStr = DerTagAt(rv, 0x03);
    Expect(rv.empty() && bitStr.size() == 66 && bitStr[0] == '\0' && bitStr[1] == '\x04', "ec uncompressed point");

    // Parse DER signature SEQUENCE { INTEGER r, INTEGER s } -> raw 64 bytes
    std::string_view sv(derSig);
    std::string sigSeq = DerTagAt(sv, 0x30);
    Expect(sv.empty(), "der sig exact");
    std::string_view sqv(sigSeq);
    std::string r = Pad32(DerTagAt(sqv, 0x02));
    std::string s = Pad32(DerTagAt(sqv, 0x02));
    Expect(sqv.empty(), "der sig ints");
    std::string rawSig = r + s;

    BCRYPT_ALG_HANDLE hashAlg = nullptr, signAlg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    Expect(BCryptOpenAlgorithmProvider(&hashAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0, "sha256 alg");
    std::string digest(32, '\0');
    Expect(BCryptHash(hashAlg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(message.data())),
        static_cast<ULONG>(message.size()), reinterpret_cast<PUCHAR>(digest.data()), 32) >= 0, "sha256 hash");
    BCryptCloseAlgorithmProvider(hashAlg, 0);

    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
    std::string pubBlob(sizeof(header) + 64, '\0');
    std::memcpy(pubBlob.data(), &header, sizeof(header));
    std::memcpy(pubBlob.data() + sizeof(header), bitStr.data() + 2, 64);
    Expect(BCryptOpenAlgorithmProvider(&signAlg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) >= 0, "ecdsa alg");
    Expect(BCryptImportKeyPair(signAlg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
        reinterpret_cast<PUCHAR>(pubBlob.data()), static_cast<ULONG>(pubBlob.size()), 0) >= 0, "import pub");
    const auto verified = BCryptVerifySignature(key, nullptr,
        reinterpret_cast<PUCHAR>(digest.data()), 32,
        reinterpret_cast<PUCHAR>(rawSig.data()), 64, 0);
    BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(signAlg, 0);
    Expect(verified >= 0, "ecdsa-p256 signature verified cryptographically");
}

void TestTicketGuardCrypto() {
    const auto pair = CreateQishuiGuard();
    Expect(Contains(pair.guardKey, "-----BEGIN PRIVATE KEY-----"), "PKCS#8 PEM private key");
    Expect(!pair.csr.empty(), "non-empty base64 CSR");
    const std::string csrPem = Unbase64(pair.csr);
    Expect(Contains(csrPem, "-----BEGIN CERTIFICATE REQUEST-----"), "PKCS#10 PEM CSR");
    const auto bStart = csrPem.find('\n');
    const auto bEnd = csrPem.rfind("\n-----END");
    Expect(bStart != csrPem.npos && bEnd != csrPem.npos && bEnd > bStart, "CSR PEM body");
    std::string csrB64;
    for (char c : csrPem.substr(bStart + 1, bEnd - bStart - 1)) {
        if (c != '\n' && c != '\r') csrB64.push_back(c);
    }
    const std::string csrDer = Unbase64(csrB64);
    std::string_view cv(csrDer);
    std::string reqSeq = DerTagAt(cv, 0x30);
    Expect(cv.empty(), "CSR exact");
    std::string_view rsv(reqSeq);
    const auto infoContentStart = rsv;
    std::string infoBody = DerTagAt(rsv, 0x30);
    const std::string infoDer(infoContentStart.substr(0, infoContentStart.size() - rsv.size()));
    std::string_view iv(infoBody);
    Expect(DerTagAt(iv, 0x02) == std::string("\0", 1), "CSR version 0");
    (void)DerTagAt(iv, 0x30);  // subject
    const auto spkiStart = iv;
    (void)DerTagAt(iv, 0x30);
    const std::string spkiDer(spkiStart.substr(0, spkiStart.size() - iv.size()));
    Expect(DerTagAt(iv, 0xA0).empty() && iv.empty(), "CSR attributes [0] empty");
    (void)DerTagAt(rsv, 0x30);  // signatureAlgorithm
    std::string sigBits = DerTagAt(rsv, 0x03);
    Expect(rsv.empty() && sigBits.size() > 2 && sigBits[0] == '\0', "CSR signature bits");
    VerifyEcdsaP256Signature(spkiDer, infoDer, sigBits.substr(1));

    const std::string msg = "ticket=t1&path=/api/luna/v1/platform/me/info/&timestamp=1700000000";
    const std::string reqSig = SignQishuiTicketGuard(pair.guardKey, msg);
    VerifyEcdsaP256Signature(spkiDer, msg, reqSig);
}

void TestQishuiAuthLifecycle() {
    std::string qrPngB64 = Base64("fake-png-bytes");
    std::string capturedCsr, capturedCert, capturedTicket, capturedClientData;
    int pollCount = 0;
    bool refreshedCode = false;
    bool rejectOnMeInfo = false;
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    auto transport = [&](const HttpRequest& req, const Cancelled&) -> HttpResponse {
        Expect(ValidHttpRequest(req), "Qishui auth request passes fixed WinHTTP route policy");
        if (Contains(req.url, "/oauth/get_qrcode/")) {
            return {200, Json{{"data", {{"token", "qr-tok-1"}, {"qrcode", qrPngB64}}}}.dump(), "application/json", {}, {}};
        }
        if (Contains(req.url, "/oauth/check_qrcode/")) {
            Expect(Contains(req.url, "token=qr-tok-1"), "check_qrcode carries qr token");
            ++pollCount;
            if (pollCount == 1) return {200, Json{{"data", {{"status", "new"}}}}.dump(), "application/json", {}, {}};
            if (pollCount == 2) return {200, Json{{"data", {{"status", "scanned"}}}}.dump(), "application/json", {}, {}};
            return {200, Json{{"data", {{"status", "confirmed"}, {"code", "auth-code-9"}}}}.dump(), "application/json", {}, {}};
        }
        if (Contains(req.url, "/access/code/get/")) {
            Expect(Contains(req.url, "auth_code=auth-code-9"), "access code get sends auth_code");
            return {200, Json{{"err_no", 0}, {"data", {{"access_code", "ac-1"}, {"open_id", "oid-1"}, {"expires_time", 7200}}}}.dump(), "application/json", {}, {}};
        }
        if (Contains(req.url, "/access/code/refresh/")) {
            refreshedCode = true;
            Expect(Contains(req.url, "access_code=ac-1"), "refresh sends prior access_code");
            return {200, Json{{"err_no", 0}, {"data", {{"access_code", "ac-2"}, {"open_id", "oid-1"}, {"expires_time", 7200}}}}.dump(), "application/json", {}, {}};
        }
        if (Contains(req.url, "/passport/open/get_access_ticket/")) {
            if (req.headers.count("bd-ticket-guard-client-csr")) capturedCsr = req.headers.at("bd-ticket-guard-client-csr");
            if (req.headers.count("bd-ticket-guard-client-cert")) capturedCert = req.headers.at("bd-ticket-guard-client-cert");
            const std::string srv = Base64(Json{
                {"ticket", refreshedCode ? "tk-2" : "tk-1"},
                {"ts_sign", refreshedCode ? "ts-2" : "ts-1"},
                {"client_cert", "-----BEGIN CERTIFICATE-----\nCERT\n-----END CERTIFICATE-----\n"}
            }.dump());
            return {200, Json{{"err_no", 0}}.dump(), "application/json", {}, {}, {{"bd-ticket-guard-server-data", srv}}};
        }
        if (Contains(req.url, "/api/luna/v1/platform/me/info/")) {
            if (rejectOnMeInfo) {
                return {200, Json{{"err_no", 28001003}, {"data", {{"error_code", 28001003}}}}.dump(), "application/json", {}, {}};
            }
            Expect(req.headers.count("access-token") && req.headers.count("bd-ticket-guard-client-data"), "me/info carries guard headers");
            capturedTicket = req.headers.at("access-token");
            capturedClientData = req.headers.at("bd-ticket-guard-client-data");
            return {200, Json{{"err_no", 0}, {"data", {{"my_info", {
                {"id", "9001"},
                {"nickname", "QishuiUser"},
                {"medium_avatar_url", "https://p3.douyinpic.com/avatar.jpg"},
                {"is_vip", true}
            }}}}}.dump(), "application/json", {}, {}};
        }
        Expect(false, "unexpected Qishui auth route");
        return {};
    };

    Json secrets = Json::object();
    const auto beginReply = RunQishui(Operation::Begin, secrets, {}, transport);
    Expect(beginReply.status == "authorizing" && beginReply.phase == "waiting", "Begin authorizing/waiting");
    Expect(beginReply.qrImage == "data:image/png;base64," + qrPngB64, "Begin returns PNG data URI");
    Expect(secrets.value("deviceId", std::string{}).size() == 19, "19-digit deviceId persisted");
    const std::string savedDeviceId = secrets["deviceId"];

    Expect(RunQishui(Operation::Poll, secrets, {}, transport).phase == "waiting", "Poll 1 waiting");
    Expect(RunQishui(Operation::Poll, secrets, {}, transport).phase == "scanned", "Poll 2 scanned");
    const auto confirmed = RunQishui(Operation::Poll, secrets, {}, transport);
    Expect(confirmed.status == "signed-in" && confirmed.userId == "9001" &&
           confirmed.displayName == "QishuiUser" &&
           confirmed.avatarUrl == "https://p3.douyinpic.com/avatar.jpg" &&
           confirmed.memberships.size() == 1 && confirmed.memberships[0].kind == "qishui-vip",
           "Poll 3 signed-in with profile and VIP membership");
    Expect(!capturedCsr.empty() && capturedTicket == "tk-1" && !secrets.contains("qrToken"),
           "CSR issued, ticket guard signed me/info, qrToken cleared");
    const auto clientData = Json::parse(Unbase64(capturedClientData));
    Expect(clientData["ts_sign"] == "ts-1" && clientData["req_content"] == "ticket,path,timestamp" &&
           !clientData["req_sign"].get<std::string>().empty(), "client-data signed payload");

    // Near-expiry refresh triggers access/code/refresh + get_access_ticket with client_cert
    secrets["expiresAt"] = nowMs + 600000;
    const auto refreshed = RunQishui(Operation::Refresh, secrets, {}, transport);
    Expect(refreshed.status == "signed-in" && refreshedCode && !capturedCert.empty() &&
           secrets["ticket"] == "tk-2" && secrets["deviceId"] == savedDeviceId,
           "Refresh renews expiring ticket using client_cert");

    // Upstream rejection expires auth credentials but keeps deviceId
    rejectOnMeInfo = true;
    const auto expired = RunQishui(Operation::Refresh, secrets, {}, transport);
    Expect(expired.status == "expired" && !secrets.contains("ticket") && !secrets.contains("guardKey") &&
           secrets.value("deviceId", std::string{}) == savedDeviceId,
           "Auth rejection clears session tokens and preserves deviceId");
}
}  // namespace

int main() {
    TestTicketGuardCrypto();
    TestQishuiAuthLifecycle();
    std::cout << "qishui account protocol tests passed\n";
    return 0;
}
