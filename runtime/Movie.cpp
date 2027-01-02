#include "Movie.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
// ---------------------------------------------------------------- MD5 (RFC 1321)
// For the movie's romChecksum. Small and unoptimised: it runs once.
struct Md5
{
    uint32_t h[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};

    static uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

    void block(const uint8_t* p)
    {
        static const uint32_t K[64] = {
            0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
            0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
            0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
            0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
            0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
            0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
            0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
            0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
        static const int S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                  5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                                  4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                  6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
        uint32_t m[16];
        for (int k = 0; k < 16; k++)
            m[k] = p[k * 4] | (p[k * 4 + 1] << 8) | (p[k * 4 + 2] << 16) | ((uint32_t)p[k * 4 + 3] << 24);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int k = 0; k < 64; k++)
        {
            uint32_t f;
            int g;
            if (k < 16) { f = (b & c) | (~b & d); g = k; }
            else if (k < 32) { f = (d & b) | (~d & c); g = (5 * k + 1) & 15; }
            else if (k < 48) { f = b ^ c ^ d; g = (3 * k + 5) & 15; }
            else { f = c ^ (b | ~d); g = (7 * k) & 15; }
            uint32_t t = d;
            d = c;
            c = b;
            b = b + rol(a + f + K[k] + m[g], S[k]);
            a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }

    std::vector<uint8_t> digest(const std::vector<uint8_t>& data)
    {
        std::vector<uint8_t> msg(data);
        uint64_t bits = (uint64_t)data.size() * 8;
        msg.push_back(0x80);
        while (msg.size() % 64 != 56) msg.push_back(0);
        for (int k = 0; k < 8; k++) msg.push_back((uint8_t)(bits >> (8 * k)));
        for (size_t off = 0; off < msg.size(); off += 64) block(&msg[off]);
        std::vector<uint8_t> out;
        for (uint32_t v : h)
            for (int k = 0; k < 4; k++) out.push_back((uint8_t)(v >> (8 * k)));
        return out;
    }
};

std::vector<uint8_t> base64Decode(const std::string& s)
{
    std::vector<uint8_t> out;
    uint32_t acc = 0;
    int bits = 0;
    for (char ch : s)
    {
        int v;
        if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
        else if (ch == '+') v = 62;
        else if (ch == '/') v = 63;
        else continue;                           // '=' padding, spaces
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((uint8_t)(acc >> bits)); }
    }
    return out;
}

std::vector<uint8_t> hexDecode(const std::string& s)
{
    std::vector<uint8_t> out;
    for (size_t k = 0; k + 1 < s.size(); k += 2)
        out.push_back((uint8_t)std::strtoul(s.substr(k, 2).c_str(), nullptr, 16));
    return out;
}

// Text gamepad field "RLDUTSBA": character k pressed -> bit k of the
// setButtons() layout (Right $01 ... A $80)
uint8_t gamepadText(const std::string& f)
{
    uint8_t b = 0;
    for (int k = 0; k < 8 && k < (int)f.size(); k++)
        if (f[k] != ' ' && f[k] != '.') b |= (uint8_t)(1 << k);
    return b;
}

// Binary gamepad byte: bit 0 = A ... bit 7 = Right, the reverse of setButtons()
uint8_t gamepadBinary(uint8_t v)
{
    uint8_t b = 0;
    for (int k = 0; k < 8; k++)
        if (v & (1 << k)) b |= (uint8_t)(0x80 >> k);
    return b;
}

// SNES pad field "UDLRsSYBXAlr" (BizHawk's order): character k pressed ->
// kSnesBits[k] of SnesHostEngine::setButtons()'s layout (A $8000 B Select
// Start Up Down Left Right X Y L R $0010)
const char kSnesNames[] = "UDLRsSYBXAlr";
const uint16_t kSnesBits[12] = {0x0800, 0x0400, 0x0200, 0x0100, 0x2000, 0x1000,
                                0x0040, 0x4000, 0x0080, 0x8000, 0x0020, 0x0010};

uint16_t snesPadText(const std::string& f)
{
    uint16_t b = 0;
    for (int k = 0; k < 12 && k < (int)f.size(); k++)
        if (f[k] != ' ' && f[k] != '.') b |= kSnesBits[k];
    return b;
}
} // namespace

#ifdef SNES2CPP
extern const char kRomSha256[];     // the built-in ROM's (rom_data_*.cpp)
#endif

namespace
{
std::string base64Encode(const std::vector<uint8_t>& data)
{
    static const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t k = 0; k < data.size(); k += 3)
    {
        uint32_t v = (uint32_t)data[k] << 16;
        if (k + 1 < data.size()) v |= (uint32_t)data[k + 1] << 8;
        if (k + 2 < data.size()) v |= data[k + 2];
        out += digits[(v >> 18) & 63];
        out += digits[(v >> 12) & 63];
        out += k + 1 < data.size() ? digits[(v >> 6) & 63] : '=';
        out += k + 2 < data.size() ? digits[v & 63] : '=';
    }
    return out;
}

// FCEUX hashes PRG then CHR (no header, no trainer)
std::vector<uint8_t> romMd5(const std::vector<uint8_t>& ines)
{
    if (ines.size() < 16) return {};
    size_t prg = ines[4], chr = ines[5];
    if ((ines[7] & 0x0c) == 0x08) { prg |= (size_t)(ines[9] & 0x0f) << 8; chr |= (size_t)(ines[9] >> 4) << 8; }
    size_t start = 16 + ((ines[6] & 0x04) ? 512 : 0);
    size_t bytes = prg * 0x4000 + chr * 0x2000;
    if (start + bytes > ines.size()) bytes = ines.size() > start ? ines.size() - start : 0;
    std::vector<uint8_t> body(ines.begin() + (long)start, ines.begin() + (long)(start + bytes));
    return Md5().digest(body);
}
} // namespace

bool Movie::load(const std::string& path, std::string& error)
{
    std::vector<uint8_t> data;
    if (FILE* f = std::fopen(path.c_str(), "rb"))
    {
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) data.insert(data.end(), buf, buf + n);
        std::fclose(f);
    }
    else { error = "cannot open " + path; return false; }

#ifdef SNES2CPP
    return loadSnes(data, error);
#endif
    // Header: "key value" lines up to the first line that starts with '|'
    int port[2] = {1, 0};
    bool binary = false;
    fourscore = false;
    long length = -1;
    size_t pos = 0;
    bool sawVersion = false;
    while (pos < data.size() && data[pos] != '|')
    {
        size_t end = pos;
        while (end < data.size() && data[end] != '\n') end++;
        std::string line(data.begin() + (long)pos, data.begin() + (long)end);
        pos = end < data.size() ? end + 1 : end;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t sp = line.find(' ');
        std::string key = line.substr(0, sp), value = sp == std::string::npos ? "" : line.substr(sp + 1);
        if (key.empty()) continue;
        if (key == "version") sawVersion = true;
        else if (key == "binary") binary = std::atoi(value.c_str()) != 0;
        else if (key == "fourscore") fourscore = std::atoi(value.c_str()) != 0;
        else if (key == "port0") port[0] = std::atoi(value.c_str());
        else if (key == "port1") port[1] = std::atoi(value.c_str());
        else if (key == "length") length = std::atol(value.c_str());
        else if (key == "palFlag") pal = std::atoi(value.c_str()) != 0;
        else if (key == "rerecordCount") rerecords = std::atol(value.c_str());
        else if (key == "romFilename") romFilename = value;
        else if (key == "romChecksum") checksum = value;
        else if (key == "comment" && value.compare(0, 7, "author ") == 0) author = value.substr(7);
        else if (key == "batteryRam") battery = hexDecode(value);
        else if (key == "savestate" && !value.empty())
        {
            error = "this movie starts from a savestate, not from power-on (not supported)";
            return false;
        }
    }
    if (!sawVersion) { error = "not an FM2 movie (no version line)"; return false; }
    // (the Four Score: four gamepads, whatever port0 and port1 say)
    if (fourscore) port[0] = port[1] = 1;
    for (int p = 0; p < 2; p++)
        if (port[p] == 2) { error = "Zapper movies are not supported"; return false; }
        else if (port[p] != 0 && port[p] != 1) { error = "unknown device on port " + std::to_string(p); return false; }

    pads.clear();
    if (binary)
    {
        // After the '|': fixed-size records (commands byte, then one byte per gamepad)
        pos++;
        size_t record = fourscore ? 5 : 1 + (port[0] == 1) + (port[1] == 1);
        while (pos + record <= data.size() && (length < 0 || (long)pads.size() < length))
        {
            Frame fr{{0, 0, 0, 0}, data[pos]};
            size_t at = pos + 1;
            for (int p = 0; p < (fourscore ? 4 : 2); p++)
                if (fourscore || port[p] == 1) fr.pad[p] = gamepadBinary(data[at++]);
            pads.push_back(fr);
            pos += record;
        }
        return true;
    }

    // Text: |commands|port0|port1|port2| (Four Score: |commands|pad 1|pad 2|pad 3|pad 4|port2|)
    while (pos < data.size() && (length < 0 || (long)pads.size() < length))
    {
        size_t end = pos;
        while (end < data.size() && data[end] != '\n') end++;
        std::string line(data.begin() + (long)pos, data.begin() + (long)end);
        pos = end < data.size() ? end + 1 : end;
        if (line.empty() || line[0] != '|') continue;
        std::vector<std::string> field;
        size_t a = 1;
        for (size_t b; (b = line.find('|', a)) != std::string::npos; a = b + 1) field.push_back(line.substr(a, b - a));
        if (field.size() < (fourscore ? 5u : 3u)) continue;
        Frame fr{{0, 0, 0, 0}, (uint8_t)std::atoi(field[0].c_str())};
        for (int p = 0; p < (fourscore ? 4 : 2); p++)
            if (fourscore || port[p] == 1) fr.pad[p] = gamepadText(field[1 + p]);
        pads.push_back(fr);
    }
    return true;
}

// A SNES movie (.snesmovie, see Movie.hpp): FM2's text layout, 12-button pads
bool Movie::loadSnes(const std::vector<uint8_t>& data, std::string& error)
{
    size_t pos = 0;
    bool first = true;
    fourscore = false;
    turbo = 1;
    while (pos < data.size() && data[pos] != '|')
    {
        size_t end = pos;
        while (end < data.size() && data[end] != '\n') end++;
        std::string line(data.begin() + (long)pos, data.begin() + (long)end);
        pos = end < data.size() ? end + 1 : end;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        if (first)
        {
            first = false;
            if (line.compare(0, 15, "snes2cpp movie ") != 0)
            {
                error = line.compare(0, 8, "version ") == 0 ? "an FCEUX movie (.fm2) is for NES games"
                                                            : "not a snes2cpp movie (.snesmovie)";
                return false;
            }
            continue;
        }
        size_t sp = line.find(' ');
        std::string key = line.substr(0, sp), value = sp == std::string::npos ? "" : line.substr(sp + 1);
        if (key == "palFlag") pal = std::atoi(value.c_str()) != 0;
        else if (key == "rerecordCount") rerecords = std::atol(value.c_str());
        else if (key == "romFilename") romFilename = value;
        else if (key == "romSha256") checksum = value;
        else if (key == "comment" && value.compare(0, 7, "author ") == 0) author = value.substr(7);
        else if (key == "batteryRam") battery = hexDecode(value);
        else if (key == "multitap") fourscore = std::atoi(value.c_str()) != 0;
        else if (key == "cpuTurbo") { turbo = std::atoi(value.c_str()); if (turbo != 2 && turbo != 3) turbo = 1; }
    }
    if (first) { error = "not a snes2cpp movie (.snesmovie)"; return false; }
    pads.clear();
    while (pos < data.size())
    {
        size_t end = pos;
        while (end < data.size() && data[end] != '\n') end++;
        std::string line(data.begin() + (long)pos, data.begin() + (long)end);
        pos = end < data.size() ? end + 1 : end;
        if (line.empty() || line[0] != '|') continue;
        std::vector<std::string> field;
        size_t a = 1;
        for (size_t b; (b = line.find('|', a)) != std::string::npos; a = b + 1) field.push_back(line.substr(a, b - a));
        if (field.size() < 2) continue;
        // (the Multitap: pads 3 and 4 follow)
        Frame fr{{snesPadText(field[1]), field.size() > 2 ? snesPadText(field[2]) : (uint16_t)0,
                  fourscore && field.size() > 3 ? snesPadText(field[3]) : (uint16_t)0,
                  fourscore && field.size() > 4 ? snesPadText(field[4]) : (uint16_t)0},
                 (uint8_t)std::atoi(field[0].c_str())};
        pads.push_back(fr);
    }
    return true;
}

const char* Movie::extension()
{
#ifdef SNES2CPP
    return ".snesmovie";
#else
    return ".fm2";
#endif
}

uint16_t Movie::buttons(size_t frame, int pad) const
{
    return frame < pads.size() ? pads[frame].pad[pad & 3] : 0;
}

bool Movie::resetAt(size_t frame) const
{
    return frame < pads.size() && (pads[frame].commands & 3) != 0;
}

int Movie::checksumMatches(const std::vector<uint8_t>& ines) const
{
#ifdef SNES2CPP
    (void)ines;
    if (checksum.size() != 64) return -1;
    std::string a = checksum, b = kRomSha256;
    for (char& c : a) c = (char)std::tolower((unsigned char)c);
    for (char& c : b) c = (char)std::tolower((unsigned char)c);
    return a == b ? 1 : 0;
#endif
    std::vector<uint8_t> want;
    if (checksum.compare(0, 7, "base64:") == 0) want = base64Decode(checksum.substr(7));
    else if (checksum.compare(0, 2, "0x") == 0) want = hexDecode(checksum.substr(2));
    if (want.size() == 32) want = hexDecode(std::string(want.begin(), want.end()));   // base64 of hex text
    if (want.size() != 16 || ines.size() < 16) return -1;
    return romMd5(ines) == want ? 1 : 0;
}

std::string Movie::checksumOf(const std::vector<uint8_t>& ines)
{
#ifdef SNES2CPP
    (void)ines;
    return kRomSha256;
#endif
    std::vector<uint8_t> md5 = romMd5(ines);
    return md5.empty() ? std::string() : "base64:" + base64Encode(md5);
}

// ---------------------------------------------------------------- recording
void MovieRecorder::frame(uint64_t f, uint16_t pad0, uint16_t pad1, uint16_t pad2, uint16_t pad3)
{
    lines.resize((size_t)f, Movie::Frame{{0, 0, 0, 0}, 0});
    lines.push_back(Movie::Frame{{pad0, pad1, pad2, pad3}, 0});
}

void MovieRecorder::reset(uint64_t f)
{
    lines.resize((size_t)f, Movie::Frame{{0, 0, 0, 0}, 0});
    lines.push_back(Movie::Frame{{0, 0, 0, 0}, 1});      // 1: Soft Reset
}

void MovieRecorder::continueFrom(const Movie& movie)
{
    lines = movie.pads;
    fourScore = movie.fourscore;
    cpuTurbo = movie.turbo;
    battery = movie.battery;                      // (the state may be from an earlier session)
    rerecords++;
}

bool MovieRecorder::save(const std::string& path, std::string& error) const
{
#ifdef SNES2CPP
    std::string text = "snes2cpp movie 1\nrerecordCount " + std::to_string(rerecords) +
                       "\npalFlag 0\nromFilename " + romFilename + "\n";
    if (!romChecksum.empty()) text += "romSha256 " + romChecksum + "\n";
    if (fourScore) text += "multitap 1\n";      // (four pads a frame)
    if (cpuTurbo > 1) text += "cpuTurbo " + std::to_string(cpuTurbo) + "\n";
    text += "comment author nes2cpp\n";
#else
    std::string text = "version 3\nemuVersion 22020\nrerecordCount " + std::to_string(rerecords) +
                       "\npalFlag 0\nromFilename " + romFilename + "\n";
    if (!romChecksum.empty()) text += "romChecksum " + romChecksum + "\n";
    text += std::string("guid 00000000-0000-0000-0000-000000000000\nfourscore ") + (fourScore ? "1" : "0") +
            "\nmicrophone 0\nport0 1\nport1 1\nport2 0\nFDS 0\nNewPPU 0\ncomment author nes2cpp\n";
#endif
    if (!battery.empty())
    {
        text += "batteryRam ";
        static const char* hex = "0123456789abcdef";
        for (uint8_t b : battery) { text += hex[b >> 4]; text += hex[b & 15]; }
        text += "\n";
    }
#ifdef SNES2CPP
    // |commands|UDLRsSYBXAlr|UDLRsSYBXAlr|  (the Multitap: four of them)
    for (const Movie::Frame& fr : lines)
    {
        text += "|" + std::to_string(fr.commands) + "|";
        for (int p = 0; p < (fourScore ? 4 : 2); p++)
        {
            for (int k = 0; k < 12; k++) text += fr.pad[p] & kSnesBits[k] ? kSnesNames[k] : '.';
            text += "|";
        }
        text += "\n";
    }
#else
    // |commands|RLDUTSBA|RLDUTSBA||  (character k: bit k of the setButtons() layout;
    // the Four Score: four of them)
    static const char* names = "RLDUTSBA";
    for (const Movie::Frame& fr : lines)
    {
        text += "|" + std::to_string(fr.commands) + "|";
        for (int p = 0; p < (fourScore ? 4 : 2); p++)
        {
            for (int k = 0; k < 8; k++) text += (fr.pad[p] >> k) & 1 ? names[k] : '.';
            text += "|";
        }
        text += "|\n";
    }
#endif
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) { error = "cannot write " + path; return false; }
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = std::fclose(f) == 0 && ok;
    if (!ok) error = "cannot write " + path;
    return ok;
}
