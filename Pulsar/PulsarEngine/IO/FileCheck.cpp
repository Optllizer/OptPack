#include <kamek.hpp>
#include <core/rvl/dvd/dvd.hpp>
#include <core/rvl/RFL/RFL.hpp>
#include <core/egg/Decomp.hpp>
#include <core/nw4r/ut/Misc.hpp>
#include <Settings/SettingsParam.hpp>
#include <IO/MyStuff.hpp>
#include <IO/FileCheck.hpp>

namespace Pulsar {
namespace FileCheck {

static const u32 packedMagic = 0x59617A; //"Yaz", whatever comes after it, as in EGG::Decomp::getExpandSize
static const u32 archiveMagic = 0x55AA382D, soundBankMagic = 0x52534152, pictureMagic = 0x0020AF30; //U8, RSAR, TPL
static const u32 fontMagic = 0x52464E54, infoMagic = 0x46494E46, lettersMagic = 0x54474C50, widthsMagic = 0x43574448, mapMagic = 0x434D4150, groupsMagic = 0x474C4752; //RFNT, FINF, TGLP, CWDH, CMAP, GLGR
static const u32 layoutMagic = 0x524C5954, animationMagic = 0x524C414E, songMagic = 0x4D546864, picturesMagic = 0x74786C31; //RLYT, RLAN, MThd, txl1
static const u32 largest = 0x1000000;

static u32 GetWord(const void* data) { return *static_cast<const u32*>(data); }
static u32 GetHalf(const void* data) { return *static_cast<const u16*>(data); }

static bool EndsWith(const char* text, const char* end) {
    const u32 length = strlen(text), endLength = strlen(end);
    return length >= endLength && strcmp(text + length - endLength, end) == 0;
}

Kind GetKind(const char* path) {
    if(strstr(path, "/UI/Font") != nullptr) return KIND_FONTS;
    if(strstr(path, "/RFLRes01.arc") != nullptr) return KIND_MIIPARTS;
    if(strstr(path, "/revo_kart.brsar") != nullptr) return KIND_SOUNDBANK;
    if(strstr(path, "/hbm/") == nullptr) return KIND_NONE;
    if(EndsWith(path, ".szs")) return KIND_HOMELAYOUT;
    if(EndsWith(path, "/SpeakerSe.arc")) return KIND_HOMESPEAKER;
    if(EndsWith(path, ".arc")) return KIND_HOMESOUNDS;
    if(EndsWith(path, ".csv")) return KIND_HOMETEXTS;
    if(EndsWith(path, ".txt")) return KIND_HOMECONFIG;
    if(EndsWith(path, ".tpl")) return KIND_HOMEICON;
    return KIND_NONE;
}

static bool IsWhole(const u8* file, u32 size) { //a packed file, followed to its end: unpacking one that was only copied in part gives anything, and one that gives more than it says writes past its memory
    const u32 length = GetWord(file + 4);
    u32 from = 0x10, made = 0;
    while(made < length) {
        if(from >= size) return false;
        u32 flags = file[from];
        ++from;
        for(u32 i = 0; i < 8 && made < length; ++i, flags <<= 1) {
            if((flags & 0x80) != 0) {
                ++from;
                ++made;
                continue;
            }
            if(from + 2 > size) return false;
            const u32 distance = ((file[from] & 0xF) << 8 | file[from + 1]) + 1;
            u32 count = file[from] >> 4;
            from += 2;
            if(distance > made) return false;
            if(count != 0) count += 2;
            else {
                if(from >= size) return false;
                count = file[from] + 0x12;
                ++from;
            }
            made += count;
        }
    }
    return from <= size && made == length;
}

u32 GetSize(s32 entry, bool isPacked) {
    DVD::FileInfo info;
    if(entry < 0 || !DVD::FastOpen(entry, &info)) return 0;
    u32 size = info.length;
    if(isPacked) {
        alignas(0x20) u32 start[8];
        const bool isRead = size >= sizeof(start) && DVD::ReadPrio(&info, start, sizeof(start), 0, 2) == sizeof(start); //the game stops for good when asked for more than there is
        size = isRead && start[0] >> 8 == packedMagic ? start[1] : 0;
    }
    DVD::Close(&info);
    return size;
}

void Free(u8* data, u32 size, EGG::Heap* heap) {
    memset(data, 0, size);
    EGG::Heap::free(data, heap);
}

u8* Read(s32 entry, bool isPacked, u32 most, EGG::Heap* heap, u32& size) {
    DVD::FileInfo info;
    size = 0;
    if(entry < 0 || !DVD::FastOpen(entry, &info)) return nullptr;
    size = info.length;
    const u32 readSize = nw4r::ut::RoundUp(size, 0x20);
    u8* file = nullptr;
    if(size != 0) file = EGG::Heap::alloc<u8>(readSize, -0x20, heap);
    const bool isRead = file != nullptr && DVD::ReadPrio(&info, file, readSize, 0, 2) >= static_cast<s32>(size);
    DVD::Close(&info);
    u8* data = nullptr;
    if(isRead && !isPacked && size <= most) data = file;
    else if(isRead && isPacked && size > 0x10 && GetWord(file) >> 8 == packedMagic && IsWhole(file, size)) {
        size = EGG::Decomp::getExpandSize(file);
        if(size <= most) data = EGG::Heap::alloc<u8>(nw4r::ut::RoundUp(size, 0x20), -0x20, heap);
        if(data != nullptr) EGG::Decomp::decodeSZS(file, data);
    }
    if(file != nullptr && file != data) Free(file, readSize, heap);
    return data;
}

static bool IsArchive(const u8* data, u32 size) { //with all of its names and files in it: one that was only copied in part still has its list of them
    if(size < 0x40 || GetWord(data) != archiveMagic) return false;
    const u32 nodesAt = GetWord(data + 4), listSize = GetWord(data + 8);
    if(nodesAt < 0x20 || nodesAt % 4 != 0 || nodesAt > size - 0xC || listSize > size - nodesAt) return false;
    const u32* nodes = reinterpret_cast<const u32*>(data + nodesAt); //of each: a folder (8 bits) and where its name is, where the file is, its size; of a folder: the one around it, its end
    const u32 count = nodes[2];
    if(count < 2 || count > listSize / 0xC) return false;
    for(u32 i = 1; i < count; ++i) {
        const u32* node = nodes + i * 3;
        if((node[0] & 0xFFFFFF) >= listSize - count * 0xC) return false;
        if((node[0] >> 24) != 0) {
            if(node[2] <= i || node[2] > count) return false;
        }
        else if(node[2] != 0 && (node[1] > size || node[2] > size - node[1])) return false;
    }
    return true;
}

static bool IsFont(const u8* font, u32 size) { //what ResFont::SetResource asks for (IsValidBinaryFile, and only blocks that Rebuild knows): a font that it refuses stops the game
    if(size < 0x20 || GetWord(font) != fontMagic || GetHalf(font + 4) != 0xFEFF || (GetHalf(font + 6) != 0x104 && GetHalf(font + 6) != 0x102) || GetWord(font + 8) < 0x20) return false;
    bool hasInfo = false, hasLetters = false;
    u32 at = GetHalf(font + 12);
    for(u32 i = GetHalf(font + 14); i > 0; --i) {
        if(at > size - 8) return false;
        const u32 kind = GetWord(font + at), blockSize = GetWord(font + at + 4);
        const u32 least = kind == infoMagic || kind == lettersMagic ? 0x20 : 0x14; //Rebuild writes into that much of it
        if(blockSize < 8 || blockSize > size || least > size - at) return false;
        if(kind == infoMagic) hasInfo = GetWord(font + at + 0x10) < size; //where the letters are
        else if(kind == lettersMagic) hasLetters = true;
        else if(kind != widthsMagic && kind != mapMagic && kind != groupsMagic) return false;
        at += blockSize;
    }
    return hasInfo && hasLetters;
}

const char* GetFontName(u32 idx) {
    static const char* const names[fontCount] = { "tt_kart_font_rodan_ntlg_pro_b.brfnt", "kart_kanji_font.brfnt", "tt_kart_extension_font.brfnt", "indicator_font.brfnt",
        "mario_font_number_red.brfnt", "mario_font_number_blue.brfnt" };
    return idx == 1 && *reinterpret_cast<const char*>(0x80000003) == 'K' ? "kart_font_korea.brfnt" : names[idx];
}

void* FindFont(ARC::Handle& archive, u32 idx, u32 size) {
    const s32 entry = ARC::ConvertPathToEntrynum(&archive, GetFontName(idx));
    ARC::FileInfo info;
    if(entry < 0 || !ARC::FastOpen(&archive, entry, &info) || info.startOffset > size || info.length > size - info.startOffset) return nullptr;
    void* font = ARC::GetStartAddrInMem(&info);
    return IsFont(static_cast<const u8*>(font), info.length) ? font : nullptr;
}

const u8* FindMiiParts(u8* data, u32 size, u32& length) {
    static const u32 kindCount = 18;
    ARC::Handle archive;
    ARC::FileInfo info;
    if(!IsArchive(data, size) || !ARC::InitHandle(data, &archive)) return nullptr;
    const s32 idx = ARC::ConvertPathToEntrynum(&archive, RFL::GetArcFilePath());
    if(idx < 0 || !ARC::FastOpen(&archive, idx, &info) || info.length < 4 + kindCount * 4) return nullptr;
    const u8* parts = static_cast<const u8*>(ARC::GetStartAddrInMem(&info));
    const u32* starts = reinterpret_cast<const u32*>(parts + 4); //after how many kinds there are, and a version
    if(GetHalf(parts) < kindCount) return nullptr;
    for(u32 i = 0; i < kindCount; ++i) if(starts[i] >= info.length) return nullptr;
    length = info.length;
    return parts;
}

static bool IsPicture(const u8* data, u32 size) { //with all of its first picture, the one that is shown. Of any others only that they are in there: TPLBind writes into each
    static const u8 bits[] = { 4, 8, 8, 16, 16, 16, 32, 0, 4, 8, 16, 0, 0, 0, 4 }; //of a pixel, in each of the console's kinds of textures
    if(size < 0x40 || GetWord(data) != pictureMagic) return false;
    const u32 count = GetWord(data + 4), list = GetWord(data + 8);
    if(count == 0 || count > 0x1000 || list % 4 != 0 || list > size - 8 || count > (size - list) / 8) return false;
    for(u32 i = 0; i < count; ++i) { //where each is described, and its colors
        const u32 picture = GetWord(data + list + i * 8), colors = GetWord(data + list + i * 8 + 4);
        if(picture % 4 != 0 || picture > size - 0x24 || colors % 4 != 0 || colors > size - 0xC) return false;
    }
    const u32 at = GetWord(data + list);
    if(at == 0) return false;
    const u32 height = GetHalf(data + at), width = GetHalf(data + at + 2), format = GetWord(data + at + 4), pixels = GetWord(data + at + 8);
    if(height == 0 || width == 0 || height > 1024 || width > 1024 || format >= sizeof(bits) || bits[format] == 0) return false;
    return pixels < size && width * height * bits[format] / 8 <= size - pixels;
}

static bool IsSameName(const char* a, const char* b) { //whatever the letters' case, as in the game's own lookup
    for(;; ++a, ++b) {
        const char x = *a >= 'A' && *a <= 'Z' ? *a + ('a' - 'A') : *a, y = *b >= 'A' && *b <= 'Z' ? *b + ('a' - 'A') : *b;
        if(x != y) return false;
        if(x == '\0') return true;
    }
}

static bool HasPicture(ARC::Handle& own, const char* name) { //the menu looks nowhere else
    const u32* nodes = reinterpret_cast<const u32*>(own.nodes);
    const s32 folder = ARC::ConvertPathToEntrynum(&own, "arc/timg");
    if(folder < 0 || (nodes[folder * 3] >> 24) == 0) return false;
    for(u32 i = folder + 1; i < nodes[folder * 3 + 2]; ++i) {
        if((nodes[i * 3] >> 24) != 0 || !IsSameName(own.fstStringPtr + (nodes[i * 3] & 0xFFFFFF), name)) continue;
        ARC::FileInfo info;
        return ARC::FastOpen(&own, i, &info) && IsPicture(static_cast<const u8*>(ARC::GetStartAddrInMem(&info)), info.length);
    }
    return false;
}

static bool HasPicturesOf(ARC::Handle& own, const u8* layout, u32 size) { //the pictures that a layout names: the menu takes each of them without a look, and TPLBind stops the game for one that is none
    u32 at = GetHalf(layout + 12);
    for(u32 i = GetHalf(layout + 14); i > 0; --i) {
        if(at > size - 8) return false;
        const u32 blockSize = GetWord(layout + at + 4);
        if(blockSize < 8 || blockSize > size) return false;
        if(GetWord(layout + at) == picturesMagic) {
            if(at > size - 0xC) return false;
            const u8* list = layout + at + 0xC; //of each: where its name is from here on, and 4 bytes more
            const u32 count = GetHalf(layout + at + 8), listSize = size - at - 0xC;
            if(count > listSize / 8) return false;
            for(u32 j = 0; j < count; ++j) {
                const u32 name = GetWord(list + j * 8);
                if(name >= listSize || !HasPicture(own, reinterpret_cast<const char*>(list + name))) return false;
            }
        }
        at += blockSize;
    }
    return true;
}

static bool HasAllOf(ARC::Handle& own, const ARC::Handle& model) { //every file that the game's own archive has: it asks for them by their names. Not the pictures: only the layouts name those
    char path[0x80];
    u32 folderEnds[8], lengths[8], depth = 0; //of the folder around the file, of that one's, ...
    folderEnds[0] = model.entryNum;
    lengths[0] = 0;
    const u32* nodes = reinterpret_cast<const u32*>(model.nodes);
    for(u32 i = 1; i < model.entryNum; ++i) {
        while(i >= folderEnds[depth]) --depth;
        const char* name = model.fstStringPtr + (nodes[i * 3] & 0xFFFFFF);
        const u32 length = strlen(name);
        if(lengths[depth] + length + 2 > sizeof(path)) return false;
        strcpy(path + lengths[depth], name);
        if((nodes[i * 3] >> 24) != 0) {
            if(depth + 1 == sizeof(folderEnds) / sizeof(folderEnds[0])) return false;
            ++depth;
            folderEnds[depth] = nodes[i * 3 + 2];
            lengths[depth] = lengths[depth - 1] + length + 1;
            path[lengths[depth] - 1] = '/';
            continue;
        }
        if(EndsWith(name, ".tpl")) continue;
        const bool isSong = EndsWith(name, ".mid"), isLayout = EndsWith(name, ".brlyt");
        const s32 entry = ARC::ConvertPathToEntrynum(&own, path);
        ARC::FileInfo info;
        if(entry < 0 || !ARC::FastOpen(&own, entry, &info)) {
            if(isSong) continue; //the menu plays one that isn't there as silence
            return false;
        }
        const u32 magic = isLayout ? layoutMagic : EndsWith(name, ".brlan") ? animationMagic : isSong ? songMagic : 0;
        const u8* data = static_cast<const u8*>(ARC::GetStartAddrInMem(&info));
        if(magic != 0 && (info.length < 0x10 || GetWord(data) != magic)) return false;
        if(isLayout && !HasPicturesOf(own, data, info.length)) return false;
        if(EndsWith(name, ".brfnt") && !IsFont(data, info.length)) return false;
    }
    return true;
}

static bool HasNumbersOf(const ARC::Handle& own, const ARC::Handle& model) { //the Wii Remotes' sounds: the menu asks for them by their numbers and takes whatever comes back. An empty one is silence
    const u32* nodes = reinterpret_cast<const u32*>(own.nodes);
    for(u32 i = 1; i < model.entryNum; ++i) if(i >= own.entryNum || (nodes[i * 3] >> 24) != 0) return false;
    return true;
}

//home.csv: UTF-16, each text between quotes. The menu only counts the quotes: with fewer than it has room for, some of its texts are nowhere
static u32 CountQuotes(const u8* texts, u32 size) {
    u32 count = 0;
    for(u32 i = 0; i + 1 < size && GetHalf(texts + i) != 0; i += 2) if(GetHalf(texts + i) == '"') ++count;
    return count;
}

//config.txt: the names of the layout and of its animations, then which of them are shown, with commas between them. The names have to be those that HasAllOf saw
static bool IsConfig(const u8* own, u32 ownSize, const u8* model, u32 modelSize) {
    u32 commas = 0, modelCommas = 0;
    for(u32 i = 0; i < modelSize; ++i) if(model[i] == ',') ++modelCommas;
    for(u32 i = 0; i < ownSize; ++i) {
        if(commas < 2 && (i >= modelSize || own[i] != model[i])) return false;
        if(own[i] == ',') ++commas;
    }
    return commas >= 2 && commas == modelCommas;
}

bool IsGood(Kind kind, const char* path, s32 entry, u8* data, u32 size, EGG::Heap* heap) {
    const s32 modelEntry = MyStuff::GetEntryNumFor(path, MENUSETTING2_MYSTUFF_DISABLED);
    if(entry == modelEntry) return true; //the game's own
    u32 modelSize;
    if(kind == KIND_MIIPARTS) return FindMiiParts(data, size, modelSize) != nullptr;
    if(kind == KIND_HOMEICON) return IsPicture(data, size);
    const bool isArchive = kind == KIND_FONTS || kind == KIND_HOMELAYOUT || kind == KIND_HOMESOUNDS || kind == KIND_HOMESPEAKER;
    ARC::Handle archive;
    if(isArchive && (!IsArchive(data, size) || !ARC::InitHandle(data, &archive))) return false;
    if(kind == KIND_FONTS) {
        for(u32 i = 0; i < fontCount; ++i) if(FindFont(archive, i, size) == nullptr) return false;
        return true;
    }
    u8* model = Read(modelEntry, kind == KIND_HOMELAYOUT, largest, heap, modelSize);
    if(model == nullptr) return false;
    bool isGood = false;
    if(kind == KIND_HOMETEXTS) isGood = CountQuotes(data, size) == CountQuotes(model, modelSize);
    else if(kind == KIND_HOMECONFIG) isGood = IsConfig(data, size, model, modelSize);
    else {
        ARC::Handle modelArchive;
        isGood = ARC::InitHandle(model, &modelArchive) && (kind == KIND_HOMESPEAKER ? HasNumbersOf(archive, modelArchive) : HasAllOf(archive, modelArchive));
    }
    Free(model, nw4r::ut::RoundUp(modelSize, 0x20), heap);
    return isGood;
}

bool IsSoundBank(s32 entry) {
    DVD::FileInfo info;
    if(entry < 0 || !DVD::FastOpen(entry, &info)) return false;
    alignas(0x20) u32 start[16]; //its name, version and size, then where its parts begin and how large they are: the names, the lists, the sounds
    bool isGood = info.length > sizeof(start) && DVD::ReadPrio(&info, start, sizeof(start), 0, 2) == sizeof(start) && start[0] == soundBankMagic
        && start[1] >= 0xFEFF0100 && start[1] <= 0xFEFF0104; //the versions that SoundArchiveFileReader knows
    for(u32 i = 4; isGood && i < 8; i += 2) isGood = start[i] < info.length && start[i + 1] <= info.length - start[i] && start[i + 1] <= 0x200000; //the game's: 0.5 and 0.6 MB
    if(isGood) isGood = start[8] < info.length && start[9] <= info.length - start[8] + 0x10000; //the sounds: a file that was only copied in part (a tool may count its last bytes otherwise)
    DVD::Close(&info);
    return isGood;
}

bool IsGoodFile(Kind kind, const char* path, s32 entry, EGG::Heap* heap) {
    if(kind == KIND_SOUNDBANK) return IsSoundBank(entry);
    u32 size;
    u8* data = Read(entry, kind == KIND_FONTS || kind == KIND_HOMELAYOUT, largest, heap, size);
    if(data == nullptr) return false;
    const bool isGood = IsGood(kind, path, entry, data, size, heap);
    Free(data, nw4r::ut::RoundUp(size, 0x20), heap);
    return isGood;
}

}//namespace FileCheck
}//namespace Pulsar
