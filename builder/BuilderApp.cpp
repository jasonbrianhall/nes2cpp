// nes2cpp Builder: a window around the build pipeline (Pipeline.cpp).
//
// Pick a .nes file, set the program's name, window title and icon, and build
// a program that needs nothing else. Play it: code the game had to interpret
// is recorded, the builder notices, and the next build translates it too.
// Settings are kept per ROM (by its SHA-1) in builder.ini, next to the
// converted games' own settings.
#include <wx/wx.h>
#include <wx/collpane.h>
#include <wx/config.h>
#include <wx/dnd.h>
#include <wx/filehistory.h>
#include <wx/fileconf.h>
#include <wx/filename.h>
#include <wx/listctrl.h>
#include <wx/statline.h>
#include <wx/thread.h>

#include <atomic>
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

// "Super Mario Bros. (JU) (PRG0) [!]" -> "Super Mario Bros."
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
};

class BuilderFrame;

class DropTarget : public wxFileDropTarget
{
public:
    explicit DropTarget(BuilderFrame* f) : frame(f) {}
    bool OnDropFiles(wxCoord, wxCoord, const wxArrayString& files) override;

private:
    BuilderFrame* frame;
};

class BuilderFrame : public wxFrame
{
public:
    BuilderFrame(const std::string& exeDir, const wxString& startRom);
    ~BuilderFrame() override;
    void openRom(const std::string& path);
    void addRecord(const std::string& path);
    void setIcon(const std::string& path);

private:
    std::string exeDir;
    std::unique_ptr<wxFileConfig> config;
    wxFileHistory history;

    // the ROM being worked on
    std::string rom, romKey;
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

    // controls
    wxTextCtrl *romText, *nameText, *titleText, *iconText, *outputText, *logText;
    wxStaticText *romInfo, *recordsNote, *statusText;
    wxStaticBitmap* iconPreview;
    wxListView* recordList;
    wxRadioBox *buildType, *targetBox = nullptr;
    wxCheckBox* standaloneBox;
    wxCheckBox* recordSessionsBox;
    wxButton *buildButton, *playButton, *openOutputButton, *addRecordButton, *removeRecordButton;
    wxGauge* gauge;
    wxCollapsiblePane* details;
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
};

bool DropTarget::OnDropFiles(wxCoord, wxCoord, const wxArrayString& files)
{
    // the ROM first, so records and an icon dropped with it go to that ROM
    for (const wxString& f : files)
        if (wxFileName(f).GetExt().Lower() == "nes") frame->openRom(U(f));
    for (const wxString& f : files)
    {
        wxString ext = wxFileName(f).GetExt().Lower();
        if (ext == "trace") frame->addRecord(U(f));
        else if (ext == "ico") frame->setIcon(U(f));
    }
    return true;
}

BuilderFrame::BuilderFrame(const std::string& dir, const wxString& startRom)
    : wxFrame(nullptr, wxID_ANY, "nes2cpp Builder"), exeDir(dir), history(9), timer(this, ID_TIMER)
{
#ifdef _WIN32
    target = Target::Windows;
#else
    target = Target::Native;
#endif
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
    Bind(wxEVT_CLOSE_WINDOW, &BuilderFrame::onClose, this);
    timer.Start(2000);
    updateState();
    if (!startRom.empty()) openRom(U(startRom));
    else setStatus(toolchainOk ? "Open a .nes file to start (File > Open ROM, or drop it on this window)."
                               : W(toolchainError),
                   toolchainOk ? wxNullColour : *wxRED);
}

BuilderFrame::~BuilderFrame()
{
    cancel = true;
    if (worker.joinable()) worker.join();
}

void BuilderFrame::makeControls()
{
    wxPanel* panel = new wxPanel(this);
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
    romInfo = new wxStaticText(gameBox->GetStaticBox(), wxID_ANY, "No ROM yet: open a .nes file or drop one here.");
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
    recordList->AppendColumn("From", wxLIST_FORMAT_LEFT, FromDIP(150));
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
    details->Bind(wxEVT_COLLAPSIBLEPANE_CHANGED, [this](wxCollapsiblePaneEvent&) {
        GetChildren().front()->Layout();
        Fit();
    });

    panel->SetSizer(top);
    wxBoxSizer* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(frameSizer);
    SetMinSize(GetSize());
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
    wxMenu* help = new wxMenu;
    help->Append(wxID_ABOUT, "&About");
    bar->Append(help, "&Help");
    SetMenuBar(bar);
    Bind(wxEVT_MENU, &BuilderFrame::onBrowseRom, this, ID_BROWSE_ROM);
    Bind(wxEVT_MENU, &BuilderFrame::onBuild, this, ID_BUILD);
    Bind(wxEVT_MENU, &BuilderFrame::onPlay, this, ID_PLAY);
    Bind(wxEVT_MENU, &BuilderFrame::onOpenOutput, this, ID_OPEN_OUTPUT);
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
    if (building) return;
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
    romText->SetValue(W(path));
    std::string desc = format("%s (mapper %d), %d KB PRG, %d KB CHR%s", ri.mapperName.c_str(), ri.mapper, ri.prgKB,
                              ri.chrKB, ri.battery ? ", battery save" : "");
    if (!ri.supported) desc = format("Mapper %d: not supported yet", ri.mapper);
    romInfo->SetLabel(W(desc));
    romInfo->SetForegroundColour(ri.supported ? wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT) : *wxRED);
    history.AddFileToHistory(W(path));
    history.Save(*config);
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
    outputText->SetValue(config->Read(group + "/output", ""));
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
        std::string next = withoutExtension(rom) + ".trace";
        if (fileExists(next) && !hiddenRecords.count(next)) rows.push_back({next, "next to the ROM"});
        std::string name = U(nameText->GetValue());
        std::string played = playTracePath(programFileName(name.empty() ? stem(rom) : name));
        if (!played.empty() && fileExists(played) && !hiddenRecords.count(played))
            rows.push_back({played, "played (found automatically)"});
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
}

// ------------------------------------------------------------------ events
void BuilderFrame::onBrowseRom(wxCommandEvent&)
{
    wxFileDialog dlg(this, "Open a NES ROM", rom.empty() ? "" : W(dirName(rom)), "", "NES ROMs (*.nes)|*.nes;*.NES",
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
    gauge->SetValue(0);
    setStatus("Building...");
    building = true;
    cancel = false;
    updateState();
    if (worker.joinable()) worker.join();
    Toolchain tc = toolchain;
    worker = std::thread([this, o, tc, recorded]() {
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
        BuildResult r = buildGame(o, tc, cb);
        CallAfter([this, r, recorded]() {
            if (r.ok) builtWith = recorded;
            buildFinished(r);
        });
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
            GetChildren().front()->Layout();
            Fit();
        }
    }
    updateState();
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
