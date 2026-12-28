#include "Util.hpp"

#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

namespace nes2cpp
{

uint64_t availableMemory()
{
#ifdef _WIN32
    MEMORYSTATUSEX m;
    m.dwLength = sizeof(m);
    return GlobalMemoryStatusEx(&m) ? (uint64_t)m.ullAvailPhys : 0;
#else
    std::ifstream f("/proc/meminfo");
    std::string key;
    uint64_t kb = 0;
    std::string unit;
    while (f >> key >> kb >> unit)
        if (key == "MemAvailable:") return kb * 1024;
    return 0;
#endif
}

bool readFile(const std::string& path, std::vector<uint8_t>& data)
{
    std::ifstream f(toPath(path), std::ios::binary);
    if (!f) return false;
    data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !f.bad();
}

bool readText(const std::string& path, std::string& text)
{
    std::ifstream f(toPath(path), std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    text = ss.str();
    return true;
}

bool writeFile(const std::string& path, const std::string& data)
{
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(toPath(tmp), std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    std::error_code ec;
    fs::rename(toPath(tmp), toPath(path), ec);
    if (ec)
    {
        fs::remove(toPath(tmp), ec);
        return false;
    }
    return true;
}

bool fileExists(const std::string& path)
{
    std::error_code ec;
    return fs::is_regular_file(toPath(path), ec);
}

bool isDirectory(const std::string& path)
{
    std::error_code ec;
    return fs::is_directory(toPath(path), ec);
}

bool makeDirs(const std::string& path)
{
    std::error_code ec;
    fs::create_directories(toPath(path), ec);
    return isDirectory(path);
}

std::string joinPath(const std::string& a, const std::string& b)
{
    if (a.empty()) return b;
    return fromPath(toPath(a) / toPath(b));
}

std::string baseName(const std::string& path) { return fromPath(toPath(path).filename()); }
std::string stem(const std::string& path) { return fromPath(toPath(path).stem()); }
std::string dirName(const std::string& path) { return fromPath(toPath(path).parent_path()); }
std::string withoutExtension(const std::string& path)
{
    fs::path p = toPath(path);
    return fromPath(p.parent_path() / p.stem());
}

std::string getEnv(const char* name)
{
#ifdef _WIN32
    // The wide environment: the narrow one is in the ANSI code page
    std::wstring wname(name, name + std::strlen(name));
    DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (n == 0) return std::string();
    std::wstring value(n, L'\0');
    n = GetEnvironmentVariableW(wname.c_str(), &value[0], n);
    value.resize(n);
    return fromPath(fs::path(value));
#else
    const char* v = std::getenv(name);
    return v ? v : "";
#endif
}

std::string format(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = std::vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    std::string s(n > 0 ? (size_t)n : 0, '\0');
    if (n > 0) std::vsnprintf(&s[0], (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return s;
}

std::string sha1Hex(const void* data, size_t size)
{
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    const uint8_t* bytes = (const uint8_t*)data;
    uint64_t bits = (uint64_t)size * 8;
    size_t total = ((size + 8) / 64 + 1) * 64;
    uint8_t block[64];
    for (size_t off = 0; off < total; off += 64)
    {
        for (int k = 0; k < 64; k++)
        {
            size_t at = off + k;
            if (at < size) block[k] = bytes[at];
            else if (at == size) block[k] = 0x80;
            else if (at >= total - 8) block[k] = (uint8_t)(bits >> ((total - 1 - at) * 8));
            else block[k] = 0;
        }
        uint32_t w[80];
        for (int k = 0; k < 16; k++)
            w[k] = (uint32_t)block[k * 4] << 24 | (uint32_t)block[k * 4 + 1] << 16 |
                   (uint32_t)block[k * 4 + 2] << 8 | block[k * 4 + 3];
        for (int k = 16; k < 80; k++) w[k] = rol(w[k - 3] ^ w[k - 8] ^ w[k - 14] ^ w[k - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int k = 0; k < 80; k++)
        {
            uint32_t f, K;
            if (k < 20) { f = (b & c) | (~b & d); K = 0x5A827999u; }
            else if (k < 40) { f = b ^ c ^ d; K = 0x6ED9EBA1u; }
            else if (k < 60) { f = (b & c) | (b & d) | (c & d); K = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; K = 0xCA62C1D6u; }
            uint32_t t = rol(a, 5) + f + e + K + w[k];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (uint32_t v : h)
        for (int k = 28; k >= 0; k -= 4) out += hex[(v >> k) & 15];
    return out;
}

}  // namespace nes2cpp
