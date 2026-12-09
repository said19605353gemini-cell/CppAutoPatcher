#include "json_mini.hpp"

#include <cctype>
#include <cstdlib>

namespace patcher {

const JsonValue* JsonValue::Get(const std::string& key) const {
    const auto* obj = AsObject();
    if (!obj) {
        return nullptr;
    }
    const auto it = obj->find(key);
    return it == obj->end() ? nullptr : &it->second;
}

std::string JsonValue::GetString(const std::string& key, const std::string& fallback) const {
    const auto* v = Get(key);
    if (v && v->IsString()) {
        return std::get<std::string>(v->data);
    }
    return fallback;
}

std::optional<std::uint64_t> JsonValue::GetUInt64(const std::string& key) const {
    const auto* v = Get(key);
    if (v && v->IsNumber()) {
        const double d = std::get<double>(v->data);
        if (d >= 0.0) {
            return static_cast<std::uint64_t>(d);
        }
    }
    return std::nullopt;
}

bool JsonValue::GetBool(const std::string& key, bool fallback) const {
    const auto* v = Get(key);
    if (v && v->IsBool()) {
        return std::get<bool>(v->data);
    }
    return fallback;
}

const JsonValue::Array* JsonValue::AsArray() const {
    return std::get_if<Array>(&data);
}

const JsonValue::Object* JsonValue::AsObject() const {
    return std::get_if<Object>(&data);
}

namespace {

class Parser {
public:
    explicit Parser(const std::string& s) : src_(s) {}

    bool Parse(JsonValue& out, std::string* err) {
        SkipWs();
        if (!ParseValue(out, err, 0)) {
            return false;
        }
        SkipWs();
        if (pos_ != src_.size()) {
            if (err) *err = "JSON sonunda beklenmeyen karakterler.";
            return false;
        }
        return true;
    }

private:
    const std::string& src_;
    size_t pos_ = 0;

    void SkipWs() {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    static void AppendUtf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool ParseHex4(std::uint32_t& outVal) {
        if (pos_ + 4 > src_.size()) {
            return false;
        }
        std::uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_++]);
            val <<= 4U;
            if (c >= '0' && c <= '9') val |= (c - '0');
            else if (c >= 'a' && c <= 'f') val |= (c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= (c - 'A' + 10);
            else return false;
        }
        outVal = val;
        return true;
    }

    bool ParseString(std::string& out, std::string* err) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            if (err) *err = "String baslangic tirnagi eksik.";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    if (err) *err = "String kacis karakteri tamamlanmadi.";
                    return false;
                }
                const char esc = src_[pos_++];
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
                        std::uint32_t cp = 0;
                        if (!ParseHex4(cp)) {
                            if (err) *err = "Gecersiz unicode kacis kodu.";
                            return false;
                        }
                        if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            std::uint32_t low = 0;
                            if (!ParseHex4(low)) {
                                if (err) *err = "Gecersiz surrogate unicode kacis kodu.";
                                return false;
                            }
                            if (low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                            }
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default:
                        if (err) *err = "Bilinmeyen kacis karakteri.";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        if (err) *err = "Kapanmamis JSON string.";
        return false;
    }

    bool ParseValue(JsonValue& out, std::string* err, int depth) {
        if (depth > 128) {
            if (err) *err = "JSON derinlik limiti asildi.";
            return false;
        }
        SkipWs();
        if (pos_ >= src_.size()) {
            if (err) *err = "Beklenmeyen JSON sonu.";
            return false;
        }

        const char c = src_[pos_];
        if (c == '"') {
            std::string s;
            if (!ParseString(s, err)) return false;
            out.data = std::move(s);
            return true;
        }
        if (c == '{') {
            ++pos_;
            JsonValue::Object obj;
            SkipWs();
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            for (;;) {
                SkipWs();
                std::string key;
                if (!ParseString(key, err)) return false;
                SkipWs();
                if (pos_ >= src_.size() || src_[pos_] != ':') {
                    if (err) *err = "JSON object ':' bekleniyordu.";
                    return false;
                }
                ++pos_;
                JsonValue val;
                if (!ParseValue(val, err, depth + 1)) return false;
                obj[std::move(key)] = std::move(val);
                SkipWs();
                if (pos_ >= src_.size()) {
                    if (err) *err = "Kapanmamis JSON object.";
                    return false;
                }
                if (src_[pos_] == '}') {
                    ++pos_;
                    out.data = std::move(obj);
                    return true;
                }
                if (src_[pos_] != ',') {
                    if (err) *err = "JSON object ',' veya '}' bekleniyordu.";
                    return false;
                }
                ++pos_;
            }
        }
        if (c == '[') {
            ++pos_;
            JsonValue::Array arr;
            SkipWs();
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            for (;;) {
                JsonValue val;
                if (!ParseValue(val, err, depth + 1)) return false;
                arr.push_back(std::move(val));
                SkipWs();
                if (pos_ >= src_.size()) {
                    if (err) *err = "Kapanmamis JSON array.";
                    return false;
                }
                if (src_[pos_] == ']') {
                    ++pos_;
                    out.data = std::move(arr);
                    return true;
                }
                if (src_[pos_] != ',') {
                    if (err) *err = "JSON array ',' veya ']' bekleniyordu.";
                    return false;
                }
                ++pos_;
            }
        }
        if (src_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (src_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (src_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            const char* start = src_.c_str() + pos_;
            char* end = nullptr;
            const double val = std::strtod(start, &end);
            if (end == start) {
                if (err) *err = "Gecersiz JSON sayisi.";
                return false;
            }
            pos_ += static_cast<size_t>(end - start);
            out.data = val;
            return true;
        }

        if (err) *err = "Beklenmeyen JSON tokeni.";
        return false;
    }
};

} // namespace

bool ParseJson(const std::string& input, JsonValue& outRoot, std::string* outError) {
    Parser parser(input);
    return parser.Parse(outRoot, outError);
}

} // namespace patcher
