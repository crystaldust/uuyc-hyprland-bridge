#pragma once

#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace uuyc_bridge::mini_json {

struct Value;
using Array  = std::vector<Value>;
using Object = std::map<std::string, Value, std::less<>>;

struct Value {
    std::variant<std::monostate, bool, double, std::string, Array, Object> data;

    bool isNull() const { return std::holds_alternative<std::monostate>(data); }
    bool isBool() const { return std::holds_alternative<bool>(data); }
    bool isNumber() const { return std::holds_alternative<double>(data); }
    bool isString() const { return std::holds_alternative<std::string>(data); }
    bool isArray() const { return std::holds_alternative<Array>(data); }
    bool isObject() const { return std::holds_alternative<Object>(data); }

    bool asBool(bool fallback = false) const {
        if (const auto* b = std::get_if<bool>(&data))
            return *b;
        return fallback;
    }

    double asDouble(double fallback = 0.0) const {
        if (const auto* d = std::get_if<double>(&data))
            return *d;
        return fallback;
    }

    int64_t asInt(int64_t fallback = 0) const {
        if (const auto* d = std::get_if<double>(&data))
            return static_cast<int64_t>(*d);
        return fallback;
    }

    const std::string* asStringPtr() const { return std::get_if<std::string>(&data); }

    std::string asString(std::string_view fallback = {}) const {
        if (const auto* s = std::get_if<std::string>(&data))
            return *s;
        return std::string(fallback);
    }

    const Array*  asArray() const { return std::get_if<Array>(&data); }
    const Object* asObject() const { return std::get_if<Object>(&data); }

    const Value* find(std::string_view key) const {
        const auto* obj = asObject();
        if (!obj)
            return nullptr;
        auto it = obj->find(key);
        return (it != obj->end()) ? &it->second : nullptr;
    }
};

namespace detail {

class Parser {
  public:
    explicit Parser(std::string_view src) : src_(src) {}

    std::optional<Value> parseRoot() {
        skipWs();
        auto val = parseValue(0);
        if (!val)
            return std::nullopt;
        skipWs();
        if (pos_ != src_.size())
            return std::nullopt;
        return val;
    }

  private:
    static constexpr int kMaxDepth = 64;

    void skipWs() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++pos_;
            else
                break;
        }
    }

    bool consumeLiteral(std::string_view lit) {
        if (src_.substr(pos_, lit.size()) == lit) {
            pos_ += lit.size();
            return true;
        }
        return false;
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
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

    std::optional<uint16_t> parseHex4() {
        if (pos_ + 4 > src_.size())
            return std::nullopt;
        uint16_t val = 0;
        for (int i = 0; i < 4; ++i) {
            char     c = src_[pos_++];
            uint16_t d = 0;
            if (c >= '0' && c <= '9')
                d = static_cast<uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                d = static_cast<uint16_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F')
                d = static_cast<uint16_t>(10 + (c - 'A'));
            else
                return std::nullopt;
            val = static_cast<uint16_t>((val << 4) | d);
        }
        return val;
    }

    std::optional<std::string> parseString() {
        if (pos_ >= src_.size() || src_[pos_] != '"')
            return std::nullopt;
        ++pos_;
        std::string out;
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"')
                return out;
            if (static_cast<unsigned char>(c) < 0x20u)
                return std::nullopt;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= src_.size())
                return std::nullopt;
            char esc = src_[pos_++];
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
                    auto u1 = parseHex4();
                    if (!u1)
                        return std::nullopt;
                    uint32_t cp = *u1;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u')
                            return std::nullopt;
                        pos_ += 2;
                        auto u2 = parseHex4();
                        if (!u2 || *u2 < 0xDC00u || *u2 > 0xDFFFu)
                            return std::nullopt;
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (*u2 - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return std::nullopt;
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return std::nullopt;
            }
        }
        return std::nullopt;
    }

    std::optional<Value> parseNumber() {
        size_t start = pos_;
        if (pos_ < src_.size() && src_[pos_] == '-')
            ++pos_;
        if (pos_ >= src_.size())
            return std::nullopt;
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9')
                ++pos_;
        } else {
            return std::nullopt;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9')
                return std::nullopt;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9')
                ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-'))
                ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9')
                return std::nullopt;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9')
                ++pos_;
        }

        double val = 0.0;
        const char* first = src_.data() + start;
        const char* last  = src_.data() + pos_;
        auto [ptr, ec]    = std::from_chars(first, last, val);
        if (ec != std::errc{} || ptr != last)
            return std::nullopt;
        return Value{val};
    }

    std::optional<Value> parseArray(int depth) {
        if (depth >= kMaxDepth)
            return std::nullopt;
        ++pos_; // '['
        skipWs();
        Array arr;
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return Value{std::move(arr)};
        }
        while (pos_ < src_.size()) {
            skipWs();
            auto elem = parseValue(depth + 1);
            if (!elem)
                return std::nullopt;
            arr.push_back(std::move(*elem));
            skipWs();
            if (pos_ >= src_.size())
                return std::nullopt;
            if (src_[pos_] == ']') {
                ++pos_;
                return Value{std::move(arr)};
            }
            if (src_[pos_] != ',')
                return std::nullopt;
            ++pos_;
        }
        return std::nullopt;
    }

    std::optional<Value> parseObject(int depth) {
        if (depth >= kMaxDepth)
            return std::nullopt;
        ++pos_; // '{'
        skipWs();
        Object obj;
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return Value{std::move(obj)};
        }
        while (pos_ < src_.size()) {
            skipWs();
            auto key = parseString();
            if (!key)
                return std::nullopt;
            skipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':')
                return std::nullopt;
            ++pos_;
            skipWs();
            auto val = parseValue(depth + 1);
            if (!val)
                return std::nullopt;
            obj.insert_or_assign(std::move(*key), std::move(*val));
            skipWs();
            if (pos_ >= src_.size())
                return std::nullopt;
            if (src_[pos_] == '}') {
                ++pos_;
                return Value{std::move(obj)};
            }
            if (src_[pos_] != ',')
                return std::nullopt;
            ++pos_;
        }
        return std::nullopt;
    }

    std::optional<Value> parseValue(int depth) {
        if (pos_ >= src_.size())
            return std::nullopt;
        switch (src_[pos_]) {
            case 'n':
                return consumeLiteral("null") ? std::optional<Value>(Value{std::monostate{}}) : std::nullopt;
            case 't':
                return consumeLiteral("true") ? std::optional<Value>(Value{true}) : std::nullopt;
            case 'f':
                return consumeLiteral("false") ? std::optional<Value>(Value{false}) : std::nullopt;
            case '"': {
                auto s = parseString();
                return s ? std::optional<Value>(Value{std::move(*s)}) : std::nullopt;
            }
            case '[':
                return parseArray(depth);
            case '{':
                return parseObject(depth);
            default:
                return parseNumber();
        }
    }

    std::string_view src_;
    size_t           pos_ = 0;
};

} // namespace detail

inline std::optional<Value> parse(std::string_view json) {
    return detail::Parser(json).parseRoot();
}

} // namespace uuyc_bridge::mini_json
