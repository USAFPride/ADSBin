/* Standalone native replay only. Never send candidate traces to disk. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

static void resources(void)
{
#ifdef _WIN32
    FILETIME start,end,k,u;
    PROCESS_MEMORY_COUNTERS mem = {0};
    if (!GetProcessTimes(GetCurrentProcess(),&start,&end,&k,&u) ||
        !K32GetProcessMemoryInfo(GetCurrentProcess(),&mem,sizeof(mem))) exit(5);
    double cpu = ((double)k.dwHighDateTime+u.dwHighDateTime)*4294967296.0
                 + k.dwLowDateTime + (double)u.dwLowDateTime;
    printf("R %.6f %llu\n",cpu/1e7,(unsigned long long)mem.PeakWorkingSetSize);
#else
    struct rusage r;
    if (getrusage(RUSAGE_SELF,&r)) exit(5);
    printf("R %.6f %llu\n",r.ru_utime.tv_sec+r.ru_stime.tv_sec+
           (r.ru_utime.tv_usec+r.ru_stime.tv_usec)/1e6,
           (unsigned long long)r.ru_maxrss*1024);
#endif
}

static uint32_t state;
static unsigned random32(void)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

/* Exactly 250 million pairs per family, no repeated buffers. */
static size_t input(uint8_t *iq, unsigned block, FILE *f, uint64_t pair, int family)
{
    if (!family) return fread(iq,1,2*block,f);
    if (pair >= 250000000u) return 0;
    if (!pair) state = 0x71ac029u + family;
    if (pair+block > 250000000u) block = (unsigned)(250000000u-pair);
    for (unsigned i=0; i<block; ++i) {
        unsigned v=random32(), x=v&255, y=(v>>8)&255;
        if (family==2 && (v>>24)>3) {
            x=120+(x&15); y=120+(y&15);
        } else if (family==3) {
            /* Square-wave interferer with amplitude jitter. */
            x=((i&4)?192:0)+(x&63);
            y=(((i+2)&4)?192:0)+(y&63);
        } else if (family==4) {
            if (x>159) x=255;
            if (x<96) x=0;
            if (y>159) y=255;
            if (y<96) y=0;
        }
        iq[2*i]=(uint8_t)x;
        iq[2*i+1]=(uint8_t)y;
    }
    return 2*block;
}
