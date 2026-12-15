#pragma once

#include "config.h"
#include "include/hardfile_defaults.h"

#include <QStringList>
#include <QVector>

class QApplication;

enum class WinUaeQtLauncherStatus {
    Canceled,
    StartRequested,
    QuitRequested,
    RestartRequested,
    Error
};

struct WinUaeQtLauncherResult {
    WinUaeQtLauncherStatus status = WinUaeQtLauncherStatus::Canceled;
    bool hardReset = false;
    int exitCode = 0;
    QString error;
    QString configPath;
    WinUaeQtConfig config;
};

struct WinUaeQtRuntimeFileDialogResult {
    bool accepted = false;
    QString path;
};

struct WinUaeQtHardwareBoard {
    int index = -1;
    QString type;
    QString name;
    QString start;
    QString end;
    QString size;
    QString id;
    bool movable = false;
};

enum class WinUaeQtBoardSettingType {
    CheckBox,
    Multi,
    String
};

enum WinUaeQtExpansionCategoryFlag {
    WinUaeQtExpansionCategoryInternal = 1 << 0,
    WinUaeQtExpansionCategoryScsi = 1 << 1,
    WinUaeQtExpansionCategoryIde = 1 << 2,
    WinUaeQtExpansionCategorySasi = 1 << 3,
    WinUaeQtExpansionCategoryCustom = 1 << 4,
    WinUaeQtExpansionCategoryPciBridge = 1 << 5,
    WinUaeQtExpansionCategoryX86Bridge = 1 << 6,
    WinUaeQtExpansionCategoryRtg = 1 << 7,
    WinUaeQtExpansionCategorySound = 1 << 8,
    WinUaeQtExpansionCategoryNet = 1 << 9,
    WinUaeQtExpansionCategoryFloppy = 1 << 10,
    WinUaeQtExpansionCategoryX86Expansion = 1 << 11
};

struct WinUaeQtBoardSetting {
    QString display;
    QString configValue;
    WinUaeQtBoardSettingType type = WinUaeQtBoardSettingType::CheckBox;
    QStringList multiDisplays;
    QStringList multiValues;
};

struct WinUaeQtBoardSubtype {
    QString display;
    QString configValue;
    int deviceFlags = 0;
    bool hasRomTypeOverride = false;
    bool noRomFile = false;
};

struct WinUaeQtExpansionBoardCatalogItem {
    QString key;
    QString display;
    int deviceFlags = 0;
    int categoryMask = 0;
    int zorro = 0;
    bool singleOnly = false;
    bool dma24Bit = false;
    bool pcmcia = false;
    bool autobootJumper = false;
    bool idJumper = false;
    bool noRomFile = false;
    bool clockPort = false;
    int extraHdPorts = 0;
    QVector<WinUaeQtBoardSubtype> subtypes;
    QVector<WinUaeQtBoardSetting> settings;
};

struct WinUaeQtCpuBoardCatalogItem {
    QString type;
    QString display;
    QString configValue;
    int maxMemoryMb = 0;
    bool ppc = false;
    QVector<WinUaeQtBoardSetting> settings;
};

struct WinUaeQtRtgBoardCatalogItem {
    QString display;
    QString configValue;
    int configType = 0;
};

struct WinUaeQtBoardCatalog {
    QVector<WinUaeQtExpansionBoardCatalogItem> expansionBoards;
    QVector<WinUaeQtCpuBoardCatalogItem> cpuBoards;
    QVector<WinUaeQtRtgBoardCatalogItem> rtgBoards;
    // Ethernet backends (slirp, pcap and tap interfaces) by name
    QStringList networkAdapters;
};

// A known (detected) ROM: its database name and the file that provides it.
struct WinUaeQtRomChoice {
    QString name;
    QString path;
};

// Which ROM combo a list is for; the bridge maps these to core ROMTYPE masks.
enum {
    WINUAE_QT_ROM_KIND_MAIN = 0,      // main Kickstart
    WINUAE_QT_ROM_KIND_EXTENDED = 1,  // extended/CD ROM
    WINUAE_QT_ROM_KIND_CARTRIDGE = 2, // freezer/cartridge
};

struct WinUaeQtHardfileInfo {
    explicit WinUaeQtHardfileInfo(bool rdbMode = false) : rdb(rdbMode)
    {
        hardfile_geometry_defaults(this, rdbMode);
    }
    int sectors, surfaces, reserved, blocksize;
    bool rdb;
    QString controller = QStringLiteral("uae0");
};

struct WinUaeQtHardwareInfoProvider {
    void *context = nullptr;
    QStringList driveSoundSets;
    bool (*hostSettingGet)(void *context, const char *key, char *out, int outLen) = nullptr;
    void (*hostSettingSet)(void *context, const char *key, const char *value) = nullptr;
    void (*hostSettingsFlush)(void *context) = nullptr;
    WinUaeQtBoardCatalog (*boardCatalog)(void *context) = nullptr;
    // Known/detected ROMs of the given WINUAE_QT_ROM_KIND_*, by database name,
    // matching the Win32 kickstart dropdowns (only recognised ROMs are listed).
    QVector<WinUaeQtRomChoice> (*romList)(void *context, int kind) = nullptr;
    // Force a rescan of the configured ROM search paths into the shared romlist.
    void (*rescanRoms)(void *context) = nullptr;
    // With romWarning, also check the model's ROMs as win32 load_quickstart()
    // does and return the core's "ROM required" message (empty if all found).
    bool (*quickstartPreset)(void *context, int model, int config, int compatibility,
        bool ntsc, int floppies, WinUaeQtConfig *preset, QString *romWarning) = nullptr;
    bool (*chipsetPreset)(void *context, const WinUaeQtConfig::Settings &settings,
        const QString &compatible, WinUaeQtConfig *preset) = nullptr;
    void (*hardfileInfo)(void *context, const QString &path, WinUaeQtHardfileInfo *info) = nullptr;
    bool (*applyConfig)(void *context, const WinUaeQtConfig &config) = nullptr;
    QVector<WinUaeQtHardwareBoard> (*boards)(void *context) = nullptr;
    bool (*customOrder)(void *context) = nullptr;
    void (*setCustomOrder)(void *context, bool enabled) = nullptr;
    bool (*canMove)(void *context, int index, int direction) = nullptr;
    int (*move)(void *context, int index, int direction) = nullptr;
    WinUaeQtConfig::Settings (*orderSettings)(void *context) = nullptr;
    void (*pollHostWindowEvents)(void *context) = nullptr;
    void (*saveScreenshot)(void *context) = nullptr;
    bool (*saveState)(void *context, const char *path) = nullptr;
    bool (*restoreState)(void *context, const char *path) = nullptr;
    bool (*sampleRipperEnabled)(void *context) = nullptr;
    void (*setSampleRipperEnabled)(void *context, bool enabled) = nullptr;
    bool (*statePlaybackEnabled)(void *context) = nullptr;
    bool (*stateRecordingEnabled)(void *context) = nullptr;
    bool (*canSaveStateRecording)(void *context) = nullptr;
    bool (*setStatePlayback)(void *context, bool enabled, const char *path) = nullptr;
    void (*toggleStateRecording)(void *context) = nullptr;
    bool (*saveStateRecording)(void *context, const char *path) = nullptr;
    void (*runProWizard)(void *context) = nullptr;
};

bool winUaeQtArgumentsSpecifyConfig(const QStringList &arguments);
QString winUaeQtInitialConfigPathFromArguments(const QStringList &arguments);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(QApplication &app);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(QApplication &app, const QString &initialConfigPath);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(QApplication &app, const QString &initialConfigPath, const WinUaeQtHardwareInfoProvider &hardwareProvider);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(QApplication &app, const QString &initialConfigPath, const QString &displayConfigPath, const WinUaeQtHardwareInfoProvider &hardwareProvider);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(QApplication &app, const WinUaeQtConfig &initialConfig, const QString &displayConfigPath, const WinUaeQtHardwareInfoProvider &hardwareProvider);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(int argc, char **argv);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(int argc, char **argv, const QString &initialConfigPath);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(int argc, char **argv, const QString &initialConfigPath, const WinUaeQtHardwareInfoProvider &hardwareProvider);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(int argc, char **argv, const QString &initialConfigPath, const QString &displayConfigPath, const WinUaeQtHardwareInfoProvider &hardwareProvider);
WinUaeQtLauncherResult runWinUaeQtLauncherForConfig(int argc, char **argv, const WinUaeQtConfig &initialConfig, const QString &displayConfigPath, const WinUaeQtHardwareInfoProvider &hardwareProvider);
WinUaeQtRuntimeFileDialogResult runWinUaeQtRuntimeFileDialog(QApplication &app, int shortcut, const QString &initialPath);
WinUaeQtRuntimeFileDialogResult runWinUaeQtRuntimeFileDialog(int argc, char **argv, int shortcut, const QString &initialPath);
int runWinUaeQtMessageBox(QApplication &app, int flags, const QString &message);
int runWinUaeQtMessageBox(int argc, char **argv, int flags, const QString &message);
using WinUaeQtDebuggerEventPump = bool (*)(void *context);
int runWinUaeQtDebuggerConsoleGetInput(QApplication &app, QString *command, WinUaeQtDebuggerEventPump eventPump, void *eventPumpContext);
int runWinUaeQtDebuggerConsoleGetInput(int argc, char **argv, QString *command, WinUaeQtDebuggerEventPump eventPump, void *eventPumpContext);
void runWinUaeQtDebuggerProcessEvents(bool debuggerActive);
void runWinUaeQtDebuggerConsoleWrite(const QString &text);
void runWinUaeQtDebuggerUpdateInfo(const QString &text);
void closeWinUaeQtDebuggerConsole();
void shutdownWinUaeQtApplication();
/* Pick the desktop or the Windows-like style; ignored once Qt is running. */
void setWinUaeQtDesktopStyle(bool enabled);
