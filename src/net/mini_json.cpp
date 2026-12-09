#include "net/mini_json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace xcm::net {

namespace {

constexpr int    kMaxJsonDepth = 32;
constexpr size_t kMaxJsonInput = 32u * 1024u * 1024u; // 32 MB safety bound

void append_utf8_codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

struct Parser {
    const char* s   = nullptr;
    size_t      len = 0;
    size_t      pos = 0;
    std::string err;

    void skip_ws() {
        while (pos < len) {
            char c = s[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else {
                break;
            }
        }
    }

    bool parse_hex4(uint16_t& out) {
        if (pos + 4 > len) return false;
        uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            int n = hex_nibble(s[pos + i]);
            if (n < 0) return false;
            v = static_cast<uint16_t>((v << 4) | static_cast<uint16_t>(n));
        }
        pos += 4;
        out = v;
        return true;
    }

    bool parse_string_raw(std::string& out) {
        if (pos >= len || s[pos] != '"') {
            err = "Expected '\"'";
            return false;
        }
        ++pos;
        out.clear();
        while (pos < len) {
            unsigned char c = static_cast<unsigned char>(s[pos++]);
            if (c == '"') {
                return true;
            }
            if (c < 0x20u) {
                err = "Unescaped control char in string";
                return false;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos >= len) {
                err = "Truncated string escape";
                return false;
            }
            char esc = s[pos++];
            switch (esc) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    uint16_t u1 = 0;
                    if (!parse_hex4(u1)) {
                        err = "Invalid \\uXXXX escape";
                        return false;
                    }
                    uint32_t cp = u1;
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (pos + 2 <= len && s[pos] == '\\' && s[pos + 1] == 'u') {
                            pos += 2;
                            uint16_t u2 = 0;
                            if (!parse_hex4(u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                                err = "Invalid UTF-16 surrogate pair";
                                return false;
                            }
                            cp = 0x10000u + (((static_cast<uint32_t>(u1) - 0xD800u) << 10) |
                                             (static_cast<uint32_t>(u2) - 0xDC00u));
                        } else {
                            cp = 0xFFFDu;
                        }
                    } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        cp = 0xFFFDu;
                    }
                    append_utf8_codepoint(out, cp);
                    break;
                }
                default:
                    err = "Unknown escape sequence";
                    return false;
            }
        }
        err = "Unterminated string";
        return false;
    }

    bool parse_number(JsonValue& out) {
        size_t start = pos;
        if (pos < len && s[pos] == '-') ++pos;
        if (pos >= len || s[pos] < '0' || s[pos] > '9') {
            err = "Invalid number";
            return false;
        }
        if (s[pos] == '0') {
            ++pos;
        } else {
            while (pos < len && s[pos] >= '0' && s[pos] <= '9') ++pos;
        }
        bool is_float = false;
        if (pos < len && s[pos] == '.') {
            is_float = true;
            ++pos;
            if (pos >= len || s[pos] < '0' || s[pos] > '9') {
                err = "Invalid fraction in number";
                return false;
            }
            while (pos < len && s[pos] >= '0' && s[pos] <= '9') ++pos;
        }
        if (pos < len && (s[pos] == 'e' || s[pos] == 'E')) {
            is_float = true;
            ++pos;
            if (pos < len && (s[pos] == '+' || s[pos] == '-')) ++pos;
            if (pos >= len || s[pos] < '0' || s[pos] > '9') {
                err = "Invalid exponent in number";
                return false;
            }
            while (pos < len && s[pos] >= '0' && s[pos] <= '9') ++pos;
        }

        const char* b = s + start;
        const char* e = s + pos;
        if (!is_float) {
            if (*b != '-') {
                uint64_t uv = 0;
                auto [ptr, ec] = std::from_chars(b, e, uv);
                if (ec == std::errc() && ptr == e) {
                    out = JsonValue::make_uint(uv);
                    return true;
                }
            } else {
                int64_t iv = 0;
                auto [ptr, ec] = std::from_chars(b, e, iv);
                if (ec == std::errc() && ptr == e) {
                    out = JsonValue::make_int(iv);
                    return true;
                }
            }
        }

        std::string num_str(b, static_cast<size_t>(e - b));
        char* endp = nullptr;
        double dv = std::strtod(num_str.c_str(), &endp);
        if (!endp || *endp != '\0' || !std::isfinite(dv)) {
            err = "Number out of range";
            return false;
        }
        out = JsonValue::make_double(dv);
        return true;
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxJsonDepth) {
            err = "JSON nesting depth exceeded";
            return false;
        }
        skip_ws();
        if (pos >= len) {
            err = "Unexpected end of JSON";
            return false;
        }
        char c = s[pos];
        if (c == 'n') {
            if (pos + 4 <= len && std::memcmp(s + pos, "null", 4) == 0) {
                pos += 4;
                out = JsonValue::make_null();
                return true;
            }
            err = "Invalid literal";
            return false;
        }
        if (c == 't') {
            if (pos + 4 <= len && std::memcmp(s + pos, "true", 4) == 0) {
                pos += 4;
                out = JsonValue::make_bool(true);
                return true;
            }
            err = "Invalid literal";
            return false;
        }
        if (c == 'f') {
            if (pos + 5 <= len && std::memcmp(s + pos, "false", 5) == 0) {
                pos += 5;
                out = JsonValue::make_bool(false);
                return true;
            }
            err = "Invalid literal";
            return false;
        }
        if (c == '"') {
            std::string str;
            if (!parse_string_raw(str)) return false;
            out = JsonValue::make_string(std::move(str));
            return true;
        }
        if (c == '[') {
            ++pos;
            out = JsonValue::make_array();
            skip_ws();
            if (pos < len && s[pos] == ']') {
                ++pos;
                return true;
            }
            for (;;) {
                JsonValue elem;
                if (!parse_value(elem, depth + 1)) return false;
                out.push_back(std::move(elem));
                skip_ws();
                if (pos < len && s[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < len && s[pos] == ']') {
                    ++pos;
                    return true;
                }
                err = "Expected ',' or ']' in array";
                return false;
            }
        }
        if (c == '{') {
            ++pos;
            out = JsonValue::make_object();
            skip_ws();
            if (pos < len && s[pos] == '}') {
                ++pos;
                return true;
            }
            for (;;) {
                skip_ws();
                std::string key;
                if (!parse_string_raw(key)) return false;
                skip_ws();
                if (pos >= len || s[pos] != ':') {
                    err = "Expected ':' after object key";
                    return false;
                }
                ++pos;
                JsonValue val;
                if (!parse_value(val, depth + 1)) return false;
                out.set(std::move(key), std::move(val));
                skip_ws();
                if (pos < len && s[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < len && s[pos] == '}') {
                    ++pos;
                    return true;
                }
                err = "Expected ',' or '}' in object";
                return false;
            }
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        err = "Unexpected character in JSON";
        return false;
    }
};

void escape_json_string(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void dump_value_into(std::string& out, const JsonValue& v) {
    switch (v.type()) {
        case JsonType::Null:
            out += "null";
            break;
        case JsonType::Bool:
            out += v.as_bool() ? "true" : "false";
            break;
        case JsonType::Int: {
            char buf[32];
            int64_t iv = v.as_int64();
            auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), iv);
            if (ec == std::errc()) {
                out.append(buf, static_cast<size_t>(ptr - buf));
            } else {
                out += "0";
            }
            break;
        }
        case JsonType::Double: {
            double dv = v.as_double();
            if (!std::isfinite(dv)) {
                out += "0.0";
            } else {
                char buf[48];
                std::snprintf(buf, sizeof(buf), "%.9g", dv);
                // Ensure JSON decimal point is always '.' even under comma-decimal LC_NUMERIC locales
                for (char* p = buf; *p; ++p) {
                    if (*p == ',') *p = '.';
                }
                out += buf;
            }
            break;
        }
        case JsonType::String:
            escape_json_string(out, v.as_string());
            break;
        case JsonType::Array: {
            out.push_back('[');
            const auto& arr = v.as_array();
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                dump_value_into(out, arr[i]);
            }
            out.push_back(']');
            break;
        }
        case JsonType::Object: {
            out.push_back('{');
            const auto& obj = v.as_object();
            for (size_t i = 0; i < obj.size(); ++i) {
                if (i > 0) out.push_back(',');
                escape_json_string(out, obj[i].first);
                out.push_back(':');
                dump_value_into(out, obj[i].second);
            }
            out.push_back('}');
            break;
        }
    }
}

} // namespace

JsonValue JsonValue::make_bool(bool b) {
    JsonValue v;
    v.type_     = JsonType::Bool;
    v.bool_val_ = b;
    return v;
}

JsonValue JsonValue::make_int(int64_t val) {
    JsonValue v;
    v.type_    = JsonType::Int;
    v.int_val_ = val;
    v.dbl_val_ = static_cast<double>(val);
    return v;
}

JsonValue JsonValue::make_uint(uint64_t val) {
    // Preserve exact 64-bit unsigned IDs (like xxHash64 track_ids) via signed two's-complement int64
    // or string if caller prefers; in JSON, <= INT64_MAX serializes as exact integer.
    if (val <= static_cast<uint64_t>(INT64_MAX)) {
        return make_int(static_cast<int64_t>(val));
    }
    // For values > INT64_MAX, store exact decimal string? Or int64 cast?
    // Wait: let's store as string? No — if caller calls as_uint64(), support both numeric & string!
    char buf[32];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), val);
    (void)ec;
    return make_string(std::string(buf, static_cast<size_t>(ptr - buf)));
}

JsonValue JsonValue::make_double(double val) {
    JsonValue v;
    v.type_    = JsonType::Double;
    v.dbl_val_ = val;
    v.int_val_ = static_cast<int64_t>(val);
    return v;
}

JsonValue JsonValue::make_string(std::string s) {
    JsonValue v;
    v.type_    = JsonType::String;
    v.str_val_ = std::move(s);
    return v;
}

JsonValue JsonValue::make_array() {
    JsonValue v;
    v.type_ = JsonType::Array;
    return v;
}

JsonValue JsonValue::make_object() {
    JsonValue v;
    v.type_ = JsonType::Object;
    return v;
}

bool JsonValue::as_bool(bool def) const noexcept {
    if (type_ == JsonType::Bool) return bool_val_;
    if (type_ == JsonType::Int)  return int_val_ != 0;
    return def;
}

int64_t JsonValue::as_int64(int64_t def) const noexcept {
    if (type_ == JsonType::Int)    return int_val_;
    if (type_ == JsonType::Double) return static_cast<int64_t>(dbl_val_);
    if (type_ == JsonType::String && !str_val_.empty()) {
        int64_t iv = 0;
        const char* b = str_val_.data();
        const char* e = b + str_val_.size();
        auto [ptr, ec] = std::from_chars(b, e, iv);
        if (ec == std::errc() && ptr == e) return iv;
    }
    return def;
}

uint64_t JsonValue::as_uint64(uint64_t def) const noexcept {
    if (type_ == JsonType::Int && int_val_ >= 0) return static_cast<uint64_t>(int_val_);
    if (type_ == JsonType::Double && dbl_val_ >= 0.0) return static_cast<uint64_t>(dbl_val_);
    if (type_ == JsonType::String && !str_val_.empty()) {
        uint64_t uv = 0;
        const char* b = str_val_.data();
        const char* e = b + str_val_.size();
        auto [ptr, ec] = std::from_chars(b, e, uv);
        if (ec == std::errc() && ptr == e) return uv;
    }
    return def;
}

double JsonValue::as_double(double def) const noexcept {
    if (type_ == JsonType::Double) return dbl_val_;
    if (type_ == JsonType::Int)    return static_cast<double>(int_val_);
    return def;
}

const std::string& JsonValue::as_string() const noexcept {
    static const std::string kEmpty;
    return (type_ == JsonType::String) ? str_val_ : kEmpty;
}

const JsonValue::Array& JsonValue::as_array() const noexcept {
    static const Array kEmpty;
    return (type_ == JsonType::Array) ? arr_val_ : kEmpty;
}

const JsonValue::Object& JsonValue::as_object() const noexcept {
    static const Object kEmpty;
    return (type_ == JsonType::Object) ? obj_val_ : kEmpty;
}

void JsonValue::push_back(JsonValue val) {
    if (type_ != JsonType::Array) {
        type_ = JsonType::Array;
        arr_val_.clear();
    }
    arr_val_.push_back(std::move(val));
}

void JsonValue::set(std::string key, JsonValue val) {
    if (type_ != JsonType::Object) {
        type_ = JsonType::Object;
        obj_val_.clear();
    }
    for (auto& kv : obj_val_) {
        if (kv.first == key) {
            kv.second = std::move(val);
            return;
        }
    }
    obj_val_.emplace_back(std::move(key), std::move(val));
}

const JsonValue* JsonValue::find(const char* key) const noexcept {
    if (type_ != JsonType::Object || !key) return nullptr;
    for (const auto& kv : obj_val_) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

std::string JsonValue::get_str(const char* key, const char* def) const {
    const JsonValue* v = find(key);
    if (v && v->is_string()) return v->as_string();
    return def ? std::string(def) : std::string();
}

int64_t JsonValue::get_int64(const char* key, int64_t def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_int64(def) : def;
}

uint64_t JsonValue::get_uint64(const char* key, uint64_t def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_uint64(def) : def;
}

double JsonValue::get_double(const char* key, double def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_double(def) : def;
}

bool JsonValue::get_bool(const char* key, bool def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_bool(def) : def;
}

std::string JsonValue::dump() const {
    std::string out;
    out.reserve(128);
    dump_value_into(out, *this);
    return out;
}

bool JsonValue::parse(const std::string& input, JsonValue& out_val, std::string* out_err) {
    if (input.size() > kMaxJsonInput) {
        if (out_err) *out_err = "JSON payload exceeds maximum size";
        return false;
    }
    Parser p{input.data(), input.size(), 0, {}};
    JsonValue tmp;
    if (!p.parse_value(tmp, 0)) {
        if (out_err) *out_err = p.err;
        return false;
    }
    p.skip_ws();
    if (p.pos != p.len) {
        if (out_err) *out_err = "Trailing characters after JSON value";
        return false;
    }
    out_val = std::move(tmp);
    return true;
}

} // namespace xcm::net
