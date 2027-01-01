// nes2cpp Builder: a window around the build pipeline (Pipeline.cpp).
//
// Pick a .nes file (or a SNES .sfc / .smc: snes2cpp), set the program's name, window title and icon, and build
// a program that needs nothing else. Play it: code the game had to interpret
// is recorded, the builder notices, and the next build translates it too.
// Settings are kept per ROM (by its SHA-1) in builder.ini, next to the
// converted games' own settings.
#include <wx/wx.h>
#include <wx/collpane.h>
#include <wx/config.h>
#include <wx/display.h>
#include <wx/dnd.h>
#include <wx/filehistory.h>
#include <wx/fileconf.h>
#include <wx/filename.h>
#include <wx/listctrl.h>
#include <wx/process.h>
#include <wx/spinctrl.h>
#include <wx/statline.h>
#include <wx/thread.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "Pipeline.hpp"
#include "Util.hpp"

using namespace nes2cpp;

namespace
{

wxString W(const std::string& utf8) { return wxString::FromUTF8(utf8.c_str()); }
std::string U(const wxString& s) { return std::string(s.utf8_str()); }

// File name for the program: the Makefile's rule, without trailing dots
std::string programFileName(const std::string& name)
{
    std::string b = binName(name);
    while (b.size() > 1 && b.back() == '.') b.pop_back();
    return b;
}

struct RecordStats
{
    std::map<std::string, std::pair<uintmax_t, int64_t>> stamp;   // path -> size, mtime
    std::map<std::string, long> perFile;
    long total = 0;                                                 // distinct across files
};

int64_t mtimeOf(const std::string& path)
{
    std::error_code ec;
    auto t = fs::last_write_time(toPath(path), ec);
    return ec ? 0 : (int64_t)t.time_since_epoch().count();
}

uintmax_t sizeOf(const std::string& path)
{
    std::error_code ec;
    auto s = fs::file_size(toPath(path), ec);
    return ec ? 0 : s;
}

long distinctInstructions(const std::vector<std::string>& files, std::map<std::string, long>& perFile)
{
    std::set<std::string> all;
    perFile.clear();
    for (const std::string& f : files)
    {
        std::string text;
        if (!readText(f, text)) continue;
        long mine = 0;
        size_t pos = 0;
        std::set<std::string> local;
        while (pos < text.size())
        {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) end = text.size();
            if (end - pos > 2 && text[pos] == 'C' && text[pos + 1] == ' ')
            {
                std::string line = text.substr(pos + 2, end - pos - 2);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                // "chunk address" exactly
                size_t sp = line.find(' ');
                if (sp != std::string::npos && line.find(' ', sp + 1) == std::string::npos)
                {
                    if (local.insert(line).second) mine++;
                    all.insert(line);
                }
            }
            else if (end - pos >= 8)
            {
                // SNES records: "BBAAAA STATE" (a ROM entry point), "R BBAAAA STATE HASH ..." (code in RAM)
                std::string line = text.substr(pos, end - pos);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                std::string key;
                auto hex6 = [](const std::string& w) {
                    return w.size() == 6 && w.find_first_not_of("0123456789ABCDEFabcdef") == std::string::npos;
                };
                if (line.size() >= 8 && line.size() <= 9 && hex6(line.substr(0, 6)) && line[6] == ' ')
                    key = "S " + line;
                else if (line.compare(0, 2, "R ") == 0 && line.size() > 30 && hex6(line.substr(2, 6)))
                {
                    size_t sp = line.find(' ', 9), sp2 = sp == std::string::npos ? sp : line.find(' ', sp + 1);
                    key = line.substr(0, sp2 == std::string::npos ? line.size() : sp2);
                }
                if (!key.empty())
                {
                    if (local.insert(key).second) mine++;
                    all.insert(key);
                }
            }
            pos = end + 1;
        }
        perFile[f] = mine;
    }
    return (long)all.size();
}

enum
{
    ID_BROWSE_ROM = wxID_HIGHEST + 1,
    ID_BROWSE_ICON,
    ID_CLEAR_ICON,
    ID_ADD_RECORD,
    ID_REMOVE_RECORD,
    ID_OPEN_RECORD_FOLDER,
    ID_BROWSE_OUTPUT,
    ID_BUILD,
    ID_PLAY,
    ID_OPEN_OUTPUT,
    ID_TIMER,
    ID_TARGET,
    ID_RECENT_CLEAR,
    ID_TRACE,
    ID_FUZZ,
    ID_ASM,
    ID_POLL,
};

enum class Tool { None, Trace, Fuzz, Asm };

class BuilderFrame;

class DropTarget : public wxFileDropTarget
{
public:
    explicit DropTarget(BuilderFrame* f) : frame(f) {}
    bool OnDropFiles(wxCoord, wxCoord, const wxArrayString& files) override;

private:
    BuilderFrame* frame;
};

// A tool the builder started (the code recorder, tools/fuzz.py, tools/trace2asm.py)
class ToolProcess : public wxProcess
{
public:
    explicit ToolProcess(BuilderFrame* f) : wxProcess(wxPROCESS_DEFAULT), frame(f) {}
    void OnTerminate(int pid, int status) override;
    BuilderFrame* frame;    // null once the window is gone
};

class BuilderFrame : public wxFrame
{
public:
    BuilderFrame(const std::string& exeDir, const wxString& startRom);
    ~BuilderFrame() override;
    void openRom(const std::string& path);
    void addRecord(const std::string& path);
    void setIcon(const std::string& path);
    void toolEnded(ToolProcess* p, int status);
    void drainTool(bool all);

private:
    std::string exeDir;
    std::string knownTraces;                    // the folder of records that come with nes2cpp
    std::unique_ptr<wxFileConfig> config;
    wxFileHistory history;

    // the ROM being worked on
    std::string rom, romKey, romSha;             // romSha: SHA-256, to find the ROM's records
    RomInfo info;
    bool titleFollowsName = true;
    std::vector<std::string> extraRecords;      // added by hand
    std::set<std::string> hiddenRecords;        // auto-found ones the user removed
    std::vector<std::string> records;           // what the list shows (and the build uses)
    RecordStats stats;
    long builtWith = -1;                        // instructions in the records at the last build

    // build state
    std::thread worker;
    std::atomic<bool> cancel{false};
    bool building = false;
    Toolchain toolchain;
    bool toolchainOk = false;
    std::string toolchainError;
    Target target;
    std::function<void(const BuildResult&)> workerDone;   // what a finished worker job leads to

    // tools: the code recorder (make trace), fuzzing (make fuzz), assembly (make asm).
    // The recorder runs here, so it's built with this computer's compiler.
    Target hostTarget;
    Toolchain hostToolchain;
    bool hostToolchainOk = false;
    std::string hostToolchainError;
    std::vector<std::string> python;              // empty: no Python 3
    std::string pythonVersion;
    ToolProcess* toolProcess = nullptr;
    long toolPid = 0;
    Tool runningTool = Tool::None;
    std::string toolOutput;                       // a line not yet complete
    std::string fuzzStopFile, asmOutput, traceFile;
    bool fuzzStopping = false, closeWhenToolEnds = false;
    wxTimer pollTimer;

    // controls
    wxTextCtrl *romText, *nameText, *titleText, *iconText, *outputText, *logText;
    wxStaticText *romInfo, *recordsNote, *statusText;
    wxStaticBitmap* iconPreview;
    wxListView* recordList;
    wxRadioBox *buildType, *targetBox = nullptr;
    wxCheckBox* standaloneBox;
    wxCheckBox* recordSessionsBox;
    wxButton *traceButton, *fuzzButton, *asmButton;
    wxSpinCtrl *fuzzMinutes, *fuzzJobs;
    wxCheckBox* fuzzVerify;
    wxStaticText* toolsNote;
    wxButton *buildButton, *playButton, *openOutputButton, *addRecordButton, *removeRecordButton;
    wxGauge* gauge;
    wxCollapsiblePane* details;
    wxScrolledWindow* scroller;                 // everything, so a small screen can scroll
    wxTimer timer;
    bool updatingFields = false;

    void makeControls();
    void makeMenus();
    void loadRomSettings();
    void saveRomSettings();
    void refreshRecords();
    void updateRecordStats(bool force);
    void updateState();
    void detectToolchain();
    std::string outputPath() const;
    std::string outputDir() const;
    void setStatus(const wxString& text, const wxColour& colour = wxNullColour);
    void appendLog(const wxString& text);

    void onBrowseRom(wxCommandEvent&);
    void onBrowseIcon(wxCommandEvent&);
    void onClearIcon(wxCommandEvent&) { setIcon(""); }
    void onAddRecord(wxCommandEvent&);
    void onRemoveRecord(wxCommandEvent&);
    void onOpenRecordFolder(wxCommandEvent&);
    void onBrowseOutput(wxCommandEvent&);
    void onBuild(wxCommandEvent&);
    void onPlay(wxCommandEvent&);
    void onOpenOutput(wxCommandEvent&);
    void onTimer(wxTimerEvent&);
    void onNameChanged(wxCommandEvent&);
    void onTitleChanged(wxCommandEvent&);
    void onTargetChanged(wxCommandEvent&);
    void onRecent(wxCommandEvent&);
    void onAbout(wxCommandEvent&);
    void onClose(wxCloseEvent&);
    void buildFinished(const BuildResult& r);

    void startWorker(const wxString& status, std::function<BuildResult(const BuildCallbacks&)> job,
                     std::function<void(const BuildResult&)> done);
    void workerFinished(const BuildResult& r);
    BuildOptions toolOptions() const;
    std::string programName() const;
    std::string repoFile(const std::string& rel) const;
    bool startTool(Tool tool, const std::vector<std::string>& args, const std::map<std::string, std::string>& env,
                   bool redirect);
    void showDetails();
    void fitToScreen();
    void onTrace(wxCommandEvent&);
    void onFuzz(wxCommandEvent&);
    void onAsm(wxCommandEvent&);
    void launchTrace(const std::string& recorder);
    void launchFuzz(const std::string& recorder);
};

void ToolProcess::OnTerminate(int, int status)
{
    if (frame) frame->toolEnded(this, status);
    delete this;
}

bool DropTarget::OnDropFiles(wxCoord, wxCoord, const wxArrayString& files)
{
    // the ROM first, so records and an icon dropped with it go to that ROM
    for (const wxString& f : files)
    {
        wxString ext = wxFileName(f).GetExt().Lower();
        if (ext == "nes" || ext == "sfc" || ext == "smc") frame->openRom(U(f));
    }
    for (const wxString& f : files)
    {
        wxString ext = wxFileName(f).GetExt().Lower();
        if (ext == "trace") frame->addRecord(U(f));
        else if (ext == "ico") frame->setIcon(U(f));
    }
    return true;
}

BuilderFrame::BuilderFrame(const std::string& dir, const wxString& startRom)
    : wxFrame(nullptr, wxID_ANY, "nes2cpp Builder"), exeDir(dir), knownTraces(knownTracesDir(dir)), history(9), timer(this, ID_TIMER)
{
    pollTimer.SetOwner(this, ID_POLL);
#ifdef _WIN32
    target = Target::Windows;
#else
    target = Target::Native;
#endif
    hostTarget = target;
    std::string cfgDir = dataDirectory();
    if (cfgDir.empty()) cfgDir = userCacheDir();
    makeDirs(cfgDir);
    config.reset(new wxFileConfig("nes2cpp Builder", "", W(joinPath(cfgDir, "builder.ini")), "",
                                  wxCONFIG_USE_LOCAL_FILE));
#ifdef __WXMSW__
    SetIcon(wxICON(aaaa));    // builder.rc
#endif
    makeControls();
    makeMenus();
    fitToScreen();
    Centre();
    SetDropTarget(new DropTarget(this));
    history.Load(*config);
    wxString lastTarget;
#ifndef _WIN32
    if (config->Read("/target", &lastTarget) && lastTarget == "windows")
    {
        target = Target::Windows;
        targetBox->SetSelection(0);
    }
#endif
    detectToolchain();
    hostToolchainOk = findToolchain(hostTarget, exeDir, hostToolchain, hostToolchainError);
    if (!findPython(python, pythonVersion)) python.clear();
    fuzzMinutes->SetValue(config->ReadLong("/fuzz/minutes", 10));
    fuzzJobs->SetValue(config->ReadLong("/fuzz/jobs", fuzzJobs->GetValue()));
    fuzzVerify->SetValue(config->ReadBool("/fuzz/verify", false));
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { drainTool(false); }, ID_POLL);
    Bind(wxEVT_CLOSE_WINDOW, &BuilderFrame::onClose, this);
    timer.Start(2000);
    updateState();
    if (!startRom.empty()) openRom(U(startRom));
    else setStatus(toolchainOk ? "Open a .nes or .sfc file to start (File > Open ROM, or drop it on this window)."
                               : W(toolchainError),
                   toolchainOk ? wxNullColour : *wxRED);
}

BuilderFrame::~BuilderFrame()
{
    if (toolProcess)
    {
        toolProcess->frame = nullptr;    // it deletes itself when it ends
        toolProcess->Detach();
    }
    cancel = true;
    if (worker.joinable()) worker.join();
}

void BuilderFrame::makeControls()
{
    scroller = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    scroller->SetScrollRate(0, FromDIP(12));
    wxWindow* panel = scroller;
    wxBoxSizer* top = new wxBoxSizer(wxVERTICAL);
    const int gap = FromDIP(6);

    // --- the game
    wxStaticBoxSizer* gameBox = new wxStaticBoxSizer(wxVERTICAL, panel, "Game");
    wxFlexGridSizer* grid = new wxFlexGridSizer(3, gap, gap);
    grid->AddGrowableCol(1);
    grid->Add(new wxStaticText(gameBox->GetStaticBox(), wxID_ANY, "ROM:"), 0, wxALIGN_CENTER_VERTICAL);
    romText = new wxTextCtrl(gameBox->GetStaticBox(), wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
    grid->Add(romText, 1, wxEXPAND);
    grid->Add(new wxButton(gameBox->GetStaticBox(), ID_BROWSE_ROM, "Open..."));
    grid->AddSpacer(0);
    romInfo = new wxStaticText(gameBox->GetStaticBox(), wxID_ANY, "No ROM yet: open a .nes or .sfc file or drop one here.");
    romInfo->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    grid->Add(romInfo, 1, wxEXPAND);
    grid->AddSpacer(0);

    grid->Add(new wxStaticText(gameBox->GetStaticBox(), wxID_ANY, "Program name:"), 0, wxALIGN_CENTER_VERTICAL);
    nameText = new wxTextCtrl(gameBox->GetStaticBox(), wxID_ANY);
    nameText->SetToolTip("The program's file name comes from this (and the game uses it to find its records).");
    grid->Add(nameText, 1, wxEXPAND);
    grid->AddSpacer(0);
    grid->Add(new wxStaticText(gameBox->GetStaticBox(), wxID_ANY, "Window title:"), 0, wxALIGN_CENTER_VERTICAL);
    titleText = new wxTextCtrl(gameBox->GetStaticBox(), wxID_ANY);
    titleText->SetToolTip("Shown in the game's title bar and in Help > About.");
    grid->Add(titleText, 1, wxEXPAND);
    grid->AddSpacer(0);

    grid->Add(new wxStaticText(gameBox->GetStaticBox(), wxID_ANY, "Icon:"), 0, wxALIGN_CENTER_VERTICAL);
    wxBoxSizer* iconRow = new wxBoxSizer(wxHORIZONTAL);
    iconPreview = new wxStaticBitmap(gameBox->GetStaticBox(), wxID_ANY, wxNullBitmap, wxDefaultPosition,
                                     FromDIP(wxSize(32, 32)));
    iconText = new wxTextCtrl(gameBox->GetStaticBox(), wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
    iconText->SetHint("none (Windows .ico file)");
    iconRow->Add(iconText, 1, wxALIGN_CENTER_VERTICAL);
    iconRow->Add(iconPreview, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, gap);
    grid->Add(iconRow, 1, wxEXPAND);
    wxBoxSizer* iconButtons = new wxBoxSizer(wxHORIZONTAL);
    iconButtons->Add(new wxButton(gameBox->GetStaticBox(), ID_BROWSE_ICON, "Choose..."));
    iconButtons->Add(new wxButton(gameBox->GetStaticBox(), ID_CLEAR_ICON, "Clear"), 0, wxLEFT, gap);
    grid->Add(iconButtons);
    gameBox->Add(grid, 1, wxEXPAND | wxALL, gap);
    top->Add(gameBox, 0, wxEXPAND | wxALL, gap);

    // --- code records
    wxStaticBoxSizer* recBox = new wxStaticBoxSizer(wxVERTICAL, panel, "Code records (.trace files)");
    wxStaticText* recHelp = new wxStaticText(
        recBox->GetStaticBox(), wxID_ANY,
        "Code the game ran while being played. Play the built game: what it had to interpret\n"
        "is recorded, and the next build translates it too, so the game gets faster each time.\n"
        "Got a .trace file from someone else? Add it here (or drop it on the window).");
    recHelp->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    recBox->Add(recHelp, 0, wxALL, gap);
    wxBoxSizer* recRow = new wxBoxSizer(wxHORIZONTAL);
    recordList = new wxListView(recBox->GetStaticBox(), wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 110)),
                                wxLC_REPORT | wxLC_SINGLE_SEL);
    recordList->AppendColumn("Record", wxLIST_FORMAT_LEFT, FromDIP(330));
    recordList->AppendColumn("Instructions", wxLIST_FORMAT_RIGHT, FromDIP(90));
    recordList->AppendColumn("From", wxLIST_FORMAT_LEFT, FromDIP(230));
    recRow->Add(recordList, 1, wxEXPAND);
    wxBoxSizer* recButtons = new wxBoxSizer(wxVERTICAL);
    addRecordButton = new wxButton(recBox->GetStaticBox(), ID_ADD_RECORD, "Add trace file...");
    addRecordButton->SetToolTip("Add a .trace file, e.g. one a friend made by playing the game.");
    recButtons->Add(addRecordButton, 0, wxEXPAND);
    removeRecordButton = new wxButton(recBox->GetStaticBox(), ID_REMOVE_RECORD, "Remove");
    recButtons->Add(removeRecordButton, 0, wxEXPAND | wxTOP, gap);
    recButtons->Add(new wxButton(recBox->GetStaticBox(), ID_OPEN_RECORD_FOLDER, "Show folder"), 0,
                    wxEXPAND | wxTOP, gap);
    recRow->Add(recButtons, 0, wxLEFT, gap);
    recBox->Add(recRow, 1, wxEXPAND | wxLEFT | wxRIGHT, gap);
    recordsNote = new wxStaticText(recBox->GetStaticBox(), wxID_ANY, "");
    recBox->Add(recordsNote, 0, wxEXPAND | wxALL, gap);
    top->Add(recBox, 1, wxEXPAND | wxLEFT | wxRIGHT, gap);

    // --- output
    wxStaticBoxSizer* outBox = new wxStaticBoxSizer(wxVERTICAL, panel, "Output");
    wxBoxSizer* outRow = new wxBoxSizer(wxHORIZONTAL);
    outRow->Add(new wxStaticText(outBox->GetStaticBox(), wxID_ANY, "Folder:"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                gap);
    outputText = new wxTextCtrl(outBox->GetStaticBox(), wxID_ANY);
    outputText->SetHint("the ROM's folder");
    outRow->Add(outputText, 1, wxALIGN_CENTER_VERTICAL);
    outRow->Add(new wxButton(outBox->GetStaticBox(), ID_BROWSE_OUTPUT, "Choose..."), 0, wxLEFT, gap);
    outBox->Add(outRow, 0, wxEXPAND | wxALL, gap);
    wxBoxSizer* optRow = new wxBoxSizer(wxHORIZONTAL);
    wxString types[] = {"Quick (reuses earlier work)", "Optimized (slower to build)"};
    buildType = new wxRadioBox(outBox->GetStaticBox(), wxID_ANY, "Build", wxDefaultPosition, wxDefaultSize, 2, types,
                               1);
    optRow->Add(buildType, 0, wxRIGHT, gap);
#ifndef _WIN32
    wxString targets[] = {"Windows (.exe)", "This computer"};
    targetBox = new wxRadioBox(outBox->GetStaticBox(), ID_TARGET, "Program for", wxDefaultPosition, wxDefaultSize, 2,
                               targets, 1);
    targetBox->SetSelection(1);
    optRow->Add(targetBox, 0, wxRIGHT, gap);
#endif
    outBox->Add(optRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
    standaloneBox = new wxCheckBox(outBox->GetStaticBox(), wxID_ANY,
                                   "Fully converted: no ROM and no interpreter in the program");
    standaloneBox->SetToolTip(
        "For a game that is completely translated. The program carries the game's graphics and data "
        "tables, not the ROM, and has no 6502 interpreter. If the game reaches an instruction that "
        "wasn't translated, it exits with a warning (the address is recorded, so building again "
        "translates it). Leave this off while you are still playing the game to record its code.");
    outBox->Add(standaloneBox, 0, wxLEFT | wxRIGHT | wxBOTTOM, gap);
    wxStaticText* standaloneNote = new wxStaticText(
        outBox->GetStaticBox(), wxID_ANY,
        "If a fully converted game reaches an instruction it doesn't know, it exits with a warning.");
    standaloneNote->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    outBox->Add(standaloneNote, 0, wxLEFT | wxRIGHT | wxBOTTOM, gap);
    recordSessionsBox = new wxCheckBox(outBox->GetStaticBox(), wxID_ANY,
                                       "Record every session (for fuzzing)");
    recordSessionsBox->SetToolTip(
        "The game saves each play session as a movie (in its <name>-sessions folder) that can be "
        "replayed with --movie. They are only useful as starting points for the fuzzer "
        "(tools/fuzz.py); leave this off otherwise. Without it, the game records only when run "
        "with --record FILE.");
    outBox->Add(recordSessionsBox, 0, wxLEFT | wxRIGHT | wxBOTTOM, gap);
    top->Add(outBox, 0, wxEXPAND | wxALL, gap);

    // --- tools (make trace / make fuzz / make asm)
    wxStaticBoxSizer* toolBox = new wxStaticBoxSizer(wxVERTICAL, panel, "Tools");
    wxWindow* tb = toolBox->GetStaticBox();
    wxFlexGridSizer* tools = new wxFlexGridSizer(2, gap, gap);
    tools->AddGrowableCol(1);
    traceButton = new wxButton(tb, ID_TRACE, "Record code...");
    traceButton->SetToolTip(
        "Play the game in the code recorder (make trace): every instruction it runs is recorded to "
        "game.trace next to the ROM, which the next build translates. Quit with Alt+X or by closing "
        "its window. Save states (F5-F8) work, so you can go back and take another path.");
    tools->Add(traceButton, 0, wxEXPAND);
    wxStaticText* traceHelp = new wxStaticText(tb, wxID_ANY, "Play everything once in the recorder: saved next to the ROM.");
    traceHelp->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    tools->Add(traceHelp, 0, wxALIGN_CENTER_VERTICAL);

    fuzzButton = new wxButton(tb, ID_FUZZ, "Fuzz");
    fuzzButton->SetToolTip(
        "Play the game with generated controller input, many runs at once (make fuzz), to reach code "
        "the records haven't, aiming at what the last build couldn't translate. It goes on from your "
        "recorded sessions (tick \"Record every session\" and play the built game first). What it "
        "reaches is used by the next build.");
    tools->Add(fuzzButton, 0, wxEXPAND);
    wxBoxSizer* fuzzRow = new wxBoxSizer(wxHORIZONTAL);
    fuzzRow->Add(new wxStaticText(tb, wxID_ANY, "Minutes:"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
    fuzzMinutes = new wxSpinCtrl(tb, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(120, -1)), wxSP_ARROW_KEYS, 1,
                                 1440, 10);
    fuzzRow->Add(fuzzMinutes, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 2 * gap);
    fuzzRow->Add(new wxStaticText(tb, wxID_ANY, "Jobs:"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
    int cpus = std::max(1, (int)std::thread::hardware_concurrency());
    fuzzJobs = new wxSpinCtrl(tb, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(110, -1)), wxSP_ARROW_KEYS, 1, 256,
                              cpus);
    fuzzJobs->SetToolTip("Runs at the same time (default: one per CPU).");
    fuzzRow->Add(fuzzJobs, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 2 * gap);
    fuzzVerify = new wxCheckBox(tb, wxID_ANY, "Verify");
    fuzzVerify->SetToolTip("Replay every run that found something from power-on before keeping it (slower).");
    fuzzRow->Add(fuzzVerify, 0, wxALIGN_CENTER_VERTICAL);
    tools->Add(fuzzRow, 0, wxEXPAND);

    asmButton = new wxButton(tb, ID_ASM, "Export assembly...");
    asmButton->SetToolTip(
        "Write ca65 source for the ROM (make asm), laid out by what the code records show the game "
        "used each byte for, with a .cfg (and .chr) to rebuild it with ld65. A game.tbl next to the "
        "ROM is used for text.");
    tools->Add(asmButton, 0, wxEXPAND);
    wxStaticText* asmHelp = new wxStaticText(tb, wxID_ANY, "ca65 source from the ROM and the records above.");
    asmHelp->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    tools->Add(asmHelp, 0, wxALIGN_CENTER_VERTICAL);
    toolBox->Add(tools, 0, wxEXPAND | wxALL, gap);
    toolsNote = new wxStaticText(tb, wxID_ANY, "");
    toolsNote->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    toolBox->Add(toolsNote, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
    top->Add(toolBox, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);

    // --- actions
    wxBoxSizer* actions = new wxBoxSizer(wxHORIZONTAL);
    buildButton = new wxButton(panel, ID_BUILD, "Build");
    buildButton->SetDefault();
    actions->Add(buildButton, 0, wxRIGHT, gap);
    playButton = new wxButton(panel, ID_PLAY, "Play");
    actions->Add(playButton, 0, wxRIGHT, gap);
    openOutputButton = new wxButton(panel, ID_OPEN_OUTPUT, "Show folder");
    actions->Add(openOutputButton, 0, wxRIGHT, gap);
    gauge = new wxGauge(panel, wxID_ANY, 100, wxDefaultPosition, FromDIP(wxSize(160, -1)));
    actions->Add(gauge, 1, wxALIGN_CENTER_VERTICAL);
    top->Add(actions, 0, wxEXPAND | wxLEFT | wxRIGHT, gap);
    statusText = new wxStaticText(panel, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_NO_AUTORESIZE);
    top->Add(statusText, 0, wxEXPAND | wxALL, gap);

    details = new wxCollapsiblePane(panel, wxID_ANY, "Details");
    wxWindow* pane = details->GetPane();
    wxBoxSizer* paneSizer = new wxBoxSizer(wxVERTICAL);
    logText = new wxTextCtrl(pane, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(-1, 170)),
                             wxTE_MULTILINE | wxTE_READONLY | wxTE_DONTWRAP | wxTE_RICH2);
    logText->SetFont(wxFont(wxFontInfo(9).Family(wxFONTFAMILY_TELETYPE)));
    paneSizer->Add(logText, 1, wxEXPAND);
    pane->SetSizer(paneSizer);
    top->Add(details, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
    details->Bind(wxEVT_COLLAPSIBLEPANE_CHANGED, [this](wxCollapsiblePaneEvent&) { fitToScreen(); });

    scroller->SetSizer(top);
    wxBoxSizer* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(scroller, 1, wxEXPAND);
    SetSizer(frameSizer);
    CreateStatusBar();

    Bind(wxEVT_BUTTON, &BuilderFrame::onBrowseRom, this, ID_BROWSE_ROM);
    Bind(wxEVT_BUTTON, &BuilderFrame::onBrowseIcon, this, ID_BROWSE_ICON);
    Bind(wxEVT_BUTTON, &BuilderFrame::onClearIcon, this, ID_CLEAR_ICON);
    Bind(wxEVT_BUTTON, &BuilderFrame::onAddRecord, this, ID_ADD_RECORD);
    Bind(wxEVT_MENU, &BuilderFrame::onAddRecord, this, ID_ADD_RECORD);
    Bind(wxEVT_BUTTON, &BuilderFrame::onRemoveRecord, this, ID_REMOVE_RECORD);
    Bind(wxEVT_BUTTON, &BuilderFrame::onOpenRecordFolder, this, ID_OPEN_RECORD_FOLDER);
    Bind(wxEVT_BUTTON, &BuilderFrame::onBrowseOutput, this, ID_BROWSE_OUTPUT);
    Bind(wxEVT_BUTTON, &BuilderFrame::onBuild, this, ID_BUILD);
    Bind(wxEVT_BUTTON, &BuilderFrame::onPlay, this, ID_PLAY);
    Bind(wxEVT_BUTTON, &BuilderFrame::onOpenOutput, this, ID_OPEN_OUTPUT);
    Bind(wxEVT_BUTTON, &BuilderFrame::onTrace, this, ID_TRACE);
    Bind(wxEVT_BUTTON, &BuilderFrame::onFuzz, this, ID_FUZZ);
    Bind(wxEVT_BUTTON, &BuilderFrame::onAsm, this, ID_ASM);
    Bind(wxEVT_TIMER, &BuilderFrame::onTimer, this, ID_TIMER);
    Bind(wxEVT_RADIOBOX, &BuilderFrame::onTargetChanged, this, ID_TARGET);
    nameText->Bind(wxEVT_TEXT, &BuilderFrame::onNameChanged, this);
    titleText->Bind(wxEVT_TEXT, &BuilderFrame::onTitleChanged, this);
    outputText->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
        if (!updatingFields) updateState();
    });
    recordList->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent&) { updateState(); });
    recordList->Bind(wxEVT_LIST_ITEM_DESELECTED, [this](wxListEvent&) { updateState(); });
}

void BuilderFrame::makeMenus()
{
    wxMenuBar* bar = new wxMenuBar;
    wxMenu* file = new wxMenu;
    file->Append(ID_BROWSE_ROM, "&Open ROM...\tCtrl+O");
    file->Append(ID_ADD_RECORD, "Add &Trace File...\tCtrl+T");
    wxMenu* recent = new wxMenu;
    history.UseMenu(recent);
    history.AddFilesToMenu(recent);
    file->AppendSubMenu(recent, "Open &Recent");
    file->AppendSeparator();
    file->Append(wxID_EXIT, "E&xit");
    bar->Append(file, "&File");
    wxMenu* build = new wxMenu;
    build->Append(ID_BUILD, "&Build\tF7");
    build->Append(ID_PLAY, "&Play\tF5");
    build->Append(ID_OPEN_OUTPUT, "Show &Output Folder");
    bar->Append(build, "&Build");
    wxMenu* toolsMenu = new wxMenu;
    toolsMenu->Append(ID_TRACE, "&Record Code...\tCtrl+R");
    toolsMenu->Append(ID_FUZZ, "&Fuzz\tCtrl+U");
    toolsMenu->Append(ID_ASM, "Export &Assembly...\tCtrl+E");
    bar->Append(toolsMenu, "&Tools");
    wxMenu* help = new wxMenu;
    help->Append(wxID_ABOUT, "&About");
    bar->Append(help, "&Help");
    SetMenuBar(bar);
    Bind(wxEVT_MENU, &BuilderFrame::onBrowseRom, this, ID_BROWSE_ROM);
    Bind(wxEVT_MENU, &BuilderFrame::onBuild, this, ID_BUILD);
    Bind(wxEVT_MENU, &BuilderFrame::onPlay, this, ID_PLAY);
    Bind(wxEVT_MENU, &BuilderFrame::onOpenOutput, this, ID_OPEN_OUTPUT);
    Bind(wxEVT_MENU, &BuilderFrame::onTrace, this, ID_TRACE);
    Bind(wxEVT_MENU, &BuilderFrame::onFuzz, this, ID_FUZZ);
    Bind(wxEVT_MENU, &BuilderFrame::onAsm, this, ID_ASM);
    Bind(wxEVT_MENU, [this](wxCommandEvent&) { Close(); }, wxID_EXIT);
    Bind(wxEVT_MENU, &BuilderFrame::onAbout, this, wxID_ABOUT);
    Bind(wxEVT_MENU, &BuilderFrame::onRecent, this, wxID_FILE1, wxID_FILE9);
}

void BuilderFrame::detectToolchain()
{
    toolchainOk = findToolchain(target, exeDir, toolchain, toolchainError);
    SetStatusText(toolchainOk ? W("Compiler: " + toolchain.description) : W("No compiler: " + toolchainError));
}

std::string BuilderFrame::outputDir() const
{
    std::string dir = U(outputText->GetValue());
    return dir.empty() ? dirName(rom) : dir;
}

std::string BuilderFrame::outputPath() const
{
    std::string name = U(nameText->GetValue());
    if (name.empty()) name = stem(rom);
    std::string file = programFileName(name);
    if (target == Target::Windows) file += ".exe";
    return joinPath(outputDir(), file);
}

void BuilderFrame::setStatus(const wxString& text, const wxColour& colour)
{
    statusText->SetLabel(text);
    statusText->SetForegroundColour(colour.IsOk() ? colour : wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
    statusText->Refresh();
}

void BuilderFrame::appendLog(const wxString& text) { logText->AppendText(text); }

// ------------------------------------------------------------------ the ROM and its settings
void BuilderFrame::openRom(const std::string& path)
{
    if (building || runningTool != Tool::None) return;
    RomInfo ri = readRomInfo(path);
    if (!ri.ok)
    {
        wxMessageBox(W(path + ":\n" + ri.error), "Can't open the ROM", wxOK | wxICON_ERROR, this);
        return;
    }
    if (!rom.empty()) saveRomSettings();
    rom = path;
    info = ri;
    romKey = romHash(path);
    romSha = romSha256(path);
    romText->SetValue(W(path));
    std::string desc = format("%s (mapper %d), %d KB PRG, %d KB CHR%s", ri.mapperName.c_str(), ri.mapper, ri.prgKB,
                              ri.chrKB, ri.battery ? ", battery save" : "");
    if (!ri.supported) desc = format("Mapper %d: not supported yet", ri.mapper);
    if (ri.snes)
    {
        desc = format("SNES, %s%s, %d KB%s%s", ri.snesMapping.c_str(), ri.fast ? " FastROM" : "", ri.romKB,
                      ri.battery ? ", battery save" : "", ri.snesChip.empty() ? "" : (", " + ri.snesChip).c_str());
        if (!ri.supported) desc = format("SNES with %s: not supported yet", ri.snesChip.c_str());
    }
    romInfo->SetLabel(W(desc));
    romInfo->SetForegroundColour(ri.supported ? wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT) : *wxRED);
    history.AddFileToHistory(W(path));
    history.Save(*config);
    config->Write("/lastRomDir", W(dirName(path)));     // where Open ROM starts next time
    loadRomSettings();
    logText->Clear();
    gauge->SetValue(0);
    setStatus(toolchainOk ? "Ready to build." : W(toolchainError), toolchainOk ? wxNullColour : *wxRED);
    SetTitle(W(U(titleText->GetValue()) + " - nes2cpp Builder"));
    updateState();
}

void BuilderFrame::loadRomSettings()
{
    updatingFields = true;
    wxString group = "/roms/" + W(romKey);
    std::string defaultName = cleanTitle(stem(rom));
    wxString name = config->Read(group + "/name", W(defaultName));
    wxString title = config->Read(group + "/title", name);
    titleFollowsName = title == name;
    nameText->SetValue(name);
    titleText->SetValue(title);
    // a ROM opened for the first time starts with the output folder last used
    outputText->SetValue(config->HasEntry(group + "/output") ? config->Read(group + "/output", "")
                                                             : config->Read("/lastOutputDir", ""));
    buildType->SetSelection(config->ReadBool(group + "/optimized", false) ? 1 : 0);
    standaloneBox->SetValue(config->ReadBool(group + "/standalone", false));
    recordSessionsBox->SetValue(config->ReadBool(group + "/recordSessions", false));
    extraRecords.clear();
    hiddenRecords.clear();
    wxString extra = config->Read(group + "/records", ""), hidden = config->Read(group + "/hidden", "");
    for (const wxString& r : wxSplit(extra, '\n'))
        if (!r.empty()) extraRecords.push_back(U(r));
    for (const wxString& r : wxSplit(hidden, '\n'))
        if (!r.empty()) hiddenRecords.insert(U(r));
    builtWith = config->ReadLong(group + "/builtWith", -1);
    updatingFields = false;
    setIcon(U(config->Read(group + "/icon", "")));
    refreshRecords();
}

void BuilderFrame::saveRomSettings()
{
    if (romKey.empty()) return;
    wxString group = "/roms/" + W(romKey);
    config->Write(group + "/rom", W(rom));
    config->Write(group + "/name", nameText->GetValue());
    config->Write(group + "/title", titleText->GetValue());
    config->Write(group + "/icon", iconText->GetValue());
    config->Write(group + "/output", outputText->GetValue());
    config->Write("/lastOutputDir", outputText->GetValue());
    config->Write(group + "/optimized", buildType->GetSelection() == 1);
    config->Write(group + "/standalone", standaloneBox->GetValue());
    config->Write(group + "/recordSessions", recordSessionsBox->GetValue());
    wxString extra, hidden;
    for (auto& r : extraRecords) extra += W(r) + "\n";
    for (auto& r : hiddenRecords) hidden += W(r) + "\n";
    config->Write(group + "/records", extra);
    config->Write(group + "/hidden", hidden);
    config->Write(group + "/builtWith", builtWith);
#ifndef _WIN32
    config->Write("/target", target == Target::Windows ? "windows" : "native");
#endif
    config->Flush();
}

void BuilderFrame::setIcon(const std::string& path)
{
    if (!path.empty())
    {
        wxImage img;
        if (!fileExists(path) || !img.LoadFile(W(path), wxBITMAP_TYPE_ICO))
        {
            wxMessageBox(W(path + "\nisn't a Windows icon (.ico) file I can read."), "Icon", wxOK | wxICON_ERROR,
                         this);
            return;
        }
        wxSize s = FromDIP(wxSize(32, 32));
        iconPreview->SetBitmap(wxBitmap(img.Scale(s.x, s.y, wxIMAGE_QUALITY_HIGH)));
    }
    else
        iconPreview->SetBitmap(wxNullBitmap);
    iconText->SetValue(W(path));
    if (!updatingFields && !rom.empty()) saveRomSettings();
}

// ------------------------------------------------------------------ records
void BuilderFrame::refreshRecords()
{
    std::vector<std::pair<std::string, std::string>> rows;   // path, where from
    if (!rom.empty())
    {
        for (const FoundTrace& t : findTraces(rom, programName(), knownTraces, romSha))
            if (!hiddenRecords.count(t.path)) rows.push_back({t.path, t.from});
        for (auto& e : extraRecords)
            if (std::find_if(rows.begin(), rows.end(), [&](auto& r) { return r.first == e; }) == rows.end())
                rows.push_back({e, fileExists(e) ? "added" : "added (missing)"});
    }
    std::vector<std::string> paths;
    for (auto& r : rows) paths.push_back(r.first);
    bool changed = paths != records;
    records = paths;
    if (changed || recordList->GetItemCount() != (int)rows.size())
    {
        recordList->DeleteAllItems();
        for (size_t k = 0; k < rows.size(); k++)
        {
            long item = recordList->InsertItem((long)k, W(rows[k].first));
            recordList->SetItem(item, 1, "");
            recordList->SetItem(item, 2, W(rows[k].second));
        }
    }
    updateRecordStats(changed);
}

void BuilderFrame::updateRecordStats(bool force)
{
    std::map<std::string, std::pair<uintmax_t, int64_t>> now;
    for (auto& r : records) now[r] = {sizeOf(r), mtimeOf(r)};
    if (!force && now == stats.stamp) return;
    stats.stamp = now;
    stats.total = distinctInstructions(records, stats.perFile);
    for (long k = 0; k < recordList->GetItemCount() && k < (long)records.size(); k++)
    {
        auto it = stats.perFile.find(records[k]);
        recordList->SetItem(k, 1, it == stats.perFile.end() ? "-" : wxString::Format("%ld", it->second));
    }
    updateState();
}

void BuilderFrame::addRecord(const std::string& path)
{
    if (rom.empty() || building) return;
    hiddenRecords.erase(path);
    if (std::find(extraRecords.begin(), extraRecords.end(), path) == extraRecords.end() &&
        std::find(records.begin(), records.end(), path) == records.end())
        extraRecords.push_back(path);
    saveRomSettings();
    refreshRecords();
}

// ------------------------------------------------------------------ state
void BuilderFrame::updateState()
{
    bool haveRom = !rom.empty() && info.supported;
    buildButton->Enable(building || (haveRom && toolchainOk));
    buildButton->SetLabel(building ? "Cancel" : (builtWith >= 0 && stats.total > builtWith ? "Build again" : "Build"));
    std::string out = rom.empty() ? std::string() : outputPath();
    bool built = !out.empty() && fileExists(out);
#ifdef _WIN32
    bool runnable = true;
#else
    bool runnable = target == Target::Native;
#endif
    playButton->Enable(!building && built && runnable);
    openOutputButton->Enable(!rom.empty());
    addRecordButton->Enable(!building && !rom.empty());
    if (wxMenuBar* bar = GetMenuBar()) bar->Enable(ID_ADD_RECORD, !building && !rom.empty());
    removeRecordButton->Enable(!building && recordList->GetFirstSelected() >= 0);
    if (rom.empty())
        recordsNote->SetLabel("");
    else if (records.empty())
        recordsNote->SetLabel("No records yet. Build and play the game: it records what it couldn't translate.");
    else if (builtWith >= 0 && stats.total > builtWith)
    {
        recordsNote->SetLabel(wxString::Format(
            "%ld new instruction(s) recorded since the last build: build again to translate them.",
            stats.total - builtWith));
        recordsNote->SetForegroundColour(wxColour(0, 110, 0));
    }
    else
    {
        recordsNote->SetLabel(wxString::Format("%ld instruction(s) in the records.", stats.total));
        recordsNote->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
    }
    nameText->Enable(!building && !rom.empty());
    titleText->Enable(!building && !rom.empty());
    outputText->Enable(!building && !rom.empty());
    buildType->Enable(!building);
    standaloneBox->Enable(!building && !rom.empty());
    recordSessionsBox->Enable(!building && !rom.empty());
    if (targetBox) targetBox->Enable(!building);

    // tools
    bool idle = !building && runningTool == Tool::None && haveRom;
    // (SNES games: the recorder is the game itself with --interpret, and the
    // fuzzer runs it the same way; the assembly export is for NES games)
    bool snes = haveRom && info.snes;
    // (a standalone SNES build keeps the ROM data the game read: graphics,
    // sound, tables and code it copies into RAM)
    wxString saLabel = snes ? "Fully converted: no ROM (only the data the game read) and no interpreter"
                            : "Fully converted: no ROM and no interpreter in the program";
    if (standaloneBox->GetLabel() != saLabel)
    {
        standaloneBox->SetLabel(saLabel);
        standaloneBox->SetToolTip(snes
            ? "For a game that is completely translated. The program has no 65C816 interpreter for the "
              "game's code, and of the ROM only the data the game read while you played normal builds "
              "(graphics, sound, tables). If the game reaches code that wasn't translated or data the "
              "build doesn't have, it stops with a warning and saves where it was a second before; what "
              "it reached is recorded, so building again adds it and the next start goes on from there. "
              "Leave this off while you are still playing the game to record its code and data."
            : "For a game that is completely translated. The program carries the game's graphics and data "
              "tables, not the ROM, and has no 6502 interpreter. If the game reaches an instruction that "
              "wasn't translated, it exits with a warning (the address is recorded, so building again "
              "translates it). Leave this off while you are still playing the game to record its code.");
        Layout();
    }
    bool recorderOk = hostToolchainOk && fileExists(repoFile(snes ? "snes/runtime/SnesEngine.cpp" : "tools/tracer/Recorder.cpp"));
    bool fuzzOk = recorderOk && !python.empty() && fileExists(repoFile("tools/fuzz.py"));
    bool asmOk = !snes && !python.empty() && fileExists(repoFile("tools/trace2asm.py"));
    traceButton->Enable(idle && recorderOk);
    traceButton->SetLabel(runningTool == Tool::Trace ? "Recording..." : "Record code...");
    if (runningTool == Tool::Fuzz)
    {
        fuzzButton->Enable(true);
        fuzzButton->SetLabel(fuzzStopping ? "Stop now" : "Stop fuzzing");
    }
    else
    {
        fuzzButton->Enable(idle && fuzzOk);
        fuzzButton->SetLabel("Fuzz");
    }
    asmButton->Enable(idle && asmOk);
    fuzzMinutes->Enable(runningTool != Tool::Fuzz);
    fuzzJobs->Enable(runningTool != Tool::Fuzz);
    fuzzVerify->Enable(runningTool != Tool::Fuzz);
    if (wxMenuBar* bar = GetMenuBar())
    {
        bar->Enable(ID_TRACE, traceButton->IsEnabled());
        bar->Enable(ID_FUZZ, fuzzButton->IsEnabled());
        bar->SetLabel(ID_FUZZ, runningTool == Tool::Fuzz ? "Stop &Fuzzing\tCtrl+U" : "&Fuzz\tCtrl+U");
        bar->Enable(ID_ASM, asmButton->IsEnabled());
    }
    wxString note;
    if (snes && hostToolchainOk)
        note = "SNES games: Record code plays the game with every instruction interpreted, and so do the "
               "fuzzer's runs. Exporting assembly is for NES games.";
    else if (!hostToolchainOk)
        note = "Recording and fuzzing need a compiler for this computer: " + W(hostToolchainError);
    else if (!fileExists(repoFile("tools/tracer/Recorder.cpp")))
        note = "The code recorder's sources (tools/tracer) aren't next to this program.";
    if (python.empty())
        note += wxString(note.empty() ? "" : "\n") +
                "Fuzzing and exporting assembly need Python 3, which wasn't found (python.org; on Windows, "
                "tick \"Add python.exe to PATH\").";
    else if (note.empty())
        note = W(pythonVersion) + " runs the fuzzer and the assembly export.";
    if (toolsNote->GetLabel() != note) toolsNote->SetLabel(note);
}

// ------------------------------------------------------------------ events
void BuilderFrame::onBrowseRom(wxCommandEvent&)
{
    wxString dir = rom.empty() ? config->Read("/lastRomDir", "") : W(dirName(rom));
    wxFileDialog dlg(this, "Open a ROM", dir, "",
                     "NES and SNES ROMs (*.nes;*.sfc;*.smc)|*.nes;*.NES;*.sfc;*.SFC;*.smc;*.SMC|"
                     "NES ROMs (*.nes)|*.nes;*.NES|SNES ROMs (*.sfc;*.smc)|*.sfc;*.SFC;*.smc;*.SMC",
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() == wxID_OK) openRom(U(dlg.GetPath()));
}

void BuilderFrame::onBrowseIcon(wxCommandEvent&)
{
    if (rom.empty()) return;
    wxFileDialog dlg(this, "Choose an icon", "", "", "Windows icons (*.ico)|*.ico;*.ICO",
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() == wxID_OK) setIcon(U(dlg.GetPath()));
}

void BuilderFrame::onAddRecord(wxCommandEvent&)
{
    if (rom.empty()) return;
    wxFileDialog dlg(this, "Add trace files", W(dirName(rom)), "", "Trace files (*.trace)|*.trace|All files|*",
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST | wxFD_MULTIPLE);
    if (dlg.ShowModal() != wxID_OK) return;
    wxArrayString paths;
    dlg.GetPaths(paths);
    for (auto& p : paths) addRecord(U(p));
}

void BuilderFrame::onRemoveRecord(wxCommandEvent&)
{
    long sel = recordList->GetFirstSelected();
    if (sel < 0 || sel >= (long)records.size()) return;
    std::string path = records[sel];
    auto it = std::find(extraRecords.begin(), extraRecords.end(), path);
    if (it != extraRecords.end()) extraRecords.erase(it);
    else hiddenRecords.insert(path);      // found automatically: just don't use it
    saveRomSettings();
    refreshRecords();
}

void BuilderFrame::onOpenRecordFolder(wxCommandEvent&)
{
    long sel = recordList->GetFirstSelected();
    std::string dir = sel >= 0 && sel < (long)records.size() ? dirName(records[sel]) : dataDirectory();
    if (!dir.empty()) wxLaunchDefaultApplication(W(dir));
}

void BuilderFrame::onBrowseOutput(wxCommandEvent&)
{
    wxDirDialog dlg(this, "Where to put the program", W(outputDir()));
    if (dlg.ShowModal() == wxID_OK) outputText->SetValue(dlg.GetPath());
}

void BuilderFrame::onNameChanged(wxCommandEvent&)
{
    if (updatingFields) return;
    if (titleFollowsName)
    {
        updatingFields = true;
        titleText->SetValue(nameText->GetValue());
        updatingFields = false;
    }
    refreshRecords();     // the played record is named after the program
    updateState();
}

void BuilderFrame::onTitleChanged(wxCommandEvent&)
{
    if (updatingFields) return;
    titleFollowsName = titleText->GetValue() == nameText->GetValue();
    SetTitle(titleText->GetValue() + " - nes2cpp Builder");
}

void BuilderFrame::onTargetChanged(wxCommandEvent&)
{
    if (!targetBox) return;
    target = targetBox->GetSelection() == 0 ? Target::Windows : Target::Native;
    detectToolchain();
    if (!toolchainOk) setStatus(W(toolchainError), *wxRED);
    else if (!rom.empty()) setStatus("Ready to build.");
    saveRomSettings();
    updateState();
}

void BuilderFrame::onRecent(wxCommandEvent& e)
{
    wxString path = history.GetHistoryFile(e.GetId() - wxID_FILE1);
    if (!wxFileExists(path))
    {
        history.RemoveFileFromHistory(e.GetId() - wxID_FILE1);
        history.Save(*config);
        wxMessageBox(path + "\nisn't there any more.", "Open Recent", wxOK | wxICON_WARNING, this);
        return;
    }
    openRom(U(path));
}

void BuilderFrame::onTimer(wxTimerEvent&)
{
    if (!rom.empty() && !building) refreshRecords();   // new records appear while the game is played
    else updateState();
}

void BuilderFrame::onBuild(wxCommandEvent&)
{
    if (building)
    {
        cancel = true;
        setStatus("Cancelling...");
        return;
    }
    if (rom.empty() || !toolchainOk) return;
    saveRomSettings();
    BuildOptions o;
    o.rom = rom;
    o.name = U(nameText->GetValue());
    if (o.name.empty()) o.name = stem(rom);
    o.title = U(titleText->GetValue());
    o.icon = target == Target::Windows ? U(iconText->GetValue()) : std::string();
    o.traces = records;
    std::string ini = withoutExtension(rom) + ".ini";
    if (fileExists(ini)) o.ini = ini;
    o.target = target;
    o.lto = buildType->GetSelection() == 1;
    o.standalone = standaloneBox->GetValue();
    o.recordSessions = recordSessionsBox->GetValue();
    o.output = outputPath();
    long recorded = stats.total;

    logText->Clear();
    startWorker("Building...", [o, tc = toolchain](const BuildCallbacks& cb) { return buildGame(o, tc, cb); },
                [this, recorded](const BuildResult& r) {
                    if (r.ok) builtWith = recorded;
                    buildFinished(r);
                });
}

void BuilderFrame::buildFinished(const BuildResult& r)
{
    building = false;
    if (worker.joinable()) worker.join();
    if (r.ok)
    {
        gauge->SetValue(100);
        uintmax_t size = sizeOf(r.output);
        wxString what = W(baseName(r.output));
        wxString how = r.cached ? wxString::Format(" (%d file(s) compiled, %d reused)", r.compiled, r.cached)
                                : wxString();
        wxString standalone = r.convert.dataBytes >= 0
            ? wxString(" Fully converted: no ROM or interpreter inside; it exits with a warning at code that "
                       "wasn't translated.")
            : wxString();
        setStatus(wxString::Format("Built %s, %.1f MB%s. %ld of the game's instructions are translated.%s", what,
                                   size / 1048576.0, how, r.convert.instructions, standalone),
                  wxColour(0, 110, 0));
        saveRomSettings();
    }
    else
    {
        gauge->SetValue(0);
        bool cancelled = r.error == "cancelled";
        setStatus(cancelled ? "Cancelled." : W(r.error), cancelled ? wxNullColour : *wxRED);
        if (!cancelled && !details->IsExpanded())
        {
            details->Expand();
            fitToScreen();
        }
    }
    updateState();
}

// ------------------------------------------------------------------ the worker thread
void BuilderFrame::startWorker(const wxString& status, std::function<BuildResult(const BuildCallbacks&)> job,
                               std::function<void(const BuildResult&)> done)
{
    gauge->SetValue(0);
    setStatus(status);
    building = true;
    cancel = false;
    workerDone = done;
    updateState();
    if (worker.joinable()) worker.join();
    worker = std::thread([this, job]() {
        BuildCallbacks cb;
        cb.log = [this](const std::string& s) {
            wxString text = W(s);
            CallAfter([this, text]() { appendLog(text); });
        };
        cb.progress = [this](int done, int total, const std::string& what) {
            wxString label = W(what);
            CallAfter([this, done, total, label]() {
                gauge->SetValue(total ? done * 100 / total : 0);
                setStatus(label + "...");
            });
        };
        cb.cancelled = [this]() { return cancel.load(); };
        BuildResult r = job(cb);
        CallAfter([this, r]() { workerFinished(r); });
    });
}

void BuilderFrame::workerFinished(const BuildResult& r)
{
    building = false;
    if (worker.joinable()) worker.join();
    auto done = std::move(workerDone);
    workerDone = nullptr;
    if (done) done(r);
    updateState();
}

// ------------------------------------------------------------------ tools
std::string BuilderFrame::programName() const
{
    std::string name = U(nameText->GetValue());
    return programFileName(name.empty() ? stem(rom) : name);
}

std::string BuilderFrame::repoFile(const std::string& rel) const
{
    const std::string& repo = !hostToolchain.repo.empty() ? hostToolchain.repo : toolchain.repo;
    return repo.empty() ? std::string() : joinPath(repo, rel);
}

BuildOptions BuilderFrame::toolOptions() const
{
    BuildOptions o;
    o.rom = rom;
    o.name = U(nameText->GetValue());
    if (o.name.empty()) o.name = stem(rom);
    o.title = U(titleText->GetValue());
    o.target = hostTarget;
    return o;
}

void BuilderFrame::showDetails()
{
    if (details->IsExpanded()) return;
    details->Expand();
    fitToScreen();
}

// The size everything needs, but no bigger than the screen the window is on:
// what doesn't fit scrolls
void BuilderFrame::fitToScreen()
{
    scroller->Layout();
    wxSize want = scroller->GetSizer()->CalcMin();
    int display = wxDisplay::GetFromWindow(this);
    wxRect area = wxDisplay(display == wxNOT_FOUND ? 0u : (unsigned)display).GetClientArea();
    // menu bar, status bar and the window's frame (not part of the client area)
    wxSize extra = GetSize() - GetClientSize();
    if (extra.y < FromDIP(40)) extra.y = FromDIP(40) + (GetStatusBar() ? GetStatusBar()->GetSize().y : 0);
    wxSize size = want + extra;
    if (size.y > area.height)
    {
        size.y = area.height;
        size.x += wxSystemSettings::GetMetric(wxSYS_VSCROLL_X, this);
    }
    size.x = std::min(size.x, area.width);
    SetMinSize(wxSize(std::min(size.x, FromDIP(480)), std::min(size.y, FromDIP(320))));
    SetSize(size);
    scroller->FitInside();
    // keep it on the screen
    wxPoint pos = GetPosition();
    int x = std::max(area.x, std::min(pos.x, area.GetRight() - size.x + 1));
    int y = std::max(area.y, std::min(pos.y, area.GetBottom() - size.y + 1));
    if (x != pos.x || y != pos.y) Move(x, y);
}

bool BuilderFrame::startTool(Tool tool, const std::vector<std::string>& args,
                             const std::map<std::string, std::string>& env, bool redirect)
{
    wxExecuteEnv ee;
    wxGetEnvMap(&ee.env);
    for (auto& kv : env) ee.env[W(kv.first)] = W(kv.second);
    ee.cwd = W(dirName(rom));
    std::vector<wxString> wargs;
    for (auto& a : args) wargs.push_back(W(a));
    std::vector<const wchar_t*> argv;
    for (auto& a : wargs) argv.push_back(a.wc_str());
    argv.push_back(nullptr);
    ToolProcess* p = new ToolProcess(this);
    if (redirect) p->Redirect();
    int flags = wxEXEC_ASYNC | wxEXEC_MAKE_GROUP_LEADER | (redirect ? wxEXEC_HIDE_CONSOLE : 0);
    long pid = wxExecute(argv.data(), flags, p, &ee);
    if (pid <= 0)
    {
        delete p;
        setStatus("Couldn't start " + W(args[0]), *wxRED);
        return false;
    }
    toolProcess = p;
    toolPid = pid;
    runningTool = tool;
    toolOutput.clear();
    if (redirect) pollTimer.Start(250);
    updateState();
    return true;
}

// Moves what the tool printed into the log; "fuzz: ..." lines also go to the status line
void BuilderFrame::drainTool(bool all)
{
    if (!toolProcess || !toolProcess->IsRedirected()) return;
    char buf[4096];
    for (wxInputStream* in : {toolProcess->GetInputStream(), toolProcess->GetErrorStream()})
        while (in && in->CanRead())
        {
            in->Read(buf, sizeof(buf));
            size_t n = in->LastRead();
            if (n == 0) break;
            toolOutput.append(buf, n);
        }
    size_t end = all ? toolOutput.size() : toolOutput.rfind('\n');
    if (end == std::string::npos || end == 0) return;
    if (!all) end++;
    std::string text = toolOutput.substr(0, end);
    toolOutput.erase(0, end);
    if (!text.empty() && text.back() != '\n') text += '\n';
    appendLog(W(text));
    if (runningTool == Tool::Fuzz && !fuzzStopping)
    {
        size_t at = text.rfind("\nfuzz: ", text.size() - 1);
        size_t from = at == std::string::npos ? (text.compare(0, 6, "fuzz: ") == 0 ? 0 : std::string::npos) : at + 1;
        if (from != std::string::npos)
        {
            std::string line = text.substr(from, text.find('\n', from) - from);
            setStatus(W(line));
        }
    }
}

void BuilderFrame::toolEnded(ToolProcess* p, int status)
{
    if (p != toolProcess) return;
    drainTool(true);
    pollTimer.Stop();
    Tool tool = runningTool;
    toolProcess = nullptr;
    toolPid = 0;
    runningTool = Tool::None;
    bool stopped = fuzzStopping;
    fuzzStopping = false;
    if (tool == Tool::Trace)
    {
        refreshRecords();
        if (fileExists(traceFile))
            setStatus(W("Recorded to " + traceFile + ". Build again to translate what it found."),
                      wxColour(0, 110, 0));
        else
            setStatus(W("The recorder wrote no record (" + traceFile + "): is the ROM's folder writable?"),
                      *wxRED);
    }
    else if (tool == Tool::Fuzz)
    {
        std::error_code ec;
        fs::remove(toPath(fuzzStopFile), ec);
        refreshRecords();
        if (status == 0 || stopped)
            setStatus(stopped ? "Fuzzing stopped; what it reached is saved. Build again to translate it."
                              : "Fuzzing finished. Build again to translate what it reached.",
                      wxColour(0, 110, 0));
        else
        {
            setStatus(wxString::Format("Fuzzing failed (exit code %d): see Details.", status), *wxRED);
            showDetails();
        }
    }
    else if (tool == Tool::Asm)
    {
        if (status == 0 && fileExists(asmOutput))
        {
            std::string dir = dirName(asmOutput), base = stem(asmOutput);
            appendLog(W("rebuild it: cd \"" + dir + "\" && ca65 " + base + ".s -o " + base + ".o && ld65 -C " + base +
                        ".cfg " + base + ".o -o rebuilt.nes\n"));
            setStatus(W("Wrote " + asmOutput + " (and its .cfg for ld65 beside it)."), wxColour(0, 110, 0));
        }
        else
        {
            setStatus(wxString::Format("Exporting the assembly failed (exit code %d): see Details.", status),
                      *wxRED);
            showDetails();
        }
    }
    updateState();
    if (closeWhenToolEnds) Close();
}

void BuilderFrame::onTrace(wxCommandEvent&)
{
    if (rom.empty() || building || runningTool != Tool::None || !hostToolchainOk) return;
    saveRomSettings();
    BuildOptions o = toolOptions();
    logText->Clear();
    startWorker("Building the code recorder...",
                [o, tc = hostToolchain](const BuildCallbacks& cb) { return buildRecorder(o, tc, cb); },
                [this](const BuildResult& r) {
                    if (!r.ok) buildFinished(r);
                    else launchTrace(r.output);
                });
}

void BuilderFrame::launchTrace(const std::string& recorder)
{
    gauge->SetValue(100);
    traceFile = withoutExtension(rom) + ".trace";
    hiddenRecords.erase(traceFile);
    saveRomSettings();
    appendLog(W("Recording to " + traceFile + "\n"));
    std::vector<std::string> args = {recorder};
    if (info.snes) args.push_back("--interpret");   // (SNES: the game itself, every instruction interpreted)
    if (startTool(Tool::Trace, args,
                  {{"NES2CPP_TRACE", traceFile}, {"NES2CPP_STATE_NAME", programName() + "-trace"}}, false))
        setStatus(W("Recording: play the game, and everything it runs goes into " + baseName(traceFile) +
                    ". Alt+X or close its window when done."));
}

void BuilderFrame::onFuzz(wxCommandEvent&)
{
    if (runningTool == Tool::Fuzz)
    {
        if (!fuzzStopping)
        {
            // fuzz.py stops starting runs, lets the running ones finish and saves
            fuzzStopping = true;
            writeFile(fuzzStopFile, "stop\n");
            setStatus("Stopping: the runs going now finish, then what was reached is saved...");
        }
        else
            wxProcess::Kill(toolPid, wxSIGTERM, wxKILL_CHILDREN);   // (it saves every 30 seconds)
        updateState();
        return;
    }
    if (rom.empty() || building || runningTool != Tool::None || !hostToolchainOk || python.empty()) return;
    saveRomSettings();
    config->Write("/fuzz/minutes", fuzzMinutes->GetValue());
    config->Write("/fuzz/jobs", fuzzJobs->GetValue());
    config->Write("/fuzz/verify", fuzzVerify->GetValue());
    config->Flush();
    BuildOptions o = toolOptions();
    logText->Clear();
    showDetails();
    startWorker("Building the code recorder...",
                [o, tc = hostToolchain](const BuildCallbacks& cb) { return buildRecorder(o, tc, cb); },
                [this](const BuildResult& r) {
                    if (!r.ok) buildFinished(r);
                    else launchFuzz(r.output);
                });
}

void BuilderFrame::launchFuzz(const std::string& recorder)
{
    gauge->SetValue(100);
    std::string work = workDirectory(toolOptions());
    fuzzStopFile = joinPath(work, "fuzz.stop");
    std::error_code ec;
    fs::remove(toPath(fuzzStopFile), ec);
    std::vector<std::string> args = python;
    args.insert(args.end(), {repoFile("tools/fuzz.py"), "--recorder", recorder, "--name", programName(),
                             "--minutes", std::to_string(fuzzMinutes->GetValue()), "--jobs",
                             std::to_string(fuzzJobs->GetValue()), "--stop-file", fuzzStopFile});
    // (SNES games: the game itself, with SNES movies; they have no missing
    // targets to aim for, so it explores freely)
    if (info.snes) args.push_back("--snes");
    std::string convertLog = joinPath(work, "convert.log");
    if (!info.snes && fileExists(convertLog))
    {
        args.push_back("--convert-log");
        args.push_back(convertLog);
    }
    else if (!info.snes)
        appendLog("No build yet, so there are no missing targets to aim for: fuzzing explores freely.\n");
    if (fuzzVerify->GetValue()) args.push_back("--verify");
    if (startTool(Tool::Fuzz, args, {{"PYTHONUNBUFFERED", "1"}, {"PYTHONIOENCODING", "utf-8"}}, true))
        setStatus(wxString::Format("Fuzzing for %d minute(s)...", fuzzMinutes->GetValue()));
}

void BuilderFrame::onAsm(wxCommandEvent&)
{
    if (rom.empty() || building || runningTool != Tool::None || python.empty()) return;
    wxString group = "/roms/" + W(romKey);
    wxString last = config->Read(group + "/asm", "");
    wxString dir = last.empty() ? W(dirName(rom)) : wxFileName(last).GetPath();
    wxString file = last.empty() ? W(stem(rom) + ".s") : wxFileName(last).GetFullName();
    wxFileDialog dlg(this, "Export assembly (a .cfg and .chr go beside it)", dir, file,
                     "ca65 source (*.s)|*.s|All files|*", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dlg.ShowModal() != wxID_OK) return;
    asmOutput = U(dlg.GetPath());
    config->Write(group + "/asm", dlg.GetPath());
    config->Flush();
    std::vector<std::string> args = python;
    args.insert(args.end(), {repoFile("tools/trace2asm.py"), rom, asmOutput});
    int used = 0;
    for (const std::string& r : records)
        if (fileExists(r))
        {
            args.push_back("--trace");
            args.push_back(r);
            used++;
        }
    std::string ini = withoutExtension(rom) + ".ini", tbl = withoutExtension(rom) + ".tbl";
    if (fileExists(ini)) args.insert(args.end(), {"--ini", ini});
    if (fileExists(tbl)) args.insert(args.end(), {"--tbl", tbl});
    logText->Clear();
    if (!used)
        appendLog("No code records: only code reachable from the vectors is found. Record code first "
                  "(Tools > Record Code) for a better layout.\n");
    gauge->SetValue(0);
    if (startTool(Tool::Asm, args, {{"PYTHONUNBUFFERED", "1"}, {"PYTHONIOENCODING", "utf-8"}}, true))
        setStatus("Exporting the assembly...");
}

void BuilderFrame::onPlay(wxCommandEvent&)
{
    std::string out = outputPath();
    if (!fileExists(out)) return;
    wxString cmd = "\"" + W(out) + "\"";
    if (wxExecute(cmd, wxEXEC_ASYNC) <= 0)
        wxMessageBox("Couldn't start " + W(out), "Play", wxOK | wxICON_ERROR, this);
    else if (standaloneBox->GetValue())
        setStatus("Playing the fully converted game. If it stops at code that wasn't translated, the address is "
                  "recorded: build again afterwards.");
    else
        setStatus("Playing. Code the game has to interpret is recorded; build again afterwards to translate it.");
}

void BuilderFrame::onOpenOutput(wxCommandEvent&)
{
    std::string dir = outputDir();
    if (!dir.empty() && isDirectory(dir)) wxLaunchDefaultApplication(W(dir));
}

void BuilderFrame::onAbout(wxCommandEvent&)
{
    wxMessageBox("nes2cpp Builder\n\nTurns an NES ROM into a program of its own: the game's code is translated "
                 "to C++ and compiled, with the ROM's graphics and data built in.\n\n" +
                     W(toolchainOk ? "Compiler: " + toolchain.description : toolchainError) +
                     "\nSources: " + W(toolchain.repo),
                 "About nes2cpp Builder", wxOK | wxICON_INFORMATION, this);
}

void BuilderFrame::onClose(wxCloseEvent& e)
{
    if (runningTool == Tool::Fuzz && !closeWhenToolEnds && e.CanVeto())
    {
        if (wxMessageBox("Fuzzing is running. Stop it (what it reached is saved) and quit?", "Quit",
                         wxYES_NO | wxICON_QUESTION, this) != wxYES)
        {
            e.Veto();
            return;
        }
        closeWhenToolEnds = true;          // quits when fuzz.py has saved
        if (!fuzzStopping)
        {
            wxCommandEvent stop;
            onFuzz(stop);
        }
        e.Veto();
        return;
    }
    if (runningTool == Tool::Asm && toolPid) wxProcess::Kill(toolPid, wxSIGTERM, wxKILL_CHILDREN);
    if (building)
    {
        if (e.CanVeto() &&
            wxMessageBox("A build is running. Stop it and quit?", "Quit", wxYES_NO | wxICON_QUESTION, this) != wxYES)
        {
            e.Veto();
            return;
        }
        cancel = true;
        if (worker.joinable()) worker.join();
    }
    if (!rom.empty()) saveRomSettings();
    timer.Stop();
    Destroy();
}

}  // namespace

class BuilderApp : public wxApp
{
public:
    bool OnInit() override
    {
        wxInitAllImageHandlers();
        SetAppName("nes2cpp Builder");
        // nes2cpp-builder [game.nes] [friend.trace ...] [--trace F ...] [icon.ico]
        // Code records given here are added to the ROM's list (and kept, like
        // ones added with the Add button), e.g. a record a friend made by playing.
        wxString startRom, icon;
        std::vector<wxString> traces;
        auto absolute = [](const wxString& f) {
            wxFileName n(f);
            n.MakeAbsolute();
            return n.GetFullPath();
        };
        for (int k = 1; k < argc; k++)
        {
            wxString a = argv[k];
            wxString ext = wxFileName(a).GetExt().Lower();
            if (a == "--trace" && k + 1 < argc) traces.push_back(absolute(argv[++k]));
            else if (a.StartsWith("--trace=")) traces.push_back(absolute(a.Mid(8)));
            else if (ext == "trace") traces.push_back(absolute(a));
            else if (ext == "ico") icon = absolute(a);
            else if (startRom.empty()) startRom = absolute(a);
        }
        BuilderFrame* frame = new BuilderFrame(executableDir(U(argv[0]).c_str()), startRom);
        frame->Show();
        if (!traces.empty() && startRom.empty())
            wxMessageBox("Code records were given without a ROM, so they weren't added.\n"
                         "Usage: nes2cpp-builder game.nes friend.trace ...",
                         "Code records", wxOK | wxICON_WARNING, frame);
        else
        {
            wxString missing;
            for (const wxString& t : traces)
                if (fileExists(U(t))) frame->addRecord(U(t));
                else missing += t + "\n";
            if (!missing.empty())
                wxMessageBox("These code records don't exist:\n" + missing, "Code records",
                             wxOK | wxICON_WARNING, frame);
        }
        if (!icon.empty() && !startRom.empty()) frame->setIcon(U(icon));
        return true;
    }
};

wxIMPLEMENT_APP(BuilderApp);
