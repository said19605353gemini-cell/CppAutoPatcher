#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace patcher {

struct JsonValue {
    using Object = std::map<std::string, JsonValue>;
    using Array = std::vector<JsonValue>;

    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data{nullptr};

    bool IsNull() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool IsBool() const { return std::holds_alternative<bool>(data); }
    bool IsNumber() const { return std::holds_alternative<double>(data); }
    bool IsString() const { return std::holds_alternative<std::string>(data); }
    bool IsArray() const { return std::holds_alternative<Array>(data); }
    bool IsObject() const { return std::holds_alternative<Object>(data); }

    const JsonValue* Get(const std::string& key) const;
    std::string GetString(const std::string& key, const std::string& fallback = "") const;
    std::optional<std::uint64_t> GetUInt64(const std::string& key) const;
    bool GetBool(const std::string& key, bool fallback = false) const;
    const Array* AsArray() const;
    const Object* AsObject() const;
};

bool ParseJson(const std::string& input, JsonValue& outRoot, std::string* outError = nullptr);

} // namespace patcher
