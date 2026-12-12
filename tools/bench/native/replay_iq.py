"""Local A/B replay of unsigned interleaved 8-bit IQ at 2 MS/s.
Usage: python tools/bench/native/replay_iq.py <local-file>
No network access, decoded aircraft records or generated files in the repo.
"""
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from run_scanner_tests import ROOT, DEMOD, COMMON, PREFIX, FRAME

DRIVER = r"""
#include <math.h>
#include <time.h>
int main(int argc,char **argv)
{
    if(argc!=2)return 2;
    FILE *f=fopen(argv[1],"rb");
    if(!f)return 2;
    static uint8_t iq[32768];
    static uint16_t mag[16384+DEMOD_STREAM_TAIL];
    static uint16_t lut[128*128];
    for(unsigned i=0;i<128;++i)
        for(unsigned q=0;q<128;++q)
            lut[(i<<7)|q]=(uint16_t)(sqrt((i+0.5)*(i+0.5)+(q+0.5)*(q+0.5))
                *65535.0/sqrt(2.0*127.5*127.5)+0.5);
    demod_stream_t stream={0};
    uint64_t pair=0;
    uint32_t seq=0;
    clock_t started=clock();
    size_t bytes;
    while((bytes=fread(iq,1,sizeof(iq),f))!=0){
        if(bytes&1u){fclose(f);return 2;}
        unsigned n=(unsigned)(bytes/2),prefix=stream.count;
        memcpy(mag,stream.samples,prefix*sizeof(uint16_t));
        for(unsigned k=0;k<n;++k){
            unsigned i=(iq[2*k]^((iq[2*k]>>7)-1u))&127u;
            unsigned q=(iq[2*k+1]^((iq[2*k+1]>>7)-1u))&127u;
            mag[prefix+k]=lut[(i<<7)|q];
        }
        uint64_t origin=pair-prefix;
        unsigned total=n+prefix;
        unsigned consumed=process_magnitude(mag,total,(int64_t)(origin/2),
            2000000u,origin,true,0,0,true);
        demod_stream_save(&stream,mag,total,consumed,seq++,origin,
            (int64_t)(origin/2),true);
        pair+=n;
    }
    if(ferror(f)){fclose(f);return 2;}
    fclose(f);
    double seconds=pair/2000000.0;
    printf("samples=%llu seconds=%.3f validated=%llu rate=%.3f adsb=%llu advanced=%llu split=%llu cpu_seconds=%.3f\n",
        (unsigned long long)pair,seconds,
        (unsigned long long)s_ctx.stats.frames_validated,
        seconds?s_ctx.stats.frames_validated/seconds:0.0,
        (unsigned long long)(s_ctx.stats.validated_df[17]+s_ctx.stats.validated_df[18]),
        (unsigned long long)s_ctx.stats.advanced_recovered,
        (unsigned long long)s_ctx.stats.split_recovered,
        (double)(clock()-started)/CLOCKS_PER_SEC);
    printf("DF0=%llu DF4=%llu DF5=%llu DF11=%llu DF16=%llu DF17=%llu DF18=%llu DF20=%llu DF21=%llu noise_skips=%llu\n",
        (unsigned long long)s_ctx.stats.validated_df[0],
        (unsigned long long)s_ctx.stats.validated_df[4],
        (unsigned long long)s_ctx.stats.validated_df[5],
        (unsigned long long)s_ctx.stats.validated_df[11],
        (unsigned long long)s_ctx.stats.validated_df[16],
        (unsigned long long)s_ctx.stats.validated_df[17],
        (unsigned long long)s_ctx.stats.validated_df[18],
        (unsigned long long)s_ctx.stats.validated_df[20],
        (unsigned long long)s_ctx.stats.validated_df[21],
        (unsigned long long)s_ctx.stats.noise_recovery_skipped);
    return 0;
}
"""
def main():
    if len(sys.argv)!=2:
        raise SystemExit(__doc__ + "\nOr use --self-test for a synthetic local fixture")
    self_test=sys.argv[1]=="--self-test"
    recording=None if self_test else Path(sys.argv[1]).resolve(strict=True)
    if recording is not None and (not recording.is_file() or recording.stat().st_size%2):
        raise SystemExit("Expected even-length raw unsigned IQ file")
    gcc=os.environ.get("ADSBIN_HOST_CC") or shutil.which("gcc")
    if not gcc:
        candidate=Path(r"C:\msys64\ucrt64\bin\gcc.exe")
        if candidate.exists():gcc=str(candidate)
    if not gcc:raise SystemExit("Native GCC unavailable")
    source=(DEMOD/"demod1090.c").read_text(encoding="utf-8")
    scanner=re.search(r"^static uint32_t process_magnitude\(.*?^\}",source,re.M|re.S)
    assert scanner
    # Keep the actual scanner's dependencies and stats; replace the test
    # callback (which retains 1024 frames) with a constant-memory sink.
    prefix=PREFIX.replace("FIXTURE_BYTES",", ".join(f"0x{x:02x}" for x in FRAME))
    a=prefix.index("static void emit_frame(")
    b=prefix.index("static void reset_results(",a)
    prefix=prefix[:a]+"""static void emit_frame(const uint8_t *d,int l,uint8_t s,
        uint16_t v,int64_t u,uint64_t t,bool c)
        {(void)d;(void)l;(void)s;(void)v;(void)u;(void)t;(void)c;}
    """+prefix[b:]
    with tempfile.TemporaryDirectory() as tmp:
        work=Path(tmp)
        if self_test:
            recording=work/"synthetic.iq"
            low=bytes((127,127));high=bytes((180,180))
            pre=b"".join(high if k in (0,2,7,9) else low for k in range(16))
            body=b"".join((high+low) if (byte>>bit)&1 else (low+high)
                for byte in FRAME for bit in range(7,-1,-1))
            recording.write_bytes((low*100+pre+body+low*660)*100+low*240)
        src=work/"replay.c"
        src.write_text(prefix+"\n"+scanner.group(0)+"\n"+DRIVER,encoding="utf-8")
        for label,recovery,primary,two,ttl,header,noise,threshold,progressive in (
            ("established decoder","0","0","0","60000000LL","0","0","768","0"),
            ("current default","1","0","0","60000000LL","1","1","768","0"),
            ("reference primary","1","1","0","60000000LL","1","1","768","0"),
            ("reference + two bit","1","0","1","60000000LL","1","1","768","0"),
            ("longer ICAO trust","1","0","0","120000000LL","1","1","768","0"),
            ("without header recovery","1","0","0","60000000LL","0","1","768","0"),
            ("without recovery noise gate","1","0","0","60000000LL","1","0","768","0"),
            ("contrast 1024","1","0","0","60000000LL","1","1","1024","0"),
            ("contrast 1275","1","0","0","60000000LL","1","1","1275","0"),
            ("progressive recovery","1","0","0","60000000LL","1","1","768","1"),
        ):
            exe=work/("replay.exe" if os.name=="nt" else "replay")
            subprocess.run([gcc,"-std=c11","-O2","-DADSBIN_REFERENCE_RECOVERY="+recovery,
                "-DADSBIN_REFERENCE_PRIMARY="+primary,"-DADSBIN_TWO_BIT_RECOVERY="+two,
                "-DMODES_ICAO_TTL_US="+ttl,"-DADSBIN_HEADER_RECOVERY="+header,
                "-DADSBIN_RECOVERY_NOISE_GATE="+noise,
                "-DADSBIN_FRAME_CONTRAST_GATE="+noise,
                "-DADSBIN_CONTRAST_MIN="+threshold,"-DADSBIN_PROGRESSIVE_RECOVERY="+progressive,
                "-I",str(DEMOD),"-I",str(COMMON/"include"),str(src),
                str(DEMOD/"demod1090_core.c"),str(COMMON/"modes_crc.c"),
                "-lm","-o",str(exe)],check=True)
            print(label,flush=True)
            result=subprocess.run([str(exe),str(recording)],check=True,text=True,capture_output=True)
            print(result.stdout,end="")
            if self_test:
                assert "validated=100 " in result.stdout, label+" clean replay mismatch"
            if self_test:
                rng=random.Random(1090)
                noise_file=work/"noise.iq"
                if not noise_file.exists():
                    noise_file.write_bytes(bytes(rng.randrange(115,141) for _ in range(4000000)))
                noise_run=subprocess.run([str(exe),str(noise_file)],check=True,text=True,capture_output=True)
                assert "validated=0 " in noise_run.stdout, label+" noise false acceptance"
                print("Noise fixture:",noise_run.stdout,end="")
        if self_test: print("Synthetic clean and noise replay: PASS")
if __name__=="__main__":
    main()
