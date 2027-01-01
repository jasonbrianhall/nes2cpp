#include "Pipeline.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include "Sha256.hpp"
#include "Util.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace nes2cpp
{

namespace
{

const char* const kCxxFlags[] = {"-O2", "-std=c++17", "-Wall", "-Wno-unused-label", "-Wno-unused-variable"};
const char* const kWindowsSystemLibs[] = {"-lm", "-ldinput8", "-ldxguid", "-ldxerr8", "-luser32", "-lgdi32",
                                          "-lwinmm", "-limm32", "-lole32", "-loleaut32", "-lshell32",
                                          "-lsetupapi", "-lversion", "-luuid"};
const int kKeepDays = 30;     // cached objects unused this long are deleted

std::vector<std::string> splitWords(const std::string& s)
{
    std::istringstream in(s);
    std::vector<std::string> out;
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

std::string firstLine(const std::string& s)
{
    std::string line = s.substr(0, s.find('\n'));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

std::string findInPath(const std::string& name)
{
#ifdef _WIN32
    const char sep = ';';
    std::vector<std::string> names = {name, name + ".exe"};
#else
    const char sep = ':';
    std::vector<std::string> names = {name};
#endif
    std::string path = getEnv("PATH");
    size_t start = 0;
    while (start <= path.size())
    {
        size_t end = path.find(sep, start);
        if (end == std::string::npos) end = path.size();
        std::string dir = path.substr(start, end - start);
        if (!dir.empty())
            for (const std::string& n : names)
            {
                std::string p = joinPath(dir, n);
                if (fileExists(p)) return p;
            }
        start = end + 1;
    }
    return std::string();
}

void prependPath(const std::string& dir)
{
    if (dir.empty()) return;
#ifdef _WIN32
    std::wstring wdir = toPath(dir).wstring();
    DWORD n = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::wstring old(n, L'\0');
    if (n) old.resize(GetEnvironmentVariableW(L"PATH", &old[0], n));
    if (old.find(wdir) == std::wstring::npos) SetEnvironmentVariableW(L"PATH", (wdir + L";" + old).c_str());
#else
    std::string old = getEnv("PATH");
    if (old.find(dir) == std::string::npos) setenv("PATH", (dir + ":" + old).c_str(), 1);
#endif
}

#ifdef _WIN32
bool hasNonAscii(const std::string& s)
{
    for (unsigned char ch : s)
        if (ch >= 0x80) return true;
    return false;
}
#endif

// A path as a MinGW tool can open it, given in its short 8.3 form on Windows
// when it has spaces or non-ASCII characters. The tools take arguments in the
// ANSI code page (a user name in another script), and GCC passes paths under
// its own folder to the linker without quotes, so a compiler in
// C:\Program Files fails to link ("ld: cannot find C:/Program"). GCC finds
// its folder from the path it was started with, so the compiler itself is
// started by its short path too.
std::string toolPath(const std::string& p)
{
#ifdef _WIN32
    if (!hasNonAscii(p) && p.find(' ') == std::string::npos) return p;
    fs::path full = toPath(p);
    fs::path existing = full, rest;
    std::error_code ec;
    while (!existing.empty() && !fs::exists(existing, ec))
    {
        rest = existing.filename() / rest;
        existing = existing.parent_path();
    }
    std::wstring w = existing.wstring();
    DWORD n = GetShortPathNameW(w.c_str(), nullptr, 0);
    if (n == 0) return p;
    std::wstring shortName(n, L'\0');
    n = GetShortPathNameW(w.c_str(), &shortName[0], n);
    shortName.resize(n);
    fs::path result = fs::path(shortName);
    if (!rest.empty()) result /= rest;
    return fromPath(result);
#else
    return p;
#endif
}

std::vector<std::string> listFiles(const std::string& dir, const std::string& ext)
{
    std::vector<std::string> out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(toPath(dir), ec))
    {
        std::string n = fromPath(e.path().filename());
        if (n.size() > ext.size() && n.compare(n.size() - ext.size(), ext.size(), ext) == 0)
            out.push_back(joinPath(dir, n));
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string headerDigest(const std::vector<std::string>& dirs)
{
    std::string all;
    for (const std::string& d : dirs)
    {
        std::vector<std::string> files;
        for (const char* ext : {".h", ".hpp", ".inc"})
            for (auto& f : listFiles(d, ext)) files.push_back(f);
        std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
            return baseName(a) < baseName(b);
        });
        for (auto& f : files)
        {
            std::string text;
            readText(f, text);
            all += baseName(f) + '\0' + text + '\0';
        }
    }
    return sha1Hex(all);
}

void pruneCache(const std::string& dir, const std::set<std::string>& keep)
{
    std::error_code ec;
    auto limit = fs::file_time_type::clock::now() - std::chrono::hours(24 * kKeepDays);
    for (auto& e : fs::directory_iterator(toPath(dir), ec))
    {
        std::string p = fromPath(e.path());
        if (keep.count(p)) continue;
        std::error_code ec2;
        if (fs::last_write_time(e.path(), ec2) < limit && !ec2) fs::remove(e.path(), ec2);
    }
}

std::string sdlPrefixUnder(const std::string& dir)
{
    // SDL2's MinGW release: <dir>/SDL2-x.y.z/x86_64-w64-mingw32, or <dir> itself
    if (fileExists(joinPath(dir, "lib/libSDL2.a")) && fileExists(joinPath(dir, "include/SDL2/SDL.h"))) return dir;
    std::error_code ec;
    std::vector<std::string> found;
    for (auto& e : fs::directory_iterator(toPath(dir), ec))
    {
        std::string p = joinPath(fromPath(e.path()), "x86_64-w64-mingw32");
        if (fileExists(joinPath(p, "lib/libSDL2.a"))) found.push_back(p);
    }
    std::sort(found.begin(), found.end());
    return found.empty() ? std::string() : found.back();
}

std::string escapeC(const std::string& s)
{
    std::string out;
    for (char ch : s)
    {
        if (ch == '\\' || ch == '"') out += '\\';
        out += ch;
    }
    return out;
}

std::string rcString(const std::string& s)
{
    std::string out = "\"";
    for (unsigned char ch : s)
    {
        if (ch == '"') out += "\"\"";
        else if (ch == '\\') out += "\\\\";
        else if (ch < 0x20 || ch == 0x7f) out += ' ';
        else out += (char)ch;
    }
    return out + "\"";
}

}  // namespace

// ------------------------------------------------------------------ processes
#ifdef _WIN32
static std::wstring quoteArg(const std::wstring& a)
{
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    for (size_t k = 0;; k++)
    {
        size_t slashes = 0;
        while (k < a.size() && a[k] == L'\\') { slashes++; k++; }
        if (k == a.size()) { out.append(slashes * 2, L'\\'); break; }
        if (a[k] == L'"') { out.append(slashes * 2 + 1, L'\\'); out += L'"'; }
        else { out.append(slashes, L'\\'); out += a[k]; }
    }
    return out + L"\"";
}

static std::mutex spawnMutex;   // pipe ends must not leak into other children

int runProcess(const std::vector<std::string>& args, std::string& output)
{
    output.clear();
    if (args.empty()) return -1;
    std::wstring cmd;
    for (const std::string& a : args)
    {
        if (!cmd.empty()) cmd += L' ';
        cmd += quoteArg(toPath(a).wstring());
    }
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    PROCESS_INFORMATION pi = {};
    {
        std::lock_guard<std::mutex> lock(spawnMutex);
        SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
        if (!CreatePipe(&readEnd, &writeEnd, &sa, 0)) return -1;
        SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = writeEnd;
        si.hStdError = writeEnd;
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(0);
        BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                                 &si, &pi);
        CloseHandle(writeEnd);
        if (!ok)
        {
            CloseHandle(readEnd);
            output = "can't start " + args[0];
            return -1;
        }
    }
    char chunk[4096];
    DWORD n;
    while (ReadFile(readEnd, chunk, sizeof(chunk), &n, nullptr) && n > 0) output.append(chunk, n);
    CloseHandle(readEnd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
#else
int runProcess(const std::vector<std::string>& args, std::string& output)
{
    output.clear();
    if (args.empty()) return -1;
    int fds[2];
    if (pipe(fds) != 0) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0)
    {
        close(fds[0]);
        output = "can't start " + args[0];
        return -1;
    }
    char chunk[4096];
    ssize_t n;
    while ((n = read(fds[0], chunk, sizeof(chunk))) > 0) output.append(chunk, (size_t)n);
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif

// ------------------------------------------------------------------ small things
std::string binName(const std::string& name)
{
    std::string out;
    for (char ch : name)
    {
        if (ch == ' ') out += '_';
        else if (std::isalnum((unsigned char)ch) || ch == '_' || ch == '.' || ch == '-') out += ch;
    }
    return out.empty() ? "game" : out;
}

std::string dataDirectory()
{
    std::string xdg = getEnv("XDG_CONFIG_HOME"), home = getEnv("HOME");
    if (!xdg.empty()) return joinPath(xdg, "nes2cpp");
    if (!home.empty()) return joinPath(joinPath(home, ".config"), "nes2cpp");
#ifdef _WIN32
    std::string appData = getEnv("APPDATA");
    if (!appData.empty()) return joinPath(appData, "nes2cpp");
#endif
    return std::string();
}

std::string playTracePath(const std::string& name)
{
    std::string dir = dataDirectory();
    return dir.empty() ? std::string() : joinPath(dir, binName(name) + ".trace");
}

std::string fuzzTracePath(const std::string& name)
{
    std::string dir = dataDirectory();
    return dir.empty() ? std::string() : joinPath(dir, binName(name) + ".fuzz.trace");
}

std::string workDirectory(const BuildOptions& o)
{
    if (!o.workDir.empty()) return o.workDir;
    std::string bin = binName(o.name.empty() ? stem(o.rom) : o.name);
    return joinPath(joinPath(userCacheDir(), "work"), bin + "-" + romHash(o.rom).substr(0, 8));
}

std::string recorderPath(const BuildOptions& o, Target target)
{
    return joinPath(workDirectory(o), target == Target::Windows ? "recorder.exe" : "recorder");
}

bool findPython(std::vector<std::string>& command, std::string& version)
{
    // (on Windows, "python" may be the Microsoft Store stub, which prints no version)
    const std::vector<std::vector<std::string>> candidates = {
#ifdef _WIN32
        {"py", "-3"}, {"python"}, {"python3"},
#else
        {"python3"}, {"python"},
#endif
    };
    for (const auto& c : candidates)
    {
        std::vector<std::string> cmd = c;
        cmd.push_back("--version");
        std::string out;
        if (runProcess(cmd, out) == 0 && out.compare(0, 9, "Python 3.") == 0)
        {
            command = c;
            version = firstLine(out);
            return true;
        }
    }
    return false;
}

std::string cleanTitle(const std::string& stemName)
{
    std::string out;
    int depth = 0;
    for (char ch : stemName)
    {
        if (ch == '(' || ch == '[') depth++;
        else if ((ch == ')' || ch == ']') && depth > 0) depth--;
        else if (depth == 0) out += ch == '_' ? ' ' : ch;
    }
    std::string collapsed;
    for (char ch : out)
        if (!(ch == ' ' && (collapsed.empty() || collapsed.back() == ' '))) collapsed += ch;
    while (!collapsed.empty() && collapsed.back() == ' ') collapsed.pop_back();
    return collapsed.empty() ? stemName : collapsed;
}

std::vector<std::string> playedTraceNames(const std::string& rom, const std::string& name)
{
    std::vector<std::string> out;
    auto add = [&](const std::string& n) {
        if (n.empty()) return;
        std::string b = binName(n);
        if (std::find(out.begin(), out.end(), b) == out.end()) out.push_back(b);
        // the builder drops trailing dots from the program's file name
        while (b.size() > 1 && b.back() == '.') b.pop_back();
        if (std::find(out.begin(), out.end(), b) == out.end()) out.push_back(b);
    };
    add(name);
    add(stem(rom));
    add(cleanTitle(stem(rom)));
    return out;
}

std::string romSha256(const std::string& rom)
{
    std::vector<uint8_t> data;
    if (isSnesRomName(rom))
        return readSnesRom(rom, data) ? nes2cpp_sha256::sha256Hex(data.data(), data.size()) : std::string();
    if (!readFile(rom, data)) return std::string();
    return nes2cpp_sha256::romSha256(data);
}

std::string traceRomSha256(const std::string& trace)
{
    // the header is at the top: read only the start
    std::ifstream f(toPath(trace), std::ios::binary);
    if (!f) return std::string();
    char buf[2048];
    f.read(buf, sizeof(buf) - 1);
    buf[f.gcount()] = 0;
    std::istringstream in(buf);
    std::string line;
    while (std::getline(in, line) && !line.empty() && line[0] == '#')
        if (line.compare(0, 13, "# rom sha256 ") == 0)
        {
            std::string h = line.substr(13);
            while (!h.empty() && (h.back() == '\r' || h.back() == ' ')) h.pop_back();
            return h;
        }
    return std::string();
}

// The records in the folder that come with nes2cpp, with the ROM each names.
// The builder window asks every 2 seconds, so the headers are read again only
// when the folder changed.
static const std::vector<std::pair<std::string, std::string>>& knownTraces(const std::string& dir)
{
    static std::string readDir;
    static fs::file_time_type readTime;
    static std::vector<std::pair<std::string, std::string>> traces;   // path, sha256
    std::error_code ec;
    fs::file_time_type time = fs::last_write_time(toPath(dir), ec);
    if (!ec && dir == readDir && time == readTime) return traces;
    readDir = ec ? std::string() : dir;
    readTime = time;
    traces.clear();
    for (const std::string& p : listFiles(dir, ".trace"))
    {
        std::string h = traceRomSha256(p);
        if (!h.empty()) traces.push_back({p, h});
    }
    std::sort(traces.begin(), traces.end());
    return traces;
}

std::vector<FoundTrace> findTraces(const std::string& rom, const std::string& name, const std::string& knownDir,
                                   const std::string& romSha)
{
    std::vector<FoundTrace> out;
    std::string mine = romSha.empty() ? romSha256(rom) : romSha;
    auto known = [&](const std::string& p) {
        return std::find_if(out.begin(), out.end(), [&](const FoundTrace& t) { return t.path == p; }) != out.end();
    };
    auto ours = [&](const std::string& p) {     // (a record that doesn't say is taken by its name)
        std::string h = traceRomSha256(p);
        return h.empty() || mine.empty() || h == mine;
    };
    std::string next = withoutExtension(rom) + ".trace";
    if (fileExists(next) && ours(next)) out.push_back({next, "next to the ROM"});
    std::vector<std::string> names = playedTraceNames(rom, name);
    const std::string program = names.empty() ? std::string() : names.front();
    for (const std::string& n : names)
    {
        std::string as = n == program ? std::string() : " as " + n;
        std::string played = playTracePath(n), fuzzed = fuzzTracePath(n);
        if (!played.empty() && fileExists(played) && !known(played) && ours(played))
            out.push_back({played, "played" + as + " (found automatically)"});
        if (!fuzzed.empty() && fileExists(fuzzed) && !known(fuzzed) && ours(fuzzed))
            out.push_back({fuzzed, "fuzzed" + as + " (found automatically)"});
    }
    // any other record in the data directory made with this ROM
    std::string dir = dataDirectory();
    std::error_code ec;
    if (!mine.empty() && !dir.empty() && isDirectory(dir))
    {
        std::vector<std::string> others;
        for (const auto& e : fs::directory_iterator(toPath(dir), ec))
        {
            std::error_code fe;
            if (!e.is_regular_file(fe) || e.path().extension() != ".trace") continue;
            std::string p = fromPath(e.path());
            if (!known(p) && traceRomSha256(p) == mine) others.push_back(p);
        }
        std::sort(others.begin(), others.end());
        for (const std::string& p : others)
        {
            std::string file = baseName(p);
            bool fuzz = file.size() > 11 && file.compare(file.size() - 11, 11, ".fuzz.trace") == 0;
            std::string n = file.substr(0, file.size() - (fuzz ? 11 : 6));
            out.push_back({p, std::string(fuzz ? "fuzzed" : "played") + " as " + n + " (same ROM)"});
        }
    }
    if (!mine.empty() && !knownDir.empty())
        for (const auto& t : knownTraces(knownDir))
            if (t.second == mine && !known(t.first)) out.push_back({t.first, "comes with nes2cpp (same ROM)"});
    return out;
}

std::vector<std::string> readTraceList(const std::string& listFile)
{
    std::vector<std::string> out;
    std::string text;
    if (!readText(listFile, text)) return out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
    {
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        out.push_back(line.substr(0, line.find('\t')));
    }
    return out;
}

long countTraceInstructions(const std::string& trace)
{
    std::string text;
    if (!readText(trace, text)) return 0;
    std::set<std::string> seen;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
    {
        std::istringstream ls(line);
        std::string kind, chunk, addr, extra;
        if (!(ls >> kind >> chunk >> addr))
        {
            // SNES: "BBAAAA STATE"
            std::istringstream ss(line);
            std::string a, st;
            if (ss >> a >> st && !(ss >> extra) && a.size() == 6 && a.find_first_not_of("0123456789ABCDEFabcdef") == std::string::npos)
                seen.insert(a + ' ' + st);
            continue;
        }
        if (kind == "R" && addr.size() <= 2)   // SNES code in RAM: R BBAAAA STATE HASH ...
        {
            std::string h;
            if (ls >> h) seen.insert("R " + chunk + ' ' + addr + ' ' + h);
            continue;
        }
        if (kind != "C" || (ls >> extra)) continue;
        seen.insert(chunk + ' ' + addr);
    }
    return (long)seen.size();
}

std::string userCacheDir()
{
#ifdef _WIN32
    std::string base = getEnv("LOCALAPPDATA");
    if (base.empty()) base = getEnv("APPDATA");
    return joinPath(base, "nes2cpp");
#else
    std::string xdg = getEnv("XDG_CACHE_HOME");
    if (!xdg.empty()) return joinPath(xdg, "nes2cpp");
    return joinPath(joinPath(getEnv("HOME"), ".cache"), "nes2cpp");
#endif
}

std::string executableDir(const char* argv0)
{
#ifdef _WIN32
    (void)argv0;
    std::wstring buf(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, &buf[0], (DWORD)buf.size());
    buf.resize(n);
    return fromPath(fs::path(buf).parent_path());
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) return fromPath(p.parent_path());
    return dirName(fromPath(fs::absolute(toPath(argv0 ? argv0 : "."), ec)));
#endif
}

RomInfo readRomInfo(const std::string& rom)
{
    RomInfo info;
    if (isSnesRomName(rom))
    {
        SnesRomInfo si = readSnesRomInfo(rom);
        info.snes = true;
        info.ok = si.ok;
        info.error = si.error;
        info.snesTitle = si.title;
        info.snesMapping = si.mapping;
        info.romKB = si.romKB;
        info.sramKB = si.sramKB;
        info.battery = si.sramKB > 0;
        info.chipset = si.chipset;
        info.snesChip = si.chip;
        info.fast = si.fast;
        info.supported = si.supported;
        return info;
    }
    std::vector<uint8_t> d;
    if (!readFile(rom, d))
    {
        info.error = "can't read the file";
        return info;
    }
    if (d.size() < 16 || d[0] != 'N' || d[1] != 'E' || d[2] != 'S' || d[3] != 0x1a)
    {
        info.error = "not an iNES ROM";
        return info;
    }
    int prg = d[4], chr = d[5];
    if ((d[7] & 0x0c) == 0x08)
    {
        prg |= (d[9] & 0x0f) << 8;
        chr |= (d[9] & 0xf0) << 4;
    }
    info.mapper = (d[6] >> 4) | (d[7] & 0xf0);
    info.prgKB = prg * 16;
    info.chrKB = chr * 8;
    info.battery = (d[6] & 2) != 0;
    info.supported = converterSupports(info.mapper);
    info.mapperName = mapperName(info.mapper);
    info.ok = true;
    return info;
}

std::string romHash(const std::string& rom)
{
    std::vector<uint8_t> d;
    if (isSnesRomName(rom))
        return readSnesRom(rom, d) ? sha1Hex(d.data(), d.size()) : std::string();
    if (!readFile(rom, d)) return std::string();
    size_t skip = 0;
    if (d.size() >= 16 && d[0] == 'N' && d[1] == 'E' && d[2] == 'S' && d[3] == 0x1a)
        skip = 16 + ((d[6] & 4) ? 512 : 0);
    skip = std::min(skip, d.size());
    return sha1Hex(d.data() + skip, d.size() - skip);
}

std::string defaultOutput(const BuildOptions& o)
{
    std::string name = binName(o.name.empty() ? stem(o.rom) : o.name);
    if (o.target == Target::Windows) name += ".exe";
    return joinPath(dirName(o.rom), name);
}

// ------------------------------------------------------------------ parallel compiles
// Memory one g++ may take on a translated bank (1200 instructions): about 300 MB
// with GCC 13; this leaves room for newer compilers and bigger code
const uint64_t kMemoryPerCompile = 1024ull << 20;

// How many compiles to run at once: one per CPU thread, but no more than the
// free memory holds (a CPU with many threads and 16 GB of memory ran out)
static unsigned compileJobs(int requested, uint64_t& freeMemory)
{
    freeMemory = availableMemory();
    if (requested > 0) return (unsigned)requested;
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
    if (freeMemory > 0) jobs = (unsigned)std::max<uint64_t>(1, std::min<uint64_t>(jobs, freeMemory / kMemoryPerCompile));
    return jobs;
}

static std::string memoryNote(uint64_t freeMemory)
{
    return freeMemory ? format(" (%.1f GB of memory free)", freeMemory / 1073741824.0) : std::string();
}

// The compiler's output when it ran out of memory (GCC: "out of memory
// allocating ...", "virtual memory exhausted"; the driver when the system
// killed cc1plus: "Killed signal terminated program")
static bool outOfMemory(const std::string& out)
{
    for (const char* s : {"out of memory", "virtual memory exhausted", "Cannot allocate memory", "Killed signal terminated",
                          "std::bad_alloc", "not enough memory", "insufficient memory"})
        if (out.find(s) != std::string::npos) return true;
    return false;
}

// ------------------------------------------------------------------ toolchain
static bool findRepo(const std::string& exeDir, std::string& repo)
{
    std::vector<std::string> candidates = {exeDir, joinPath(exeDir, "nes2cpp"), joinPath(exeDir, "share/nes2cpp")};
    std::string up = exeDir;
    for (int k = 0; k < 3; k++)
    {
        up = dirName(up);
        if (!up.empty()) candidates.push_back(up);
    }
    std::error_code ec;
    candidates.push_back(fromPath(fs::current_path(ec)));
    for (const std::string& c : candidates)
        if (fileExists(joinPath(c, "runtime/Engine.cpp")) && fileExists(joinPath(c, "runtime/main.cpp")))
        {
            repo = c;
            return true;
        }
    return false;
}

std::string knownTracesDir(const std::string& exeDir)
{
    std::string repo;
    if (!findRepo(exeDir, repo)) return std::string();
    std::string dir = joinPath(repo, "traces");
    return isDirectory(dir) ? dir : std::string();
}

bool findToolchain(Target target, const std::string& exeDir, Toolchain& tc, std::string& error)
{
    tc = Toolchain();
#ifdef _WIN32
    target = Target::Windows;     // the native target on Windows
#endif
    tc.target = target;
    if (!findRepo(exeDir, tc.repo))
    {
        error = "The nes2cpp sources (the runtime folder) weren't found next to this program.";
        return false;
    }
    std::string sdlVersion;
    if (target == Target::Windows)
    {
#ifdef _WIN32
        std::string bundled = joinPath(exeDir, "toolchain/mingw64/bin");
        std::string gxx = fileExists(joinPath(bundled, "g++.exe")) ? joinPath(bundled, "g++.exe") : findInPath("g++");
        if (gxx.empty())
        {
            error = "No compiler: the toolchain folder next to this program is missing, and g++ (MinGW-w64) "
                    "isn't on PATH.";
            return false;
        }
        gxx = toolPath(gxx);
        if (gxx.find(' ') != std::string::npos)
        {
            error = "The compiler's folder has a space in its name and this drive has no short (8.3) names: " +
                    dirName(gxx) + ". Put nes2cpp in a folder without spaces (C:\\nes2cpp, say).";
            return false;
        }
        tc.binDir = dirName(gxx);
        tc.cxx = {gxx};
        std::string wr = joinPath(tc.binDir, "windres.exe");
        tc.windres = toolPath(fileExists(wr) ? wr : findInPath("windres"));
        std::vector<std::string> sdlDirs = {joinPath(exeDir, "toolchain/SDL2"), joinPath(tc.repo, ".tools"),
                                            dirName(tc.binDir)};   // MSYS2: /mingw64
#else
        std::string gxx = findInPath("x86_64-w64-mingw32-g++-posix");
        if (gxx.empty()) gxx = findInPath("x86_64-w64-mingw32-g++");
        if (gxx.empty())
        {
            error = "No MinGW-w64 cross compiler (x86_64-w64-mingw32-g++). On Debian/Ubuntu: "
                    "apt install g++-mingw-w64-x86-64-posix";
            return false;
        }
        tc.cxx = {gxx};
        tc.windres = findInPath("x86_64-w64-mingw32-windres");
        std::vector<std::string> sdlDirs = {joinPath(exeDir, "toolchain/SDL2"), joinPath(tc.repo, ".tools")};
#endif
        std::string prefix;
        for (const std::string& d : sdlDirs)
            if (!(prefix = sdlPrefixUnder(d)).empty()) break;
        if (prefix.empty())
        {
            error = "SDL2 for MinGW wasn't found (toolchain/SDL2 next to this program, or .tools/ in the "
                    "nes2cpp folder: run  make windows ROM=examples/hello/hello.nes  once to fetch it).";
            return false;
        }
        if (tc.windres.empty())
        {
            error = "windres (MinGW-w64's resource compiler) wasn't found next to the compiler.";
            return false;
        }
        tc.cflags = {"-I" + toolPath(joinPath(prefix, "include")), "-I" + toolPath(joinPath(prefix, "include/SDL2")),
                     "-Dmain=SDL_main"};
        tc.ldflags = {"-s", "-static", "-static-libgcc", "-static-libstdc++", "-mwindows",
                      "-Wl,--dynamicbase", "-Wl,--nxcompat", "-Wl,--high-entropy-va"};
#ifdef _WIN32
        // GCC adds its default manifest with %:if-exists(default-manifest.o%s), which
        // pastes the path back in as text: under C:\Program Files it splits at the
        // space ("ld: cannot find C:/Program"). -B makes GCC look in this folder
        // first, by its short path, so the path it pastes has no space.
        std::string crtDir = joinPath(dirName(tc.binDir), "x86_64-w64-mingw32/lib");
        if (fileExists(joinPath(crtDir, "default-manifest.o"))) tc.ldflags.push_back("-B" + toolPath(crtDir) + "/");
#endif
        tc.libs = {"-L" + toolPath(joinPath(prefix, "lib")), "-lmingw32", "-lSDL2main", "-lSDL2"};
        for (const char* l : kWindowsSystemLibs) tc.libs.push_back(l);
        std::string v;
        std::string sdlVer = baseName(dirName(prefix));    // SDL2-2.30.10
        sdlVersion = sdlVer.compare(0, 5, "SDL2-") == 0 ? sdlVer.substr(5) : std::string();
    }
    else
    {
        std::string cxx = getEnv("CXX");
        if (cxx.empty()) cxx = "g++";
        tc.cxx = splitWords(cxx);
        std::string out;
        if (runProcess({"sdl2-config", "--cflags"}, out) != 0)
        {
            error = "SDL2 wasn't found (sdl2-config). Install libsdl2-dev or brew install sdl2.";
            return false;
        }
        tc.cflags = splitWords(out);
        runProcess({"sdl2-config", "--libs"}, out);
        tc.libs = splitWords(out);
        if (runProcess({"sdl2-config", "--version"}, out) == 0) sdlVersion = firstLine(out);
    }
    prependPath(tc.binDir);
    std::vector<std::string> versionCmd = tc.cxx;
    versionCmd.push_back("--version");
    std::string out;
    if (runProcess(versionCmd, out) != 0)
    {
        error = "The compiler (" + tc.cxx[0] + ") doesn't run.";
        return false;
    }
    tc.description = firstLine(out);
    if (tc.target == Target::Windows)
        tc.description += sdlVersion.empty() ? ", static SDL2" : ", static SDL2 " + sdlVersion;
    else if (!sdlVersion.empty())
        tc.description += ", SDL2 " + sdlVersion;
    return true;
}

// ------------------------------------------------------------------ the build
namespace
{

struct Builder
{
    const BuildOptions& o;
    const Toolchain& tc;
    const BuildCallbacks& cb;
    BuildResult result;

    Builder(const BuildOptions& opt, const Toolchain& t, const BuildCallbacks& c) : o(opt), tc(t), cb(c) {}

    void log(const std::string& s)
    {
        if (cb.log) cb.log(s);
    }
    void progress(int done, int total, const std::string& what)
    {
        if (cb.progress) cb.progress(done, total, what);
    }
    bool cancelled() { return cb.cancelled && cb.cancelled(); }

    bool fail(const std::string& message)
    {
        result.ok = false;
        result.error = message;
        return false;
    }

    bool run(const std::vector<std::string>& args, const std::string& what)
    {
        std::string out;
        int rc = runProcess(args, out);
        if (!out.empty()) log(out.back() == '\n' ? out : out + "\n");
        if (rc != 0) return fail(what + " failed" + (rc < 0 ? " (couldn't start " + args[0] + ")" : ""));
        return true;
    }

    std::vector<std::string> cxxFlags() const
    {
        std::vector<std::string> f(std::begin(kCxxFlags), std::end(kCxxFlags));
        if (o.lto) f.push_back("-flto");
        if (o.standalone) f.push_back("-DNES2CPP_STANDALONE");
        if (!o.recordSessions) f.push_back("-DNES2CPP_NO_SESSIONS");
        // only the game's own mapper is compiled (runtime/Mappers.hpp)
        RomInfo info = readRomInfo(o.rom);
        if (info.error.empty()) f.push_back("-DNES2CPP_MAPPER=" + std::to_string(info.mapper));
        return f;
    }

    bool build()
    {
        const int steps = 5;
        RomInfo info = readRomInfo(o.rom);
        if (!info.ok) return fail(o.rom + ": " + info.error);
        if (info.snes) return buildSnes(info);
        if (!info.supported) return fail(format("Mapper %d isn't supported yet.", info.mapper));
        std::string name = o.name.empty() ? stem(o.rom) : o.name;
        std::string title = o.title.empty() ? name : o.title;
        std::string bin = binName(name);
        std::string work = workDirectory(o);
        std::string gen = joinPath(work, "gen");
        if (!makeDirs(gen)) return fail("can't make " + gen);
        std::string output = o.output.empty() ? defaultOutput(o) : o.output;
        if (!dirName(output).empty() && !makeDirs(dirName(output))) return fail("can't make " + dirName(output));

        // 1. translate
        progress(0, steps, "Translating the game");
        log("Translating " + o.rom + "\n");
        ConvertOptions co;
        co.rom = o.rom;
        co.outDir = gen;
        co.traces = o.traces;
        co.ini = o.ini;
        co.standalone = o.standalone;
        std::ostringstream report;
        try
        {
            result.convert = convertRom(co, report);
        }
        catch (const std::exception& e)
        {
            return fail(e.what());
        }
        writeFile(joinPath(work, "convert.log"), report.str());
        {
            // the report without the long address lists (as make prints it)
            std::istringstream in(report.str());
            std::string line, shown;
            while (std::getline(in, line))
                if (line.compare(0, 3, "  $") != 0) shown += line + "\n";
            log(shown);
        }
        if (cancelled()) return fail("cancelled");

        // 2. embed the ROM (standalone: only the names; the data is in gen/GameRom.cpp)
        progress(1, steps, o.standalone ? "Writing the game's names" : "Embedding the ROM");
        std::string romData = joinPath(work, "rom_data.cpp");
        if (!writeRomData(romData, name, title, o.standalone)) return false;

        // 3. Windows: version information and icon
        std::string resObj;
        if (tc.target == Target::Windows)
        {
            progress(2, steps, "Adding the icon and version information");
            if (!windowsResources(work, title, bin, resObj)) return false;
        }
        if (cancelled()) return fail("cancelled");

        // 4. compile
        progress(3, steps, "Compiling");
        std::vector<std::string> sources = listFiles(joinPath(tc.repo, "runtime"), ".cpp");
        for (auto& s : listFiles(gen, ".cpp")) sources.push_back(s);
        sources.push_back(romData);
        std::vector<std::string> includes = {joinPath(tc.repo, "runtime"), gen};
        return compileAndLink(sources, includes, cxxFlags(), resObj, output, steps);
    }

    // SNES ROMs: snes2cpp (SnesConverter.cpp), and the SNES runtime (snes/runtime)
    // with nes2cpp's front end (runtime/main.cpp and its menus) built with SNES2CPP,
    // as snes/snes.mk does
    bool buildSnes(const RomInfo& info, const std::string& outputOverride = std::string())
    {
        const int steps = 5;
        if (!info.supported)
            return fail(format("\"%s\" has %s: snes2cpp handles ROM-only cartridges (with or without "
                               "battery RAM) and the enhancement chips but the ST018, the Super Game Boy and the "
                               "Satellaview.",
                               info.snesTitle.c_str(), info.snesChip.c_str()));
        if (!fileExists(joinPath(tc.repo, "snes/runtime/SnesEngine.cpp")))
            return fail("The SNES runtime (snes/runtime) wasn't found in " + tc.repo + ".");
        std::string name = o.name.empty() ? stem(o.rom) : o.name;
        std::string title = o.title.empty() ? name : o.title;
        std::string bin = binName(name);
        std::string work = workDirectory(o);
        std::string gen = joinPath(work, "snes-gen");
        if (!makeDirs(gen)) return fail("can't make " + gen);
        std::string output = !outputOverride.empty() ? outputOverride : o.output.empty() ? defaultOutput(o) : o.output;
        if (!dirName(output).empty() && !makeDirs(dirName(output))) return fail("can't make " + dirName(output));

        // 1. translate
        progress(0, steps, "Translating the game");
        log("Translating " + o.rom + "\n");
        SnesConvertOptions co;
        co.rom = o.rom;
        co.outDir = gen;
        co.traces = o.traces;
        std::ostringstream report;
        try
        {
            SnesConvertResult r = convertSnesRom(co, report);
            result.convert.instructions = r.instructions;
            result.convert.traced = r.traced;
        }
        catch (const std::exception& e)
        {
            return fail(e.what());
        }
        writeFile(joinPath(work, "convert.log"), report.str());
        log(report.str());
        if (cancelled()) return fail("cancelled");

        // 2. embed the ROM (standalone: the data the game read)
        progress(1, steps, o.standalone ? "Embedding the ROM data the game read" : "Embedding the ROM");
        std::string romData = joinPath(work, "rom_data.cpp");
        if (!writeSnesRomData(romData, title)) return false;

        // 3. Windows: version information and icon
        std::string resObj;
        if (tc.target == Target::Windows)
        {
            progress(2, steps, "Adding the icon and version information");
            if (!windowsResources(work, title, bin, resObj)) return false;
        }
        if (cancelled()) return fail("cancelled");

        // 4. compile
        progress(3, steps, "Compiling");
        std::vector<std::string> sources = listFiles(joinPath(tc.repo, "snes/runtime"), ".cpp");
        for (const char* f : {"main.cpp", "SDLGui.cpp", "SDLInput.cpp", "Rewind.cpp", "SimpleINI.cpp", "XBRZScaler.cpp",
                              "Movie.cpp"})
            sources.push_back(joinPath(joinPath(tc.repo, "runtime"), f));
        for (auto& s : listFiles(gen, ".cpp")) sources.push_back(s);
        sources.push_back(romData);
        std::vector<std::string> includes = {joinPath(tc.repo, "snes/runtime"), joinPath(tc.repo, "runtime"), gen};
        std::vector<std::string> flags(std::begin(kCxxFlags), std::end(kCxxFlags));
        if (o.lto) flags.push_back("-flto");
        for (const char* d : {"-DSNES2CPP", "-DSNES2CPP_STATS"}) flags.push_back(d);
        if (!o.recordSessions) flags.push_back("-DNES2CPP_NO_SESSIONS");   // (as for NES games)
        if (o.standalone) flags.push_back("-DSNES2CPP_STANDALONE");
        return compileAndLink(sources, includes, flags, resObj, output, steps);
    }

    // rom_data.cpp for SNES games, as snes/tools/sfc2cpp.py writes it (the ROM
    // after any copier header; standalone: only the header and the data the
    // code records' D lines say the game read)
    bool writeSnesRomData(const std::string& romData, const std::string& title)
    {
        std::vector<uint8_t> rom;
        if (!readSnesRom(o.rom, rom)) return fail("can't read " + o.rom);
        std::string sha = nes2cpp_sha256::sha256Hex(rom.data(), rom.size());
        std::string data = "// Generated by nes2cpp (as snes/tools/sfc2cpp.py): the ROM, built into the program.\n";
        data += "extern const char kGameTitle[] = \"" + escapeC(title) + "\";\n";
        data += "extern const char kRomName[] = \"" + escapeC(baseName(o.rom)) + "\";\n";
        data += "extern const char kRomSha256[] = \"" + sha + "\";\n";
        data += format("extern const unsigned long kEmbeddedRomSize = %luUL;\n", (unsigned long)rom.size());
        auto bytes = [&](size_t from, size_t to) {
            for (size_t i = from; i < to; i += 16)
            {
                data += "    ";
                for (size_t k = i; k < std::min(to, i + 16); k++) data += format(k > i ? ",%u" : "%u", rom[k]);
                data += ",\n";
            }
        };
        if (o.standalone)
        {
            std::vector<std::pair<size_t, size_t>> ranges;
            for (const std::string& t : o.traces)
            {
                std::string text;
                if (!readText(t, text)) continue;
                std::istringstream in(text);
                std::string line;
                bool same = true;
                while (std::getline(in, line))
                {
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                    if (line.rfind("# rom sha256 ", 0) == 0)
                    {
                        std::string h = line.substr(line.find_last_of(' ') + 1);
                        for (char& c : h) c = (char)tolower((unsigned char)c);
                        same = h == sha;
                        continue;
                    }
                    unsigned a = 0, b = 0;
                    if (same && line.rfind("D ", 0) == 0 && sscanf(line.c_str() + 2, "%x-%x", &a, &b) == 2 && a <= b &&
                        b < rom.size())
                        ranges.push_back({a, (size_t)b + 1});
                }
            }
            bool none = ranges.empty();
            for (size_t h : {0x7FC0u, 0xFFC0u, 0x40FFC0u})
                if (h + 0x40 <= rom.size()) ranges.push_back({h - 0x10, h + 0x40});   // (with the extended header)
            std::sort(ranges.begin(), ranges.end());
            std::vector<std::pair<size_t, size_t>> pieces;
            for (auto& r : ranges)
            {
                if (!pieces.empty() && r.first <= pieces.back().second + 64)
                    pieces.back().second = std::max(pieces.back().second, r.second);
                else
                    pieces.push_back(r);
            }
            size_t total = 0;
            for (auto& p : pieces) total += p.second - p.first;
            data += "// standalone: only the ROM's header and the data the game read in earlier sessions\n";
            data += format("extern const unsigned long kRomPieceCount = %luUL;\n", (unsigned long)pieces.size());
            data += "extern const unsigned long kRomPieces[] = {\n";
            for (auto& p : pieces) data += format("    %luUL, %luUL,\n", (unsigned long)p.first, (unsigned long)(p.second - p.first));
            data += "};\nextern const unsigned char kRomPieceData[] = {\n";
            for (auto& p : pieces) bytes(p.first, p.second);
            data += "};\n";
            log(format("Standalone: %.1f KB of the ROM's %lu KB is built in (the header and the data the game read%s)\n",
                       total / 1024.0, (unsigned long)(rom.size() / 1024),
                       none ? ": none recorded yet, play a normal build first" : ""));
        }
        else
        {
            data += "extern const unsigned char kEmbeddedRom[] = {\n";
            bytes(0, rom.size());
            data += "};\n";
        }
        if (!writeFile(romData, data)) return fail("can't write " + romData);
        return true;
    }

    // Compiles (into the object cache, or in one go with LTO), links, and puts
    // the program in place
    bool compileAndLink(const std::vector<std::string>& sources, const std::vector<std::string>& includes,
                        const std::vector<std::string>& flags, const std::string& resObj, const std::string& output,
                        int steps)
    {
        std::vector<std::string> incFlags;
        for (auto& d : includes) incFlags.push_back("-I" + toolPath(d));
        std::string tmpOut = output + ".part";
        std::vector<std::string> link = tc.cxx;
        link.insert(link.end(), flags.begin(), flags.end());

        if (o.lto)
        {
            // -flto alone runs one link-time job per CPU thread: as many as the
            // memory holds (the same code either way)
            uint64_t freeMemory = 0;
            unsigned jobs = compileJobs(o.jobs, freeMemory);
            log(format("Compiling %lu files with link-time optimization (this takes a while), %u job(s) at a time%s\n",
                       (unsigned long)sources.size(), jobs, memoryNote(freeMemory).c_str()));
            std::vector<std::string> cmd = tc.cxx;
            for (const std::string& f : flags) cmd.push_back(f == "-flto" ? format("-flto=%u", jobs) : f);
            cmd.insert(cmd.end(), tc.cflags.begin(), tc.cflags.end());
            cmd.insert(cmd.end(), incFlags.begin(), incFlags.end());
            for (auto& s : sources) cmd.push_back(toolPath(s));
            if (!resObj.empty()) cmd.push_back(toolPath(resObj));
            cmd.insert(cmd.end(), tc.ldflags.begin(), tc.ldflags.end());
            cmd.insert(cmd.end(), tc.libs.begin(), tc.libs.end());
            cmd.push_back("-o");
            cmd.push_back(toolPath(tmpOut));
            progress(4, steps, "Compiling and linking");
            if (!run(cmd, "Compiling")) return false;
            result.compiled = (int)sources.size();
        }
        else
        {
            if (!compileCached(sources, includes, incFlags, flags)) return false;
            if (cancelled()) return fail("cancelled");
            progress(4, steps, "Linking");
            for (auto& obj : objects) link.push_back(toolPath(obj));
            if (!resObj.empty()) link.push_back(toolPath(resObj));
            link.insert(link.end(), tc.ldflags.begin(), tc.ldflags.end());
            link.insert(link.end(), tc.libs.begin(), tc.libs.end());
            link.push_back("-o");
            link.push_back(toolPath(tmpOut));
            if (!run(link, "Linking")) return false;
        }

        // 5. put it in place (a running game can't be replaced on Windows)
        std::error_code ec;
        fs::path finalPath = toPath(output);
        if (fs::exists(finalPath, ec))
        {
            fs::remove(finalPath, ec);
            if (ec)
            {
                fs::remove(toPath(tmpOut), ec);
                return fail("Couldn't replace " + output + ": is the game still running? Close it and build again.");
            }
        }
        fs::rename(toPath(tmpOut), finalPath, ec);
        if (ec) return fail("Couldn't write " + output + ": " + ec.message());
        progress(steps, steps, "Done");
        result.output = output;
        result.ok = true;
        return true;
    }

    // The Windows version information and icon, compiled to resObj
    bool windowsResources(const std::string& work, const std::string& title, const std::string& bin, std::string& resObj)
    {
        std::string rc = "#include <winver.h>\n\n";
        if (!o.icon.empty())
        {
            std::vector<uint8_t> ico;
            if (!readFile(o.icon, ico)) return fail("can't read the icon " + o.icon);
            if (ico.size() < 6 || ico[0] != 0 || ico[1] != 0 || ico[2] != 1 || ico[3] != 0)
                return fail(o.icon + " isn't a Windows icon (.ico) file");
            if (!writeFile(joinPath(work, "icon.ico"), std::string(ico.begin(), ico.end())))
                return fail("can't copy the icon");
            rc += "1 ICON \"icon.ico\"\n\n";
        }
        rc += "1 VERSIONINFO\nFILEVERSION 1,0,0,0\nPRODUCTVERSION 1,0,0,0\nFILEOS VOS_NT_WINDOWS32\n"
              "FILETYPE VFT_APP\nBEGIN\n  BLOCK \"StringFileInfo\"\n  BEGIN\n    BLOCK \"040904B0\"\n    BEGIN\n";
        rc += "      VALUE \"FileDescription\", " + rcString(title) + "\n";
        rc += "      VALUE \"ProductName\", " + rcString(title) + "\n";
        rc += "      VALUE \"OriginalFilename\", " + rcString(bin + ".exe") + "\n";
        rc += "      VALUE \"InternalName\", " + rcString(bin) + "\n";
        rc += "      VALUE \"FileVersion\", \"1.0\"\n      VALUE \"ProductVersion\", \"1.0\"\n"
              "      VALUE \"Comments\", \"Converted with nes2cpp\"\n    END\n  END\n"
              "  BLOCK \"VarFileInfo\"\n  BEGIN\n    VALUE \"Translation\", 0x409, 1200\n  END\nEND\n";
        std::string rcFile = joinPath(work, "resources.rc");
        if (!writeFile(rcFile, rc)) return fail("can't write " + rcFile);
        resObj = joinPath(work, "resources.o");
        if (!run({tc.windres, "--include-dir", toolPath(work), toolPath(rcFile), "-O", "coff", "-o",
                  toolPath(resObj)},
                 "Adding the icon"))
            return false;
        return true;
    }

    // rom_data.cpp: the names and (not standalone) the ROM, as tools/bin2cpp.py writes it
    bool writeRomData(const std::string& romData, const std::string& name, const std::string& title, bool standalone)
    {
        std::vector<uint8_t> rom;
        if (!readFile(o.rom, rom)) return fail("can't read " + o.rom);
        std::string data = standalone
            ? "// Generated by nes2cpp (as tools/bin2cpp.py --no-rom): a standalone build, so no ROM (see gen/GameRom.cpp).\n"
            : "// Generated by nes2cpp (as tools/bin2cpp.py): the ROM, embedded so the program needs no file.\n";
        data += "extern const char kGameTitle[] = \"" + escapeC(title) + "\";\n";
        data += "extern const char kRomName[] = \"" + escapeC(name) + "\";\n";
        data += "extern const char kRomSha256[] = \"" + nes2cpp_sha256::romSha256(rom) + "\";\n";
        if (!standalone)
        {
            data += format("extern const unsigned long kEmbeddedRomSize = %luUL;\n", (unsigned long)rom.size());
            data += "extern const unsigned char kEmbeddedRom[] = {\n";
            for (size_t i = 0; i < rom.size(); i += 16)
            {
                data += "    ";
                for (size_t k = i; k < std::min(rom.size(), i + 16); k++)
                    data += format(k > i ? ", 0x%02x" : "0x%02x", rom[k]);
                data += ",\n";
            }
            data += "};\n";
        }
        if (!writeFile(romData, data)) return fail("can't write " + romData);
        return true;
    }

    // make trace's program: runtime + tools/tracer/Recorder.cpp (in place of the
    // generated code) + the ROM; compiled like the Makefile's $(RECORDER)
    bool buildRecorder()
    {
        RomInfo info = readRomInfo(o.rom);
        if (!info.ok) return fail(o.rom + ": " + info.error);
        // SNES games: the recorder is the game itself, run with --interpret
        if (info.snes) return buildSnes(info, recorderPath(o, tc.target));
        if (!info.supported) return fail(format("Mapper %d isn't supported yet.", info.mapper));
        std::string recorderSrc = joinPath(tc.repo, "tools/tracer/Recorder.cpp");
        std::string stub = joinPath(tc.repo, "tools/tracer/stub");
        if (!fileExists(recorderSrc) || !isDirectory(stub))
            return fail("The code recorder's sources (tools/tracer) weren't found in " + tc.repo + ".");
        std::string name = o.name.empty() ? stem(o.rom) : o.name;
        std::string work = workDirectory(o);
        if (!makeDirs(work)) return fail("can't make " + work);
        progress(0, 5, "Preparing the code recorder");
        std::string romData = joinPath(work, "recorder_rom_data.cpp");
        if (!writeRomData(romData, name, o.title.empty() ? name : o.title, false)) return false;
        std::vector<std::string> sources = listFiles(joinPath(tc.repo, "runtime"), ".cpp");
        sources.push_back(recorderSrc);
        sources.push_back(romData);
        std::vector<std::string> includes = {joinPath(tc.repo, "runtime"), stub};
        std::vector<std::string> incFlags;
        for (auto& d : includes) incFlags.push_back("-I" + toolPath(d));
        std::vector<std::string> flags(std::begin(kCxxFlags), std::end(kCxxFlags));
        log("Building the code recorder\n");
        if (!compileCached(sources, includes, incFlags, flags)) return false;
        if (cancelled()) return fail("cancelled");
        progress(4, 5, "Linking the code recorder");
        std::string output = recorderPath(o, tc.target), tmpOut = output + ".part";
        std::vector<std::string> link = tc.cxx;
        link.insert(link.end(), flags.begin(), flags.end());
        for (auto& obj : objects) link.push_back(toolPath(obj));
        link.insert(link.end(), tc.ldflags.begin(), tc.ldflags.end());
        link.insert(link.end(), tc.libs.begin(), tc.libs.end());
        link.push_back("-o");
        link.push_back(toolPath(tmpOut));
        if (!run(link, "Linking the code recorder")) return false;
        std::error_code ec;
        fs::remove(toPath(output), ec);
        fs::rename(toPath(tmpOut), toPath(output), ec);
        if (ec) return fail("Couldn't write " + output + ": is the recorder still running? " + ec.message());
        progress(5, 5, "Done");
        result.output = output;
        result.ok = true;
        return true;
    }

    std::vector<std::string> objects;

    bool compileCached(const std::vector<std::string>& sources, const std::vector<std::string>& includes,
                       const std::vector<std::string>& incFlags, const std::vector<std::string>& flags)
    {
        std::string cache = joinPath(userCacheDir(), "objcache");
        if (!makeDirs(cache)) return fail("can't make " + cache);
        std::vector<std::string> versionCmd = tc.cxx;
        versionCmd.push_back("--version");
        std::string compilerId;
        runProcess(versionCmd, compilerId);
        std::string base;
        for (auto& w : tc.cxx) base += w + ' ';
        base += '\0' + compilerId + '\0';
        for (auto& f : flags) base += f + ' ';
        base += '\0';
        for (auto& f : tc.cflags) base += f + ' ';
        base += '\0' + headerDigest(includes) + '\0';

        struct Job { std::string src, obj; };
        std::vector<Job> todo;
        objects.clear();
        for (const std::string& src : sources)
        {
            std::string text;
            if (!readText(src, text)) return fail("can't read " + src);
            std::string obj = joinPath(cache, sha1Hex(base + text) + ".o");
            objects.push_back(obj);
            std::error_code ec;
            if (fileExists(obj))
                fs::last_write_time(toPath(obj), fs::file_time_type::clock::now(), ec);   // still in use
            else
                todo.push_back({src, obj});
        }
        result.cached = (int)(sources.size() - todo.size());
        result.compiled = (int)todo.size();
        uint64_t freeMemory = 0;
        unsigned jobs = compileJobs(o.jobs, freeMemory);
        jobs = std::min<unsigned>(jobs, std::max<size_t>(1, todo.size()));
        log(format("Compiling %lu of %lu files (%d unchanged since an earlier build), %u at a time%s\n",
                   (unsigned long)todo.size(), (unsigned long)sources.size(), result.cached, jobs,
                   memoryNote(freeMemory).c_str()));

        std::atomic<size_t> nextJob(0), done(0);
        std::atomic<bool> failed(false), memoryShort(false);
        std::mutex logMutex;
        std::string firstError;
        std::vector<size_t> queue(todo.size());
        for (size_t k = 0; k < queue.size(); k++) queue[k] = k;
        // compiles that ran out of memory while others ran: compiled again, one at a time
        std::vector<size_t> again;
        auto worker = [&]() {
            for (;;)
            {
                if (memoryShort) return;   // (the rest waits for one at a time)
                size_t q = nextJob++;
                if (q >= queue.size() || failed || cancelled()) return;
                size_t k = queue[q];
                const Job& job = todo[k];
                std::string tmp = job.obj + format(".%lu.tmp", (unsigned long)k);
                std::vector<std::string> cmd = tc.cxx;
                cmd.insert(cmd.end(), flags.begin(), flags.end());
                cmd.insert(cmd.end(), tc.cflags.begin(), tc.cflags.end());
                cmd.insert(cmd.end(), incFlags.begin(), incFlags.end());
                cmd.push_back("-c");
                cmd.push_back(toolPath(job.src));
                cmd.push_back("-o");
                cmd.push_back(toolPath(tmp));
                std::string out;
                int rc = runProcess(cmd, out);
                std::error_code ec;
                if (rc == 0) fs::rename(toPath(tmp), toPath(job.obj), ec);
                else fs::remove(toPath(tmp), ec);
                std::lock_guard<std::mutex> lock(logMutex);
                if (rc != 0 && jobs > 1 && outOfMemory(out))
                {
                    if (!memoryShort)
                        log("  out of memory with " + format("%u", jobs) + " compiles at once: the rest one at a time\n");
                    memoryShort = true;
                    again.push_back(k);
                    continue;
                }
                size_t n = ++done;
                log(format("  [%lu/%lu] %s %s\n", (unsigned long)n, (unsigned long)todo.size(), rc == 0 && !ec ? "compiled" : "FAILED",
                           baseName(job.src).c_str()));
                if (!out.empty()) log(out.back() == '\n' ? out : out + "\n");
                if (rc != 0 || ec)
                {
                    if (!failed) firstError = "Compiling " + baseName(job.src) + " failed (see the log)";
                    failed = true;
                }
                progress(3, 5, format("Compiling (%lu of %lu)", (unsigned long)n, (unsigned long)todo.size()));
            }
        };
        std::vector<std::thread> threads;
        for (unsigned t = 0; t < jobs; t++) threads.emplace_back(worker);
        for (auto& t : threads) t.join();
        if (memoryShort && !failed && !cancelled())
        {
            for (size_t q = nextJob; q < queue.size(); q++) again.push_back(queue[q]);
            std::sort(again.begin(), again.end());
            queue = again;
            nextJob = 0;
            jobs = 1;
            memoryShort = false;
            worker();
        }
        if (failed) return fail(firstError);
        if (cancelled()) return fail("cancelled");
        pruneCache(cache, std::set<std::string>(objects.begin(), objects.end()));
        return true;
    }
};

}  // namespace

BuildResult buildGame(const BuildOptions& options, const Toolchain& tc, const BuildCallbacks& callbacks)
{
    Builder b(options, tc, callbacks);
    b.build();
    return b.result;
}

BuildResult buildRecorder(const BuildOptions& options, const Toolchain& tc, const BuildCallbacks& callbacks)
{
    Builder b(options, tc, callbacks);
    b.buildRecorder();
    return b.result;
}

}  // namespace nes2cpp
