#pragma once

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ktm::mcp {

// Lightweight, exception-free JSON value for MCP JSON-RPC 2.0 (works under /EHs-c- /GR-).
struct JsonValue {
    enum class Type : uint8_t {
        Null = 0,
        Bool,
        Int,
        Double,
        String,
        Array,
        Object
    };

    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;

    Type type = Type::Null;
    bool bool_val = false;
    int64_t int_val = 0;
    double double_val = 0.0;
    std::string str_val;
    Array arr_val;
    Object obj_val;

    JsonValue() = default;
    JsonValue(std::nullptr_t) : type(Type::Null) {}
    JsonValue(bool b) : type(Type::Bool), bool_val(b) {}
    JsonValue(int i) : type(Type::Int), int_val(i) {}
    JsonValue(int64_t i) : type(Type::Int), int_val(i) {}
    JsonValue(uint32_t u) : type(Type::Int), int_val(static_cast<int64_t>(u)) {}
    JsonValue(uint64_t u) : type(Type::Int), int_val(static_cast<int64_t>(u)) {}
    JsonValue(double d) : type(Type::Double), double_val(d) {}
    JsonValue(const char* s) : type(Type::String), str_val(s ? s : "") {}
    JsonValue(std::string s) : type(Type::String), str_val(std::move(s)) {}
    JsonValue(std::string_view sv) : type(Type::String), str_val(sv) {}
    JsonValue(Array a) : type(Type::Array), arr_val(std::move(a)) {}
    JsonValue(Object o) : type(Type::Object), obj_val(std::move(o)) {}

    static JsonValue object() { return JsonValue(Object{}); }
    static JsonValue array() { return JsonValue(Array{}); }

    [[nodiscard]] bool is_null() const noexcept { return type == Type::Null; }
    [[nodiscard]] bool is_bool() const noexcept { return type == Type::Bool; }
    [[nodiscard]] bool is_number() const noexcept { return type == Type::Int || type == Type::Double; }
    [[nodiscard]] bool is_string() const noexcept { return type == Type::String; }
    [[nodiscard]] bool is_array() const noexcept { return type == Type::Array; }
    [[nodiscard]] bool is_object() const noexcept { return type == Type::Object; }

    [[nodiscard]] const JsonValue* find(std::string_view key) const noexcept {
        if (type != Type::Object) return nullptr;
        auto it = obj_val.find(key);
        return (it == obj_val.end()) ? nullptr : &it->second;
    }

    [[nodiscard]] std::string get_string(std::string_view key, std::string fallback = {}) const {
        if (const auto* v = find(key); v && v->is_string()) {
            return v->str_val;
        }
        return fallback;
    }

    [[nodiscard]] bool get_bool(std::string_view key, bool fallback = false) const noexcept {
        if (const auto* v = find(key); v && v->is_bool()) {
            return v->bool_val;
        }
        return fallback;
    }

    [[nodiscard]] int64_t get_int(std::string_view key, int64_t fallback = 0) const noexcept {
        if (const auto* v = find(key)) {
            if (v->type == Type::Int) return v->int_val;
            if (v->type == Type::Double && std::isfinite(v->double_val) &&
                v->double_val >= -9223372036854775808.0 && v->double_val < 9223372036854775808.0) {
                return static_cast<int64_t>(v->double_val);
            }
        }
        return fallback;
    }

    [[nodiscard]] bool try_get_u32(std::string_view key, uint32_t& out) const noexcept {
        const auto* v = find(key);
        if (!v || !v->is_number()) return false;
        if (v->type == Type::Int) {
            if (v->int_val < 0 || v->int_val > 0xFFFFFFFFLL) return false;
            out = static_cast<uint32_t>(v->int_val);
            return true;
        }
        if (v->type == Type::Double && std::isfinite(v->double_val) &&
            v->double_val >= 0.0 && v->double_val <= 4294967295.0 &&
            std::floor(v->double_val) == v->double_val) {
            out = static_cast<uint32_t>(v->double_val);
            return true;
        }
        return false;
    }

    [[nodiscard]] bool try_get_u64(std::string_view key, uint64_t& out) const noexcept {
        const auto* v = find(key);
        if (!v || !v->is_number()) return false;
        if (v->type == Type::Int) {
            if (v->int_val < 0) return false;
            out = static_cast<uint64_t>(v->int_val);
            return true;
        }
        if (v->type == Type::Double && std::isfinite(v->double_val) &&
            v->double_val >= 0.0 && v->double_val < 18446744073709551616.0 &&
            std::floor(v->double_val) == v->double_val) {
            out = static_cast<uint64_t>(v->double_val);
            return true;
        }
        return false;
    }

    [[nodiscard]] uint32_t get_u32(std::string_view key, uint32_t fallback = 0) const noexcept {
        uint32_t out = fallback;
        return try_get_u32(key, out) ? out : fallback;
    }

    void set(std::string key, JsonValue val) {
        if (type != Type::Object) {
            type = Type::Object;
            obj_val.clear();
        }
        obj_val.insert_or_assign(std::move(key), std::move(val));
    }

    void push_back(JsonValue val) {
        if (type != Type::Array) {
            type = Type::Array;
            arr_val.clear();
        }
        arr_val.push_back(std::move(val));
    }
};

namespace detail {

inline void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : s_(input) {}

    bool parse(JsonValue& out, std::string& err) {
        skip_ws();
        if (!parse_value(out, err, 0)) return false;
        skip_ws();
        if (pos_ != s_.size()) {
            err = "Unexpected trailing characters in JSON";
            return false;
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 64;
    std::string_view s_;
    std::size_t pos_ = 0;

    void skip_ws() noexcept {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out, std::string& err, int depth) {
        if (depth > kMaxDepth) {
            err = "JSON nesting too deep";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            err = "Unexpected end of JSON";
            return false;
        }
        const char c = s_[pos_];
        if (c == 'n') return parse_literal("null", JsonValue(nullptr), out, err);
        if (c == 't') return parse_literal("true", JsonValue(true), out, err);
        if (c == 'f') return parse_literal("false", JsonValue(false), out, err);
        if (c == '"') {
            std::string str;
            if (!parse_string(str, err)) return false;
            out = JsonValue(std::move(str));
            return true;
        }
        if (c == '{') return parse_object(out, err, depth + 1);
        if (c == '[') return parse_array(out, err, depth + 1);
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out, err);

        err = "Invalid JSON token";
        return false;
    }

    bool parse_literal(std::string_view lit, JsonValue val, JsonValue& out, std::string& err) {
        if (s_.substr(pos_, lit.size()) != lit) {
            err = "Invalid JSON literal";
            return false;
        }
        pos_ += lit.size();
        out = std::move(val);
        return true;
    }

    bool parse_hex4(uint32_t& code) noexcept {
        if (pos_ + 4 > s_.size()) return false;
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_ + i];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        pos_ += 4;
        code = val;
        return true;
    }

    bool parse_string(std::string& out, std::string& err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            err = "Expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20u) {
                err = "Unescaped control char in JSON string";
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) {
                err = "Unterminated escape sequence";
                return false;
            }
            const char esc = s_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) {
                        err = "Invalid \\u escape";
                        return false;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                            err = "Unpaired high UTF-16 surrogate";
                            return false;
                        }
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!parse_hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                            err = "Invalid UTF-16 surrogate pair";
                            return false;
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        err = "Unpaired low UTF-16 surrogate";
                        return false;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    err = "Unknown JSON escape";
                    return false;
            }
        }
        err = "Unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& err) {
        const std::size_t start = pos_;
        bool is_float = false;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) {
            err = "Invalid number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            err = "Invalid number";
            return false;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err = "Invalid fraction in number";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err = "Invalid exponent in number";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }

        std::string num_str(s_.substr(start, pos_ - start));
        char* end_ptr = nullptr;
        if (!is_float) {
            errno = 0;
            long long iv = std::strtoll(num_str.c_str(), &end_ptr, 10);
            if (errno != ERANGE && end_ptr == num_str.c_str() + num_str.size()) {
                out = JsonValue(static_cast<int64_t>(iv));
                return true;
            }
        }
        errno = 0;
        double dv = std::strtod(num_str.c_str(), &end_ptr);
        if (errno == ERANGE || end_ptr != num_str.c_str() + num_str.size() || !std::isfinite(dv)) {
            err = "Number out of range";
            return false;
        }
        out = JsonValue(dv);
        return true;
    }

    bool parse_array(JsonValue& out, std::string& err, int depth) {
        ++pos_; // skip '['
        JsonValue::Array arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out = JsonValue(std::move(arr));
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parse_value(elem, err, depth)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= s_.size()) {
                err = "Unterminated array";
                return false;
            }
            if (s_[pos_] == ']') {
                ++pos_;
                out = JsonValue(std::move(arr));
                return true;
            }
            if (s_[pos_] != ',') {
                err = "Expected ',' or ']' in array";
                return false;
            }
            ++pos_;
        }
    }

    bool parse_object(JsonValue& out, std::string& err, int depth) {
        ++pos_; // skip '{'
        JsonValue::Object obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out = JsonValue(std::move(obj));
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                err = "Expected ':' after object key";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, err, depth)) return false;
            obj.insert_or_assign(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) {
                err = "Unterminated object";
                return false;
            }
            if (s_[pos_] == '}') {
                ++pos_;
                out = JsonValue(std::move(obj));
                return true;
            }
            if (s_[pos_] != ',') {
                err = "Expected ',' or '}' in object";
                return false;
            }
            ++pos_;
        }
    }
};

inline void dump_escaped_string(std::string& out, std::string_view sv) {
    out.push_back('"');
    for (unsigned char c : sv) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8]{};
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

inline void dump_value(std::string& out, const JsonValue& v) {
    switch (v.type) {
        case JsonValue::Type::Null:
            out += "null";
            break;
        case JsonValue::Type::Bool:
            out += (v.bool_val ? "true" : "false");
            break;
        case JsonValue::Type::Int: {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v.int_val));
            out += buf;
            break;
        }
        case JsonValue::Type::Double: {
            if (!std::isfinite(v.double_val)) {
                out += "null";
            } else {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "%.6g", v.double_val);
                out += buf;
            }
            break;
        }
        case JsonValue::Type::String:
            dump_escaped_string(out, v.str_val);
            break;
        case JsonValue::Type::Array: {
            out.push_back('[');
            for (std::size_t i = 0; i < v.arr_val.size(); ++i) {
                if (i > 0) out.push_back(',');
                dump_value(out, v.arr_val[i]);
            }
            out.push_back(']');
            break;
        }
        case JsonValue::Type::Object: {
            out.push_back('{');
            bool first = true;
            for (const auto& [k, val] : v.obj_val) {
                if (!first) out.push_back(',');
                first = false;
                dump_escaped_string(out, k);
                out.push_back(':');
                dump_value(out, val);
            }
            out.push_back('}');
            break;
        }
    }
}

} // namespace detail

inline std::optional<JsonValue> parse_json(std::string_view input, std::string* error_out = nullptr) {
    JsonValue val;
    std::string err;
    detail::JsonParser parser(input);
    if (!parser.parse(val, err)) {
        if (error_out) *error_out = std::move(err);
        return std::nullopt;
    }
    return val;
}

inline std::string dump_json(const JsonValue& v) {
    std::string out;
    out.reserve(256);
    detail::dump_value(out, v);
    return out;
}

} // namespace ktm::mcp
