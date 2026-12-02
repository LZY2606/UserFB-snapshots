#ifndef _mpeg_dvd_ac3_h_
#define _mpeg_dvd_ac3_h_

#include <stdint.h>
#include <stddef.h>
#include "mpeg-ps.h"
#include "mpeg-ps-internal.h"

// DVD-Video style AC-3 audio over private_stream_1(0xbd)
// The demuxer recovers independent AC-3 syncframes per substream(0x80-0x87)
// from the shared private stream and rebuilds their presentation timestamps.

struct dvd_ac3_t;

/// @param[in] onpacket frame delivery callback(ps_demuxer_t onpacket)
/// @param[in] param user-defined parameter(onpacket param)
struct dvd_ac3_t* dvd_ac3_create(ps_demuxer_onpacket onpacket, void* param);
void dvd_ac3_destroy(struct dvd_ac3_t* dvd);

/// Allocate a pes slot for private_stream_1 inside the demuxer stream table
/// @return NULL-no more slot
struct pes_t* dvd_ac3_pes_slot(struct psm_t* psm);

/// Handle one complete private_stream_1 PES payload
/// @param[in] pts PES presentation timestamp, PTS_NO_VALUE if the PES carries none
/// @return 0-ok, <0-error(invalid private header / pointer mismatch / bad frame)
int dvd_ac3_pes(struct dvd_ac3_t* dvd, int64_t pts, const uint8_t* data, size_t bytes);

/// @return 0-ok, <0-a partial AC-3 frame remains
int dvd_ac3_finish(struct dvd_ac3_t* dvd);

#endif /* !_mpeg_dvd_ac3_h_ */
