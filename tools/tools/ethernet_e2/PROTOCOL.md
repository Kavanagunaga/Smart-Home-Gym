# VL9D v1 E2 wire contract

This implements the proposal in `.backups/ethernet_feasibility_review/ETHERNET_FEASIBILITY.md`. Frame header integers are **big-endian/network order**; samples are IEEE754 binary32 **little-endian**, row-major `(42,54)`, in millimetres. C emits bytes explicitly. No native C struct, padded 9088-byte allocation or host-native float encoding is sent.

| Offset | Bytes | Field |
| ---: | ---: | --- |
| 0 | 4 | ASCII `VL9D` |
| 4 | 1 | Version 1 |
| 5 | 1 | Pixel format 1 = ZF32_LE |
| 6 | 2 | Flags 3: bit0=12000 mm invalid sentinel enabled, bit1=frame-ready observation timestamp at 1 ms resolution |
| 8 | 2 | Header bytes 64 |
| 10 | 2 | Sensor 0 |
| 12 | 4 | Nonzero host-selected session nonce |
| 16 | 4 | Actual processed sensor uint32 frame ID |
| 20 | 8 | MCU frame-ready wait-return observation, microseconds, 1 ms granularity |
| 28 | 2 | Width 54 |
| 30 | 2 | Height 42 |
| 32 | 2 | Fragment index 0..7 |
| 34 | 2 | Fragment count 8 |
| 36 | 4 | Logical image byte offset = index×1200 |
| 40 | 2 | Payload bytes: 1200 for 0..6, 672 for 7 |
| 42 | 1 | Unit 1 = mm |
| 43 | 1 | Reserved 0 |
| 44 | 4 | Total logical image bytes 9072 |
| 48 | 4 | Complete image CRC-32 |
| 52 | 4 | Header+this-payload CRC-32; treat these 4 bytes as zero when computing |
| 56 | 8 | Reserved 0 |

Python header format: `!4sBBHHHIIQHHHHIHBBIII8s`, exactly 64 bytes. UDP payloads are 1264 bytes (first seven) and 736 bytes (last); IPv4 packets remain below MTU1500. CRC is CRC-32/ISO-HDLC, reflected polynomial `0xEDB88320`, initial/final XOR `0xFFFFFFFF`; check vector `123456789 → 0xCBF43926`, equivalent to `zlib.crc32(data)`.

The image CRC covers only the 9072 serialized sample bytes. Fragment CRC covers all 64 header bytes plus that fragment's payload, with offset52..55 zeroed. Invalid finite values, signed zero, infinities and NaN payloads remain in the image. Masking for display/statistics does not change storage.

## E2-only START/ACK control

The feasibility proposal allowed a host START nonce but did not assign its wire layout. E2 defines a separate 24-byte control, network-order `!4sBBHIIII`:

| Offset | Bytes | Field |
| ---: | ---: | --- |
| 0 | 4 | ASCII `VL9C` |
| 4 | 1 | Version 1 |
| 5 | 1 | Kind 1=START, 2=complete-frame ACK |
| 6 | 2 | Length 24 |
| 8 | 4 | Nonzero session nonce |
| 12 | 4 | START:0; ACK:actual frame ID |
| 16 | 4 | START:0; ACK:complete-frame CRC |
| 20 | 4 | Whole-control CRC with this field zeroed |

Host controls originate from `192.168.77.1:50000` to board `.2:50001`. The board latches the first valid START, then ignores other START sessions and never recaptures. Host repeats START only while awaiting the first valid frame fragment. It sends ACK only after full reassembly/CRC and saving; when `--uart-log` is requested, UART agreement is required before ACK.

E2 firmware sends exactly eight frame datagrams once. Host assembly is bounded to one identity `(peer,session,sensor,frame)`, accepts reordered/exact duplicate fragments, rejects other identities, permanently invalidates conflicting metadata/duplicates and checks complete-frame CRC before publication. A missing-fragment deadline of 2 s accommodates this stopped-acquisition experiment's bounded per-packet TX; it is not the later continuous-streaming latency policy. No incomplete/previous-frame replacement image is displayed.
