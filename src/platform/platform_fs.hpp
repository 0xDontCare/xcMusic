#pragma once

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace xcm {

#ifdef _WIN32
std::wstring utf8_to_wide(std::string_view utf8);
std::string  wide_to_utf8(std::wstring_view wide);
#endif

/**
 * Converts a UTF-8 path string into std::filesystem::path without lossy ANSI CP_ACP
 * narrow conversion on Windows 7.
 */
std::filesystem::path fs_from_utf8(std::string_view utf8_path);

/**
 * Converts a std::filesystem::path back into a UTF-8 std::string on all platforms.
 */
std::string fs_to_utf8(const std::filesystem::path& p);

/**
 * Opens a UTF-8 file path using _wfopen on Windows and std::fopen on POSIX.
 */
std::FILE* fopen_utf8(const std::string& utf8_path, const char* mode);

/**
 * Checks whether an existing regular file is writable by the current process
 * (respecting POSIX W_OK on Linux and FILE_ATTRIBUTE_READONLY / ACLs on Windows).
 */
bool is_file_writable_utf8(const std::string& utf8_path);

/**
 * Returns true if `file_utf8` resides inside `dir_utf8` (canonicalized, handling
 * native path separators and Windows case-insensitivity).
 */
bool path_is_within_directory(const std::string& file_utf8, const std::string& dir_utf8);

/**
 * Builds a RFC 8089 percent-encoded `file://` URI from a local POSIX or Windows path.
 */
std::string path_to_file_uri(const std::string& utf8_path);

/**
 * Returns available root drive paths on Windows (e.g. "C:\\", "Z:\\"); empty on POSIX.
 */
std::vector<std::string> list_logical_drives();

/**
 * Discovers removable / secondary media mount roots (/run/media, /media, /mnt on Linux;
 * removable, network, and secondary drives on Windows).
 */
std::vector<std::string> list_portable_device_roots();

/**
 * Resolves the user's default Music folder in UTF-8 ($HOME/Music on Linux;
 * FOLDERID_Music / %USERPROFILE%\Music on Windows 7).
 */
std::string default_user_music_directory();

/**
 * Resolves a per-user temporary file path for caching embedded cover art.
 */
std::filesystem::path temp_cover_cache_path(const char* ext);

/**
 * Opens an external URL (https://..., file://...) or local file/directory path in the OS
 * default handler without linking windowing toolkits into UI panel code.
 */
bool open_url_or_path_utf8(const std::string& url_or_path);

/**
 * Returns freed allocator arenas / heap pages back to the OS kernel after bulk background
 * tasks (MIR batch analysis, ReplayGain scanning, library rescans, feature hibernation).
 */
void release_unused_process_memory() noexcept;

} // namespace xcm
