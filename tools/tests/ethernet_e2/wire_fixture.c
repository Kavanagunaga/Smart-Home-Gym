/* Synthetic bit-pattern fixture, never presented as sensor data. */
#include "depth_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    assert(depth_crc32("123456789",9)==0xcbf43926U);
    static const uint32_t bits[]={0,0x80000000,0x7fc12345,0x7f800000,0xff800000,
                                 0x463b8000,0xbf800000,0x443a8000,1};
    static float source[DEPTH_PIXELS];
    static depth_snapshot_t snapshot;
    for (unsigned i=0;i<DEPTH_PIXELS;++i) memcpy(&source[i],&bits[i%9],4);
    assert(!depth_snapshot_capture(&snapshot,source,53,42,7,1000));
    assert(depth_snapshot_capture(&snapshot,source,54,42,0xfffffffeU,4294967319000ULL));
    memset(source,0,sizeof source);
    assert(!depth_snapshot_capture(&snapshot,source,54,42,9,2000));
    depth_tick_t tick={0};
    assert(depth_tick_us(&tick,0xfffffff0U)==4294967280000ULL);
    assert(depth_tick_us(&tick,23)==4294967319000ULL);
    uint8_t packet[DEPTH_HEADER_BYTES+DEPTH_FRAGMENT_BYTES];
    assert(depth_packet_encode(&snapshot,0,0,packet,sizeof packet)==0);
    assert(depth_packet_encode(&snapshot,1,8,packet,sizeof packet)==0);
    assert(depth_packet_encode(&snapshot,1,0,packet,64)==0);
    for (unsigned i=0;i<DEPTH_FRAGMENTS;++i) {
        size_t length=depth_packet_encode(&snapshot,0x1234abcdU,i,packet,sizeof packet);
        assert(length==(i==7 ? 736U : 1264U));
        uint8_t prefix[2]={(uint8_t)(length>>8),(uint8_t)length};
        assert(fwrite(prefix,1,2,stdout)==2);
        assert(fwrite(packet,1,length,stdout)==length);
    }
    uint8_t control[24]; uint32_t session,frame,crc;
    assert(depth_control_encode(control,1,0x1234abcdU,0,0));
    assert(depth_control_decode(control,24,1,&session,&frame,&crc));
    assert(session==0x1234abcdU && frame==0 && crc==0);
    control[3]^=1; assert(!depth_control_decode(control,24,1,&session,&frame,&crc));
    return 0;
}
