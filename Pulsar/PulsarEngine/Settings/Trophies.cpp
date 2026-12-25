#include <Settings/Settings.hpp>
#include <PulsarSystem.hpp>
#include <SlotExpansion/CupsConfig.hpp>
#include <IO/IO.hpp>

//A beaten staff ghost's trophy is a file in the track's ghost folder, "Trophy.pul" next to its leaderboard, and no longer in Settings.pul.
//The file has the same layout as Retro Rewind's (TrophyFile)
namespace Pulsar {
namespace Settings {

static const char trophyFileName[] = "Trophy.pul";

//IOS reads and writes in place, so the 0x18 bytes of a file get a whole cache line
union TrophyBuffer {
    TrophyFile file;
    u8 line[0x20];
};

//The reverse of CupsConfig::ConvertTrack_IdxToPulsarId, -1 if the track isn't in the pack
s32 Mgr::GetTrophyIdx(PulsarId id) const {
    const CupsConfig* cupsConfig = CupsConfig::sInstance;
    s32 idx = id;
    if(CupsConfig::IsReg(id)) {
        if(!cupsConfig->HasRegs() || id >= 32) return -1;
    }
    else idx = (id - PULSARID_FIRSTCT) + (cupsConfig->HasRegs() ? 32 : 0);
    return idx < cupsConfig->GetEffectiveTrackCount() ? idx : -1;
}

void Mgr::ReadTrophyFile(PulsarId id, u8& flags) const {
    char folder[IOS::ipcMaxPath];
    CupsConfig::sInstance->GetTrackGhostFolder(folder, id);
    char path[IOS::ipcMaxPath];
    snprintf(path, IOS::ipcMaxPath, "%s/%s", folder, trophyFileName);

    IO* io = this->trophyIO;
    if(!io->OpenFile(path, FILE_MODE_READ)) return;
    alignas(0x20) TrophyBuffer buffer;
    const TrophyFile& file = buffer.file;
    const bool isValid = io->Read(sizeof(TrophyBuffer), &buffer) >= static_cast<s32>(sizeof(TrophyFile)) && file.header.magic == TrophyFile::fileMagic
        && file.header.version == TrophyFile::fileVersion && file.crc32 == CupsConfig::sInstance->GetCRC32(id); //not another track's file
    io->Close();
    if(isValid) for(int mode = 0; mode < 4; ++mode) if(file.hasTrophy[mode] != 0) flags |= 1 << mode;
}

bool Mgr::WriteTrophyFile(PulsarId id) const {
    const s32 idx = this->GetTrophyIdx(id);
    if(idx < 0) return false;

    IO* io = this->trophyIO;
    char folder[IOS::ipcMaxPath];
    CupsConfig::sInstance->GetTrackGhostFolder(folder, id);
    if(!io->FolderExists(folder) && !io->CreateFolder(folder)) return false; //a trophy from Settings.pul can be older than the folder
    char path[IOS::ipcMaxPath];
    snprintf(path, IOS::ipcMaxPath, "%s/%s", folder, trophyFileName);

    alignas(0x20) TrophyBuffer buffer;
    memset(&buffer, 0, sizeof(TrophyBuffer));
    TrophyFile& file = buffer.file;
    file.header.magic = TrophyFile::fileMagic;
    file.header.version = TrophyFile::fileVersion;
    file.header.size = sizeof(TrophyFile);
    file.crc32 = CupsConfig::sInstance->GetCRC32(id);
    for(int mode = 0; mode < 4; ++mode) file.hasTrophy[mode] = (this->trophyFlags[idx] >> mode) & 1;

    if(!io->OpenFile(path, FILE_MODE_WRITE) && !io->CreateAndOpen(path, FILE_MODE_WRITE)) return false;
    const bool isWritten = io->Overwrite(sizeof(TrophyFile), &buffer) == static_cast<s32>(sizeof(TrophyFile));
    io->Close();
    return isWritten;
}

void Mgr::CountTrophies() {
    const u32 trackCount = CupsConfig::sInstance->GetEffectiveTrackCount();
    for(int mode = 0; mode < 4; ++mode) {
        u16 count = 0;
        for(u32 idx = 0; idx < trackCount; ++idx) count += (this->trophyFlags[idx] >> mode) & 1;
        this->trophyCount[mode] = count;
    }
}

//Reads the file of every track on the task thread, so that the game doesn't start later because of it.
//Only the first start with trophy files does it right away, as the trophies of Settings.pul have to be moved after it
void Mgr::InitTrophies() {
    const System* system = System::sInstance;
    const u32 trackCount = CupsConfig::sInstance->GetEffectiveTrackCount();
    this->trophyIO = IO::CreateSeparate(IO::sInstance->type, system->heap, system->taskThread);
    this->trophyFlags = new (system->heap) u8[trackCount];
    memset(this->trophyFlags, 0, trackCount);
    const bool isMoved = this->rawBin->GetSection<MiscParams>().trophyFilesMagic == TrophyFile::fileMagic;
    if(isMoved && system->taskThread->Request(&Mgr::LoadTrophies, this, 0)) return;
    LoadTrophies(this);
    if(!isMoved) this->MoveTrophiesToFiles();
}

void Mgr::LoadTrophies(Mgr* self) {
    const CupsConfig* cupsConfig = CupsConfig::sInstance;
    const u32 trackCount = cupsConfig->GetEffectiveTrackCount();
    for(u32 idx = 0; idx < trackCount; ++idx) self->ReadTrophyFile(cupsConfig->ConvertTrack_IdxToPulsarId(idx), self->trophyFlags[idx]);
    self->CountTrophies();
}

//Once per Settings.pul, and again at the next start if a file couldn't be written.
//Settings.pul keeps its trophies, an older version of the pack still shows them
void Mgr::MoveTrophiesToFiles() {
    MiscParams& params = this->rawBin->GetSection<MiscParams>();
    const TrophiesHolder& trophiesHolder = this->rawBin->GetSection<TrophiesHolder>();
    const CupsConfig* cupsConfig = CupsConfig::sInstance;
    const u32 trackCount = cupsConfig->GetEffectiveTrackCount();
    bool isDone = true;
    for(u32 i = 0; i < params.trackCount; ++i) {
        const TrackTrophy& trophy = trophiesHolder.trophies[i];
        u8 flags = 0;
        for(int mode = 0; mode < 4; ++mode) if(trophy.hastrophy[mode]) flags |= 1 << mode;
        if(flags == 0) continue;
        for(u32 idx = 0; idx < trackCount; ++idx) {
            const PulsarId id = cupsConfig->ConvertTrack_IdxToPulsarId(idx);
            if(cupsConfig->GetCRC32(id) != trophy.crc32) continue;
            if((this->trophyFlags[idx] | flags) != this->trophyFlags[idx]) {
                this->trophyFlags[idx] |= flags;
                if(!this->WriteTrophyFile(id)) isDone = false;
            }
            break;
        }
    }
    this->CountTrophies();
    if(isDone) {
        params.trophyFilesMagic = TrophyFile::fileMagic;
        this->Save();
    }
}

void Mgr::AddTrophy(PulsarId id, TTMode mode) {
    const s32 idx = this->GetTrophyIdx(id);
    if(idx < 0 || ((this->trophyFlags[idx] >> mode) & 1) != 0) return;
    this->trophyFlags[idx] |= 1 << mode;
    ++this->trophyCount[mode];
    this->trophyToSave = id;
}

void Mgr::SaveTrophy() {
    const PulsarId id = this->trophyToSave;
    if(id == PULSARID_NONE) return;
    this->trophyToSave = PULSARID_NONE;
    this->WriteTrophyFile(id);
}

bool Mgr::HasTrophy(PulsarId id, TTMode mode) const {
    const s32 idx = this->GetTrophyIdx(id);
    return idx >= 0 && ((this->trophyFlags[idx] >> mode) & 1) != 0;
}

} //namespace Settings
} //namespace Pulsar
