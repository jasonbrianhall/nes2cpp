// Small helpers shared by the converter, the build pipeline and the GUI.
// Paths are UTF-8 std::strings everywhere; toPath() makes a filesystem path
// of one (wide on Windows, so names outside the ANSI code page work).
#pragma once
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace nes2cpp
{
namespace fs = std::filesystem;

inline fs::path toPath(const std::string& utf8)
{
#if defined(__cpp_char8_t)
    return fs::path(std::u8string(utf8.begin(), utf8.end()));
#else
    return fs::u8path(utf8);
#endif
}

inline std::string fromPath(const fs::path& p)
{
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

bool readFile(const std::string& path, std::vector<uint8_t>& data);
bool readText(const std::string& path, std::string& text);
// Writes through a temporary file and renames it over path
bool writeFile(const std::string& path, const std::string& data);
bool fileExists(const std::string& path);
bool isDirectory(const std::string& path);
bool makeDirs(const std::string& path);
std::string joinPath(const std::string& a, const std::string& b);
std::string baseName(const std::string& path);          // "dir/game.nes" -> "game.nes"
std::string stem(const std::string& path);              // "dir/game.nes" -> "game"
std::string dirName(const std::string& path);           // "dir/game.nes" -> "dir"
std::string withoutExtension(const std::string& path);  // "dir/game.nes" -> "dir/game"
std::string getEnv(const char* name);

// printf into a std::string
std::string format(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

// physical memory free for new programs, in bytes (0: can't tell)
uint64_t availableMemory();

std::string sha1Hex(const void* data, size_t size);
inline std::string sha1Hex(const std::string& s) { return sha1Hex(s.data(), s.size()); }

}  // namespace nes2cpp
