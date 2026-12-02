#ifndef NES2CPP_SIMPLEINI_HPP
#define NES2CPP_SIMPLEINI_HPP

// Minimal INI file ([section] key = value) for the front end's settings:
// the same interface as WarpNES's SimpleINI (Configuration.hpp).

#include <map>
#include <string>

class SimpleINI
{
public:
    bool loadFromFile(const std::string& filename);
    bool saveToFile(const std::string& filename) const;

    std::string getString(const std::string& section, const std::string& key,
                          const std::string& defaultValue = "") const;
    int getInt(const std::string& section, const std::string& key, int defaultValue = 0) const;
    void setString(const std::string& section, const std::string& key, const std::string& value);
    void setInt(const std::string& section, const std::string& key, int value);

private:
    std::map<std::string, std::map<std::string, std::string>> data;
};

#endif
