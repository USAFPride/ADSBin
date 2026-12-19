/* Insert firmware types and functions in a temporary translation unit. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "demod_stream.h"
/* IQ_HEADER */
/* USB_STATS */
enum { USB_TRANSFER_STATUS_COMPLETED, USB_TRANSFER_STATUS_NO_DEVICE,
       USB_TRANSFER_STATUS_STALL, USB_TRANSFER_STATUS_CANCELED, TRANSIENT, OVERFLOW, TIMEOUT };
typedef struct {
    void *context;
    uint8_t *data_buffer;
    int status, actual_num_bytes, num_bytes;
} usb_transfer_t;
typedef struct {
    bool want_stream, pipe_canceling, pipe_probe_attempted, mlat_clock_invalid;
    bool do_recover, do_restream, gap_pending, have_i;
    uint8_t pending_i;
    int dev, bulk_ep, urbs_inflight, last_error;
    usb_transfer_t *urb[2];
    int64_t last_block_us, rate_window_us;
    uint64_t rate_window_bytes, mlat_sample_index;
    uint32_t block_seq;
    usb_rtlsdr_stats_t stats;
} usb_rtlsdr_dev_t;
#define RTLSDR_URB_SIZE 32768u
#define ESP_OK 0
#define pdTRUE 1
#define ADSBIN_ERR_USB_STALL 1
#define lock() ((void)0)
#define unlock() ((void)0)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define xTaskNotify(...) ((void)0)
#define usb_host_endpoint_halt(...) ((void)0)
#define usb_host_endpoint_flush(...) ((void)0)
#define usb_host_endpoint_clear(...) ((void)0)
#define usb_host_client_handle_events(...) ((void)0)
#define xRingbufferSendAcquire(r,s,n,t) acquire(s,n)
#define xRingbufferSendComplete(r,s) deliver(s)
typedef int esp_err_t;
static struct {
    usb_rtlsdr_dev_t dev[1];
    bool task_run, task;
    unsigned block_size_pairs;
} s_ctx;
static unsigned s_diag_urb_counter, submissions, fail_submit, delivered;
static int64_t adsbin_now_us(void) { static int64_t t; return ++t; }
static int usb_host_transfer_submit(usb_transfer_t *x) { return ++submissions==fail_submit; }
static _Alignas(iq_block_t) uint8_t slot[sizeof(iq_block_t)+RTLSDR_URB_SIZE];
static uint8_t input[RTLSDR_URB_SIZE], output[2*RTLSDR_URB_SIZE];
static bool full, gap, valid, reused;
static demod_stream_t stream_state;
static uint64_t origin;
static unsigned sequence;
static __attribute__((noinline)) bool acquire(void **p,size_t n) {
    assert(n<=sizeof(slot));
    if (full) return false;
    *p=slot;
    return true;
}
static void deliver(iq_block_t *b) {
    assert(b->n_bytes && !(b->n_bytes&1) && b->n_bytes<=2*s_ctx.block_size_pairs);
    assert(delivered+b->n_bytes<=sizeof(output));
    memcpy(output+delivered,b->samples,b->n_bytes);
    delivered+=b->n_bytes;
    gap=b->stream_gap;
    valid=b->sample_clock_valid;
    origin=b->sample_index;
    sequence=b->seq;
    const iq_block_t *blk=b;
    /* HANDLE_GAP */
    reused=demod_stream_contiguous(&stream_state,blk->seq,origin,valid);
    const uint16_t tail=7;
    demod_stream_save(&stream_state,&tail,1,0,sequence,origin+blk->n_bytes/2-1,0,valid);
}
#define ESP_ERR_INVALID_STATE 2
#define usb_host_lib_handle_events(t,f) ((void)(f))
#define vTaskDelay(t) ((void)0)
/* CALLBACK */
#if !HISTORICAL
static int pulse, fail_pulse;
static int step(int value) {
    assert(pulse<4 && value==((int[]){0x1002,0,1,0})[pulse]);
    return ++pulse==fail_pulse;
}
#define RTL_DEMOD_SOFT_RST_ON 1
#define RTL_DEMOD_SOFT_RST_OFF 0
#define rtl_write_reg(d,r,b,v,n) step(v)
#define rtl_demod_write(d,r,v,n) step(v)
static int restart(usb_rtlsdr_dev_t *d,int fault) {
    assert(d->do_restream && !d->do_recover && !d->urbs_inflight);
    d->do_restream=false;
    cancel_urbs(d);
    pulse=0;
    fail_pulse=fault;
    /* RESET_SEQUENCE */
    return rerr;
}
#endif
static usb_rtlsdr_dev_t *reset(void) {
    memset(&s_ctx,0,sizeof(s_ctx));
    memset(slot,0,sizeof(slot));
    s_ctx.task_run=true;
    s_ctx.block_size_pairs=16384;
    s_ctx.dev[0].want_stream=true;
    s_ctx.dev[0].urbs_inflight=1;
    submissions=fail_submit=delivered=0;
    demod_stream_reset(&stream_state);
    full=gap=valid=false;
    return s_ctx.dev;
}
static void receive(int status,int offset,int bytes) {
    usb_transfer_t x={s_ctx.dev,input+offset,status,bytes,RTLSDR_URB_SIZE};
    bulk_in_cb(&x);
}
int main(void) {
    for (unsigned i=0;i<sizeof(input);i++) input[i]=(i*37u+i/256u)&255u;
#if !HISTORICAL
    size_t bytes;
    assert(iq_ring_size(16384,8,&bytes) && bytes==8*(sizeof(iq_block_t)+12+32768));
    assert(!iq_ring_size(1u<<31,8,&bytes));
    assert(!iq_ring_size(16384,UINT32_MAX,&bytes));
    assert(!iq_ring_size(0,1,&bytes));
#endif
    unsigned failures=0;
    for (int split=1;split<32768;split++) {
        usb_rtlsdr_dev_t *d=reset();
        receive(0,0,split);
        receive(0,0,0);
        receive(0,split,32768-split);
        assert(d->stats.urb_input_bytes==32768 && submissions==3);
        failures+=delivered!=32768 || memcmp(input,output,32768) || d->mlat_sample_index!=16384;
    }
    printf("USB splits with loss or corruption: %u/32767\n",failures);
    assert(failures==(HISTORICAL ? 16384u : 0u));
    usb_rtlsdr_dev_t *d=reset();
#if HISTORICAL
    receive(TRANSIENT,0,0);
    receive(0,0,2);
    receive(TRANSIENT,0,0);
    receive(0,2,2);
    assert(!valid && !gap && reused);
    cancel_urbs((usb_rtlsdr_dev_t[1]){{0}});
    return 0;
#else
    const int errors[]={TRANSIENT,OVERFLOW,TIMEOUT,USB_TRANSFER_STATUS_CANCELED,
                        USB_TRANSFER_STATUS_STALL};
    for(unsigned k=0;k<sizeof(errors)/sizeof(errors[0]);k++) {
        for(int lost=0;lost<4;lost++) {
            d=reset();
            d->urbs_inflight=2;
            receive(0,0,1);
            assert(d->have_i && !d->do_restream);
            receive(errors[k],1,lost);
            assert(!d->have_i && d->do_restream && submissions==1);
            receive(0,1+lost,3); /* queued completion, possibly Q first */
            assert(!delivered && !d->mlat_sample_index && submissions==1);
            assert(!restart(d,0) && pulse==4 && d->urbs_inflight==1);
            receive(0,8,3);
            receive(0,11,1);
            assert(!memcmp(output,input+8,4) && delivered==4 && !valid && reused);
        }
    }
    d=reset();
    d->urbs_inflight=2;
    fail_submit=1;
    receive(0,0,1);
    receive(0,1,3);
    assert(!d->have_i && !delivered && submissions==1 && !restart(d,0));
    receive(0,8,2);
    assert(gap && !valid && !memcmp(output,input+8,2));
    d=reset();
    receive(0,0,1);
    d->pipe_canceling=true;
    receive(USB_TRANSFER_STATUS_CANCELED,0,0);
    assert(!d->do_restream && !d->have_i && !d->urbs_inflight);
    for(int fault=1;fault<=4;fault++) {
        d=reset();
        receive(0,0,1);
        receive(TRANSIENT,0,0);
        assert(restart(d,fault)!=ESP_OK && submissions==1 && d->pipe_canceling);
    }
    d=reset();
    d->urbs_inflight=2;
    receive(0,0,1);
    receive(TRANSIENT,0,0);
    receive(USB_TRANSFER_STATUS_NO_DEVICE,0,0);
    assert(d->do_recover && !delivered && !d->urbs_inflight);
    d=reset();
    for(int i=0;i<3;i++) {
        receive(0,0,1);
        receive(TRANSIENT,0,0);
        assert(!restart(d,0));
        receive(0,2,2);
        assert(gap && !valid && !reused && origin==(unsigned)i);
    }
#endif
    receive(0,4,2);
    assert(!gap && !valid && reused);
    d=reset();
    d->block_seq=UINT32_MAX-1;
    receive(0,0,1);
    receive(0,0,32768);
    assert(delivered==32768 && d->have_i && sequence==UINT32_MAX);
    assert(output[0]==input[0] && !memcmp(output+1,input,32767));
    receive(0,0,1);
    assert(sequence==0 && origin==16384 && reused && !d->have_i);
    assert(output[32768]==input[32767] && output[32769]==input[0]);
    d=reset();
    s_ctx.block_size_pairs=2;
    receive(0,0,1);
    full=true;
    receive(0,1,4);
    full=false;
    receive(0,5,5);
    assert(d->stats.overflow_drops==1 && d->stats.total_blocks==2 && delivered==6);
    assert(!memcmp(output,input+4,6) && origin==4 && sequence==3 && valid);
    d=reset();
    receive(0,0,1);
    receive(TRANSIENT,0,0);
#if !HISTORICAL
    assert(!restart(d,0));
#endif
    full=true;
    receive(0,2,2);
    full=false;
    receive(0,4,2);
    assert(gap && !valid && origin==1 && !memcmp(output,input+4,2));
    d->urbs_inflight=0;
    cancel_urbs(d);
    assert(d->gap_pending && !d->have_i && d->mlat_clock_invalid);
    d=reset();
    fail_submit=1;
    receive(0,0,1);
    assert(d->do_restream && d->stats.urb_submit_failures==1 && !d->urbs_inflight && !d->have_i);
    d=reset();
    receive(USB_TRANSFER_STATUS_STALL,0,0);
    assert(d->do_restream && !d->urbs_inflight && d->gap_pending);
    d=reset();
    receive(USB_TRANSFER_STATUS_NO_DEVICE,0,0);
    assert(d->do_recover && !d->urbs_inflight && !submissions);
    d=reset();
    receive(0,0,-1);
    assert(!submissions && d->do_restream && !delivered);
    d=reset();
    usb_transfer_t other={0};
    d->urb[1]=&other;
    receive(0,0,32768);
    assert(d->urbs_inflight==2 && submissions==2 && d->pipe_probe_attempted);
    d->pipe_canceling=true;
    receive(USB_TRANSFER_STATUS_CANCELED,0,0);
    receive(USB_TRANSFER_STATUS_CANCELED,0,0);
    assert(!d->urbs_inflight && submissions==2);
    puts("USB ownership, pressure, gaps and rearm checks passed");
}
