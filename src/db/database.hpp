#pragma once

#include <cstdint>
#include <sqlite3.h>
#include <string>

namespace xcm {

class DatabaseManager {
public:
    DatabaseManager() = default;
    ~DatabaseManager();

    DatabaseManager(const DatabaseManager&) = delete;
    DatabaseManager& operator=(const DatabaseManager&) = delete;

    bool open(const std::string& db_path);
    void close();
    bool initialize_schema();

    sqlite3* handle() const noexcept { return db_; }

    static uint64_t compute_track_id(const std::string& canonical_path, int64_t mtime);
    static uint32_t compute_string_hash32(const std::string& normalized_str);

private:
    bool execute_sql(const char* sql);
    sqlite3* db_ = nullptr;
};

} // namespace xcm
