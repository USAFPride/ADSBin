"""Native regression tests for the actual ADSBin demodulator."""

import ctypes as C
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CORE = ROOT / "components/demod1090"
NATIVE = Path(__file__).resolve().parent

sys.path.insert(
    0, str(ROOT / "tools/bench/tests")
)

from test_demod_baseline import FRAME
from test_preamble_quality import proposed_detect
from test_demod_combined import make_corpus


def compiler():
    configured = os.environ.get("ADSBIN_HOST_CC")

    if configured:
        return configured

    if os.name == "nt":
        gcc = Path(r"C:\msys64\ucrt64\bin\gcc.exe")

        if gcc.exists():
            return str(gcc)

    gcc = shutil.which("gcc")

    if not gcc:
        raise RuntimeError("Native GCC not found")

    return gcc


def run_tests(library):

    lib = C.CDLL(str(library))

    lib.test_detect.argtypes = [
        C.POINTER(C.c_uint16),
        C.c_uint32,
        C.c_uint32,
        C.POINTER(C.c_uint8),
        C.POINTER(C.c_uint16)
    ]

    lib.test_detect.restype = C.c_int

    lib.test_slice.argtypes = [
        C.POINTER(C.c_uint16),
        C.c_uint32,
        C.c_uint32,
        C.c_int,
        C.POINTER(C.c_uint8)
    ]

    lib.test_slice.restype = C.c_int

    samples, expected = make_corpus()
    n = len(samples)

    buffer = (C.c_uint16 * n)(*samples)

    score = C.c_uint8()
    level = C.c_uint16()
    data = (C.c_uint8 * 14)()

    native_hits = 0
    reference_hits = 0
    differences = []

    # The improved Python reference applies threshold 28.
    # The C detector exposes the raw correlation score.
    # Compare both after applying the same threshold.

    for start in range(n - 18):

        reference = bool(proposed_detect(samples, start))

        native = bool(
            lib.test_detect(
                buffer, n, start,
                C.byref(score),
                C.byref(level)
            )
        ) and score.value >= 28

        reference_hits += int(reference)
        native_hits += int(native)

        if reference != native:
            differences.append(start)

    print("Corpus samples:", n)
    print("Reference detector hits:", reference_hits)
    print("Native detector hits:", native_hits)
    print("Detector disagreements:", len(differences))

    assert not differences, differences[:20]

    # Verify the actual slicer independently of scan skipping.
    # All injected frames must be recoverable at their known
    # physical preamble alignment.

    recovered = 0

    for entry in expected:

        if isinstance(entry, (tuple, list)):
            start = int(entry[0])
        else:
            start = int(entry)

        assert start > 0

        bits = lib.test_slice(
            buffer,
            n,
            start,
            112,
            data
        )

        assert bits == 112, (start, bits)
        assert bytes(data) == FRAME, start

        recovered += 1

    print("Independently sliced fixtures:", recovered)

    assert recovered == 100

    # Exercise every short-buffer length from zero through
    # a complete long frame. Calls use valid allocated memory,
    # while n defines the logical available sample count.

    short_buffer = (C.c_uint16 * 256)(
        *([100] * 256)
    )

    for count in range(256):

        lib.test_detect(
            short_buffer,
            count,
            0,
            C.byref(score),
            C.byref(level)
        )

        for want in (56, 112):

            bits = lib.test_slice(
                short_buffer,
                count,
                0,
                want,
                data
            )

            assert 0 <= bits <= want

    print("Short-buffer cases: PASS")
    print("Improved detector and slicer regression: PASS")


def main():

    gcc = compiler()

    env = os.environ.copy()
    env["PATH"] = (
        str(Path(gcc).resolve().parent)
        + os.pathsep + env["PATH"]
    )

    # Each optimization runs in its own Python subprocess.
    # This also releases the Windows DLL before cleanup.

    with tempfile.TemporaryDirectory() as directory:

        work = Path(directory)

        for optimization in ("-O0", "-O2"):

            extension = ".dll" if os.name == "nt" else ".so"

            library = work / (
                "demod_" + optimization[1:] + extension
            )

            command = [
                gcc,
                "-std=c11",
                optimization,
                "-Wall",
                "-Wextra",
                "-Werror",
                "-shared",
                "-I", str(CORE)
            ]

            if os.name != "nt":
                command.append("-fPIC")

            command.extend([
                str(CORE / "demod1090_core.c"),
                str(NATIVE / "demod_test_adapter.c"),
                "-o", str(library)
            ])

            print(
                "\n=== NATIVE BUILD " + optimization + " ===",
                flush=True
            )

            subprocess.run(
                command,
                env=env,
                check=True
            )

            subprocess.run([
                sys.executable,
                str(Path(__file__).resolve()),
                "--library",
                str(library)
            ], env=env, check=True)

    print("\nAll native regression tests passed.")


if __name__ == "__main__":

    if len(sys.argv) == 3 and sys.argv[1] == "--library":
        run_tests(Path(sys.argv[2]))
    else:
        main()
