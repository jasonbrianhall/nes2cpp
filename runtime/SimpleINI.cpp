#include "SimpleINI.hpp"

#include <cstdio>
#include <cstdlib>

static std::string trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

bool SimpleINI::loadFromFile(const std::string& filename)
{
    FILE* f = std::fopen(filename.c_str(), "r");
    if (!f) return false;
    std::string section;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), f))
    {
        std::string line = trim(buf);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[')
        {
            size_t end = line.find(']');
            section = trim(line.substr(1, end == std::string::npos ? std::string::npos : end - 1));
            continue;
        }
        size_t eq = line.find('=');
        if (eq != std::string::npos)
            data[section][trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    std::fclose(f);
    return true;
}

bool SimpleINI::saveToFile(const std::string& filename) const
{
    FILE* f = std::fopen(filename.c_str(), "w");
    if (!f) return false;
    for (const auto& sec : data)
    {
        std::fprintf(f, "[%s]\n", sec.first.c_str());
        for (const auto& kv : sec.second)
            std::fprintf(f, "%s = %s\n", kv.first.c_str(), kv.second.c_str());
        std::fprintf(f, "\n");
    }
    std::fclose(f);
    return true;
}

std::string SimpleINI::getString(const std::string& section, const std::string& key,
                                 const std::string& defaultValue) const
{
    auto s = data.find(section);
    if (s == data.end()) return defaultValue;
    auto k = s->second.find(key);
    return k == s->second.end() ? defaultValue : k->second;
}

int SimpleINI::getInt(const std::string& section, const std::string& key, int defaultValue) const
{
    std::string v = getString(section, key, "");
    if (v.empty()) return defaultValue;
    char* end = nullptr;
    long n = std::strtol(v.c_str(), &end, 10);
    return (end && *end == 0) ? (int)n : defaultValue;
}

void SimpleINI::setString(const std::string& section, const std::string& key, const std::string& value)
{
    data[section][key] = value;
}

void SimpleINI::setInt(const std::string& section, const std::string& key, int value)
{
    data[section][key] = std::to_string(value);
}
