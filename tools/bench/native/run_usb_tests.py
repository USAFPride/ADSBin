"""Host tests of the actual transfer callback with an in-memory no-wait ring."""
from pathlib import Path
import argparse
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
USB = ROOT / 'components/usb_rtlsdr'
BASE = '8f4dd2c41138be0b854e318ff25fb570bdefaa43'


def structure(path, name):
    source = path.read_text(encoding='utf8')
    end = source.index('} '+name+';') + len(name)+3
    return source[source.rindex('typedef struct {', 0, end):end]


def function(source, signature):
    first = source.index(signature)
    return source[first:source.index('\n}', first)+2]+'\n'


def build(work, historical):
    source = (USB/'usb_rtlsdr.c').read_text(encoding='utf8')
    if historical:
        source = subprocess.check_output(['git','show',BASE+':components/usb_rtlsdr/usb_rtlsdr.c'],
                                         cwd=ROOT,text=True,encoding='utf8')
    functions = '' if historical else (function(source,'static void mark_stream_gap(')
                                        + function(source,'static bool iq_ring_size('))
    for signature in ('static bool push_iq_block(', 'static void bulk_in_cb(', 'static void cancel_urbs('):
        functions += function(source,signature)
    probe = (Path(__file__).with_name('usb_fixture.c')).read_text(encoding='utf8')
    probe = probe.replace('/* IQ_HEADER */', structure(ROOT/'components/common/include/adsbin_types.h','iq_block_t'))
    probe = probe.replace('/* USB_STATS */',structure(USB/'include/usb_rtlsdr.h','usb_rtlsdr_stats_t'))
    if not historical:
        # Preserve the log-only retry counter in the no-logging test build.
        functions += '#undef ESP_LOGE\n#define ESP_LOGE(...) ((void)attempts)\n'
        functions += function(source,'static esp_err_t submit_urbs(')
        start = source.index('esp_err_t rerr = rtl_write_reg',source.index('static void task_do_recovery('))
        probe = probe.replace('/* RESET_SEQUENCE */',source[start:source.index('unlock();',start)])
    probe = probe.replace('/* CALLBACK */',functions)
    demod = ROOT/'components/demod1090'
    if not historical:
        task = (demod/'demod1090.c').read_text(encoding='utf8')
        boundary = next(line for line in task.splitlines() if 'if (blk->stream_gap)' in line)
        probe = probe.replace('/* HANDLE_GAP */', boundary.strip())
    src = work/'callback.c'
    src.write_text(probe, encoding='utf8')
    exe = work/'callback.exe'
    subprocess.run(['gcc','-O2','-std=c11','-Wall','-Werror','-DHISTORICAL='+str(int(historical)),
                    '-I',str(demod),str(src),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--historical',action='store_true')
    args=parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        if args.historical:
            build(Path(tmp),True)
        build(Path(tmp),False)
