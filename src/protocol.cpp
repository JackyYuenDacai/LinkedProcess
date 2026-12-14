#include "lp.hpp"
#include <climits>
#ifdef _WIN32
#include <windows.h>

#include <bcrypt.h>
#else
#include <openssl/hmac.h>
#include <openssl/rand.h>
#endif

namespace lp {
string randomBytes(size_t count) {
    require(count <= INT_MAX, "random request too large");
    string s(count, 0);
    auto *data = reinterpret_cast<unsigned char *>(s.data());
#ifdef _WIN32
    require(BCryptGenRandom(nullptr, data, ULONG(count), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0,
            "random source failed");
#else
    require(RAND_bytes(data, int(count)) == 1, "random source failed");
#endif
    return s;
}
static constexpr char hex[] = "0123456789abcdef";
string keygen() {
    string result;
    for (unsigned char c : randomBytes(32)) {
        result += hex[c >> 4];
        result += hex[c & 15];
    }
    return result;
}
string mac(const string &key, const string &data) {
    string output(32, 0);
    auto *p = reinterpret_cast<const unsigned char *>(data.data());
    auto *dst = reinterpret_cast<unsigned char *>(output.data());
#ifdef _WIN32
    BCRYPT_ALG_HANDLE alg = nullptr;
    require(!BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                         BCRYPT_ALG_HANDLE_HMAC_FLAG),
            "HMAC provider unavailable");
    BCRYPT_HASH_HANDLE hash = nullptr;
    auto *secret = reinterpret_cast<PUCHAR>(const_cast<char *>(key.data()));
    bool ok = BCryptCreateHash(alg, &hash, nullptr, 0, secret, ULONG(key.size()), 0) == 0 &&
              BCryptHashData(hash, const_cast<PUCHAR>(p), ULONG(data.size()), 0) == 0 &&
              BCryptFinishHash(hash, dst, 32, 0) == 0;
    if (hash)
        BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    require(ok, "HMAC failed");
#else
    require(HMAC(EVP_sha256(), key.data(), int(key.size()), p, data.size(), dst, nullptr) !=
                nullptr,
            "HMAC failed");
#endif
    return output;
}
void verify(const string &expected, const string &actual) {
    require(expected.size() == 32 && actual.size() == 32, "authentication failed");
    volatile unsigned diff = 0;
    for (size_t i = 0; i < 32; ++i)
        diff |= unsigned(expected[i] ^ actual[i]);
    require(!diff, "authentication failed");
}

namespace {
void validateUtf8(const string &s) {
    for (size_t i = 0; i < s.size();) {
        unsigned c = (unsigned char)s[i++];
        if (c < 128)
            continue;
        require(c >= 194 && c <= 244, "invalid UTF-8");
        unsigned n = c < 224 ? 1 : c < 240 ? 2 : 3;
        unsigned cp = c & (127u >> (n + 1));
        for (unsigned j = 0; j < n; ++j) {
            require(i < s.size() && (s[i] & 192) == 128, "invalid UTF-8");
            cp = (cp << 6) | (s[i++] & 63);
        }
        require((n != 2 || cp >= 2048) && (n != 3 || cp >= 65536) && cp <= 0x10ffff &&
                    (cp < 0xd800 || cp > 0xdfff),
                "invalid UTF-8");
    }
}
void appendScalar(string &out, unsigned c) {
    require(c > 0 && c <= 0x10ffff && (c < 0xd800 || c > 0xdfff), "invalid Unicode scalar");
    if (c < 128) {
        out += char(c);
        return;
    }
    if (c < 2048)
        out += char(192 | (c >> 6));
    else {
        if (c <= 65535)
            out += char(224 | (c >> 12));
        else {
            out += char(240 | (c >> 18));
            out += char(128 | ((c >> 12) & 63));
        }
        out += char(128 | ((c >> 6) & 63));
    }
    out += char(128 | (c & 63));
}
// The wire format only permits an array of strings, with no nested objects.
struct Parser {
    const string &text;
    size_t i = 0;
    char next() {
        require(i < text.size(), "truncated arguments");
        return text[i++];
    }
    void space() {
        while (i < text.size() &&
               (text[i] == ' ' || text[i] == '\r' || text[i] == '\t' || text[i] == '\n'))
            ++i;
    }
    unsigned unit() {
        unsigned v = 0;
        for (int j = 0; j < 4; ++j) {
            char c = next();
            if (c >= 'A' && c <= 'F')
                c = char(c + 32);
            require((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'), "invalid Unicode escape");
            v = v * 16 + (c <= '9' ? c - '0' : 10 + c - 'a');
        }
        return v;
    }
    string item() {
        space();
        require(next() == '"', "expected a string argument");
        string value;
        for (;;) {
            char c = next();
            if (c == '"')
                return value;
            require((unsigned char)c >= 32, "invalid control character");
            if (c != '\\') {
                value += c;
                continue;
            }
            switch (c = next()) {
            case '"':
            case '\\':
            case '/':
                value += c;
                break;
            case 'n':
                value += '\n';
                break;
            case 'r':
                value += '\r';
                break;
            case 't':
                value += '\t';
                break;
            case 'b':
                value += '\b';
                break;
            case 'f':
                value += '\f';
                break;
            case 'u': {
                unsigned cp = unit();
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    require(next() == '\\' && next() == 'u', "missing low surrogate");
                    unsigned low = unit();
                    require(low >= 0xdc00 && low <= 0xdfff, "invalid low surrogate");
                    cp = 65536 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                }
                appendScalar(value, cp);
                break;
            }
            default:
                throw Error("invalid JSON escape");
            }
        }
    }
};
void checkCode(const string &s) {
    require(s.size() <= 4194304 && s.compare(0, 4, "LNK\1") == 0,
            "expected Linked v1 bytecode (max 4 MiB)");
}
} // namespace
string quote(const string &s) {
    validateUtf8(s);
    string result = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            result += '\\';
            result += char(c);
        } else if (c == '\n')
            result += "\\n";
        else if (c < 32) {
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        } else
            result += char(c);
    }
    return result + '"';
}
Args parseArgs(const string &text) {
    require(text.size() <= 8192, "arguments exceed 8192 bytes");
    validateUtf8(text);
    Parser p{text};
    Args args;
    p.space();
    require(p.next() == '[', "expected string array");
    p.space();
    if (p.i < text.size() && text[p.i] == ']')
        ++p.i;
    else
        for (;;) {
            require(args.size() < 128, "too many arguments");
            args.push_back(p.item());
            p.space();
            char c = p.next();
            if (c == ']')
                break;
            require(c == ',', "expected comma");
        }
    p.space();
    require(p.i == text.size(), "trailing JSON");
    return args;
}
string job(const string &code, const Args &args) {
    checkCode(code);
    require(args.size() <= 128, "too many arguments");
    string raw = "[";
    for (auto &a : args) {
        require(a.find('\0') == string::npos, "embedded NUL");
        if (raw.size() > 1)
            raw += ',';
        raw += quote(a);
    }
    raw += ']';
    require(raw.size() <= 8192, "arguments exceed 8192 bytes");
    string message = "J";
    for (int shift = 24; shift >= 0; shift -= 8)
        message += char((raw.size() >> shift) & 255);
    return message + raw + code;
}
Job decode(const string &payload) {
    require(payload.size() >= 9 && payload[0] == 'J', "invalid job");
    uint32_t n = 0;
    for (int i = 1; i < 5; i++)
        n = (n << 8) | (unsigned char)payload[i];
    require(n <= 8192 && n <= payload.size() - 5, "invalid argument size");
    auto code = payload.substr(5 + n);
    checkCode(code);
    return {parseArgs(payload.substr(5, n)), std::move(code)};
}
} // namespace lp
