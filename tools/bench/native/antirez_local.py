"""Private Windows replay. Supply pristine dump1090.c and a unified manifest."""
import sys, subprocess, tempfile, hashlib, time, json
from pathlib import Path
from unified import sources, compile_one, replay, summarize

def build(source, tmp):
    data = Path(source).read_bytes()
    if hashlib.sha1(b'blob %d\0' % len(data)+data).hexdigest() != 'd080470c38db744fec25bddea6f9b5fdbdad90f5':
        raise ValueError('expected efe64db source')
    s = data.decode()
    s = s[:s.index('#include <sys/ioctl.h>')] + """
#include <windows.h>
#include <psapi.h>
typedef void rtlsdr_dev_t;
#define ANET_ERR_LEN 256
static long long origin, position;
""" + s[s.index('#include "anet.h"')+len('#include "anet.h"'):]
    s = s[:s.index('void modesInitRTLSDR(void) {')] + s[s.index('void dumpMagnitudeBar(int index, int magnitude) {'):]
    a=s.index('int decodeMovementField(int movement) {')
    move=s[a:s.index('\n}',a)+2]
    s = s[:s.index('void useModesMessage(struct modesMessage *mm) {')]+move
    s = s.replace('= getTermRows();','= 25;')
    s = s.replace('time(NULL)', '(1000+position/2000000)')
    s = s.replace('decodeModesMessage(&mm,msg);','position=origin+j; decodeModesMessage(&mm,msg);')
    assert 'position=origin+j' in s
    s += r"""
void useModesMessage(struct modesMessage *m){
    if(!m->crcok || position<0)return;
    printf("%lld %d ",position,m->errorbit!=-1);
    for(int i=0;i<m->msgbits/8;i++)printf("%02x",m->msg[i]);
    puts("");
}
int main(void){
    _setmode(0,_O_BINARY);
    modesInitConfig(); modesInit();
    int tail=(MODES_FULL_LEN-1)*4;
    origin=-tail/2;
    for(;;){
        memcpy(Modes.data,Modes.data+MODES_DATA_LEN,tail);
        int n=fread(Modes.data+tail,1,MODES_DATA_LEN,stdin);
        if(!n)break;
        Modes.data_len=tail+n;
        computeMagnitudeVector();
        detectModeS(Modes.magnitude,Modes.data_len/2);
        origin+=n/2;
    }
    PROCESS_MEMORY_COUNTERS pm;
    FILETIME a,b,k,u;
    if(ferror(stdin)||!GetProcessMemoryInfo(GetCurrentProcess(),&pm,sizeof(pm))||
       !GetProcessTimes(GetCurrentProcess(),&a,&b,&k,&u))return 2;
    ULARGE_INTEGER kc={.LowPart=k.dwLowDateTime,.HighPart=k.dwHighDateTime};
    ULARGE_INTEGER uc={.LowPart=u.dwLowDateTime,.HighPart=u.dwHighDateTime};
    printf("R %f %llu\n",(kc.QuadPart+uc.QuadPart)/1e7,(unsigned long long)pm.PeakWorkingSetSize);
}
"""
    src=tmp/'external.c'
    src.write_text(s)
    exe=tmp/'external.exe'
    subprocess.run(['gcc','-O2',str(src),'-o',str(exe),'-lpsapi','-lm'],check=True)
    return exe

if __name__=='__main__':
    with tempfile.TemporaryDirectory() as d:
        exe=build(sys.argv[1],Path(d))
        control=compile_one(Path(d),'B0')
        seen=set()
        for i,(path,_) in enumerate(sources(sys.argv[2]),1):
            raw,stats=replay(control,path)
            base=[(s,v[0]) for s,v in raw.items()]
            with path.open('rb') as f:
                start=time.perf_counter()
                lines=subprocess.check_output([exe],stdin=f).splitlines()
                wall=time.perf_counter()-start
            tag,cpu,peak=lines.pop().split()
            assert tag==b'R'
            rows=[line.split() for line in lines]
            events=[(int(s),bytes.fromhex(w.decode())) for s,c,w in rows]
            addresses,row=summarize(events,base,True)
            seen.update(addresses)
            print(json.dumps(dict(run=i,**row,corrected=sum(int(c) for s,c,w in rows),
                cpu=float(cpu),peak=int(peak),wall=wall,control_cpu=stats['cpu_s'],
                control_peak=stats['peak_bytes'])),flush=True)
        print('Distinct',len(seen))
