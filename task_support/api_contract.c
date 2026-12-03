#include "nestegg/nestegg_opus.h"
_Static_assert(sizeof(((nestegg_opus_packet *)0)->base_ns)==sizeof(int64_t),"signed time");
_Static_assert(sizeof(((nestegg_opus_packet *)0)->decoded_samples)==sizeof(uint32_t),"sample count");
int task_api_contract(nestegg *ctx) {
 nestegg_opus_reader *reader=0;nestegg_opus_packet *packet=0;
 int r=nestegg_opus_reader_create(&reader,ctx,1,960);
 if(r)return r;
 r=nestegg_opus_reader_next(reader,&packet);
 if(packet)nestegg_free_opus_packet(packet);
 nestegg_opus_reader_destroy(reader);return r;
}
