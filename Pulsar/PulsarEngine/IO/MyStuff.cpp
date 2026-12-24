#include <kamek.hpp>
#include <core/rvl/dvd/dvd.hpp>
#include <core/rvl/ipc/ipc.hpp>
#include <Settings/Settings.hpp>
#include <Settings/SettingsParam.hpp>
#include <Settings/SettingsBinary.hpp>
#include <IO/MyStuff.hpp>

extern "C" s32 DVDConvertPathToEntryNum2nd(const char* path); //2nd instruction of DVD::ConvertPathToEntryNum
extern "C" s32 IOSOpen2nd(const char* path, u32 mode); //2nd instruction of IOS::Open

namespace Pulsar {
namespace MyStuff {

//Where optpack.xml puts the folders on the disc
static const char folder1[] = "/MyStuff1/";
static const char folder2[] = "/MyStuff2/";
static const char folderCTGP[] = "/MyStuffCTGP/";

static const u32 maxPath = 0x80;
static u8 bootMode = MENUSETTING2_MYSTUFF_DISABLED; //until the settings are loaded

u32 GetMode() {
    u32 mode = bootMode;
    if(Settings::Mgr::IsLoaded()) mode = Settings::Mgr::Get().GetSettingValue(Settings::SETTINGSTYPE_MENU2, SETTINGMENU2_SCROLL_MYSTUFF);
    if(mode >= MENUSETTING2_MYSTUFF_COUNT) mode = MENUSETTING2_MYSTUFF_DISABLED;
    return mode;
}

static asm s32 GameLookup(register const char* path) {
    nofralloc
    stwu r1, -0x30(r1)
    b DVDConvertPathToEntryNum2nd
}

//Like IO::OpenFix: some launchers hook the first instruction
static asm s32 OpenFix(register const char* path, register u32 mode) {
    nofralloc
    stwu r1, -0x20(r1)
    b IOSOpen2nd
}

//Case insensitive like the disc's paths, start has to be lower case
static bool StartsWith(const char* path, const char* start) {
    for(; *start != '\0'; ++path, ++start) {
        char c = *path;
        if(c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if(c != *start) return false;
    }
    return true;
}

static s32 FindFile(const char* folder, const char* subFolder, const char* file) {
    char path[maxPath];
    if(strlen(folder) + strlen(subFolder) + strlen(file) >= maxPath) return -1;
    strcpy(path, folder);
    strcat(path, subFolder);
    strcat(path, file);
    return GameLookup(path);
}

static s32 FindInFolder(const char* folder, const char* path) {
    const char* name = path;
    for(const char* c = path; *c != '\0'; ++c) if(*c == '/') name = c + 1;
    if(*name == '\0') return -1;

    s32 entryNum = -1;
    if(StartsWith(path, "sound/strm/")) entryNum = FindFile(folder, "packmusic/", name);
    if(entryNum < 0) entryNum = FindFile(folder, "", path);
    if(entryNum < 0 && name != path) entryNum = FindFile(folder, "", name);
    return entryNum;
}

static s32 FindOwnFile(const char* path, u32 mode) {
    if(StartsWith(path, "binaries/") || StartsWith(path, "rel/")) return -1; //the pack's and the game's code
    const bool isSound = StartsWith(path, "sound/");

    s32 entryNum = -1;
    switch(mode) {
        case MENUSETTING2_MYSTUFF_MUSIC_1:
            if(!isSound) break;
        case MENUSETTING2_MYSTUFF_1:
        case MENUSETTING2_MYSTUFF_CTGP_1:
            entryNum = FindInFolder(folder1, path);
            break;
        case MENUSETTING2_MYSTUFF_MUSIC_2:
            if(!isSound) break;
        case MENUSETTING2_MYSTUFF_2:
        case MENUSETTING2_MYSTUFF_CTGP_2:
            entryNum = FindInFolder(folder2, path);
            break;
    }
    if(entryNum < 0 && isSound && (mode == MENUSETTING2_MYSTUFF_CTGP || mode == MENUSETTING2_MYSTUFF_CTGP_1 || mode == MENUSETTING2_MYSTUFF_CTGP_2)) {
        entryNum = FindInFolder(folderCTGP, path);
    }
    return entryNum;
}

//The boot screen is loaded before the settings are, so its mode is taken straight from the settings file (the current version of it only)
static void LoadBootMode() {
    static bool isLoaded = false;
    if(isLoaded) return;
    isLoaded = true;

    s32 fd = OpenFix("file/optpack/Settings.pul", 0); //Riivolution, whose modes start at 0
    if(fd < 0) fd = OpenFix("/shared2/Pulsar/optpack/Settings.pul", IOS::MODE_READ); //Dolphin
    if(fd < 0) return;
    alignas(0x20) u8 buffer[0x100];
    const s32 size = IOS::Read(fd, buffer, sizeof(buffer));
    IOS::Close(fd);

    const Settings::BinaryHeader& header = *reinterpret_cast<const Settings::BinaryHeader*>(buffer);
    if(size < 0x20 || header.magic != 'PULP' || header.version != 4) return;
    const u32 offset = header.offsets[Settings::SECTION_PAGES];
    if((offset & 3) != 0 || offset > size || offset + sizeof(Settings::PagesHolder) + sizeof(Settings::Page) * Settings::SETTINGSTYPE_MENU2 > size) return;
    const Settings::PagesHolder& pages = *reinterpret_cast<const Settings::PagesHolder*>(buffer + offset);
    if(pages.header.magic != Settings::PagesHolder::pageMagic || pages.pulsarPageCount <= Settings::SETTINGSTYPE_MENU2) return;
    bootMode = pages.pages[Settings::SETTINGSTYPE_MENU2].settings[SETTINGMENU2_SCROLL_MYSTUFF];
}

//Every file the game or the pack opens by its path goes through here
static s32 ConvertPathToEntryNum(const char* path) {
    const char* relPath = path;
    while(*relPath == '/') ++relPath;
    if(!Settings::Mgr::IsLoaded() && StartsWith(relPath, "boot/strap/")) LoadBootMode();

    const u32 mode = GetMode();
    if(mode != MENUSETTING2_MYSTUFF_DISABLED) {
        const s32 entryNum = FindOwnFile(relPath, mode);
        if(entryNum >= 0) return entryNum;
    }
    return GameLookup(path);
}
kmBranch(0x8015df4c, ConvertPathToEntryNum);

}//namespace MyStuff
}//namespace Pulsar
