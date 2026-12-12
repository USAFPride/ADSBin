/**
 * @file    adsbin_app.c
 * @brief   ADSBin entry point + full Stage-3 pipeline wiring (plan S2).
 *
 * @details
 *   `main` is the top of the dependency graph: it is the ONLY translation unit
 *   that constructs the shared inter-task IPC (the IQ ring + the frame/msg
 *   queues), creates every FreeRTOS task and pins it to its design core, and
 *   calls each component's `*_start()` / `*_init()` entry point. Components never
 *   create the shared queues or pin themselves; they receive the handles.
 *
 *   The realised S2 data flow:
 *
 *     usb_rtlsdr (Core 0)                       demod1090 (Core 0)
 *       └─ IQ ring (owned by usb_rtlsdr) ────────►┐
 *                                                 │ magnitude/preamble/bit-slice
 *                                                 ▼
 *                                        frame_queue (modes_frame_t, by value)
 *                                                 │
 *     ┌───────────────────────────────────────────┘
 *     ▼  DECODE GLUE TASK (Core 1, owned here)
 *   modes_decode_frame() ──► adsb_msg_t ──► msg_queue
 *                                                       └► status_notify_traffic()
 *                                                 │
 *     ┌───────────────────────────────────────────┘
 *     ▼  TRAFFIC GLUE TASK (Core 1, owned here)
 *   traffic_ingest() + ~1 Hz traffic_age()
 *
 *   Additional Core-1 helper main owns:
 *     - the read-only serial status console, used by the host diagnostic tools.
 *
 *   The glue tasks exist because demod1090 and modes_decode are deliberately
 *   decoupled (they share only the POD `modes_frame_t` / `adsb_msg_t` ABI), so
 *   the cross-component "pop a frame, decode it, fan the result out" plumbing is
 *   integration policy and therefore lives here, not in any one component.
 *
 * @copyright Novabox / ADSBin. Receive-only, experimental, non-certified.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <inttypes.h>   // PRIX32 / PRIu32 for portable 32-bit log formatting
#include <string.h>
#include <math.h>       // NAN / isnan() for the +STATUS temperature tokens

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_idf_version.h"
#include "sdkconfig.h"

#include <stdio.h>    // fputs/fflush for the serial status reply (text; CRLF-safe).
#include <unistd.h>   // read()/STDIN_FILENO for UNBUFFERED console input — see the
                      // status console task for why stdio getchar() won't do.

#include "adsbin_app.h"     // pipeline plumbing + task tuning knobs (frozen)
#include "adsbin_types.h"   // ADSBIN_CORE_*, adsbin_now_us(), modes_frame_t, adsb_msg_t

// Component public contracts (the frozen source of truth for every call below).
#include "adsbin_config.h"  // config_init / config_get
#include "receiver_ref.h"        // receiver_ref_init / receiver_ref_get
#include "usb_rtlsdr.h"     // RTL-SDR USB-HS host driver
#include "demod1090.h"      // 1090ES demodulator (Core 0)
#include "modes_crc.h"
#include "modes_decode.h"   // Mode-S / ADS-B decoder (Core 1)
#include "traffic.h"        // traffic table manager (Core 1)
#include "wifi_link.h"
#include "wifi_station.h"
#include "remote_beast.h"
#include "web_ui.h"
#include "device_security.h"
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
#include "remote_wireguard.h"
#endif      // open SoftAP on the on-board C6 (esp-hosted, S10)
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "status.h"         // LEDs + temperature watchdog

/// Log tag for the application core.
static const char *TAG = "adsbin";

/* ───────────────────────────────────────────────────────────────────────────
 *  Task stacks. Sized for the work each task actually does: the glue tasks do a
 *  queue pop + one decode/ingest call (the heavy LUT/CPR state lives inside the
 *  components, on the heap), so they stay modest. The inject console only parses
 *  a short hex line.
 * ─────────────────────────────────────────────────────────────────────────── */
#define ADSBIN_DECODE_TASK_STACK   6144   /**< decode glue: modes_decode_frame().  */
#define ADSBIN_TRAFFIC_TASK_STACK  4096   /**< traffic glue: ingest + age.         */
#define ADSBIN_CONSOLE_TASK_STACK   4096   /**< Serial status line reader.        */

/* Bench RF diagnostics: run on Core 1, never in the USB/DSP hot path.
 * Actual input sample rate, ring drops, and I/Q range distinguish a USB
 * throughput problem from a flatline tuner or too-strict demodulator. */
/* Fixed-size counters; independent of RF and Beast drops. */
static _Atomic uint32_t local_offered,local_dropped,local_merged,local_errors;
static _Atomic uint32_t local_queue_peak,local_ingest_peak_us,local_age_peak_us;
static void local_peak(_Atomic uint32_t *peak,uint32_t value)
{
    uint32_t old=atomic_load_explicit(peak,memory_order_relaxed);
    while(value>old && !atomic_compare_exchange_weak_explicit(peak,&old,value,
        memory_order_relaxed,memory_order_relaxed)){}
}
static adsbin_pipeline_t s_pipeline;          /**< IQ ring + frame/msg queues.     */

static void rf_diag_task(void *arg)
{
    (void)arg;
    usb_rtlsdr_stats_t prev_usb = {0};
    static demod1090_stats_t prev_demod;
    int64_t previous_us = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        usb_rtlsdr_stats_t u = {0};
        static demod1090_stats_t d;
        if (usb_rtlsdr_get_stats(&u) != ESP_OK) continue;
        demod1090_get_stats(&d);
        int64_t now_us = esp_timer_get_time();
        if (!previous_us || now_us <= previous_us ||
            d.frames_validated < prev_demod.frames_validated ||
            u.total_bytes < prev_usb.total_bytes) {
            prev_usb = u;
            prev_demod = d;
            previous_us = now_us;
            continue;
        }
        double elapsed = (now_us-previous_us)/1000000.0;
        ESP_LOGW("rf_diag",
                 "elapsed=%.3fs VALID/sec=%.2f SPS=%lu CAL_SPS=%lu USB_blocks/window=%llu USB_bytes/window=%llu "
                 "USB_drops/window=%llu DSP_blocks/window=%llu DSP_drops/window=%llu "
                 "DSP_samples/window=%llu PRE/window=%llu FRM/window=%llu "
                 "INCOMPLETE/window=%llu UNSUPPORTED/window=%llu "
                 "CRCFAIL/window=%llu VALID/window=%llu QDROP/window=%llu "
                 "IQ_I=[%u,%u] IQ_Q=[%u,%u] IQ_pairs=%lu",
                 elapsed, (d.frames_validated-prev_demod.frames_validated)/elapsed,
                 (unsigned long)u.measured_sps,
                 (unsigned long)u.mlat_cal_rate_sps,
                 (unsigned long long)(u.total_blocks - prev_usb.total_blocks),
                 (unsigned long long)(u.total_bytes - prev_usb.total_bytes),
                 (unsigned long long)(u.overflow_drops - prev_usb.overflow_drops),
                 (unsigned long long)(d.iq_blocks_consumed - prev_demod.iq_blocks_consumed),
                 (unsigned long long)(d.iq_blocks_dropped - prev_demod.iq_blocks_dropped),
                 (unsigned long long)(d.samples_processed - prev_demod.samples_processed),
                 (unsigned long long)(d.preambles_detected - prev_demod.preambles_detected),
                 (unsigned long long)(d.frames_emitted - prev_demod.frames_emitted),
                 (unsigned long long)(d.candidates_incomplete - prev_demod.candidates_incomplete),
                 (unsigned long long)(d.candidates_unsupported_df - prev_demod.candidates_unsupported_df),
                 (unsigned long long)(d.candidates_crc_failed - prev_demod.candidates_crc_failed),
                 (unsigned long long)(d.frames_validated - prev_demod.frames_validated),
                 (unsigned long long)(d.queue_overflows - prev_demod.queue_overflows),
                 (unsigned)u.iq_min_i, (unsigned)u.iq_max_i,
                 (unsigned)u.iq_min_q, (unsigned)u.iq_max_q,
                 (unsigned long)u.iq_sample_pairs);
        /* Instrumentation on the 1090 USB device only. The 12 ms threshold is
         * above the 8.192 ms ideal spacing of 32 KiB at 2.0 MS/s. Intervals
         * >=100 ms are reported separately, not averaged (e.g. recovery). */
        const uint64_t completed = u.urb_completions - prev_usb.urb_completions;
        const uint64_t gaps = u.urb_gap_count - prev_usb.urb_gap_count;
        const uint64_t gap_us = u.urb_gap_sum_us - prev_usb.urb_gap_sum_us;
        const uint64_t sampled = u.urb_prestats_samples - prev_usb.urb_prestats_samples;
        const uint64_t prestats_us = u.urb_prestats_sum_us - prev_usb.urb_prestats_sum_us;
        ESP_LOGW("usb_perf",
                 "elapsed=%.3fs URB/window=%llu USB_input_B/window=%llu SHORT/window=%llu "
                 "GAP_avg_us=%llu GAP_max_seen_us=%lu GAP_over12ms/window=%llu "
                 "GAP_over100ms/window=%llu PRESTATS_avg_us=%llu PRESTATS_max_seen_us=%lu "
                 "PRESTATS_n/window=%llu RESUBMIT_fail/window=%llu",
                 elapsed,
                 (unsigned long long)completed,
                 (unsigned long long)(u.urb_input_bytes - prev_usb.urb_input_bytes),
                 (unsigned long long)(u.urb_short_transfers - prev_usb.urb_short_transfers),
                 (unsigned long long)(gaps ? gap_us / gaps : 0),
                 (unsigned long)u.urb_gap_max_us,
                 (unsigned long long)(u.urb_gap_over_12ms - prev_usb.urb_gap_over_12ms),
                 (unsigned long long)(u.urb_gap_over_100ms - prev_usb.urb_gap_over_100ms),
                 (unsigned long long)(sampled ? prestats_us / sampled : 0),
                 (unsigned long)u.urb_prestats_max_us,
                 (unsigned long long)sampled,
                 (unsigned long long)(u.urb_submit_failures - prev_usb.urb_submit_failures));
        uint64_t pb=d.profile_blocks-prev_demod.profile_blocks;
        if(pb){
            ESP_LOGI("demod1090","PROFILE/blk: magnitude=%llu cyc preamble-scan=%llu cyc (n=%llu) stack_free_bytes=%u pressure_blocks=%llu pressure_high_blocks=%llu",
                (unsigned long long)((d.profile_mag_cycles-prev_demod.profile_mag_cycles)/pb),
                (unsigned long long)((d.profile_scan_cycles-prev_demod.profile_scan_cycles)/pb),
                (unsigned long long)pb,(unsigned)d.stack_free_bytes,
                (unsigned long long)(d.pressure_blocks-prev_demod.pressure_blocks),
                (unsigned long long)(d.pressure_high_blocks-prev_demod.pressure_high_blocks));
        }
#define RF_DELTA(field) ((unsigned long long)(d.field-prev_demod.field))
        ESP_LOGI("demod1090","RECOVERY window: phase=%llu crc=%llu ref_pre=%llu ref_valid=%llu weak=%llu df11=%llu advanced=%llu split=%llu split_valid=%llu unknown_icao=%llu header_recovered=%llu df11_direct=%llu noise_skips=%llu",
            RF_DELTA(phase_recovered),RF_DELTA(crc_recovered),RF_DELTA(reference_preambles),
            RF_DELTA(reference_valid),RF_DELTA(weak_recovered),RF_DELTA(df11_overlay),
            RF_DELTA(advanced_recovered),RF_DELTA(split_candidates),RF_DELTA(split_recovered),
            RF_DELTA(candidates_unknown_icao),RF_DELTA(header_recovered),RF_DELTA(df11_direct),
            RF_DELTA(noise_recovery_skipped));
        ESP_LOGI("demod1090","CONTRAST window: bins=0-255/256-767/768-1274/1275+ valid=%llu/%llu/%llu/%llu rejected=%llu/%llu/%llu/%llu",
            RF_DELTA(frame_contrast_valid[0]),RF_DELTA(frame_contrast_valid[1]),
            RF_DELTA(frame_contrast_valid[2]),RF_DELTA(frame_contrast_valid[3]),
            RF_DELTA(frame_contrast_rejected[0]),RF_DELTA(frame_contrast_rejected[1]),
            RF_DELTA(frame_contrast_rejected[2]),RF_DELTA(frame_contrast_rejected[3]));
        ESP_LOGI("demod1090","ACQUISITION window: unknown_df=0:%llu,4:%llu,5:%llu,11:%llu,16:%llu,20:%llu,21:%llu",
            RF_DELTA(unknown_df[0]),RF_DELTA(unknown_df[4]),RF_DELTA(unknown_df[5]),
            RF_DELTA(unknown_df[11]),RF_DELTA(unknown_df[16]),RF_DELTA(unknown_df[20]),RF_DELTA(unknown_df[21]));
        ESP_LOGI("demod1090","DF rates: elapsed=%.3fs total=%.2f DF0=%.2f DF4=%.2f DF5=%.2f DF11=%.2f DF16=%.2f DF17=%.2f DF18=%.2f DF20=%.2f DF21=%.2f",
            elapsed,(double)RF_DELTA(frames_validated)/elapsed,
            (double)RF_DELTA(validated_df[0])/elapsed,(double)RF_DELTA(validated_df[4])/elapsed,
            (double)RF_DELTA(validated_df[5])/elapsed,(double)RF_DELTA(validated_df[11])/elapsed,
            (double)RF_DELTA(validated_df[16])/elapsed,(double)RF_DELTA(validated_df[17])/elapsed,
            (double)RF_DELTA(validated_df[18])/elapsed,(double)RF_DELTA(validated_df[20])/elapsed,
            (double)RF_DELTA(validated_df[21])/elapsed);
#undef RF_DELTA
        static uint32_t prev_offered,prev_dropped,prev_merged,prev_errors;
        uint32_t offered=atomic_load_explicit(&local_offered,memory_order_relaxed);
        uint32_t dropped_local=atomic_load_explicit(&local_dropped,memory_order_relaxed);
        uint32_t merged=atomic_load_explicit(&local_merged,memory_order_relaxed);
        uint32_t errors=atomic_load_explicit(&local_errors,memory_order_relaxed);
        uint32_t peak=atomic_exchange_explicit(&local_queue_peak,0u,memory_order_relaxed);
        uint32_t ingest=atomic_exchange_explicit(&local_ingest_peak_us,0u,memory_order_relaxed);
        uint32_t age=atomic_exchange_explicit(&local_age_peak_us,0u,memory_order_relaxed);
        ESP_LOGI("traffic_diag","offered=%lu processed=%lu local_drops=%lu errors=%lu queue_now=%u queue_peak_sampled=%lu ingest_max_us=%lu age_max_us=%lu",
            (unsigned long)(offered-prev_offered),(unsigned long)(merged-prev_merged),
            (unsigned long)(dropped_local-prev_dropped),(unsigned long)(errors-prev_errors),
            (unsigned)uxQueueMessagesWaiting(s_pipeline.msg_queue),
            (unsigned long)peak,(unsigned long)ingest,(unsigned long)age);
        prev_offered=offered;prev_merged=merged;prev_dropped=dropped_local;prev_errors=errors;
#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG)
        static remote_beast_stats_t prev_beast;
        remote_beast_stats_t beast={0};
        remote_beast_get_stats(&beast);
        ESP_LOGI("beast_diag","connected=%u sent=%lu dropped=%lu offline=%lu queued=%lu",
            (unsigned)beast.connected,(unsigned long)(beast.sent-prev_beast.sent),
            (unsigned long)(beast.dropped-prev_beast.dropped),
            (unsigned long)(beast.discarded_offline-prev_beast.discarded_offline),
            (unsigned long)beast.queued);
        prev_beast=beast;
#endif
        ESP_LOGI("memory_diag",
                 "internal_free=%u internal_min=%u internal_largest=%u psram_free=%u psram_min=%u psram_largest=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        prev_usb = u;
        prev_demod = d;
        previous_us = now_us;
    }
}

/* ───────────────────────────────────────────────────────────────────────────
 *  Pipeline cadence / sizing knobs.
 * ─────────────────────────────────────────────────────────────────────────── */
#define ADSBIN_AGE_INTERVAL_US     (1000000)   /**< traffic_age() cadence (~1 Hz).  */
#define ADSBIN_DECODE_POP_TICKS    portMAX_DELAY /**< block on the frame queue.     */
#define ADSBIN_TRAFFIC_POP_MS      100         /**< msg-queue poll so age can run.  */
#define ADSBIN_CONSOLE_MAX_LINE     80          /**< Maximum serial console command length. */

/* ───────────────────────────────────────────────────────────────────────────
 *  Singleton plumbing + the handles the glue tasks need. Built once in
 *  adsbin_app_init()/adsbin_app_start(); read-only thereafter from the tasks.
 * ─────────────────────────────────────────────────────────────────────────── */

static traffic_handle_t  s_traffic;           /**< Traffic table instance.         */

/* Safe snapshot for read-only web telemetry; traffic owns its own lock. */
static size_t web_ui_aircraft_count(void)
{
    return s_traffic ? traffic_count(s_traffic) : 0u;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Receiver reference helper
 *
 *  modes_decode wants a per-call receiver_ref reference for *local* CPR. receiver_ref_get()
 *  is non-blocking and internally synchronized, so we simply snapshot it once per
 *  frame on the decode task; that always reflects the latest manual/GPS fix
 *  without main caching anything stale.
 * ═══════════════════════════════════════════════════════════════════════════ */

/**
 * @brief Copy the current receiver_ref reference, returning NULL when unset.
 *
 * @param scratch  Caller-provided storage to copy the reference into.
 * @return @p scratch when a valid reference exists, else NULL (=> global CPR).
 */
static const receiver_ref_t *receiver_ref_snapshot(receiver_ref_t *scratch)
{
    // receiver_ref_get() always fills the struct (even when !valid) so the caller can
    // inspect valid/source; we translate "!valid" into the NULL the decode/local
    // CPR contract expects ("NULL or !valid => global only").
    if (receiver_ref_get(scratch) != ESP_OK || !scratch->valid) {
        return NULL;
    }
    return scratch;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  DECODE GLUE TASK (Core 1)
 *
 *  Pops candidate frames from demod1090's output queue, runs the full Mode-S /
 *  ADS-B decode against the live receiver_ref reference, and on MODES_OK fans the
 *  decoded message out: (a) onto msg_queue for the traffic task, (b) to any sink
 *  that opted into per-message feed, and (c) to the status LED heartbeat.
 * ═══════════════════════════════════════════════════════════════════════════ */

/**
 * @brief Core-1 decode worker: frame_queue -> modes_decode_frame -> msg_queue.
 */
static void decode_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "decode task up on core %d", xPortGetCoreID());

    modes_frame_t  frame;     // by-value frame popped from the queue
    adsb_msg_t     msg;       // decoded result handed to traffic/sinks
    receiver_ref_t  own;       // scratch for the per-frame receiver_ref snapshot

    for (;;) {
        // Block until demod1090 hands us a candidate frame. The frame is POD and
        // copied by value out of the queue, so demod1090 may recycle its slot
        // the instant the receive returns — we own this copy.
        if (xQueueReceive(s_pipeline.frame_queue, &frame, ADSBIN_DECODE_POP_TICKS) != pdTRUE) {
            continue;
        }

        /*
         * Every frame from this queue has passed demodulator
         * validation. Forward independently of local decoding.
         */
#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG)
        remote_beast_offer(&frame);
#endif

        if(frame.df!=17u && frame.df!=18u){
            memset(&msg,0,sizeof(msg));
            uint32_t addr=0;
            if(frame.df==11u)
                addr=((uint32_t)frame.data[1]<<16)|((uint32_t)frame.data[2]<<8)|frame.data[3];
            else if(!adsbin_modes_crc_syndrome(frame.data,frame.len_bytes,&addr))
                continue;
            if(!addr || addr>=0xFFFFFFu)continue;
            msg.icao=addr;
            msg.rx_time_us=frame.rx_time_us;
            msg.downlink_format=frame.df;
            msg.signal_level=(int16_t)(frame.signal_level/2u);
            if(frame.df==5u||frame.df==21u){
                unsigned id=((unsigned)(frame.data[2]&31u)<<8)|frame.data[3];
                /* ID13 bit order C1 A1 C2 A2 C4 A4 X B1 D1 B2 D2 B4 D4. */
                if(id && !(id&0x40u)){
                    unsigned a=((id>>11)&1u)|(((id>>9)&1u)<<1)|(((id>>7)&1u)<<2);
                    unsigned b=((id>>5)&1u)|(((id>>3)&1u)<<1)|(((id>>1)&1u)<<2);
                    unsigned c=((id>>12)&1u)|(((id>>10)&1u)<<1)|(((id>>8)&1u)<<2);
                    unsigned d=((id>>4)&1u)|(((id>>2)&1u)<<1)|((id&1u)<<2);
                    msg.squawk=(uint16_t)((a<<12)|(b<<8)|(c<<4)|d);
                    msg.has_squawk=true;
                }
            }
            if((frame.df==20u||frame.df==21u)&&frame.len_bytes==14u&&frame.data[4]==0x20u){
                uint64_t packed=0;
                for(unsigned k=5u;k<11u;++k)packed=(packed<<8)|frame.data[k];
                bool ok=true,nonblank=false;
                for(unsigned k=0;k<8u;++k){
                    unsigned code=(unsigned)(packed>>(42u-6u*k))&63u;
                    char ch=code>=1u&&code<=26u?(char)('A'+code-1u):
                        code>=48u&&code<=57u?(char)('0'+code-48u):code==32u?' ':0;
                    if(!ch){ok=false;break;}
                    msg.callsign[k]=ch;if(ch!=' ')nonblank=true;
                }
                msg.callsign[8]=0;msg.has_callsign=ok&&nonblank;
            }
            if(frame.df==0u||frame.df==4u||frame.df==16u||frame.df==20u){
                unsigned ac=((unsigned)(frame.data[2]&31u)<<8)|frame.data[3];
                if((ac&0x50u)==0x10u){
                    unsigned n=((ac&0x1F80u)>>2)|((ac&0x20u)>>1)|(ac&15u);
                    msg.altitude_ft=(int32_t)n*25-1000;
                    msg.has_altitude=true;
                }
            }
        }else{
            const receiver_ref_t *ref=receiver_ref_snapshot(&own);
            modes_result_t r=modes_decode_prevalidated_frame(frame.data,frame.len_bytes,
                frame.rx_time_us,ref,&msg);
            if(r!=MODES_OK){
                /* Even unsupported ES payloads identify a validated transmitter. */
                memset(&msg,0,sizeof(msg));
                msg.icao=((uint32_t)frame.data[1]<<16)|((uint32_t)frame.data[2]<<8)|frame.data[3];
                if(!msg.icao||msg.icao>=0xFFFFFFu)continue;
                msg.rx_time_us=frame.rx_time_us;
                msg.signal_level=-1;
            }
            msg.downlink_format=frame.df;
        }

        // (a) Hand the decoded observation to the traffic task. Bounded wait so a
        //     wedged traffic task can never back-pressure the decode loop into
        //     starving demod1090's output queue — drop-with-trace instead.
        atomic_fetch_add_explicit(&local_offered,1u,memory_order_relaxed);
        if (xQueueSend(s_pipeline.msg_queue, &msg, 0) != pdTRUE) {
            atomic_fetch_add_explicit(&local_dropped,1u,memory_order_relaxed);
            local_peak(&local_queue_peak,ADSBIN_MSG_QUEUE_LEN);
        } else {
            local_peak(&local_queue_peak,(uint32_t)uxQueueMessagesWaiting(s_pipeline.msg_queue));
        }

        // (c) Heartbeat: flash the TRAFFIC LED on a fresh position fix only, so
        //     the LED genuinely means "I just resolved an aircraft's position".
        if (msg.has_position) {
            status_notify_traffic();
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  TRAFFIC GLUE TASK (Core 1)
 *
 *  The single writer of the traffic table: pops decoded messages from msg_queue
 *  and merges them, and on a ~1 Hz cadence ages the table (the traffic component
 *  starts no timer of its own — that is main's job, per its header).
 * ═══════════════════════════════════════════════════════════════════════════ */

/**
 * @brief Core-1 traffic worker: msg_queue -> traffic_ingest + periodic age.
 */
static void traffic_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "traffic task up on core %d", xPortGetCoreID());

    adsb_msg_t msg;                       // by-value message popped from the queue
    int64_t    last_age_us = adsbin_now_us();

    for (;;) {
        // Poll the message queue with a bounded wait. The timeout doubles as our
        // aging tick source: even with no traffic flowing we still wake ~10x/s,
        // so the 1 Hz traffic_age() below always runs on schedule.
        if (xQueueReceive(s_pipeline.msg_queue, &msg,
                          pdMS_TO_TICKS(ADSBIN_TRAFFIC_POP_MS)) == pdTRUE) {
            // Merge this observation into the per-ICAO record. The ingest result
            // is informational here (new/updated/filtered); the table handles all
            // of merge, cull and eviction internally.
            traffic_ingest_result_t res;
            int64_t begin=esp_timer_get_time();
            esp_err_t err = traffic_ingest(s_traffic, &msg, &res);
            local_peak(&local_ingest_peak_us,(uint32_t)(esp_timer_get_time()-begin));
            atomic_fetch_add_explicit(err==ESP_OK?&local_merged:&local_errors,1u,memory_order_relaxed);
        }

        // ~1 Hz aging pass: drop targets unheard past expiry and demote stale
        // position fixes. Driven off the one microsecond clock, not ticks.
        int64_t now = adsbin_now_us();
        if (now - last_age_us >= ADSBIN_AGE_INTERVAL_US) {
            last_age_us = now;
            uint32_t expired = 0;
            int64_t begin=esp_timer_get_time();
            traffic_age(s_traffic, now, &expired);
            local_peak(&local_age_peak_us,(uint32_t)(esp_timer_get_time()-begin));
            if (expired) {
                ESP_LOGD(TAG, "aged out %" PRIu32 " target(s)", expired);
            }
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  STATUS CONSOLE HANDLER (Core 1)
 *
 *  Implements the read-only serial diagnostic contract in
 *  tools/bench/WIRE_CONTRACT.md. The +STATUS command reports
 *  receiver health, temperature and decode counters.
 *  Console commands do not introduce frames into the RF pipeline.
 * ═══════════════════════════════════════════════════════════════════════════ */

/**
 * @brief Convert one ASCII hex nibble to its 0..15 value, or -1 if not hex.
 */

/**
 * @brief Write a short reply line back to the host over the console link.
 *
 * Uses stdio so the reply follows whatever transport the console is configured
 * for (UART0 on boards whose USB-C jack routes through a USB-UART bridge, or the
 * native USB Serial/JTAG on boards that break that controller out). fflush()
 * pushes it out immediately rather than waiting on the line buffer, so the host
 * sees the +OK/+ERR with no added latency.
 */
static void console_reply(const char *line)
{
    fputs(line, stdout);
    fflush(stdout);
}

/**
 * @brief Map a status_health_t to its short wire token.
 *
 * The health enum is internal to the status component (no public getter), so we
 * derive the wire value from the same observable inputs the LED logic uses: the
 * dongle liveness and the over-temp condition. This keeps the +STATUS HEALTH
 * token honest without adding a new status-component accessor.
 */
static const char *health_token(bool device_present, bool overtemp)
{
    if (overtemp)        return "OVERTEMP";
    if (!device_present) return "NO_DONGLE";
    return "OK";
}

/**
 * @brief Handle the "+STATUS" console verb — emit one frozen unit-status line.
 *
 * @details
 *   The QC bench (tools/bench/adsbin_bench.py) sends "+STATUS" and reads back a single
 *   "=== ADSBIN STATUS ... ===" line so a manufacturing operator can see, at a
 *   glance, whether a freshly-built unit is healthy: SDR dongle presence/stream,
 *   die temperature (live + peak), coarse health and decode counters.
 *   Every field is read through an existing public accessor
 *   — no new component state — so this verb is a pure observer and never perturbs
 *   the decode path. The grammar is frozen in WIRE_CONTRACT.md §4.
 *
 * @param line  The received console line.
 * @return true if the line was a +STATUS command (handled); false otherwise.
 */
static bool status_handle_line(const char *line)
{
    // Exact-prefix match; tolerate a trailing argument-free token only.
    if (strncmp(line, "+STATUS", 7) != 0) {
        return false;
    }

    /* ── SDR dongle liveness ─────────────────────────────────────────────────
     * device_present / streaming come straight from the driver's liveness
     * snapshot; active_count tells the operator how many sticks were adopted. */
    usb_rtlsdr_status_t ust = (usb_rtlsdr_status_t){0};
    (void)usb_rtlsdr_get_status(&ust);
    int dongles = usb_rtlsdr_active_count();

    /* ── Die temperature (live + peak) ───────────────────────────────────────
     * status_get_temperature() returns INVALID_STATE before the first sample; we
     * flag that as NAN-on-the-wire so the host shows "--" rather than a fake 0. */
    float temp_c = NAN;
    (void)status_get_temperature(&temp_c);     // leaves temp_c = NAN if no sample
    float peak_c = status_get_peak_temperature();

    // Over-temp is inferred from the live reading vs the status component's
    // critical threshold. That threshold is private to status.c, so we mirror its
    // documented default (95 °C) here for the QC readout; the component's own
    // hysteretic watchdog remains the authority that actually latches OVERTEMP.
    const float STATUS_QC_CRIT_C = 95.0f;
    bool overtemp = (!isnan(temp_c) && temp_c >= STATUS_QC_CRIT_C);

    /* ── Decode-chain counters (the localization ladder) ─────────────────────
     * These let an operator (or us, debugging in the field) see exactly WHERE the
     * 1090 pipeline goes quiet: RF → preamble → frame → CRC → position. Read down
     * the ladder until a token reads 0 and that is where the break is:
     *   PRE  > 0  the detector found potential Mode-S preambles
     *   FRM  > 0  the demodulator queued validated frames
     *   COK  > 0  queued frames accepted by the decoder parity gate
     *   POS  > 0  positions were resolved (full decode working)
     * A healthy box at an airport shows all of them climbing; PRE=0 means the RF
     * front-end (tune / IF / antenna) is still wrong even though USB streams. */
    demod1090_stats_t dstat = (demod1090_stats_t){0};
    demod1090_get_stats(&dstat);
    modes_decode_stats_t mstat = (modes_decode_stats_t){0};
    modes_decode_get_stats(&mstat);
    /* Sum the two CPR resolution paths into one POS token for the readout. */
    uint32_t positions = mstat.positions_global + mstat.positions_local;

    /* ── Render the one frozen line (WIRE_CONTRACT.md §4) ─────────────────────
     * TEMP/PEAK emit "nan" (printf's NAN spelling) when unsampled; the host
     * parser treats a non-finite value as "no data". All other tokens are always
     * present so the host can rely on a fixed field set. The decode-ladder tokens
     * (PRE/FRM/COK/CFAIL/DFDROP/POS) are appended after the legacy fields so older
     * parsers that key on the leading tokens keep working. */
    char buf[320];
    int n = snprintf(buf, sizeof(buf),
                     "=== ADSBIN STATUS "
                     "DONGLES=%d PRESENT=%d STREAMING=%d "
                     "TEMP=%.1f PEAK=%.1f HEALTH=%s "
                     "PRE=%llu FRM=%llu COK=%u CFAIL=%u DFDROP=%u POS=%u ===\n",
                     dongles,
                     (int)ust.device_present,
                     (int)ust.streaming,
                     (double)temp_c,
                     (double)peak_c,
                     health_token(ust.device_present, overtemp),
                     (unsigned long long)dstat.preambles_detected,
                     (unsigned long long)dstat.frames_emitted,
                     (unsigned)mstat.crc_ok,
                     (unsigned)mstat.crc_fail,
                     (unsigned)mstat.df_dropped,
                     (unsigned)positions);
    if (n > 0) {
        console_reply(buf);
    }
    return true;
}

/** Dispatch read-only serial status commands. */
static void console_handle_line(char *line)
{
    // The +STATUS verb (manufacturing QC unit-status query). Pure observer.
    if (status_handle_line(line)) {
        return;
    }
}

/** Read serial console lines and dispatch status queries. */
static void status_console_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "status console task up on core %d", xPortGetCoreID());

    char   line[ADSBIN_CONSOLE_MAX_LINE + 1];
    size_t len = 0;

    for (;;) {
        // Read one byte from the console via the raw VFS file descriptor, NOT
        // stdio. stdio's getchar() imposes its own line buffering and the choice
        // of underlying stdin path (rom polling vs the installed UART driver) is
        // ambiguous at this layer, which left injected lines unread. read() on
        // STDIN_FILENO is unbuffered and goes straight through the console VFS —
        // which the sink transport has bound to the interrupt-driven UART driver —
        // so a byte is delivered the instant it lands. The driver yields the CPU
        // while waiting, so this task simply parks between commands. read()<=0 is
        // a transient empty/closed read; back off briefly and retry.
        char ch;
        int n = read(STDIN_FILENO, &ch, 1);
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            // End of line: NUL-terminate and dispatch (ignoring blank lines).
            if (len > 0) {
                line[len] = '\0';
                console_handle_line(line);
                len = 0;
            }
        } else if (len < ADSBIN_CONSOLE_MAX_LINE) {
            // Accumulate printable input into the line buffer.
            line[len++] = (char)ch;
        } else {
            // Overlong line with no terminator — drop it to avoid wedging, and
            // resync on the next newline.
            len = 0;
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Lifecycle
 * ═══════════════════════════════════════════════════════════════════════════ */

const adsbin_pipeline_t *adsbin_app_pipeline(void)
{
    return &s_pipeline;
}

/**
 * @brief One-shot bring-up: config + receiver_ref, then construct the shared IPC.
 *
 * Order matters: config_init() opens NVS and loads settings; receiver_ref_init()
 * seeds the reference from that config. The IQ ring is NOT built here — it is
 * owned by usb_rtlsdr and fetched after usb_rtlsdr_init() in adsbin_app_start();
 * here we only construct the two FreeRTOS queues main owns.
 */
esp_err_t adsbin_app_init(void)
{
    // Boot banner: chip + cores + IDF version — the fastest confirmation that the
    // dual-core P4 target and toolchain are correct when bringing up a board.
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, "ADSBin booting - ESP-IDF %s", esp_get_idf_version());
    ESP_LOGI(TAG, "chip: %d core(s), silicon rev v%d.%d",
             chip.cores, chip.revision / 100, chip.revision % 100);

    // Persistent settings first: gain, receiver reference and filters.
    esp_err_t err = config_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "config_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = device_security_init();
    if (err != ESP_OK) ESP_LOGE(TAG, "Local security failed closed: %s", esp_err_to_name(err));
    device_security_start_reset_button();

    // Receiver reference reference, seeded from the just-loaded config (manual lat/lon if
    // present; otherwise an invalid ref => global-CPR-only, which is fully valid).
    err = receiver_ref_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "receiver_ref_init failed: %s", esp_err_to_name(err));
        return err;
    }

    // Construct the two queues main owns. Both carry small POD structs by value,
    // so the queue copies them and no refcounting / ownership tracking is needed.
    //   frame_queue : demod1090 (Core 0) -> decode task (Core 1)
    //   msg_queue   : decode task (Core 1) -> traffic task (Core 1)
    s_pipeline.frame_queue = xQueueCreate(ADSBIN_FRAME_QUEUE_LEN, sizeof(modes_frame_t));
    s_pipeline.msg_queue   = xQueueCreate(ADSBIN_MSG_QUEUE_LEN,   sizeof(adsb_msg_t));
    // The IQ ring is filled in adsbin_app_start() from usb_rtlsdr_get_iq_ring().
    s_pipeline.iq_ring     = NULL;

    if (s_pipeline.frame_queue == NULL || s_pipeline.msg_queue == NULL) {
        ESP_LOGE(TAG, "failed to allocate pipeline queues");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "pipeline queues built (frame=%d, msg=%d)",
             ADSBIN_FRAME_QUEUE_LEN, ADSBIN_MSG_QUEUE_LEN);
    return ESP_OK;
}

/**
 * @brief Build the status_config_t from the menuconfig LED selection.
 *
 * The LED pin is board-specific, so it stays operator-selectable via Kconfig.
 * A <0 pin means "no LED" — the status component then runs the temp watchdog and
 * health logic without driving any GPIO.
 */
static status_config_t status_cfg_from_kconfig(void)
{
    status_config_t cfg = {0};
    // POWER + TRAFFIC share the one configured LED pin in the MVP (most boards
    // expose a single user LED); a future two-LED board overrides this here.
    cfg.led_power_gpio   = CONFIG_ADSBIN_STATUS_LED_GPIO;
    cfg.led_traffic_gpio = CONFIG_ADSBIN_STATUS_LED_GPIO;
#if CONFIG_ADSBIN_STATUS_LED_ACTIVE_LOW
    cfg.leds_active_low  = true;
#else
    cfg.leds_active_low  = false;
#endif
    // Zeroed thresholds/period => the status component's documented defaults.
    return cfg;
}

/**
 * @brief Start every component, fetch the IQ ring, and launch the glue tasks.
 *
 * This is the body of the S2 graph: bring the radio up, wire demod1090 to the IQ
 * ring + frame_queue, stand up decode/traffic/sinks/status, then create the
 * Core-1 glue tasks main owns and pin them to ADSBIN_CORE_DECODE.
 */
esp_err_t adsbin_app_start(void)
{
    esp_err_t err;

    // Snapshot config once for the start sequence (gain + sink map drive setup).
    adsbin_config_t cfg;
    if (config_get(&cfg) != ESP_OK) {
        ESP_LOGW(TAG, "config_get failed; using compiled defaults for start");
        memset(&cfg, 0, sizeof(cfg));
    }

    /* ── 1. USB-HS host + RTL-SDR ───────────────────────────────────────────
     * Install the host stack and allocate the IQ ring, then begin streaming. The
     * ring is OWNED by usb_rtlsdr; we fetch the handle and hand it to demod1090. */
    const usb_rtlsdr_config_t usb_cfg = {
        .ring_capacity_blocks = ADSBIN_IQ_RING_BLOCKS,  // >= 8 blocks (S2 sizing)
        .block_size_iq_pairs  = 0,                      // driver default
        .usb_task_priority    = ADSBIN_PRIO_USB,        // top of the Core-0 stack
        .usb_task_core_id     = ADSBIN_CORE_DSP,        // RX pinned to Core 0
        .auto_recover         = true,                   // re-enumerate on stall (S10)
    };
    err = usb_rtlsdr_init(&usb_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_rtlsdr_init failed: %s", esp_err_to_name(err));
        return err;
    }

    /* ── Bring the C6 Wi-Fi SoftAP up BEFORE the SDRs start streaming ───────────
     * The esp-hosted RPC bring-up of the C6 SoftAP shares the SDIO transport and
     * CPU with the USB-RX + demod path. If both RTL-SDRs are already streaming at
     * ~4.8 MB/s when wifi_link_start_ap() issues its RPCs, the call HANGS (the C6
     * coprocessor RPC never completes) and the "ADSBin" AP never appears — so a
     * tablet can never connect. Doing it here, while the bus is quiet, lets the AP
     * come up cleanly; the SDRs then start a moment later. Wi-Fi setup is
     * independent of data publishers. Failure is non-fatal. */
#ifdef CONFIG_ADSBIN_REMOTE_ENABLE
    esp_err_t station_err = wifi_station_start();
    if (station_err != ESP_OK) ESP_LOGW(TAG, "STA start failed: %s", esp_err_to_name(station_err));
#else
    {
        const wifi_link_ap_cfg_t apcfg_early = {
            .ssid        = CONFIG_ADSBIN_AP_SSID,
            .channel     = CONFIG_ADSBIN_AP_CHANNEL,
            .max_clients = CONFIG_ADSBIN_AP_MAX_CLIENTS,
        };
        esp_err_t werr = wifi_link_start_ap(&apcfg_early);
        if (werr != ESP_OK) {
            ESP_LOGW(TAG, "early wifi_link_start_ap failed (%s) - WiFi disabled, "
                          "wired path unaffected", esp_err_to_name(werr));
        }
        else {
            /* Bench AP+STA: start upstream Wi-Fi test before SDR streaming.
             * Never stop the ADSBin setup AP; leave it as a recovery path. */
            esp_err_t sta_err = wifi_station_start_apsta();
            if (sta_err != ESP_OK)
                ESP_LOGW(TAG, "AP+STA setup unavailable: %s", esp_err_to_name(sta_err));
        }
    }

#endif /* remote STA vs SoftAP */

    // The ring exists once init succeeds — capture it before anyone consumes it.
    s_pipeline.iq_ring = usb_rtlsdr_get_iq_ring();
    if (s_pipeline.iq_ring == NULL) {
        ESP_LOGE(TAG, "usb_rtlsdr_get_iq_ring returned NULL after init");
        return ESP_ERR_INVALID_STATE;
    }

    // Begin streaming at 1090ES with the configured tuner gain. A missing/auto
    // gain falls back to the driver default; a fixed gain disables AGC (S5.3).
    usb_rtlsdr_stream_config_t stream_cfg = {
        .center_freq_hz      = ADSB_CENTER_FREQ_HZ,
        .sample_rate_sps     = ADSB_SAMPLE_RATE_HZ,
        .gain_mode           = (cfg.tuner_gain_tenth_db == ADSBIN_CFG_GAIN_AUTO)
                                   ? USB_RTLSDR_GAIN_HW_AGC
                                   : USB_RTLSDR_GAIN_MANUAL_FIXED,
        .gain_tenth_db       = (cfg.tuner_gain_tenth_db == ADSBIN_CFG_GAIN_AUTO)
                                   ? 0
                                   : cfg.tuner_gain_tenth_db,
        .freq_correction_ppm = 0,
        .bias_tee_enable     = false,
        .device_index        = 0,
    };
    err = usb_rtlsdr_start(&stream_cfg);
    if (err != ESP_OK) {
        // A missing dongle is non-fatal: the rest of the pipeline still stands up
        // so receiver diagnostics remain available without RF. Reflect it on the LED.
        ESP_LOGW(TAG, "usb_rtlsdr_start failed (%s) - continuing without RF",
                 esp_err_to_name(err));
    }

    /* ── 2. demod1090 (Core 0) ──────────────────────────────────────────────
     * Init the DSP front end, then start its Core-0 task reading the IQ ring and
     * writing candidate frames into the queue main owns. */
    const demod1090_config_t demod_cfg = {
        .sample_rate_hz     = ADSB_SAMPLE_RATE_HZ,
        .task_core_id       = ADSBIN_CORE_DSP,    // hard-RT, sits below USB RX
        .task_priority      = ADSBIN_PRIO_DEMOD,
        .task_stack_size    = 0,                  // component default
        .preamble_threshold = 0,                  // component default (0 => default)
    };
    err = demod1090_init(&demod_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "demod1090_init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = demod1090_start(s_pipeline.iq_ring, s_pipeline.frame_queue);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "demod1090_start failed: %s", esp_err_to_name(err));
        return err;
    }

    /* ── 3. modes_decode (Core 1) ───────────────────────────────────────────
     * Allocate the CPR pairing cache + CRC tables. The decode task created below
     * is the only caller of modes_decode_frame(). */
    err = modes_decode_init(NULL);   // NULL => documented decoder defaults
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "modes_decode_init failed: %s", esp_err_to_name(err));
        return err;
    }

    /* ── 4. traffic table (Core 1) ──────────────────────────────────────────
     * Start with documented defaults, then layer in any config-driven culls so
     * an operator's range/altitude/expiry settings take effect. */
    traffic_config_t tcfg;
    traffic_config_default(&tcfg);
    if (cfg.target_expiry_s > 0) {
        tcfg.expiry_ms = cfg.target_expiry_s * 1000u;
    }
    if (cfg.max_targets > 0) {
        tcfg.max_targets = (uint16_t)cfg.max_targets;
    }
    err = traffic_init(&tcfg, &s_traffic);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "traffic_init failed: %s", esp_err_to_name(err));
        return err;
    }

    // Bind the receiver_ref reference for range cull + relative geometry. NULL/!valid
    // disables receiver-relative geometry (global CPR remains available) — fully supported.
    {
        receiver_ref_t own;
        const receiver_ref_t *ref = receiver_ref_snapshot(&own);
        traffic_set_receiver_ref(s_traffic, ref);
    }

    /* ── 5. Beast forwarding (Core 1) ───────────────────────────────── */
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
    esp_err_t wg_err = remote_wireguard_start();
    if (wg_err != ESP_OK) ESP_LOGW(TAG, "WireGuard start failed: %s", esp_err_to_name(wg_err));
#endif
#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG)
    esp_err_t beast_err = remote_beast_start();
    if (beast_err != ESP_OK)
        ESP_LOGW(TAG, "Beast TCP sender start failed: %s", esp_err_to_name(beast_err));
#endif
    /* ── 6. status (Core 1) ─────────────────────────────────────────────────
     * LEDs + temperature watchdog. Reflect dongle presence on the power LED. */
    status_config_t scfg = status_cfg_from_kconfig();
    err = status_init(&scfg);
    if (err != ESP_OK) {
        // Non-fatal: the box still decodes without indicators. Log and continue.
        ESP_LOGW(TAG, "status_init failed: %s", esp_err_to_name(err));
    } else {
        // Drive the initial health from whether a dongle actually streamed.
        usb_rtlsdr_status_t ust;
        if (usb_rtlsdr_get_status(&ust) == ESP_OK) {
            status_set_health(ust.device_present ? STATUS_HEALTH_OK
                                                 : STATUS_HEALTH_NO_DONGLE);
        }
    }

    /* ── 7. Core-1 glue tasks main owns ─────────────────────────────────────
     * decode + traffic + the serial status reader. All pinned to Core 1 so the
     * hard-real-time Core-0 DSP path is never preempted by integration glue. */
    BaseType_t ok;

    ok = xTaskCreatePinnedToCore(decode_task, "adsbin_decode",
                                 ADSBIN_DECODE_TASK_STACK, NULL,
                                 ADSBIN_PRIO_DECODE, NULL, ADSBIN_CORE_DECODE);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create decode task");
        return ESP_ERR_NO_MEM;
    }

    ok = xTaskCreatePinnedToCore(traffic_task, "adsbin_traffic",
                                 ADSBIN_TRAFFIC_TASK_STACK, NULL,
                                 ADSBIN_PRIO_TRAFFIC, NULL, ADSBIN_CORE_DECODE);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create traffic task");
        return ESP_ERR_NO_MEM;
    }

    // The inject console reads the console link via stdio, which the IDF console
    // (UART0 or USB Serial/JTAG, per sdkconfig) has already brought up by now, so
    // the reader can pull bytes immediately without owning a peripheral itself.
    ok = xTaskCreatePinnedToCore(status_console_task, "adsbin_console",
                                 ADSBIN_CONSOLE_TASK_STACK, NULL,
                                 ADSBIN_PRIO_STATUS, NULL, ADSBIN_CORE_DECODE);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create status console task");
        return ESP_ERR_NO_MEM;
    }

    BaseType_t diag_ok = xTaskCreatePinnedToCore(rf_diag_task, "adsbin_rf_diag",
                                                 4096, NULL, ADSBIN_PRIO_STATUS,
                                                 NULL, ADSBIN_CORE_DECODE);
    if (diag_ok != pdPASS) {
        ESP_LOGW(TAG, "RF diagnostic task unavailable");
    }

    ESP_LOGI(TAG, "pipeline up: usb->demod(core0) -> decode/traffic/Beast(core1)");

    /* Best-effort: the web server never gates SDR reception. It is read-only
     * until authenticated TLS provisioning and encrypted NVS are available. */
    esp_err_t web_err = web_ui_start(web_ui_aircraft_count, s_traffic);
    if (web_err != ESP_OK) {
        ESP_LOGW(TAG, "Web dashboard unavailable: %s", esp_err_to_name(web_err));
    }

    return ESP_OK;
}

/**
 * @brief ESP-IDF entry point. Bootstrap on the startup core, then hand off.
 *
 * app_main runs on Core 0 (PRO_CPU) only to wire things up; after the tasks are
 * pinned it returns and imposes no steady-state load on either core.
 */
void app_main(void)
{
    web_ota_trial_start();
    ESP_ERROR_CHECK(adsbin_app_init());
    ESP_ERROR_CHECK(adsbin_app_start());
}
