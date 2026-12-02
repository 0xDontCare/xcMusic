#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace xcm::net {

enum class JsonType : uint8_t {
    Null   = 0,
    Bool   = 1,
    Int    = 2,
    Double = 3,
    String = 4,
    Array  = 5,
    Object = 6
};

class JsonValue {
public:
    using Array  = std::vector<JsonValue>;
    using Object = std::vector<std::pair<std::string, JsonValue>>;

    JsonValue() = default;
    static JsonValue make_null() { return JsonValue(); }
    static JsonValue make_bool(bool b);
    static JsonValue make_int(int64_t v);
    static JsonValue make_uint(uint64_t v);
    static JsonValue make_double(double v);
    static JsonValue make_string(std::string s);
    static JsonValue make_array();
    static JsonValue make_object();

    JsonType type() const noexcept { return type_; }
    bool is_null()   const noexcept { return type_ == JsonType::Null; }
    bool is_bool()   const noexcept { return type_ == JsonType::Bool; }
    bool is_number() const noexcept { return type_ == JsonType::Int || type_ == JsonType::Double; }
    bool is_string() const noexcept { return type_ == JsonType::String; }
    bool is_array()  const noexcept { return type_ == JsonType::Array; }
    bool is_object() const noexcept { return type_ == JsonType::Object; }

    bool               as_bool(bool def = false) const noexcept;
    int64_t            as_int64(int64_t def = 0) const noexcept;
    uint64_t           as_uint64(uint64_t def = 0) const noexcept;
    double             as_double(double def = 0.0) const noexcept;
    const std::string& as_string() const noexcept;
    const Array&       as_array() const noexcept;
    const Object&      as_object() const noexcept;

    // Mutators for building Arrays and Objects
    void push_back(JsonValue val);
    void set(std::string key, JsonValue val);
    void set_bool(std::string key, bool v)        { set(std::move(key), make_bool(v)); }
    void set_int(std::string key, int64_t v)      { set(std::move(key), make_int(v)); }
    void set_uint(std::string key, uint64_t v)    { set(std::move(key), make_uint(v)); }
    void set_double(std::string key, double v)    { set(std::move(key), make_double(v)); }
    void set_str(std::string key, std::string v)  { set(std::move(key), make_string(std::move(v))); }

    // Object convenience lookups
    const JsonValue* find(const char* key) const noexcept;
    std::string      get_str(const char* key, const char* def = "") const;
    int64_t          get_int64(const char* key, int64_t def = 0) const noexcept;
    uint64_t         get_uint64(const char* key, uint64_t def = 0) const noexcept;
    double           get_double(const char* key, double def = 0.0) const noexcept;
    bool             get_bool(const char* key, bool def = false) const noexcept;

    std::string dump() const;
    static bool parse(const std::string& input, JsonValue& out_val, std::string* out_err = nullptr);

private:
    JsonType    type_     = JsonType::Null;
    bool        bool_val_ = false;
    int64_t     int_val_  = 0;
    double      dbl_val_  = 0.0;
    std::string str_val_;
    Array       arr_val_;
    Object      obj_val_;
};

} // namespace xcm::net
