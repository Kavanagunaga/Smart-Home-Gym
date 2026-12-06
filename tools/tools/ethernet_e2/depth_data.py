"""Bit-preserving storage and the same validity/center convention as firmware."""
import json
from pathlib import Path
import re
import zlib
import numpy as np
from protocol import FRAME_BYTES, WIDTH, HEIGHT


def as_depth_array(raw):
    if len(raw) != FRAME_BYTES:
        raise ValueError('requires exactly 9072 logical image bytes')
    return np.frombuffer(raw,dtype='<f4').reshape(HEIGHT,WIDTH).copy()


def check_array(a):
    if a.shape != (HEIGHT,WIDTH) or a.dtype.kind != 'f' or a.dtype.itemsize != 4:
        raise ValueError('requires the native 42x54 float32 frame')


def valid_mask(a):
    check_array(a)
    # Signaling NaNs are expected invalid input, not a reason to change saved bits.
    with np.errstate(invalid='ignore'):
        return np.isfinite(a) & (a > 0) & (a < 12000)


def decimal_text(value):
    # Target disassembly uses VFMA for value*10+0.5: one binary32 rounding.
    # Binary64 is exact enough for this expression over the valid depth range.
    tenths = int(np.float32(float(np.float32(value))*10.0+0.5))
    return f'{tenths//10}.{tenths%10}'


def summarize(a, frame_id):
    mask=valid_mask(a); cx,cy=WIDTH//2,HEIGHT//2
    total=np.float32(0); count=0
    for y in range(cy-1,cy+2):
        for x in range(cx-1,cx+2):
            if mask[y,x]: total=np.float32(total+a[y,x]); count+=1
    center_valid=bool(mask[cy,cx])
    mean=np.float32(total/np.float32(count)) if count else None
    return {'frame_id':int(frame_id),'center_x':cx,'center_y':cy,
            'center_valid':int(center_valid),
            'center_mm':float(a[cy,cx]) if center_valid else None,
            'center_raw_bits':f'{int(a.astype("<f4",copy=False).view("<u4")[cy,cx]):08x}',
            'roi_mean_mm':float(mean) if mean is not None else None,
            'roi_valid':count,'roi_total':9,'frame_valid':int(mask.sum()),
            'center_text':decimal_text(a[cy,cx]) if center_valid else 'NA',
            'roi_mean_text':decimal_text(mean) if count else 'NA'}


def compare_uart(summary, text):
    pattern=(r'\[DEPTH\] frame=(\d+) center=\((\d+),(\d+)\) center_mm=(\S+) '
             r'center_valid=(\d+) roi_mean_mm=(\S+) valid=(\d+)/(\d+)')
    matches=[m for m in re.finditer(pattern,text) if int(m[1])==summary['frame_id']]
    if len(matches)!=1:
        raise ValueError(f"need exactly one UART DEPTH line for SAME frame {summary['frame_id']}")
    actual=matches[0].groups()
    expected=tuple(str(x) for x in (summary['frame_id'],summary['center_x'],summary['center_y'],
                   summary['center_text'],summary['center_valid'],summary['roi_mean_text'],
                   summary['roi_valid'],summary['roi_total']))
    if actual!=expected:
        raise ValueError(f'UART depth mismatch: received={actual} expected={expected}')
    return matches[0][0]


def compare_uart_capture(meta,text):
    compare_uart(meta['summary'],text)
    pattern=(r'\[E2 SNAPSHOT\] frame=(\d+) timestamp_us=0x([0-9A-Fa-f]{16}) '
             r'bytes=(\d+) crc32=([0-9A-Fa-f]{8}) center_raw_bits=([0-9A-Fa-f]{8})')
    matches=[m for m in re.finditer(pattern,text) if int(m[1])==meta['frame_id']]
    if len(matches)!=1:
        raise ValueError('need one E2 SNAPSHOT line for this frame; use a fresh complete UART log')
    m=matches[0]
    if (int(m[2],16),int(m[3]),int(m[4],16),int(m[5],16))!=(
            meta['timestamp_us'],9072,int(meta['frame_crc32'],16),int(meta['summary']['center_raw_bits'],16)):
        raise ValueError('UART snapshot timestamp/CRC/original center bits mismatch')
    sessions=re.findall(r'\[E2 SESSION\] host-selected=([0-9A-Fa-f]{8})',text)
    if len(sessions)!=1 or int(sessions[0],16)!=meta['session_id']:
        raise ValueError('UART session mismatch/missing; use the same acquisition log')


def save_frame(frame, output):
    if zlib.crc32(frame.raw)!=frame.frame_crc:
        raise ValueError('cannot save frame with invalid CRC')
    a=as_depth_array(frame.raw)
    output=Path(output)/f'session_{frame.session_id:08x}_frame_{frame.frame_id:010d}'
    output.mkdir(parents=True,exist_ok=False)
    np.save(output/'depth.npy',a,allow_pickle=False)
    (output/'depth_zf32le.bin').write_bytes(frame.raw)
    meta={'protocol':'VL9D','version':1,'session_id':frame.session_id,'sensor_id':0,
          'frame_id':frame.frame_id,'timestamp_us':frame.timestamp_us,
          'timestamp_semantics':'MCU frame-ready wait-return observation, 1 ms resolution; not host wall time',
          'width':WIDTH,'height':HEIGHT,'pixel_format':'ZF32_LE','units':'mm',
          'logical_bytes':FRAME_BYTES,'frame_crc32':f'{frame.frame_crc:08x}',
          'flags':frame.flags,'source_ip':frame.peer[0],'source_port':frame.peer[1],
          'validity':'finite and 0 < depth_mm < 12000; original invalid values retained',
          'summary':summarize(a,frame.frame_id)}
    (output/'metadata.json').write_text(json.dumps(meta,indent=2,allow_nan=False)+'\n')
    return output


def load_capture(directory):
    directory=Path(directory)
    meta=json.loads((directory/'metadata.json').read_text())
    if (meta['protocol'],meta['version'],meta['width'],meta['height'],meta['pixel_format'],
        meta['units'],meta['logical_bytes'])!=('VL9D',1,54,42,'ZF32_LE','mm',9072):
        raise ValueError('invalid capture metadata')
    a=np.load(directory/'depth.npy',allow_pickle=False)
    check_array(a)
    raw=a.astype('<f4',copy=False).tobytes()
    if raw!=(directory/'depth_zf32le.bin').read_bytes() or f'{zlib.crc32(raw):08x}'!=meta['frame_crc32']:
        raise ValueError('saved original bytes/NumPy/frame CRC mismatch')
    if summarize(a,meta['frame_id'])!=meta['summary']:
        raise ValueError('saved summary mismatch')
    return a,meta
