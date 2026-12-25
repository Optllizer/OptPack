#ifndef _PUL_REPLACEDTRACKS_
#define _PUL_REPLACEDTRACKS_
#include <kamek.hpp>
#include <SlotExpansion/CupsConfig.hpp>

namespace Pulsar {
namespace Ghosts {

//CRC32 of the track that replaces a regular track (My Stuff); 0 if the regular track is Nintendo's, and for custom tracks
u32 GetReplacedTrackCRC32(PulsarId id);

}//namespace Ghosts
}//namespace Pulsar

#endif
