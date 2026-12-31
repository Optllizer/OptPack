#include <kamek.hpp>
#include <core/rvl/OS/OS.hpp>
#include <core/rvl/OS/OSCache.hpp>
#include <core/rvl/dvd/dvd.hpp>
#include <core/rvl/arc/arc.hpp>
#include <core/rvl/MEM/MEMexpHeap.hpp>
#include <core/rvl/HBM/HBM.hpp>
#include <core/egg/Decomp.hpp>
#include <core/nw4r/ut/Misc.hpp>
#include <core/System/SystemManager.hpp>
#include <core/RK/RKSystem.hpp>
#include <MarioKartWii/Archive/ArchiveMgr.hpp>
#include <MarioKartWii/Archive/ArchiveHolder.hpp>
#include <MarioKartWii/Audio/AudioManager.hpp>
#include <MarioKartWii/Audio/GameAudioHeap.hpp>
#include <MarioKartWii/Audio/FileManager.hpp>
#include <MarioKartWii/Mii/MiiGroup.hpp>
#include <MarioKartWii/Scene/GameScene.hpp>
#include <MarioKartWii/Scene/RootScene.hpp>
#include <MarioKartWii/3D/GlobeMgr.hpp>
#include <MarioKartWii/System/HomeButton.hpp>
#include <MarioKartWii/UI/Section/SectionMgr.hpp>
#include <MarioKartWii/UI/Text/FontMgr.hpp>
#include <Settings/SettingsParam.hpp>
#include <IO/MyStuff.hpp>
#include <IO/FileCheck.hpp>
#include <IO/StartFiles.hpp>

extern "C" {
bool ArchiveMgrExecuteTask(ArchiveMgr* mgr, EGG::TaskThread::TaskFunction function, void* args); //80541c48: on the archive thread, back once it is done
//the fonts
bool ResFontSetResource(nw4r::ut::ResFont* font, void* brfnt); //800b28d0
void GameFontInit(Text::GameFont* font); //805d1214: a texture object for each of its sheets
void* GameNewArray(u32 size); //80229df0
void GXInvalidateTexAll(); //80171110
//the Mii parts
u8* MiiPartsLoader(); //800bc420, RFL::iGetLoader: 0x90 the parts' size, 0x94 where they are
void MiiPartsReadHeader(); //800bc810: where each kind of part begins
//the HOME menu
void* HomeMenuLoadFile(HomeMenuMgr* home, const char* path, EGG::Heap* heap, bool isPacked, u32* size); //8051d5e8
void HomeStopSounds(); //801770ac
void HomeDeleteSpeaker(void* speaker, int isFreeing); //801763a8, its destructor: ends its timers, and homeSpeaker is null then, so that a Wii Remote's late answer finds nothing
void OSCancelAlarm(void* alarm); //801a0964
s32 TPLBind(void* tpl); //801b7410
extern void* homeSpeaker; //80344930, its part for the Wii Remotes' speakers
extern u8* homeSound; //80344938: 0x1434c its archive, 0x146b4 and 0x146b8 its two files
extern u8* homeButton; //80344950, the menu itself
extern u8 homeRemoteTimers[]; //80344860, one for each Wii Remote: they run on for a second after the menu was closed
//the sound bank
void ArcPlayerStopAllSound(EGG::ArcPlayer* player); //80210fec
void* DisposeCallbackMgrGet(); //80090c00
void DisposeCallbackErase(void* mgr, void* callback); //80090d30
void* AudioFilesInit(nw4r::snd::SoundArchive* archive, nw4r::snd::SoundHeap* heap); //806feaa0
void AudioLoadControlsGroup(Audio::Manager* manager); //807175a0
u32 GameHeapSetType(Audio::GameHeap* heap, u32 type); //806fe084
}

namespace Pulsar {
namespace StartFiles {

static const u32 moreRoom = 0x400000; //what a file of the player's may have on top of the game's: a broken one mustn't ask for all there is

//The game's copies stay where they are for good. Their memory is given out once, at the game's start (later there is none to be had): as much as the largest file takes that
//the setting can bring
static u32 GetRoom(const char* path, s32 inUse, bool isPacked, u32 size, u32 end) { //size: of the one in use; end: what has to be behind it
    u32 room = size;
    for(u32 mode = MENUSETTING2_MYSTUFF_DISABLED; mode < MENUSETTING2_MYSTUFF_COUNT; ++mode) {
        const s32 entry = MyStuff::GetEntryNumFor(path, mode);
        if(entry == inUse) continue;
        const u32 other = FileCheck::GetSize(entry, isPacked);
        if(other > room && other <= size + moreRoom) room = other;
    }
    return nw4r::ut::RoundUp(room + end, 0x20);
}

//--- The fonts

static const u32 fontCount = FileCheck::fontCount;
static char fontPath[0x40]; //as the game asks for it: the Korean disc has Font_K.szs
static s32 fontEntry = -1; //whose are in use
static u32 fontRoom = 0;
static u16 textureCount[fontCount]; //the texture objects each font has room for
static void* texturesInUse = nullptr;
static volatile bool isLoadingFonts = false;
/*Dolphin knows a texture again by its address and some samples of its data: fonts with only a few letters changed could keep their old ones for a while. So each
change puts them 32 bytes further on, at one of four places*/
static const u32 placeCount = 4;
static u32 place = 0;

static u32 GetArchiveRoom(u8* packed) { //ArchiveFile::Decompress: how much memory any archive gets
    const u32 size = EGG::Decomp::getExpandSize(packed);
    if(!isLoadingFonts || fontPath[0] == '\0') return size;
    isLoadingFonts = false;
    fontEntry = DVD::ConvertPathToEntryNum(fontPath);
    fontRoom = GetRoom(fontPath, fontEntry, true, size, 0);
    return fontRoom + (placeCount - 1) * 0x20;
}
kmCall(0x80519530, GetArchiveRoom);

static ArchivesHolder* LoadFonts(ArchiveMgr& mgr, ArchiveSource type, EGG::Heap* heap, const char* name) { //RootScene::InitInstances
    isLoadingFonts = true;
    ArchivesHolder* fonts = mgr.LoadArchive(type, heap, name);
    isLoadingFonts = false;
    return fonts;
}
kmCall(0x80543988, LoadFonts);

static void* NewTextures(u32 size) { return texturesInUse != nullptr ? texturesInUse : GameNewArray(size); } //GameFont::Init
kmCall(0x805d123c, NewTextures);

static u32 GetSheetCount(const Text::GameFont& font) { return font.fontInfo->glyph->imageCount; }

static bool NeedsFonts() { return fontRoom != 0 && DVD::ConvertPathToEntryNum(fontPath) != fontEntry; }

static void* AllocPermanent(u32 size) { //memory that stays for good: the root scene's, else the system's
    void* block = EGG::Heap::alloc(size, 0x20, RootScene::sInstance->expHeapGroup.heaps[1]);
    if(block == nullptr) block = EGG::Heap::alloc(size, 0x20, RKSystem::mInstance.EGGSystem);
    if(block != nullptr) memset(block, 0, size);
    return block;
}

static bool SwitchFonts(s32 entry, EGG::Heap* heap) {
    u32 size;
    u8* data = FileCheck::Read(entry, true, fontRoom, heap, size);
    if(data == nullptr) return false;
    const bool isGood = FileCheck::IsGood(FileCheck::KIND_FONTS, fontPath, entry, data, size, heap);
    if(isGood) {
        for(u32 i = 0; i < fontCount; ++i) if(textureCount[i] == 0) textureCount[i] = GetSheetCount(*Text::FontMgr::sInstance->fonts[i]); //of the fonts in use: before the new ones lie over them
        ArchiveFile& file = ArchiveMgr::sInstance->archivesHolders[ARCHIVE_HOLDER_FONT]->archives[0];
        place = (place + 1) % placeCount;
        u8* fonts = static_cast<u8*>(file.rawArchive) + place * 0x20;
        memcpy(fonts, data, size);
        OS::DCStoreRange(fonts, size); //the letters are drawn from the memory
        ARC::InitHandle(fonts, &file.archive->handle);
        for(u32 i = 0; i < fontCount; ++i) { //the font objects stay: whoever has one has the new letters
            Text::GameFont& font = *Text::FontMgr::sInstance->fonts[i];
            font.resource = nullptr; //as its constructor leaves it
            font.fontInfo = nullptr;
            font.lastCharCode = 0;
            font.lastGlyphIndex = 0xFFFF;
            ResFontSetResource(&font, FileCheck::FindFont(file.archive->handle, i, size));
            const u32 sheets = GetSheetCount(font);
            if(sheets > textureCount[i]) {
                GX::TexObj* textures = static_cast<GX::TexObj*>(AllocPermanent(sheets * sizeof(GX::TexObj)));
                if(textures != nullptr) {
                    font.fontTexObjs = textures;
                    textureCount[i] = sheets;
                }
            }
            if(sheets > textureCount[i]) continue; //no memory for more texture objects (a few hundred bytes): too few for this font, so it keeps the ones it had
            texturesInUse = font.fontTexObjs;
            GameFontInit(&font);
            texturesInUse = nullptr;
        }
        fontEntry = entry;
    }
    EGG::Heap::free(data, heap);
    return isGood;
}

//--- The parts of the Miis. The game copies them out of their archive once and tells its Mii library where they are, which takes from there what a Mii needs when it is made

static const char miiPath[] = "/contents/RFLRes01.arc";
static s32 miiEntry = -1;
static u32 miiRoom = 0;
static bool areMiisOld = false; //the pictures that stay from scene to scene

static void* LoadMiiParts(const ArchiveMgr& mgr, u32 idx, const char* path, EGG::Heap* heap, u32* size, s32 alignment) { //MiiManager::Init, in place of ArchiveMgr::GetContentFileNewBuffer
    u32 partsSize = 0;
    const void* parts = mgr.contentArchives[idx].GetFile(path, &partsSize);
    if(parts == nullptr) return nullptr;
    miiEntry = DVD::ConvertPathToEntryNum(miiPath);
    const u32 room = GetRoom(miiPath, miiEntry, false, partsSize, 0); //an archive is a bit larger than what is in it
    void* copy = EGG::Heap::alloc(room, alignment, heap);
    if(copy == nullptr) return nullptr;
    miiRoom = room;
    memcpy(copy, parts, partsSize);
    *size = partsSize;
    return copy;
}
kmCall(0x80526df0, LoadMiiParts);

static bool NeedsMiiParts() { return miiRoom != 0 && DVD::ConvertPathToEntryNum(miiPath) != miiEntry; }

static bool SwitchMiiParts(s32 entry, EGG::Heap* heap) {
    u8* loader = MiiPartsLoader();
    if(loader == nullptr) return false;
    u32 size, length = 0;
    u8* data = FileCheck::Read(entry, false, miiRoom + 0x1000, heap, size);
    if(data == nullptr) return false;
    const u8* parts = FileCheck::FindMiiParts(data, size, length);
    const bool isGood = parts != nullptr && length <= miiRoom;
    if(isGood) {
        memcpy(*reinterpret_cast<void**>(loader + 0x94), parts, length);
        *reinterpret_cast<u32*>(loader + 0x90) = length;
        MiiPartsReadHeader();
        miiEntry = entry;
        areMiisOld = true;
    }
    EGG::Heap::free(data, heap);
    return isGood;
}

static void RedrawGroup(MiiGroup& group) {
    if(group.mii == nullptr) return;
    for(u32 i = 0; i < group.miiCount; ++i) {
        Mii* mii = group.mii[i];
        if(mii == nullptr) continue;
        group.mii[i] = nullptr; //or it would be deleted first
        group.AddMii(i, mii);
    }
}

void RedrawMiis() { //the players of this console, and everybody of a room: drawn once, for all the scenes after that
    if(!areMiisOld || GameScene::GetCurrent()->id == SCENE_ID_RACE) return; //a race hasn't the light that the menus draw them with: when the next menu begins
    areMiisOld = false;
    SectionParams* params = SectionMgr::sInstance->sectionParams;
    if(params == nullptr) return;
    RedrawGroup(params->playerMiis);
    RedrawGroup(params->localPlayerMiis);
}

/*--- The HOME menu. The game makes it once, and its library has no way to end it. But all it makes lies in one block of memory that it was given for that, and while the menu is closed only
its timers and its sound know of it from outside. So the timers are stopped, and it is made once more in the same block, from the new files*/

struct HomeFile {
    char path[0x24];
    u8* data;
    u32 room;
    s32 entry;
    FileCheck::Kind kind;
    bool isPacked;
};
enum { HOME_LAYOUT, HOME_SPEAKER, HOME_TEXTS, HOME_CONFIG, HOME_ICON, HOME_SOUND, HOME_COUNT }; //in the order of HomeMenuMgr's constructor
static HomeFile homeFiles[HOME_COUNT];
static u32 homeCount = 0;

/*The game also loads /contents/HomeButton.arc and HomeButtonSe.arc there (2.4 MB of MEM2), which nothing ever asks for: the menu is made from the files in /hbm. And as My Stuff
gives a file of the player's by its name, a HomeButtonSe.arc of the player's took the place of both: a broken one stopped the game at its start, in ArchiveFile::Load*/
kmWrite32(0x8051d714, 0x60000000); //HomeMenuMgr::__ct: ArchiveMgr::LoadContentArchive(1)
kmWrite32(0x8051d724, 0x60000000); //and (2)

static u32 GetHomeRoom(u32 size, bool isPacked) { return isPacked ? size : nw4r::ut::RoundUp(size, 0x20); } //what the game asks for: not a byte more may be written there
static u32 GetHomeEnd(FileCheck::Kind kind) { return kind == FileCheck::KIND_HOMETEXTS || kind == FileCheck::KIND_HOMECONFIG ? 2 : 0; } //the texts end with a zero, which isn't in the file

static void* LoadHomeFile(HomeMenuMgr* home, const char* path, EGG::Heap* heap, bool isPacked, u32* size) { //HomeMenuMgr's constructor
    const bool isKept = homeCount < HOME_COUNT && strlen(path) < sizeof(homeFiles[0].path); //without all of them it stays as it is
    const s32 entry = DVD::ConvertPathToEntryNum(path);
    /*A larger place is made before the game loads the file into one of its own, which is given back: then nothing is left of that but free memory behind the larger one. And it is given
    back empty. At its start the game counts on memory that nobody has used yet: the network's Controller never sets its currentSub, and with the menu's pictures in there the game
    crashed at its first menu*/
    const FileCheck::Kind kind = FileCheck::GetKind(path);
    const u32 inUse = FileCheck::GetSize(entry, isPacked);
    const u32 room = isKept && inUse != 0 ? GetRoom(path, entry, isPacked, inUse, GetHomeEnd(kind)) : 0;
    u8* larger = nullptr;
    if(room > GetHomeRoom(inUse, isPacked)) larger = EGG::Heap::alloc<u8>(room, 0x20, heap);
    u32 ownSize = 0;
    u8* data = static_cast<u8*>(HomeMenuLoadFile(home, path, heap, isPacked, &ownSize));
    if(size != nullptr) *size = ownSize;
    if(larger != nullptr && (data == nullptr || ownSize > room)) {
        EGG::Heap::free(larger, heap);
        larger = nullptr;
    }
    if(data == nullptr || !isKept) return data;
    HomeFile& file = homeFiles[homeCount++];
    strcpy(file.path, path);
    file.isPacked = isPacked;
    file.kind = kind;
    file.entry = entry;
    file.room = GetHomeRoom(ownSize, isPacked);
    if(larger != nullptr) {
        memcpy(larger, data, ownSize);
        memset(larger + ownSize, 0, room - ownSize);
        memset(data, 0, file.room);
        EGG::Heap::free(data, heap);
        data = larger;
        file.room = room;
    }
    else if(GetHomeEnd(kind) != 0) memset(data + ownSize, 0, file.room - ownSize);
    file.data = data;
    return data;
}
kmCall(0x8051d744, LoadHomeFile);
kmCall(0x8051d760, LoadHomeFile);
kmCall(0x8051d77c, LoadHomeFile);
kmCall(0x8051d798, LoadHomeFile);
kmCall(0x8051d7bc, LoadHomeFile);
kmCall(0x8051d828, LoadHomeFile);

static bool NeedsHome() {
    const HomeMenuMgr* home = HomeMenuMgr::sInstance;
    if(home == nullptr || homeCount != HOME_COUNT || home->isActive) return false;
    for(u32 i = 0; i < HOME_COUNT; ++i) if(DVD::ConvertPathToEntryNum(homeFiles[i].path) != homeFiles[i].entry) return true;
    return false;
}

static bool ReplaceHomeFile(u32 idx, s32 entry, EGG::Heap* heap, u32& size) { //false: it is no good, and the game's copy is as it was
    HomeFile& file = homeFiles[idx];
    u8* data = FileCheck::Read(entry, file.isPacked, file.room - GetHomeEnd(file.kind), heap, size);
    if(data == nullptr) return false;
    const bool isGood = FileCheck::IsGood(file.kind, file.path, entry, data, size, heap);
    if(isGood) {
        memcpy(file.data, data, size);
        memset(file.data + size, 0, file.room - size);
        OS::DCStoreRange(file.data, file.room);
        file.entry = entry;
    }
    EGG::Heap::free(data, heap);
    return isGood;
}

static bool RenewHomeFile(u32 idx, EGG::Heap* heap, u32& size) {
    for(u32 tries = 0; tries < 2; ++tries) { //once more when the player's was refused: the game's then
        const s32 entry = DVD::ConvertPathToEntryNum(homeFiles[idx].path);
        if(entry == homeFiles[idx].entry && idx != HOME_LAYOUT) return false; //the layout's textures were changed when the menu was made from it: always a fresh one
        if(ReplaceHomeFile(idx, entry, heap, size)) return true;
        MyStuff::Refuse(entry);
    }
    return false;
}

static void SwitchHome(EGG::Heap* heap) {
    u32 size;
    if(!RenewHomeFile(HOME_LAYOUT, heap, size)) return; //not even the game's own could be read: the menu stays as it is
    HomeMenuMgr& home = *HomeMenuMgr::sInstance;
    HomeStopSounds();
    if(homeSpeaker != nullptr) HomeDeleteSpeaker(homeSpeaker, 0); //made again with the menu
    const u32 timers = *reinterpret_cast<const char*>(0x80000003) == 'K' ? 0x468 : 0x418; //the Korean game has a newer version of the library
    for(u32 i = 0; i < 9; ++i) OSCancelAlarm(homeButton + timers + i * 0x30); //one that doesn't run is left as it is
    for(u32 i = 0; i < 4; ++i) OSCancelAlarm(homeRemoteTimers + i * 0x30);
    MEM::DestroyExpHeap(static_cast<MEM::HeapHandle>(home.dataInfo.mem));
    for(u32 i = HOME_LAYOUT + 1; i < HOME_COUNT; ++i) {
        if(!RenewHomeFile(i, heap, size)) continue;
        if(i == HOME_CONFIG) home.dataInfo.configBufSize = size;
        else if(i == HOME_ICON) TPLBind(homeFiles[i].data);
    }
    if(homeSound != nullptr) { //as HBM::CreateSound does it
        static const char* const names[] = { "wt\\HomeButtonSe.wt", "wt\\HomeButtonSe.pcm" };
        ARC::Handle& archive = *reinterpret_cast<ARC::Handle*>(homeSound + 0x1434c);
        ARC::InitHandle(homeFiles[HOME_SOUND].data, &archive);
        for(u32 i = 0; i < 2; ++i) {
            ARC::FileInfo info;
            if(ARC::Open(&archive, names[i], &info)) *reinterpret_cast<void**>(homeSound + 0x146b4 + i * 4) = ARC::GetStartAddrInMem(&info);
        }
    }
    HBM::Create(&home.dataInfo);
    HBM::SetAdjustFlag(SystemManager::sInstance->isWideScreen != 0);
}

//--- The sound bank

static const char soundPath[] = "/sound/revo_kart.brsar";
static bool isSoundOpen = false;

static bool NeedsSound() { return MyStuff::GetSoundArchiveEntry() >= 0 && DVD::ConvertPathToEntryNum(soundPath) != MyStuff::GetSoundArchiveEntry(); }

static void OpenSound(void*) { //as Audio::Manager::OpenBRSAR, which doesn't say whether it worked
    EGG::ArcPlayer* player = Audio::Manager::sInstance;
    isSoundOpen = player->OpenArchive(soundPath, nullptr, 1, nullptr) != nullptr;
}

static void CloseSound() { //and gives back all that came out of it: EGG::ExpAudioMgr kept the heap's state right before it opened the bank, as its level 1
    Audio::Manager* manager = Audio::Manager::sInstance;
    static_cast<EGG::ArcPlayer*>(manager)->CloseArchive();
    static_cast<EGG::SoundHeapMgr*>(manager)->LoadState(1);
    *reinterpret_cast<void**>(&manager->sound3DManager.sound3DParamPool) = nullptr; //its free blocks lay in there: the next bank's are only added to the ones it has
    MyStuff::NoteSoundArchiveAgain();
}

static void SwitchSound() {
    Audio::Manager* manager = Audio::Manager::sInstance;
    EGG::ArcPlayer* player = manager;
    ArcPlayerStopAllSound(player);
    OS::SleepTicks(20 * (OS::GetTimerClock() / 1000)); //the sound thread's own round
    DisposeCallbackErase(DisposeCallbackMgrGet(), reinterpret_cast<u8*>(player->soundArchivePlayer->fileManager) + 4); //Audio::FileManager: AudioFilesInit tells of it again
    CloseSound();
    ArchiveMgrExecuteTask(ArchiveMgr::sInstance, &OpenSound, nullptr);
    if(!isSoundOpen) { //the player's is no good: the game's
        MyStuff::Refuse(MyStuff::GetSoundArchiveEntry());
        CloseSound();
        ArchiveMgrExecuteTask(ArchiveMgr::sInstance, &OpenSound, nullptr);
    }
    player->soundArchivePlayer->fileManager = static_cast<nw4r::snd::detail::SoundArchivePlayer_FileManager*>(
        AudioFilesInit(player->dvdSoundArchiveptr, &static_cast<EGG::SoundHeapMgr*>(manager)->heap));
    AudioLoadControlsGroup(manager); //the sounds that are always there
}

//--- When

/*The start. With My Stuff on, the game opens the player's files itself then, and one that is no good would stop it. So the player's is looked at when the game asks for such a file
for the first time: that is right before it opens it. One that isn't good is refused, and the game gets its own. On the main and the archive thread, one after the other*/
static bool isStarted = false; //the first scene is there: from then on Switch looks at every file it takes

void NoteLookup(const char* path) {
    if(isStarted) return;
    const FileCheck::Kind kind = FileCheck::GetKind(path);
    if(kind == FileCheck::KIND_NONE) return;
    if(isLoadingFonts && fontPath[0] == '\0' && kind == FileCheck::KIND_FONTS && strlen(path) < sizeof(fontPath)) strcpy(fontPath, path);
    static s32 seen[9]; //the fonts, the Mii parts, the sound bank and the HOME menu's six
    static volatile u32 seenCount = 0;
    const s32 entry = MyStuff::GetOwnEntry(path);
    if(entry < 0) return;
    for(u32 i = 0; i < seenCount; ++i) if(seen[i] == entry) return;
    const int level = OS::DisableInterrupts();
    if(seenCount < sizeof(seen) / sizeof(seen[0])) {
        seen[seenCount] = entry;
        ++seenCount;
    }
    OS::RestoreInterrupts(level);
    if(FileCheck::IsGoodFile(kind, path, entry, RootScene::sInstance->expHeapGroup.heaps[1])) return;
    MyStuff::Refuse(entry);
    OS::Report("Pulsar: My Stuff: %s is broken: the game's own instead\n", path);
}

bool NeedsSwitch() { return NeedsFonts() || NeedsMiiParts() || NeedsHome() || NeedsSound(); }

static void SwitchFiles(void*) { //the archive thread, where the game reads its archives: a disc that can't be read is told as always
    EGG::Heap* heap = GameScene::GetCurrent()->structsHeaps.heaps[1];
    if(NeedsFonts()) {
        const s32 entry = DVD::ConvertPathToEntryNum(fontPath);
        if(!SwitchFonts(entry, heap)) MyStuff::Refuse(entry);
    }
    if(NeedsMiiParts()) {
        const s32 entry = DVD::ConvertPathToEntryNum(miiPath);
        if(!SwitchMiiParts(entry, heap)) MyStuff::Refuse(entry);
    }
    if(NeedsHome()) SwitchHome(heap);
    if(NeedsSound()) {
        const s32 entry = DVD::ConvertPathToEntryNum(soundPath);
        if(!FileCheck::IsSoundBank(entry)) MyStuff::Refuse(entry);
    }
}

void Switch() {
    isStarted = true;
    if(!NeedsSwitch()) return;
    ArchiveMgrExecuteTask(ArchiveMgr::sInstance, &SwitchFiles, nullptr);
    if(NeedsFonts() || NeedsMiiParts()) ArchiveMgrExecuteTask(ArchiveMgr::sInstance, &SwitchFiles, nullptr); //a file of the player's was refused: the game's then
    GXInvalidateTexAll();
    if(NeedsSound()) SwitchSound();
    OS::Report("Pulsar: My Stuff: fonts %d, Mii parts %d, HOME menu %d, sound bank %d\n", fontEntry, miiEntry, homeFiles[HOME_LAYOUT].entry, MyStuff::GetSoundArchiveEntry());
}

static u32 StartScene(Audio::GameHeap* heap, u32 type) {
    Switch();
    return GameHeapSetType(heap, type);
}
kmCall(0x805551a0, StartScene); //MenuScene::CreateAndInitInstances
kmCall(0x805542a4, StartScene); //RaceScene::CreateAndInitInstances, a battle
kmCall(0x805542bc, StartScene); //RaceScene::CreateAndInitInstances, a race

static GlobeMgr* StartGlobe() { //GlobeScene::CreateAndInitInstances
    Switch();
    return GlobeMgr::CreateInstance();
}
kmCall(0x805539dc, StartGlobe);

}//namespace StartFiles
}//namespace Pulsar
