"""Host regression for production Beast encoder and FIFO completion accounting."""
import re
import shutil
import subprocess
import tempfile
from pathlib import Path
ROOT=Path(__file__).resolve().parents[3]
source=(ROOT/"components/remote_beast/remote_beast.c").read_text()
encoder=re.search(r"^static size_t encode\(.*?^\}",source,re.M|re.S)
assert encoder
prefix=r"""
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
#define CONFIG_ADSBIN_MLAT_EXPERIMENTAL 1
typedef struct {uint8_t len_bytes,data[14]; uint64_t beast_ticks; bool beast_clock_valid;} modes_frame_t;
static bool enabled=true;
static bool remote_beast_mlat_enabled(void){return enabled;}
"""
feedback = source[source.index("static portMUX_TYPE s_feedback_lock"):source.index("/* One absolute deadline")]
prefix += r"""
#define portMUX_TYPE int
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(p) ((void)(p))
#define taskEXIT_CRITICAL(p) ((void)(p))
#define CONFIG_ADSBIN_REMOTE_WIREGUARD 1
static bool s_connected=true,wifi=true,vpn=true;
static uint32_t s_reconnects;
static int64_t now;
static bool wifi_station_is_connected(void){return wifi;}
static bool remote_wireguard_peer_up(void){return vpn;}
static int64_t esp_timer_get_time(void){return now;}
"""
prefix += r"""
#define CONFIG_ADSBIN_WEB_HTTP_CONFIG 1
static uint32_t interval_capture_age,interval_sender_gap;
"""
header=(ROOT/"components/remote_beast/include/remote_beast.h").read_text()
prefix += header[header.index("typedef struct {"):header.index("/* Read-only, lock-free")]
prefix += source[source.index("static void beast_peak("):source.index("static uint32_t beast_elapsed(")]
prefix += source[source.index("remote_beast_interval_t remote_beast_take_interval("):source.index("void remote_beast_get_stats(")]
driver=r"""
int main(void){
    unsigned status=0;
    assert(feedback_reply("synchronized\n",13,&status) && status==1);
    assert(feedback_reply("synchronizing\n",14,&status) && status==2);
    assert(feedback_reply("disconnected\n",13,&status) && status==3);
    assert(feedback_reply("unknown\n",8,&status) && !status);
    assert(!feedback_reply("synchronized\n\0junk\n",19,&status) && !status);
    assert(!feedback_reply("synchronized\n\0",14,&status) && !status);
    assert(!feedback_reply("synchronized",12,&status) && !status);
    assert(!feedback_reply("",0,&status) && !status);
    beast_peak(&interval_capture_age,14614924);
    beast_peak(&interval_capture_age,14844231);
    beast_peak(&interval_capture_age,1);
    beast_peak(&interval_sender_gap,14883955);
    remote_beast_interval_t peaks=remote_beast_take_interval();
    assert(peaks.capture_age_us==14844231 && peaks.sender_gap_us==14883955);
    peaks=remote_beast_take_interval();
    assert(!peaks.capture_age_us && !peaks.sender_gap_us);
    assert(!strcmp(remote_beast_mlat_sync(),"unknown"));
    feedback_publish(1,0);
    assert(!strcmp(remote_beast_mlat_sync(),"synchronized"));
    s_connected=false;
    assert(!strcmp(remote_beast_mlat_sync(),"unknown"));
    ++s_reconnects;
    s_connected=true;
    assert(!strcmp(remote_beast_mlat_sync(),"unknown"));
    feedback_publish(1,0); /* old poll completed after reconnect */
    assert(!strcmp(remote_beast_mlat_sync(),"unknown"));
    feedback_publish(1,1);
    assert(!strcmp(remote_beast_mlat_sync(),"synchronized"));
    now=30000001;
    assert(!strcmp(remote_beast_mlat_sync(),"unknown"));
    feedback_publish(1,1);
    vpn=false;
    assert(!strcmp(remote_beast_mlat_sync(),"unknown"));
    vpn=true;
    feedback_publish(0,1);
    assert(!strcmp(remote_beast_mlat_sync(),"unknown"));
    uint8_t buf[704],plain[21];
    size_t ends[16],n=0;
    for(unsigned i=0;i<16;i++){
        modes_frame_t f={.len_bytes=i%2?14:7,.beast_ticks=0x1a0203040500ULL+i,.beast_clock_valid=true};
        memset(f.data,0x1a,sizeof(f.data));
        f.data[0]=(uint8_t)i;
        size_t len=encode(&f,buf+n,sizeof(buf)-n);
        assert(len>0);n+=len;ends[i]=n;
    }
    size_t start=0;
    for(unsigned i=0;i<16;i++){
        assert(buf[start]==0x1a && buf[start+1]==(i%2?'3':'2'));
        unsigned k=0;
        for(size_t j=start+2;j<ends[i];j++){
            uint8_t x=buf[j];plain[k++]=x;
            if(x==0x1a){assert(j+1<ends[i]&&buf[j+1]==0x1a);++j;}
        }
        assert(k==(i%2?21u:14u));
        uint64_t ticks=0;
        for(unsigned j=0;j<6;j++)ticks=(ticks<<8)|plain[j];
        assert(ticks==0x1a0203040500ULL+i && plain[7]==i && plain[6]==0);
        start=ends[i];
    }
    unsigned completed=0;
    for(size_t offset=0;offset<=n;offset++){
        while(completed<16 && ends[completed]<=offset)++completed;
        unsigned expected=0;
        for(unsigned j=0;j<16;j++)expected+=ends[j]<=offset;
        assert(completed==expected);
    }
    modes_frame_t f={.len_bytes=14,.beast_ticks=123,.beast_clock_valid=false};
    assert(encode(&f,buf,sizeof(buf))==23);
    for(unsigned j=2;j<8;j++)assert(buf[j]==0);
    f.beast_clock_valid=true;enabled=false;
    assert(encode(&f,buf,sizeof(buf))==23);
    for(unsigned j=2;j<8;j++)assert(buf[j]==0);
    return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    p=Path(d);c=p/"beast.c";c.write_text(prefix+feedback+encoder.group(0)+driver)
    exe=p/"beast"
    subprocess.run([shutil.which("gcc") or "gcc","-std=c11","-Wall","-Wextra","-Werror",str(c),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
print("Beast encoding/order/timestamp and feedback freshness regression: PASS")
