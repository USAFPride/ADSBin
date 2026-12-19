"""Private continuous 2 MS/s replay of the merged and working-tree decoder."""
from pathlib import Path
import re
import subprocess
import time

from run_scanner_tests import ROOT, COMMON, DEMOD, PREFIX, FRAME

BASE = '8f4dd2c41138be0b854e318ff25fb570bdefaa43'
HERE = Path(__file__).resolve().parent

PROBE = r"""
#include <math.h>
#include "stream_metrics.h"
#define DEMOD_MAX_IQ_PAIRS 16384u
static uint16_t mag_row[256];
static uint8_t mag_col[256];
static struct { uint16_t *mag, *mag_lut; unsigned mag_cap; } conversion;
static uint64_t current;
static bool corrected;
static void emit_frame(const uint8_t *data, int len, uint8_t score,
                       uint16_t level, int64_t us, uint64_t ticks, bool valid) {
    if (!valid || ticks != (current*6 & 0xffffffffffffULL)) exit(6);
    printf("M %llu %d %u %u ", (unsigned long long)current, corrected, score, level);
    for (int i=0; i<len; i++) printf("%02x", data[i]);
    puts("");
}
"""


def extract(source, name):
    return re.search(r'^static uint32_t '+name+r'\(.*?^\}',source,re.M|re.S)[0]


def compile_one(work, name):
    if name not in ('B0','control'):
        raise ValueError('unknown build')
    source = (DEMOD/'demod1090.c').read_text(encoding='utf8')
    if name == 'B0':
        for file in ('demod1090.c', 'demod1090_core.c', 'demod1090_core.h',
                     'modes_validation.h', 'demod_stream.h', '../common/modes_crc.c',
                     '../common/include/modes_crc.h'):
            path = (DEMOD/file).resolve()
            original = subprocess.check_output(
                ['git','show',BASE+':'+path.relative_to(ROOT).as_posix()],cwd=ROOT)
            original = original.replace(b'\r\n',b'\n')
            if file == 'demod1090.c':
                source = original.decode()
            elif original != path.read_bytes().replace(b'\r\n',b'\n'):
                raise ValueError('review changed baseline dependency: '+file)
    scanner = extract(source,'process_magnitude')
    # Mark the first validation result before recovery can alter the candidate.
    for marker, insertion in [('++local_preambles;', 'current=first_pair+j;'),
                              ('bool unknown_icao=', 'corrected=!valid;')]:
        if scanner.count(marker)!=1:
            raise ValueError('review scanner instrumentation')
        scanner=scanner.replace(marker,insertion+marker)
    convert = extract(source,'block_to_magnitude').replace('s_ctx.', 'conversion.')
    prefix = PREFIX.split('static void emit_frame(')[0].replace(
        'FIXTURE_BYTES', ','.join(map(str, FRAME)))
    src=work/(name+'.c')
    src.write_text(prefix+PROBE+convert+'\n'+scanner+'\n#include "stream_driver.h"\n',encoding='utf8')
    exe=work/(name+'.exe')
    subprocess.run(['gcc','-std=c11','-O2','-I',str(HERE),'-I',str(DEMOD),
                    '-I',str(COMMON/'include'),str(src),str(DEMOD/'demod1090_core.c'),
                    str(COMMON/'modes_crc.c'),'-lm','-o',str(exe)],check=True)
    return exe


def replay(exe,path,family=0,pressure=0,block=16384):
    start=time.perf_counter()
    proc=subprocess.run([str(exe),str(path),str(family),str(pressure),str(block)],
                        stdout=subprocess.PIPE,text=True,check=True)
    stats=dict(wall_s=round(time.perf_counter()-start,5))
    events={}
    for line in proc.stdout.splitlines():
        tag,*fields=line.split()
        if tag=='M':
            sample,corrected,score,level,word=fields
            origin=int(sample)
            if origin in events:
                raise ValueError('repeated exact origin')
            events[origin]=(bytes.fromhex(word),int(corrected),int(score),int(level))
        elif tag=='R':
            stats.update(cpu_s=float(fields[0]),peak_bytes=int(fields[1]))
        elif tag=='N':
            stats['pairs']=int(fields[0])
        else:
            raise ValueError('unexpected native record')
    expected=250000000 if family else path.stat().st_size//2
    if stats.get('pairs')!=expected or 'cpu_s' not in stats:
        raise ValueError('incomplete replay')
    return events,stats


def parity(word):
    remainder=0
    for byte in word[:-3]:
        remainder ^= byte<<16
        for _ in range(8):
            remainder=((remainder<<1) ^ (0xfff409 if remainder & 0x800000 else 0)) & 0xffffff
    return remainder ^ int.from_bytes(word[-3:],'big')
