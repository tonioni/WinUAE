#include "launcher_bridge.h"

#include "drive_sound_sets.h"
#include "launcher.h"
#include "prefs_adapter.h"

#include <QByteArray>
#include <QVector>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <stdio.h>
#include <string.h>

// Qt defines Qt::HANDLE, and the Unix core compatibility header defines HANDLE.
#include "sysconfig.h"
#include "sysdeps.h"
#include "options.h"
#include "filesys.h"
#include "memory.h"
#include "autoconf.h"
#include "rommgr.h"
#include "romscan.h"
#include "xwin.h"
#include "host.h"
#include "uae.h"
#include "video.h"
#include "audio.h"
#include "debug.h"
#include "inputrecord.h"
#include "savestate.h"
#include "newcpu.h"
#include "zfile.h"
#include "gfxboard.h"
#include "ethernet.h"
#include "sana2.h"
#include "registry.h"
#ifdef PROWIZARD
#include "moduleripper.h"
#endif

extern struct netdriverdata **target_ethernet_enumerate(void);

static QString bridgeText(const TCHAR *text)
{
    return text && text[0] ? QString::fromLocal8Bit(text) : QString();
}

static QStringList bridgeTextList(const TCHAR *text)
{
    QStringList items;
    if (!text) {
        return items;
    }
    const TCHAR *p = text;
    while (p[0]) {
        items.append(bridgeText(p));
        while (p[0]) {
            p++;
        }
        p++;
    }
    return items;
}

static QString bridgeBoardDisplay(const TCHAR *name, const TCHAR *manufacturer)
{
    QString display = bridgeText(name);
    const QString maker = bridgeText(manufacturer);
    if (!maker.isEmpty()) {
        display += QStringLiteral(" (%1)").arg(maker);
    }
    return display;
}

static WinUaeQtBoardSetting bridgeBoardSetting(const struct expansionboardsettings *setting)
{
    WinUaeQtBoardSetting item;
    if (!setting) {
        return item;
    }

    const QStringList names = bridgeTextList(setting->name);
    const QStringList configs = bridgeTextList(setting->configname);
    item.display = names.value(0);
    item.configValue = configs.value(0);
    if (setting->type == EXPANSIONBOARD_MULTI) {
        item.type = WinUaeQtBoardSettingType::Multi;
        item.multiDisplays = names.mid(1);
        item.multiValues = configs.mid(1);
    } else if (setting->type == EXPANSIONBOARD_STRING) {
        item.type = WinUaeQtBoardSettingType::String;
    } else {
        item.type = WinUaeQtBoardSettingType::CheckBox;
    }
    return item;
}

static QVector<WinUaeQtBoardSetting> bridgeBoardSettings(const struct expansionboardsettings *settings)
{
    QVector<WinUaeQtBoardSetting> items;
    if (!settings) {
        return items;
    }
    for (int i = 0; settings[i].name; i++) {
        WinUaeQtBoardSetting item = bridgeBoardSetting(&settings[i]);
        if (!item.display.isEmpty() && !item.configValue.isEmpty()) {
            items.append(item);
        }
    }
    return items;
}

static int bridgeExpansionCategoryMask(int deviceFlags)
{
    int mask = 0;
    if (deviceFlags & EXPANSIONTYPE_INTERNAL) {
        mask |= WinUaeQtExpansionCategoryInternal;
    }
    if ((deviceFlags & EXPANSIONTYPE_SCSI) && !(deviceFlags & (EXPANSIONTYPE_SASI | EXPANSIONTYPE_CUSTOM))) {
        mask |= WinUaeQtExpansionCategoryScsi;
    }
    if (deviceFlags & EXPANSIONTYPE_IDE) {
        mask |= WinUaeQtExpansionCategoryIde;
    }
    if (deviceFlags & EXPANSIONTYPE_SASI) {
        mask |= WinUaeQtExpansionCategorySasi;
    }
    if (deviceFlags & EXPANSIONTYPE_CUSTOM) {
        mask |= WinUaeQtExpansionCategoryCustom;
    }
    if (deviceFlags & EXPANSIONTYPE_PCI_BRIDGE) {
        mask |= WinUaeQtExpansionCategoryPciBridge;
    }
    if (deviceFlags & EXPANSIONTYPE_X86_BRIDGE) {
        mask |= WinUaeQtExpansionCategoryX86Bridge;
    }
    if (deviceFlags & EXPANSIONTYPE_RTG) {
        mask |= WinUaeQtExpansionCategoryRtg;
    }
    if (deviceFlags & EXPANSIONTYPE_SOUND) {
        mask |= WinUaeQtExpansionCategorySound;
    }
    if (deviceFlags & EXPANSIONTYPE_NET) {
        mask |= WinUaeQtExpansionCategoryNet;
    }
    if (deviceFlags & EXPANSIONTYPE_FLOPPY) {
        mask |= WinUaeQtExpansionCategoryFloppy;
    }
    if (deviceFlags & EXPANSIONTYPE_X86_EXPANSION) {
        mask |= WinUaeQtExpansionCategoryX86Expansion;
    }
    return mask;
}

static WinUaeQtBoardCatalog bridgeBoardCatalog(void *)
{
    WinUaeQtBoardCatalog catalog;

    struct netdriverdata **drivers = target_ethernet_enumerate();
    for (int i = 0; drivers && i < MAX_TOTAL_NET_DEVICES && drivers[i]; i++) {
        if (drivers[i]->name) {
            catalog.networkAdapters.append(bridgeText(drivers[i]->name));
        }
    }
    ethernet_updateselection();

    for (int i = 0; expansionroms[i].name; i++) {
        const struct expansionromtype *rom = &expansionroms[i];
        if (rom->romtype & ROMTYPE_CPUBOARD) {
            continue;
        }
        WinUaeQtExpansionBoardCatalogItem item;
        item.key = bridgeText(rom->name);
        item.display = bridgeBoardDisplay(rom->friendlyname, rom->friendlymanufacturer);
        item.deviceFlags = rom->deviceflags;
        item.categoryMask = bridgeExpansionCategoryMask(rom->deviceflags);
        item.zorro = rom->zorro;
        item.singleOnly = rom->singleonly;
        item.dma24Bit = rom->deviceflags & EXPANSIONTYPE_DMA24;
        item.pcmcia = rom->deviceflags & EXPANSIONTYPE_PCMCIA;
        item.autobootJumper = rom->autoboot_jumper;
        item.idJumper = rom->id_jumper;
        item.noRomFile = rom->romtype & ROMTYPE_NOT;
        item.clockPort = rom->deviceflags & EXPANSIONTYPE_CLOCKPORT;
        item.extraHdPorts = rom->extrahdports;
        if (rom->subtypes) {
            for (int j = 0; rom->subtypes[j].name; j++) {
                WinUaeQtBoardSubtype subtype;
                subtype.display = bridgeText(rom->subtypes[j].name);
                subtype.configValue = bridgeText(rom->subtypes[j].configname);
                subtype.deviceFlags = rom->subtypes[j].deviceflags;
                subtype.hasRomTypeOverride = rom->subtypes[j].romtype != 0;
                subtype.noRomFile = rom->subtypes[j].romtype & ROMTYPE_NOT;
                item.subtypes.append(subtype);
            }
        }
        item.settings = bridgeBoardSettings(rom->settings);
        if (!item.key.isEmpty() && !item.display.isEmpty()) {
            catalog.expansionBoards.append(item);
        }
    }

    for (int type = 0; cpuboards[type].name; type++) {
        if (!cpuboards[type].subtypes || cpuboards[type].id < 0) {
            continue;
        }
        const QString typeName = bridgeText(cpuboards[type].name);
        for (int subtype = 0; cpuboards[type].subtypes[subtype].name; subtype++) {
            const struct cpuboardsubtype *st = &cpuboards[type].subtypes[subtype];
            WinUaeQtCpuBoardCatalogItem item;
            item.type = typeName;
            item.display = bridgeText(st->name);
            item.configValue = bridgeText(st->configname);
            item.maxMemoryMb = st->maxmemory > 0 ? st->maxmemory / (1024 * 1024) : 0;
            item.ppc = item.configValue.compare(QStringLiteral("BlizzardPPC"), Qt::CaseInsensitive) == 0
                || item.configValue.compare(QStringLiteral("CyberStormPPC"), Qt::CaseInsensitive) == 0;
            item.settings = bridgeBoardSettings(st->settings);
            if (!item.type.isEmpty() && !item.display.isEmpty() && !item.configValue.isEmpty()) {
                catalog.cpuBoards.append(item);
            }
        }
    }

    for (int index = 0;; index++) {
        const int id = gfxboard_get_id_from_index(index);
        if (id < 0) {
            break;
        }
        WinUaeQtRtgBoardCatalogItem item;
        item.display = bridgeBoardDisplay(gfxboard_get_name(id), gfxboard_get_manufacturername(id));
        item.configValue = bridgeText(gfxboard_get_configname(id));
        struct rtgboardconfig rbc = {};
        rbc.rtgmem_type = id;
        rbc.rtgmem_size = 4 * 1024 * 1024;
        item.configType = gfxboard_get_configtype(&rbc);
        if (!item.display.isEmpty() && !item.configValue.isEmpty()) {
            catalog.rtgBoards.append(item);
        }
    }

    return catalog;
}

static QString bridgeHex(uae_u32 value)
{
    return QStringLiteral("0x%1").arg(value, 8, 16, QLatin1Char('0'));
}

static QVector<WinUaeQtHardwareBoard> bridgeHardwareBoards(void *context)
{
    struct uae_prefs *prefs = static_cast<struct uae_prefs *>(context);
    QVector<WinUaeQtHardwareBoard> boards;
    if (!prefs) {
        return boards;
    }

    expansion_generate_autoconfig_info(prefs);
    for (int i = 0;; i++) {
        struct autoconfig_info *aci = expansion_get_autoconfig_data(prefs, i);
        if (!aci) {
            break;
        }
        WinUaeQtHardwareBoard board;
        board.index = i;
        board.type = aci->zorro >= 1 && aci->zorro <= 3 ? QStringLiteral("Z%1").arg(aci->zorro) : QStringLiteral("-");
        if (aci->parent_of_previous) {
            board.name += QStringLiteral(" - ");
        } else if (aci->parent_address_space || aci->parent_romtype) {
            board.name += QStringLiteral("? ");
        }
        board.name += bridgeText(aci->name);
        if (board.name.isEmpty()) {
            board.name = QStringLiteral("<no name>");
        }
        board.start = aci->start != 0xffffffff ? bridgeHex(aci->start) : QStringLiteral("-");
        board.end = aci->size != 0 ? bridgeHex(aci->start + aci->size - 1) : QStringLiteral("-");
        board.size = aci->size != 0 ? bridgeHex(aci->size) : QStringLiteral("-");
        if (aci->autoconfig_bytes[0] != 0xff) {
            board.id = QStringLiteral("0x%1/0x%2")
                .arg((aci->autoconfig_bytes[4] << 8) | aci->autoconfig_bytes[5], 4, 16, QLatin1Char('0'))
                .arg(aci->autoconfig_bytes[1], 2, 16, QLatin1Char('0'));
        } else {
            board.id = QStringLiteral("-");
        }
        board.movable = expansion_can_move(prefs, i);
        boards.append(board);
    }
    return boards;
}

static bool bridgeApplyHardwareConfig(void *context, const WinUaeQtConfig &config)
{
    struct uae_prefs *prefs = static_cast<struct uae_prefs *>(context);
    return applyWinUaeQtConfigToPrefs(config, prefs);
}

static bool bridgeHardwareCustomOrder(void *context)
{
    struct uae_prefs *prefs = static_cast<struct uae_prefs *>(context);
    return prefs && prefs->autoconfig_custom_sort;
}

static void bridgeSetHardwareCustomOrder(void *context, bool enabled)
{
    struct uae_prefs *prefs = static_cast<struct uae_prefs *>(context);
    if (!prefs) {
        return;
    }
    prefs->autoconfig_custom_sort = enabled;
    expansion_set_autoconfig_sort(prefs);
}

static bool bridgeHardwareCanMove(void *context, int index, int direction)
{
    struct uae_prefs *prefs = static_cast<struct uae_prefs *>(context);
    return prefs
        && expansion_can_move(prefs, index)
        && expansion_autoconfig_move(prefs, index, direction, true) >= 0;
}

static int bridgeMoveHardwareBoard(void *context, int index, int direction)
{
    struct uae_prefs *prefs = static_cast<struct uae_prefs *>(context);
    if (!prefs) {
        return -1;
    }
    return expansion_autoconfig_move(prefs, index, direction, false);
}

static QString bridgeOrderOnlyValue(const QString &value)
{
    for (QString token : value.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        token = token.trimmed();
        if (token.startsWith(QStringLiteral("order="), Qt::CaseInsensitive)) {
            return token;
        }
    }
    return QString();
}

static WinUaeQtConfig::Settings bridgeHardwareOrderSettings(void *context)
{
    struct uae_prefs *prefs = static_cast<struct uae_prefs *>(context);
    WinUaeQtConfig::Settings settings;
    if (!prefs) {
        return settings;
    }

    struct zfile *file = zfile_fopen_empty(nullptr, _T("unix-qt-prefs.uae"), 0);
    if (!file) {
        return settings;
    }
    cfgfile_save_options(file, prefs, CONFIG_TYPE_ALL);
    size_t len = 0;
    const uae_u8 *data = zfile_get_data_pointer(file, &len);
    const QString text = data && len ? QString::fromLocal8Bit((const char *)data, int(len)) : QString();
    zfile_fclose(file);

    for (QString line : text.split(QLatin1Char('\n'))) {
        line = line.trimmed();
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            continue;
        }
        const QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1).trimmed();
        if (key == QStringLiteral("board_custom_order")) {
            settings.insert(key, value);
            continue;
        }
        const QString order = bridgeOrderOnlyValue(value);
        if (!order.isEmpty()) {
            settings.insert(key, order);
        }
    }
    return settings;
}

static void bridgeCopyPath(TCHAR *dst, size_t dstSize, const char *path)
{
    if (!dst || !dstSize) {
        return;
    }
    if (!path) {
        path = "";
    }
    _tcsncpy(dst, path, dstSize - 1);
    dst[dstSize - 1] = 0;
}

static void bridgeSaveScreenshot(void *)
{
    screenshot(-1, 1, 0);
}

static bool bridgeSaveState(void *, const char *path)
{
    if (!path || !path[0] || strlen(path) >= MAX_DPATH) {
        return false;
    }

    TCHAR statePath[MAX_DPATH];
    bridgeCopyPath(statePath, sizeof statePath / sizeof(TCHAR), path);
    savestate_initsave(statePath, 1, true, true);
    return save_state(savestate_fname, STATE_SAVE_DESCRIPTION) != 0;
}

static bool bridgeRestoreState(void *, const char *path)
{
    if (!path || !path[0] || strlen(path) >= MAX_DPATH) {
        return false;
    }

    TCHAR statePath[MAX_DPATH];
    bridgeCopyPath(statePath, sizeof statePath / sizeof(TCHAR), path);
    savestate_initsave(statePath, 1, true, false);
    savestate_state = STATE_DORESTORE;
    return true;
}

static bool bridgeSampleRipperEnabled(void *)
{
    return sampleripper_enabled != 0;
}

static void bridgeSetSampleRipperEnabled(void *, bool enabled)
{
    if ((sampleripper_enabled != 0) == enabled) {
        return;
    }
    sampleripper_enabled = enabled ? 1 : 0;
    audio_sampleripper(-1);
}

static bool bridgeStatePlaybackEnabled(void *)
{
    return input_play != 0;
}

static bool bridgeStateRecordingEnabled(void *)
{
    return input_record != 0;
}

static bool bridgeCanSaveStateRecording(void *)
{
    return input_record > INPREC_RECORD_NORMAL;
}

static bool bridgeSetStatePlayback(void *, bool enabled, const char *path)
{
    if (input_record) {
        inprec_close(true);
    }
    if (!enabled) {
        if (input_play) {
            inprec_close(true);
        }
        return true;
    }
    if (!path || !path[0]) {
        return false;
    }
    inprec_close(true);
    input_play = INPREC_PLAY_NORMAL;
    bridgeCopyPath(currprefs.inprecfile, sizeof currprefs.inprecfile / sizeof(TCHAR), path);
    set_special(SPCFLAG_MODE_CHANGE);
    return true;
}

static void bridgeToggleStateRecording(void *)
{
    if (input_play) {
        inprec_playtorecord();
    } else if (input_record) {
        inprec_close(true);
    } else {
        input_record = INPREC_RECORD_START;
        set_special(SPCFLAG_MODE_CHANGE);
    }
}

static bool bridgeSaveStateRecording(void *, const char *path)
{
    if (input_record <= INPREC_RECORD_NORMAL || !path || !path[0]) {
        return false;
    }

    TCHAR inputPath[MAX_DPATH];
    TCHAR statePath[MAX_DPATH];
    bridgeCopyPath(inputPath, sizeof inputPath / sizeof(TCHAR), path);
    _sntprintf(statePath, sizeof statePath / sizeof(TCHAR), _T("%s.uss"), inputPath);
    statePath[(sizeof statePath / sizeof(TCHAR)) - 1] = 0;

    inprec_save(inputPath, statePath);
    statefile_save_recording(statePath);
    return true;
}

#ifdef PROWIZARD
static void bridgeRunProWizard(void *)
{
    moduleripper();
}
#endif

static void bridgePollHostWindowEvents(void *)
{
    unix_host_check_quit();
    bool quitRequested = false;
    unix_video_poll_window_events(&quitRequested);
    if (quitRequested) {
        uae_quit();
    }
    unix_host_check_quit();
}

static bool bridgePollDebuggerHostWindowEvents(void *context)
{
    bridgePollHostWindowEvents(context);
    return debugger_active != 0;
}

static bool bridgeHostSettingGet(void *, const char *key, char *out, int outLen)
{
    int size = outLen;
    out[0] = 0;
    return regquerystr(nullptr, key, out, &size) != 0;
}

static void bridgeHostSettingSet(void *, const char *key, const char *value)
{
    regsetstr(nullptr, key, value);
}

static void bridgeHostSettingsFlush(void *)
{
    registry_flush();
}

/* The Qt style is fixed when the QApplication is created, so read the
 * setting before any entry point can create it. */
static void bridgeApplyStyleSetting()
{
    char value[16];
    if (bridgeHostSettingGet(nullptr, "QtDesktopStyle", value, sizeof value)) {
        setWinUaeQtDesktopStyle(atoi(value) != 0);
    }
}

static uae_u32 bridgeRomTypeMask(int kind)
{
    switch (kind) {
    case WINUAE_QT_ROM_KIND_EXTENDED:
        return ROMTYPE_EXTCD32 | ROMTYPE_EXTCDTV | ROMTYPE_ARCADIABIOS | ROMTYPE_ALG;
    case WINUAE_QT_ROM_KIND_CARTRIDGE:
        return ROMTYPE_FREEZER | ROMTYPE_ARCADIAGAME | ROMTYPE_CD32CART;
    case WINUAE_QT_ROM_KIND_MAIN:
    default:
        return ROMTYPE_KICK | ROMTYPE_KICKCD32;
    }
}

// List the detected ROMs of a given kind by database name, mirroring win32
// addromfiles(): same type-acceptance test, dedupe by name, sort by priority.
static QVector<WinUaeQtRomChoice> bridgeRomList(void *, int kind)
{
    struct RomEntry {
        int priority;
        QString name;
        QString path;
    };
    std::vector<RomEntry> entries;
    const uae_u32 type = bridgeRomTypeMask(kind);
    struct romlist *rl = romlist_getit();
    const int count = romlist_count();
    for (int i = 0; rl && i < count; i++) {
        struct romdata *rd = rl[i].rd;
        if (!rd) {
            continue;
        }
        const bool match =
            (((rd->type & ROMTYPE_GROUP_MASK) & (type & ROMTYPE_GROUP_MASK))
                && ((rd->type & ROMTYPE_SUB_MASK) == (type & ROMTYPE_SUB_MASK) || !(type & ROMTYPE_SUB_MASK)))
            || (rd->type & type) == ROMTYPE_NONE
            || (rd->type & type) == ROMTYPE_NOT;
        if (!match) {
            continue;
        }
        TCHAR name[MAX_DPATH];
        getromname(rd, name);
        if (!name[0]) {
            continue;
        }
        const QString qname = QString::fromLocal8Bit(name);
        bool dup = false;
        for (const RomEntry &e : entries) {
            if (e.name.compare(qname, Qt::CaseInsensitive) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        entries.push_back({ rd->sortpriority, qname,
            rl[i].path ? QString::fromLocal8Bit(rl[i].path) : QString() });
    }
    std::stable_sort(entries.begin(), entries.end(), [](const RomEntry &a, const RomEntry &b) {
        if (a.priority != b.priority) {
            return a.priority < b.priority;
        }
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    QVector<WinUaeQtRomChoice> out;
    out.reserve(int(entries.size()));
    for (const RomEntry &e : entries) {
        out.append({ e.name, e.path });
    }
    return out;
}

static void bridgeRescanRoms(void *context)
{
    unix_romscan_refresh(static_cast<struct uae_prefs *>(context), true);
}

static bool bridgeConfigFromPrefs(struct uae_prefs *prefs, WinUaeQtConfig *config,
    bool includeDefaults = false);

static bool bridgeQuickstartPreset(void *context, int model, int config, int compatibility,
    bool ntsc, int floppies, WinUaeQtConfig *preset, QString *romWarning)
{
    if (!context || !preset) {
        return false;
    }
    // built_in_prefs changes the inline hardware fields only. Borrow the host
    // settings, without default_prefs() resetting global config/debugger state.
    auto temp = std::make_unique<uae_prefs>(*static_cast<uae_prefs *>(context));
    temp->all_lines = nullptr;
    temp->ntscmode = ntsc;
    temp->nr_floppies = floppies;
    temp->romfile[0] = temp->romextfile[0] = temp->romextfile2[0] = 0;
    temp->cartfile[0] = temp->flashfile[0] = 0;
    // A missing ROM must not prevent displaying the machine's hardware preset.
    // With romWarning, collect the message win32 shows for a missing ROM.
    std::string warning;
    if (romWarning) {
        romWarning->clear();
        unix_gui_message_capture(&warning);
    }
    built_in_prefs(temp.get(), model, config, compatibility, romWarning ? 1 : 0);
    if (romWarning) {
        unix_gui_message_capture(nullptr);
        *romWarning = QString::fromLocal8Bit(warning.c_str());
    }
    // Resolve CPU constraints as the core does before running the machine.
    // In particular, a fast A3000 preset must not retain the previous MMU.
    fixup_cpu(temp.get());
    if (!bridgeConfigFromPrefs(temp.get(), preset, true)) {
        return false;
    }
    // Clear controls whose disabled values are normally omitted from configs.
    if (!temp->fpu_model) {
        preset->setValue(QStringLiteral("fpu_model"), QStringLiteral("0"));
    }
    if (!temp->mmu_model) {
        preset->setValue(QStringLiteral("mmu_model"), QStringLiteral("0"));
    }
    // The serializer omits disabled RTG boards and expansion SCSI controllers.
    preset->setValue(QStringLiteral("gfxcard_size"), QString::number(temp->rtgboards[0].rtgmem_size / 0x100000));
    for (const QString &key : { QStringLiteral("scsi_a3000"), QStringLiteral("scsi_a4000t") }) {
        if (!preset->settings().contains(key)) {
            preset->setValue(key, QStringLiteral("false"));
        }
    }
    return true;
}

static bool bridgeChipsetPreset(void *context, const WinUaeQtConfig::Settings &settings,
    const QString &compatible, WinUaeQtConfig *preset)
{
    if (!context || !preset) {
        return false;
    }
    auto temp = std::make_unique<uae_prefs>(*static_cast<uae_prefs *>(context));
    temp->all_lines = nullptr;
    // Chipset defaults depend on CPU, RAM expansions and PAL/NTSC. Read the
    // current controls, rather than the last hardware-info preview.
    for (const char *name : { "cpu_model", "cpu_compatible", "chipmem_size",
            "bogomem_size", "fastmem_size", "z3mem_size", "cpuboard_type", "ntsc" }) {
        const QString key = QString::fromLatin1(name);
        if (settings.contains(key)) {
            QByteArray value = settings.value(key).toLocal8Bit();
            cfgfile_parse_option(temp.get(), name, value.data(), 0);
        }
    }
    QByteArray value = compatible.toLocal8Bit();
    cfgfile_parse_option(temp.get(), _T("chipset_compatible"), value.data(), 0);
    if (!bridgeConfigFromPrefs(temp.get(), preset, true)) {
        return false;
    }
    for (const QString &key : { QStringLiteral("scsi_a3000"), QStringLiteral("scsi_a4000t") }) {
        if (!preset->settings().contains(key)) {
            preset->setValue(key, QStringLiteral("false"));
        }
    }
    return true;
}

static void bridgeHardfileInfo(void *, const QString &path, WinUaeQtHardfileInfo *info)
{
    uaedev_config_info ci;
    uci_set_defaults(&ci, info->rdb);
    const QByteArray filename = path.toLocal8Bit();
    if (filename.size() >= sizeof ci.rootdir) {
        return;
    }
    _tcscpy(ci.rootdir, filename.constData());
    info->rdb = hdf_probe_rdb(&ci);
    info->sectors = ci.sectors;
    info->surfaces = ci.surfaces;
    info->reserved = ci.reserved;
    info->blocksize = ci.blocksize;
    if (ci.controller_type == HD_CONTROLLER_TYPE_CUSTOM_FIRST) {
        info->controller = QStringLiteral("custom0_%1").arg(bridgeText(expansionroms[0].name));
    }
}

static QStringList bridgeDriveSoundSets()
{
    TCHAR directory[MAX_DPATH];
    get_plugin_path(
        directory,
        sizeof directory / sizeof directory[0],
        _T("floppysounds"));
    return winUaeQtDiscoverDriveSoundSets(bridgeText(directory));
}

static WinUaeQtHardwareInfoProvider bridgeHardwareProvider(struct uae_prefs *prefs, bool runtimeActions)
{
    WinUaeQtHardwareInfoProvider provider;
    provider.context = prefs;
    provider.driveSoundSets = bridgeDriveSoundSets();
    provider.hostSettingGet = bridgeHostSettingGet;
    provider.hostSettingSet = bridgeHostSettingSet;
    provider.hostSettingsFlush = bridgeHostSettingsFlush;
    provider.romList = bridgeRomList;
    provider.rescanRoms = bridgeRescanRoms;
    provider.quickstartPreset = bridgeQuickstartPreset;
    provider.chipsetPreset = bridgeChipsetPreset;
    provider.hardfileInfo = bridgeHardfileInfo;
    provider.boardCatalog = bridgeBoardCatalog;
    provider.applyConfig = bridgeApplyHardwareConfig;
    provider.boards = bridgeHardwareBoards;
    provider.customOrder = bridgeHardwareCustomOrder;
    provider.setCustomOrder = bridgeSetHardwareCustomOrder;
    provider.canMove = bridgeHardwareCanMove;
    provider.move = bridgeMoveHardwareBoard;
    provider.orderSettings = bridgeHardwareOrderSettings;
    provider.sampleRipperEnabled = bridgeSampleRipperEnabled;
    provider.setSampleRipperEnabled = bridgeSetSampleRipperEnabled;
    provider.restoreState = bridgeRestoreState;
    if (runtimeActions) {
        provider.pollHostWindowEvents = bridgePollHostWindowEvents;
        provider.saveScreenshot = bridgeSaveScreenshot;
        provider.saveState = bridgeSaveState;
        provider.statePlaybackEnabled = bridgeStatePlaybackEnabled;
        provider.stateRecordingEnabled = bridgeStateRecordingEnabled;
        provider.canSaveStateRecording = bridgeCanSaveStateRecording;
        provider.setStatePlayback = bridgeSetStatePlayback;
        provider.toggleStateRecording = bridgeToggleStateRecording;
        provider.saveStateRecording = bridgeSaveStateRecording;
#ifdef PROWIZARD
        provider.runProWizard = bridgeRunProWizard;
#endif
    }
    return provider;
}

static QStringList bridgeArguments(int argc, char **argv)
{
    QStringList arguments;
    arguments.reserve(argc);
    for (int i = 0; i < argc; i++) {
        arguments.append(QString::fromLocal8Bit(argv[i]));
    }
    return arguments;
}

static bool bridgeCopyPath(const QString &path, char *out, size_t outLen)
{
    if (!out || outLen == 0) {
        return path.isEmpty();
    }
    out[0] = 0;
    if (path.isEmpty()) {
        return true;
    }
    const QByteArray bytes = path.toLocal8Bit();
    if (size_t(bytes.size()) >= outLen) {
        return false;
    }
    memcpy(out, bytes.constData(), size_t(bytes.size()) + 1);
    return true;
}

static bool bridgeConfigFromPrefs(struct uae_prefs *prefs, WinUaeQtConfig *config, bool includeDefaults)
{
    if (!prefs || !config) {
        return false;
    }
    struct zfile *file = zfile_fopen_empty(nullptr, _T("unix-qt-prefs.uae"), 0);
    if (!file) {
        return false;
    }
    if (includeDefaults) {
        cfgfile_save_options_full(file, prefs, CONFIG_TYPE_ALL);
    } else {
        cfgfile_save_options(file, prefs, CONFIG_TYPE_ALL);
    }
    size_t len = 0;
    const uae_u8 *data = zfile_get_data_pointer(file, &len);
    const QString text = data && len ? QString::fromLocal8Bit((const char *)data, int(len)) : QString();
    zfile_fclose(file);

    QString error;
    if (!config->loadFromText(text, &error)) {
        const QByteArray bytes = error.toLocal8Bit();
        fprintf(stderr, "Unix Qt UI failed to parse runtime config: %s\n", bytes.constData());
        return false;
    }
    return true;
}

static int bridgeHandleLauncherResult(
    const WinUaeQtLauncherResult &result,
    struct uae_prefs *prefs,
    char *selectedConfigPath,
    size_t selectedConfigPathLen,
    int *exitCode)
{
    if (result.status == WinUaeQtLauncherStatus::StartRequested
        || result.status == WinUaeQtLauncherStatus::RestartRequested) {
        if (selectedConfigPath
            && selectedConfigPathLen > 0
            && !bridgeCopyPath(result.configPath, selectedConfigPath, selectedConfigPathLen)) {
            fprintf(stderr, "Unix Qt UI warning: selected config path is too long\n");
        }
        // Commit: reset prefs to defaults first so the merged config fully
        // defines the machine (win32 prefs_to_gui-style full replace).
        if (!applyWinUaeQtConfigToPrefs(result.config, prefs, true)) {
            fprintf(stderr, "Unix Qt UI failed: no preferences target available\n");
            if (exitCode) {
                *exitCode = 1;
            }
            return WINUAE_QT_LAUNCHER_ERROR;
        }
        if (result.status == WinUaeQtLauncherStatus::RestartRequested) {
            if (exitCode) {
                *exitCode = 0;
            }
            return WINUAE_QT_LAUNCHER_RESTART;
        }
        return result.hardReset ? WINUAE_QT_LAUNCHER_RESET : WINUAE_QT_LAUNCHER_START;
    }
    if (result.status == WinUaeQtLauncherStatus::QuitRequested) {
        if (exitCode) {
            *exitCode = 0;
        }
        return WINUAE_QT_LAUNCHER_QUIT;
    }
    if (result.status == WinUaeQtLauncherStatus::Error) {
        QByteArray error = result.error.toLocal8Bit();
        fprintf(stderr, "Unix Qt UI failed: %s\n", error.constData());
        if (exitCode) {
            *exitCode = result.exitCode ? result.exitCode : 1;
        }
        return WINUAE_QT_LAUNCHER_ERROR;
    }
    if (exitCode) {
        *exitCode = 0;
    }
    return WINUAE_QT_LAUNCHER_EXIT;
}

int winUaeQtLauncherArgumentsSpecifyConfig(int argc, char **argv)
{
    return winUaeQtArgumentsSpecifyConfig(bridgeArguments(argc, argv)) ? 1 : 0;
}

int winUaeQtLauncherInitialConfigPath(int argc, char **argv, char *path, size_t pathLen)
{
    if (path && pathLen > 0) {
        path[0] = 0;
    }
    const QString initialPath = winUaeQtInitialConfigPathFromArguments(bridgeArguments(argc, argv));
    if (initialPath.isEmpty()) {
        return 0;
    }
    return bridgeCopyPath(initialPath, path, pathLen) ? 1 : -1;
}

int runWinUaeQtLauncherForPrefs(int argc, char **argv, struct uae_prefs *prefs, int *exitCode)
{
    return runWinUaeQtLauncherForPrefsWithConfig(argc, argv, prefs, nullptr, 0, exitCode);
}

int runWinUaeQtLauncherForPrefsWithConfig(int argc, char **argv, struct uae_prefs *prefs, const char *initialConfigPath, int runtimeActions, int *exitCode)
{
    return runWinUaeQtLauncherForPrefsWithConfigPaths(
        argc,
        argv,
        prefs,
        initialConfigPath,
        nullptr,
        nullptr,
        0,
        runtimeActions,
        exitCode);
}

int runWinUaeQtLauncherForPrefsWithConfigPaths(
    int argc,
    char **argv,
    struct uae_prefs *prefs,
    const char *initialConfigPath,
    const char *displayConfigPath,
    char *selectedConfigPath,
    size_t selectedConfigPathLen,
    int runtimeActions,
    int *exitCode)
{
    if (selectedConfigPath && selectedConfigPathLen > 0) {
        selectedConfigPath[0] = 0;
    }
    const QString initialPath = initialConfigPath && initialConfigPath[0]
        ? QString::fromLocal8Bit(initialConfigPath)
        : QString();
    const QString displayPath = displayConfigPath && displayConfigPath[0]
        ? QString::fromLocal8Bit(displayConfigPath)
        : QString();
    bridgeApplyStyleSetting();
    WinUaeQtLauncherResult result = runWinUaeQtLauncherForConfig(
        argc,
        argv,
        initialPath,
        displayPath,
        bridgeHardwareProvider(prefs, runtimeActions != 0));
    return bridgeHandleLauncherResult(result, prefs, selectedConfigPath, selectedConfigPathLen, exitCode);
}

int runWinUaeQtLauncherForPrefsWithConfigSnapshot(
    int argc,
    char **argv,
    struct uae_prefs *prefs,
    const char *displayConfigPath,
    char *selectedConfigPath,
    size_t selectedConfigPathLen,
    int runtimeActions,
    int *exitCode)
{
    if (selectedConfigPath && selectedConfigPathLen > 0) {
        selectedConfigPath[0] = 0;
    }

    WinUaeQtConfig initialConfig;
    if (!bridgeConfigFromPrefs(prefs, &initialConfig)) {
        fprintf(stderr, "Unix Qt UI failed: could not snapshot runtime preferences\n");
        if (exitCode) {
            *exitCode = 1;
        }
        return WINUAE_QT_LAUNCHER_ERROR;
    }

    const QString displayPath = displayConfigPath && displayConfigPath[0]
        ? QString::fromLocal8Bit(displayConfigPath)
        : QString();
    bridgeApplyStyleSetting();
    WinUaeQtLauncherResult result = runWinUaeQtLauncherForConfig(
        argc,
        argv,
        initialConfig,
        displayPath,
        bridgeHardwareProvider(prefs, runtimeActions != 0));
    return bridgeHandleLauncherResult(result, prefs, selectedConfigPath, selectedConfigPathLen, exitCode);
}

int runWinUaeQtRuntimeFileDialog(int argc, char **argv, int shortcut, const char *initialPath, char *selectedPath, size_t selectedPathLen, int *exitCode)
{
    if (!selectedPath || selectedPathLen == 0) {
        if (exitCode) {
            *exitCode = 1;
        }
        return WINUAE_QT_LAUNCHER_ERROR;
    }
    selectedPath[0] = 0;

    const QString initial = initialPath && initialPath[0]
        ? QString::fromLocal8Bit(initialPath)
        : QString();
    bridgeApplyStyleSetting();
    const WinUaeQtRuntimeFileDialogResult result = runWinUaeQtRuntimeFileDialog(argc, argv, shortcut, initial);
    if (!result.accepted) {
        if (exitCode) {
            *exitCode = 0;
        }
        return WINUAE_QT_LAUNCHER_EXIT;
    }

    const QByteArray path = result.path.toLocal8Bit();
    if (size_t(path.size()) >= selectedPathLen) {
        fprintf(stderr, "Unix Qt UI failed: selected path is too long\n");
        if (exitCode) {
            *exitCode = 1;
        }
        return WINUAE_QT_LAUNCHER_ERROR;
    }
    memcpy(selectedPath, path.constData(), size_t(path.size()) + 1);
    if (exitCode) {
        *exitCode = 0;
    }
    return WINUAE_QT_LAUNCHER_START;
}

int runWinUaeQtMessageBox(int argc, char **argv, int flags, const char *message, int *exitCode)
{
    bridgeApplyStyleSetting();
    const int result = runWinUaeQtMessageBox(
        argc,
        argv,
        flags,
        message && message[0] ? QString::fromLocal8Bit(message) : QString());
    if (exitCode) {
        *exitCode = 0;
    }
    return result;
}

int runWinUaeQtDebuggerConsoleGetInput(int argc, char **argv, char *out, size_t outLen, int *exitCode)
{
    if (out && outLen > 0) {
        out[0] = 0;
    }
    QString command;
    bridgeApplyStyleSetting();
    const int result = runWinUaeQtDebuggerConsoleGetInput(
        argc,
        argv,
        &command,
        bridgePollDebuggerHostWindowEvents,
        nullptr);
    if (result < 0) {
        if (exitCode) {
            *exitCode = 0;
        }
        return result;
    }
    const QByteArray bytes = command.toLocal8Bit();
    if (!out || outLen == 0 || size_t(bytes.size()) >= outLen) {
        if (exitCode) {
            *exitCode = 1;
        }
        return -1;
    }
    memcpy(out, bytes.constData(), size_t(bytes.size()) + 1);
    if (exitCode) {
        *exitCode = 0;
    }
    return bytes.size();
}

void winUaeQtDebuggerProcessEvents(int debuggerActive)
{
    runWinUaeQtDebuggerProcessEvents(debuggerActive != 0);
}

void runWinUaeQtDebuggerConsoleWrite(const char *text)
{
    runWinUaeQtDebuggerConsoleWrite(text ? QString::fromLocal8Bit(text) : QString());
}

void runWinUaeQtDebuggerUpdateInfo(const char *text)
{
    runWinUaeQtDebuggerUpdateInfo(text ? QString::fromLocal8Bit(text) : QString());
}

void runWinUaeQtDebuggerConsoleClose(void)
{
    closeWinUaeQtDebuggerConsole();
}

void winUaeQtShutdown(void)
{
    shutdownWinUaeQtApplication();
}
