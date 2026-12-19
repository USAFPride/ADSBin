/* Private host process. Event output must go only to the Python parent. */
int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    FILE *f = fopen(argv[1],"rb");
    unsigned family=atoi(argv[2]), block=atoi(argv[4]);
    recovery_pressure=atoi(argv[3]);
    if (!f || family>4 || !block || block>DEMOD_MAX_IQ_PAIRS) return 2;
    static uint8_t iq[32768];
    static uint16_t mag[DEMOD_MAX_IQ_PAIRS+DEMOD_STREAM_TAIL], lut[128*128];
    conversion.mag=mag;
    conversion.mag_cap=sizeof(mag)/sizeof(mag[0]);
    conversion.mag_lut=lut;
    for (unsigned v=0; v<256; v++) {
        unsigned folded=(v^((v>>7)-1u))&127u;
        mag_row[v]=folded<<7;
        mag_col[v]=folded;
    }
    for (unsigned i=0; i<128; i++)
        for (unsigned q=0; q<128; q++)
            lut[(i<<7)|q]=(uint16_t)(sqrt((i+0.5)*(i+0.5)+(q+0.5)*(q+0.5))
                *65535.0/sqrt(2.0*127.5*127.5)+0.5);
    demod_stream_t stream={0};
    uint64_t pair=0;
    uint32_t seq=0;
    size_t bytes;
    while ((bytes=input(iq,block,f,pair,family))) {
        unsigned n=block_to_magnitude(iq,bytes);
        if (!n) return 3;
        if (!demod_stream_contiguous(&stream,seq,pair,true))
            demod_stream_reset(&stream);
        unsigned carry=stream.count;
        if (carry) {
            memmove(mag+carry,mag,n*sizeof(*mag));
            memcpy(mag,stream.samples,carry*sizeof(*mag));
        }
        uint64_t origin=pair-carry;
        int64_t us=carry ? stream.first_us : (int64_t)(pair/2);
        unsigned total=n+carry;
        unsigned used=process_magnitude(mag,total,us,2000000,origin,true,0,0,true);
        if (used>total || total-used>DEMOD_STREAM_TAIL) return 4;
        demod_stream_save(&stream,mag,total,used,seq++,origin,us,true);
        pair+=n;
    }
    if (ferror(f)) return 5;
    fclose(f);
    printf("N %llu\n",(unsigned long long)pair);
    resources();
    return 0;
}
