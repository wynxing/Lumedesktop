#include "platform/windows/music_provider_http.h"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace lume::music::auth {
namespace {
constexpr std::size_t MaxInput = 1024 * 1024;
void Require(bool ok) { if (!ok) throw std::runtime_error("music crypto error"); }
PUCHAR Bytes(std::string_view text) { return reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())); }
struct Algorithm {
    BCRYPT_ALG_HANDLE value = nullptr;
    explicit Algorithm(LPCWSTR name, ULONG flags = 0) { Require(BCryptOpenAlgorithmProvider(&value, name, nullptr, flags) >= 0); }
    ~Algorithm() { if (value) BCryptCloseAlgorithmProvider(value, 0); }
};
struct Key {
    BCRYPT_KEY_HANDLE value = nullptr;
    ~Key() { if (value) BCryptDestroyKey(value); }
};
struct Agreement {
    BCRYPT_SECRET_HANDLE value = nullptr;
    ~Agreement() { if (value) BCryptDestroySecret(value); }
};
struct Local {
    void* value = nullptr;
    ~Local() { if (value) LocalFree(value); }
};
std::string Hex(std::string_view input) {
    constexpr char alphabet[] = "0123456789abcdef";
    std::string output;
    output.reserve(input.size() * 2);
    for (unsigned char c : input) { output += alphabet[c >> 4]; output += alphabet[c & 15]; }
    return output;
}
}  // namespace
std::string UrlEncode(std::string_view input) {
    Require(input.size() <= MaxInput);
    constexpr char alphabet[] = "0123456789ABCDEF";
    std::string output;
    for (unsigned char c : input) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') output += static_cast<char>(c);
        else { output += '%'; output += alphabet[c >> 4]; output += alphabet[c & 15]; }
    }
    return output;
}
std::string Base64(std::string_view input) {
    Require(input.size() <= MaxInput);
    if (input.empty()) return {};
    DWORD size = 0;
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    Require(CryptBinaryToStringA(Bytes(input), static_cast<DWORD>(input.size()), flags, nullptr, &size));
    std::string output(size, '\0');
    Require(CryptBinaryToStringA(Bytes(input), static_cast<DWORD>(input.size()), flags, output.data(), &size));
    output.resize(size);
    if (!output.empty() && output.back() == '\0') output.pop_back();
    return output;
}
std::string RandomHex(std::size_t bytes) {
    Require(bytes <= 4096);
    std::string output(bytes, '\0');
    if (bytes) Require(BCryptGenRandom(nullptr, Bytes(output), static_cast<ULONG>(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0);
    auto hex = Hex(output);
    SecureZeroMemory(output.data(), output.size());
    return hex;
}
std::string Unbase64(std::string_view input) {
    Require(!input.empty() && input.size() <= MaxInput && input.size() % 4 == 0 &&
        input.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") == input.npos);
    DWORD size = 0;
    Require(CryptStringToBinaryA(input.data(), static_cast<DWORD>(input.size()), CRYPT_STRING_BASE64,
        nullptr, &size, nullptr, nullptr));
    std::string output(size, '\0');
    Require(CryptStringToBinaryA(input.data(), static_cast<DWORD>(input.size()), CRYPT_STRING_BASE64,
        Bytes(output), &size, nullptr, nullptr));
    output.resize(size);
    Require(Base64(output) == input);
    return output;
}
std::string HmacSha256(std::string_view key, std::string_view input) {
    Require(key.size() <= MaxInput && input.size() <= MaxInput);
    Algorithm hash(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    std::string output(32, '\0');
    Require(BCryptHash(hash.value, Bytes(key), static_cast<ULONG>(key.size()), Bytes(input),
        static_cast<ULONG>(input.size()), Bytes(output), 32) >= 0);
    return output;
}
std::pair<std::string, std::string> X25519(std::string_view peerPublicKey) {
    Require(peerPublicKey.size() == 32);
    Algorithm algorithm(BCRYPT_ECDH_ALGORITHM);
    constexpr wchar_t curve[] = L"curve25519";
    Require(BCryptSetProperty(algorithm.value, BCRYPT_ECC_CURVE_NAME,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(curve)), sizeof(curve), 0) >= 0);
    Key local, peer;
    Require(BCryptGenerateKeyPair(algorithm.value, &local.value, 0, 0) >= 0 &&
        BCryptFinalizeKeyPair(local.value, 0) >= 0);
    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC, 32};
    std::string blob(sizeof(header) + 64, '\0');
    std::memcpy(blob.data(), &header, sizeof(header));
    // CNG's curve25519 coordinate bytes match RFC 7748; RAW_SECRET is reversed.
    std::copy(peerPublicKey.begin(), peerPublicKey.end(), blob.begin() + sizeof(header));
    Require(BCryptImportKeyPair(algorithm.value, nullptr, BCRYPT_ECCPUBLIC_BLOB, &peer.value,
        Bytes(blob), static_cast<ULONG>(blob.size()), 0) >= 0);
    ULONG size = 0;
    Require(BCryptExportKey(local.value, nullptr, BCRYPT_ECCPUBLIC_BLOB, Bytes(blob),
        static_cast<ULONG>(blob.size()), &size, 0) >= 0 && size == blob.size());
    std::string publicKey(blob.data() + sizeof(header), 32), secret(32, '\0');
    Agreement agreement;
    Require(BCryptSecretAgreement(local.value, peer.value, &agreement.value, 0) >= 0 &&
        BCryptDeriveKey(agreement.value, BCRYPT_KDF_RAW_SECRET, nullptr, Bytes(secret), 32, &size, 0) >= 0 && size == 32);
    Require(secret.find_first_not_of('\0') != secret.npos);
    std::reverse(secret.begin(), secret.end());
    return {std::move(publicKey), std::move(secret)};
}
std::string AesGcm(std::string_view input, std::string_view key, std::string_view iv) {
    Require(input.size() <= MaxInput && key.size() == 16 && iv.size() == 12);
    Algorithm algorithm(BCRYPT_AES_ALGORITHM);
    Require(BCryptSetProperty(algorithm.value, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)), sizeof(BCRYPT_CHAIN_MODE_GCM), 0) >= 0);
    Key handle;
    Require(BCryptGenerateSymmetricKey(algorithm.value, &handle.value, nullptr, 0, Bytes(key), 16, 0) >= 0);
    std::string output(input.size() + 16, '\0');
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = Bytes(iv); info.cbNonce = 12;
    info.pbTag = Bytes(output) + input.size(); info.cbTag = 16;
    ULONG written = 0;
    Require(BCryptEncrypt(handle.value, Bytes(input), static_cast<ULONG>(input.size()), &info, nullptr, 0,
        Bytes(output), static_cast<ULONG>(input.size()), &written, 0) >= 0 && written == input.size());
    return output;
}
std::string HashHex(std::string_view input, std::string_view algorithm) {
    Require(input.size() <= MaxInput);
    const bool md5 = algorithm == "MD5" || algorithm == "md5";
    Require(md5 || algorithm == "SHA256" || algorithm == "sha256" || algorithm == "SHA-256");
    Algorithm hash(md5 ? BCRYPT_MD5_ALGORITHM : BCRYPT_SHA256_ALGORITHM);
    std::string output(md5 ? 16 : 32, '\0');
    Require(BCryptHash(hash.value, nullptr, 0, Bytes(input), static_cast<ULONG>(input.size()),
        Bytes(output), static_cast<ULONG>(output.size())) >= 0);
    return Hex(output);
}
std::string Aes(std::string_view input, std::string_view key, std::string_view iv, bool encrypt) {
    Require(input.size() <= MaxInput && (key.size() == 16 || key.size() == 24 || key.size() == 32) &&
        (iv.empty() || iv.size() == 16) && (encrypt || (!input.empty() && input.size() % 16 == 0)));
    Algorithm algorithm(BCRYPT_AES_ALGORITHM);
    const auto mode = iv.empty() ? BCRYPT_CHAIN_MODE_ECB : BCRYPT_CHAIN_MODE_CBC;
    Require(BCryptSetProperty(algorithm.value, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(mode)),
        static_cast<ULONG>((wcslen(mode) + 1) * sizeof(wchar_t)), 0) >= 0);
    Key handle;
    Require(BCryptGenerateSymmetricKey(algorithm.value, &handle.value, nullptr, 0,
        Bytes(key), static_cast<ULONG>(key.size()), 0) >= 0);
    std::string workingIv(iv), output(input.size() + 16, '\0');
    ULONG written = 0;
    const auto crypt = encrypt ? BCryptEncrypt : BCryptDecrypt;
    const auto status = crypt(handle.value, Bytes(input), static_cast<ULONG>(input.size()), nullptr,
        workingIv.empty() ? nullptr : Bytes(workingIv), static_cast<ULONG>(workingIv.size()),
        Bytes(output), static_cast<ULONG>(output.size()), &written, BCRYPT_BLOCK_PADDING);
    if (status < 0) { SecureZeroMemory(output.data(), output.size()); Require(false); }
    output.resize(written);
    return output;
}
std::string RsaEncrypt(std::string_view input, std::string_view publicPem, bool raw) {
    Require(input.size() <= 1024 && !publicPem.empty() && publicPem.size() <= 16384 &&
        publicPem.find('\0') == publicPem.npos);
    DWORD size = 0;
    Require(CryptStringToBinaryA(publicPem.data(), static_cast<DWORD>(publicPem.size()),
        CRYPT_STRING_BASE64HEADER, nullptr, &size, nullptr, nullptr));
    Require(size <= 8192);
    std::vector<BYTE> der(size);
    Require(CryptStringToBinaryA(publicPem.data(), static_cast<DWORD>(publicPem.size()),
        CRYPT_STRING_BASE64HEADER, der.data(), &size, nullptr, nullptr));
    Key key;
    Local decoded;
    DWORD decodedSize = 0;
    if (publicPem.find("-----BEGIN PUBLIC KEY-----") != publicPem.npos) {
        Require(CryptDecodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, der.data(), size,
            CRYPT_DECODE_ALLOC_FLAG, nullptr, &decoded.value, &decodedSize));
        auto* info = static_cast<CERT_PUBLIC_KEY_INFO*>(decoded.value);
        Require(info->Algorithm.pszObjId && std::strcmp(info->Algorithm.pszObjId, szOID_RSA_RSA) == 0);
        Require(CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, info, 0, nullptr, &key.value));
    } else {
        Require(publicPem.find("-----BEGIN RSA PUBLIC KEY-----") != publicPem.npos);
        Require(CryptDecodeObjectEx(X509_ASN_ENCODING, RSA_CSP_PUBLICKEYBLOB, der.data(), size,
            CRYPT_DECODE_ALLOC_FLAG, nullptr, &decoded.value, &decodedSize));
        Require(decodedSize >= sizeof(BLOBHEADER) + sizeof(RSAPUBKEY));
        const auto* rsa = reinterpret_cast<const RSAPUBKEY*>(static_cast<const BYTE*>(decoded.value) + sizeof(BLOBHEADER));
        Require(rsa->magic == 0x31415352 && rsa->bitlen >= 512 && rsa->bitlen <= 8192 &&
            rsa->bitlen % 8 == 0 && rsa->pubexp >= 3 && (rsa->pubexp & 1));
        const ULONG modulusSize = rsa->bitlen / 8;
        Require(decodedSize == sizeof(BLOBHEADER) + sizeof(RSAPUBKEY) + modulusSize);
        BYTE exponent[4] = {static_cast<BYTE>(rsa->pubexp >> 24), static_cast<BYTE>(rsa->pubexp >> 16),
            static_cast<BYTE>(rsa->pubexp >> 8), static_cast<BYTE>(rsa->pubexp)};
        std::size_t start = 0;
        while (start < 3 && exponent[start] == 0) ++start;
        BCRYPT_RSAKEY_BLOB header{BCRYPT_RSAPUBLIC_MAGIC, rsa->bitlen, static_cast<ULONG>(4 - start), modulusSize, 0, 0};
        std::vector<BYTE> blob(sizeof(header) + header.cbPublicExp + modulusSize);
        std::memcpy(blob.data(), &header, sizeof(header));
        std::memcpy(blob.data() + sizeof(header), exponent + start, header.cbPublicExp);
        const auto* modulus = reinterpret_cast<const BYTE*>(rsa + 1);
        std::reverse_copy(modulus, modulus + modulusSize, blob.begin() + sizeof(header) + header.cbPublicExp);
        Algorithm algorithm(BCRYPT_RSA_ALGORITHM);
        Require(BCryptImportKeyPair(algorithm.value, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key.value,
            blob.data(), static_cast<ULONG>(blob.size()), 0) >= 0);
    }
    ULONG bits = 0, count = 0;
    Require(BCryptGetProperty(key.value, BCRYPT_KEY_LENGTH, reinterpret_cast<PUCHAR>(&bits),
        sizeof(bits), &count, 0) >= 0 && bits >= 512 && bits <= 8192 && bits % 8 == 0);
    const auto modulusSize = bits / 8;
    Require(input.size() <= (raw ? modulusSize : modulusSize - 11));
    // CNG raw RSA requires a full-width, big-endian integer.
    std::string padded;
    if (raw) { padded.assign(modulusSize - input.size(), '\0'); padded.append(input); input = padded; }
    std::string output(modulusSize, '\0');
    const auto status = BCryptEncrypt(key.value, Bytes(input), static_cast<ULONG>(input.size()), nullptr,
        nullptr, 0, Bytes(output), static_cast<ULONG>(output.size()), &count, raw ? BCRYPT_PAD_NONE : BCRYPT_PAD_PKCS1);
    SecureZeroMemory(padded.data(), padded.size());
    Require(status >= 0);
    output.resize(count);
    return output;
}

namespace {
std::string DerTag(unsigned char tag, std::string_view content) {
    Require(content.size() <= 65535);
    std::string out;
    out.push_back(static_cast<char>(tag));
    if (content.size() < 128) {
        out.push_back(static_cast<char>(content.size()));
    } else if (content.size() < 256) {
        out.push_back(static_cast<char>(0x81));
        out.push_back(static_cast<char>(content.size()));
    } else {
        out.push_back(static_cast<char>(0x82));
        out.push_back(static_cast<char>((content.size() >> 8) & 0xff));
        out.push_back(static_cast<char>(content.size() & 0xff));
    }
    out.append(content);
    return out;
}
std::string DerInt(std::string_view bigEndian) {
    while (bigEndian.size() > 1 && bigEndian.front() == '\0') bigEndian.remove_prefix(1);
    std::string body;
    if (bigEndian.empty() || static_cast<unsigned char>(bigEndian.front()) >= 0x80) body.push_back('\0');
    body.append(bigEndian);
    return DerTag(0x02, body);
}
std::string EcdsaRawToDer(std::string_view raw64) {
    Require(raw64.size() == 64);
    return DerTag(0x30, DerInt(raw64.substr(0, 32)) + DerInt(raw64.substr(32, 32)));
}
std::string Wrap64(std::string_view b64) {
    std::string out;
    for (std::size_t i = 0; i < b64.size(); i += 64) {
        if (i) out.push_back('\n');
        out.append(b64.substr(i, 64));
    }
    return out;
}
std::string Sha256Raw(std::string_view input) {
    Require(input.size() <= MaxInput);
    Algorithm hash(BCRYPT_SHA256_ALGORITHM);
    std::string output(32, '\0');
    Require(BCryptHash(hash.value, nullptr, 0, Bytes(input), static_cast<ULONG>(input.size()),
        Bytes(output), 32) >= 0);
    return output;
}
std::string_view ReadTlv(std::string_view& cursor, unsigned char expectedTag) {
    Require(cursor.size() >= 2 && static_cast<unsigned char>(cursor[0]) == expectedTag);
    const unsigned char firstLen = static_cast<unsigned char>(cursor[1]);
    std::size_t offset = 2;
    std::size_t len = 0;
    if (firstLen < 0x80) {
        len = firstLen;
    } else {
        const std::size_t count = firstLen & 0x7f;
        Require(count >= 1 && count <= 2 && cursor.size() >= offset + count);
        for (std::size_t i = 0; i < count; ++i) len = (len << 8) | static_cast<unsigned char>(cursor[offset++]);
        Require(len >= 0x80);
    }
    Require(cursor.size() >= offset + len);
    auto value = cursor.substr(offset, len);
    cursor.remove_prefix(offset + len);
    return value;
}
std::string PemDecode(std::string_view pem, const char* header) {
    Require(!pem.empty() && pem.size() <= 16384 && pem.find('\0') == pem.npos && pem.find(header) != pem.npos);
    DWORD size = 0;
    Require(CryptStringToBinaryA(pem.data(), static_cast<DWORD>(pem.size()),
        CRYPT_STRING_BASE64HEADER, nullptr, &size, nullptr, nullptr));
    Require(size > 0 && size <= 8192);
    std::string der(size, '\0');
    Require(CryptStringToBinaryA(pem.data(), static_cast<DWORD>(pem.size()),
        CRYPT_STRING_BASE64HEADER, Bytes(der), &size, nullptr, nullptr));
    der.resize(size);
    return der;
}
}  // namespace

QishuiGuardKeyPair CreateQishuiGuard() {
    Algorithm alg(BCRYPT_ECDSA_P256_ALGORITHM);
    Key key;
    Require(BCryptGenerateKeyPair(alg.value, &key.value, 256, 0) >= 0 &&
        BCryptFinalizeKeyPair(key.value, 0) >= 0);
    ULONG blobSize = sizeof(BCRYPT_ECCKEY_BLOB) + 96;
    std::string blob(blobSize, '\0');
    ULONG exported = 0;
    Require(BCryptExportKey(key.value, nullptr, BCRYPT_ECCPRIVATE_BLOB, Bytes(blob), blobSize, &exported, 0) >= 0 &&
        exported == blobSize);
    const auto* header = reinterpret_cast<const BCRYPT_ECCKEY_BLOB*>(blob.data());
    Require(header->dwMagic == BCRYPT_ECDSA_PRIVATE_P256_MAGIC && header->cbKey == 32);
    const std::string_view x(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), 32);
    const std::string_view y(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB) + 32, 32);
    const std::string_view d(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB) + 64, 32);

    // OIDs: 1.2.840.10045.2.1 (ecPublicKey), 1.2.840.10045.3.1.7 (prime256v1), 1.2.840.10045.4.3.2 (ecdsa-with-SHA256)
    const std::string oidEc("\x2a\x86\x48\xce\x3d\x02\x01", 7);
    const std::string oidP256("\x2a\x86\x48\xce\x3d\x03\x01\x07", 8);
    const std::string oidSha256("\x2a\x86\x48\xce\x3d\x04\x03\x02", 8);
    const std::string algId = DerTag(0x30, DerTag(0x06, oidEc) + DerTag(0x06, oidP256));
    std::string pubPoint(1, '\x04');
    pubPoint.append(x).append(y);
    const std::string pubBitString = DerTag(0x03, std::string(1, '\0') + pubPoint);
    const std::string spki = DerTag(0x30, algId + pubBitString);

    std::string ecPrivate = DerTag(0x30,
        DerTag(0x02, std::string(1, '\x01')) +
        DerTag(0x04, d) +
        DerTag(0xA1, pubBitString));
    std::string pkcs8 = DerTag(0x30,
        DerTag(0x02, std::string(1, '\0')) +
        algId +
        DerTag(0x04, ecPrivate));
    std::string guardKey = "-----BEGIN PRIVATE KEY-----\n" + Wrap64(Base64(pkcs8)) + "\n-----END PRIVATE KEY-----\n";
    SecureZeroMemory(blob.data(), blob.size());
    SecureZeroMemory(ecPrivate.data(), ecPrivate.size());
    SecureZeroMemory(pkcs8.data(), pkcs8.size());

    auto rdn = [](unsigned char attrId, std::string_view val) {
        const unsigned char oidBytes[] = {0x55, 0x04, attrId};
        return DerTag(0x31, DerTag(0x30,
            DerTag(0x06, std::string_view(reinterpret_cast<const char*>(oidBytes), 3)) +
            DerTag(0x0C, val)));
    };
    const std::string subject = DerTag(0x30, rdn(3, "bd-ticket-guard") + rdn(11, "") + rdn(10, ""));
    const std::string info = DerTag(0x30, DerTag(0x02, std::string(1, '\0')) + subject + spki + DerTag(0xA0, ""));
    const std::string digest = Sha256Raw(info);
    std::string rawSig(64, '\0');
    ULONG sigLen = 0;
    Require(BCryptSignHash(key.value, nullptr, Bytes(digest), static_cast<ULONG>(digest.size()),
        Bytes(rawSig), static_cast<ULONG>(rawSig.size()), &sigLen, 0) >= 0 && sigLen == 64);
    const std::string derSig = EcdsaRawToDer(rawSig);
    const std::string req = DerTag(0x30,
        info +
        DerTag(0x30, DerTag(0x06, oidSha256)) +
        DerTag(0x03, std::string(1, '\0') + derSig));
    const std::string csrPem = "-----BEGIN CERTIFICATE REQUEST-----\n" + Wrap64(Base64(req)) + "\n-----END CERTIFICATE REQUEST-----\n";
    return {std::move(guardKey), Base64(csrPem)};
}

std::string SignQishuiTicketGuard(std::string_view guardKeyPem, std::string_view input) {
    Require(input.size() <= MaxInput);
    std::string pkcs8 = PemDecode(guardKeyPem, "-----BEGIN PRIVATE KEY-----");
    std::string_view cur(pkcs8);
    auto root = ReadTlv(cur, 0x30);
    Require(cur.empty());
    Require(ReadTlv(root, 0x02) == std::string_view("\0", 1));
    auto alg = ReadTlv(root, 0x30);
    Require(ReadTlv(alg, 0x06) == std::string_view("\x2a\x86\x48\xce\x3d\x02\x01", 7));
    Require(ReadTlv(alg, 0x06) == std::string_view("\x2a\x86\x48\xce\x3d\x03\x01\x07", 8));
    Require(alg.empty());
    auto privOctet = ReadTlv(root, 0x04);
    Require(root.empty());

    auto ecSeq = ReadTlv(privOctet, 0x30);
    Require(privOctet.empty());
    Require(ReadTlv(ecSeq, 0x02) == std::string_view("\x01", 1));
    const auto d = ReadTlv(ecSeq, 0x04);
    Require(d.size() == 32);
    if (!ecSeq.empty() && static_cast<unsigned char>(ecSeq[0]) == 0xA0) {
        auto curveWrap = ReadTlv(ecSeq, 0xA0);
        Require(ReadTlv(curveWrap, 0x06) == std::string_view("\x2a\x86\x48\xce\x3d\x03\x01\x07", 8));
        Require(curveWrap.empty());
    }
    auto pubWrap = ReadTlv(ecSeq, 0xA1);
    Require(ecSeq.empty());
    auto pubBits = ReadTlv(pubWrap, 0x03);
    Require(pubWrap.empty() && pubBits.size() == 66 && pubBits[0] == '\0' && pubBits[1] == '\x04');
    const auto x = pubBits.substr(2, 32);
    const auto y = pubBits.substr(34, 32);

    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PRIVATE_P256_MAGIC, 32};
    std::string blob(sizeof(header) + 96, '\0');
    std::memcpy(blob.data(), &header, sizeof(header));
    std::memcpy(blob.data() + sizeof(header), x.data(), 32);
    std::memcpy(blob.data() + sizeof(header) + 32, y.data(), 32);
    std::memcpy(blob.data() + sizeof(header) + 64, d.data(), 32);
    SecureZeroMemory(pkcs8.data(), pkcs8.size());

    Algorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM);
    Key key;
    const auto imported = BCryptImportKeyPair(algorithm.value, nullptr, BCRYPT_ECCPRIVATE_BLOB,
        &key.value, Bytes(blob), static_cast<ULONG>(blob.size()), 0);
    SecureZeroMemory(blob.data(), blob.size());
    Require(imported >= 0);

    const std::string digest = Sha256Raw(input);
    std::string rawSig(64, '\0');
    ULONG sigLen = 0;
    Require(BCryptSignHash(key.value, nullptr, Bytes(digest), static_cast<ULONG>(digest.size()),
        Bytes(rawSig), static_cast<ULONG>(rawSig.size()), &sigLen, 0) >= 0 && sigLen == 64);
    return EcdsaRawToDer(rawSig);
}
}  // namespace lume::music::auth
