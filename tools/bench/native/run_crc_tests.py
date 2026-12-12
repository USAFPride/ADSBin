"""Native tests for ADSBin shared Mode S CRC."""

import os
import sys
import random
import ctypes as C
import shutil
import tempfile
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
COMMON = ROOT / "components/common"

sys.path.insert(0, str(ROOT / "tools/bench/tests"))

from test_demod_baseline import FRAME


def parity_reference(payload):

    value = int.from_bytes(payload, "big") << 24

    polynomial = 0x1FFF409

    for bit in range(len(payload) * 8 + 23, 23, -1):
        if value & (1 << bit):
            value ^= polynomial << (bit - 24)

    return value & 0xFFFFFF


def run_tests(path):

    lib = C.CDLL(str(path))

    syndrome = lib.adsbin_modes_crc_syndrome

    syndrome.argtypes = [
        C.POINTER(C.c_uint8),
        C.c_size_t,
        C.POINTER(C.c_uint32)
    ]

    syndrome.restype = C.c_bool

    valid = lib.adsbin_modes_crc_es_valid

    valid.argtypes = [
        C.POINTER(C.c_uint8),
        C.c_size_t
    ]

    valid.restype = C.c_bool

    def buffer(frame):
        return (C.c_uint8 * len(frame))(*frame)

    def calculate(frame):
        output = C.c_uint32()

        assert syndrome(
            buffer(frame),
            len(frame),
            C.byref(output)
        )

        return output.value

    def is_valid(frame):
        return bool(valid(buffer(frame), len(frame)))

    assert len(FRAME) == 14
    assert calculate(FRAME) == 0
    assert is_valid(FRAME)

    print("Known synthetic DF17 fixture: PASS")

    # Every single-bit corruption must be rejected.
    for bit in range(112):

        damaged = bytearray(FRAME)
        damaged[bit // 8] ^= 1 << (7 - bit % 8)

        assert calculate(damaged) != 0
        assert not is_valid(damaged)

    print("Single-bit corruption rejection: 112/112 PASS")

    rng = random.Random(1090)

    for length in (7, 14):

        for _ in range(2000):

            frame = bytes(
                rng.randrange(256)
                for _ in range(length)
            )

            expected = (
                parity_reference(frame[:-3])
                ^ int.from_bytes(frame[-3:], "big")
            )

            assert calculate(frame) == expected

        print(
            f"{length}-byte random CRC comparisons:"
            " 2000/2000 PASS"
        )

    # Generate valid direct-parity fixtures for DF17 and DF18.
    for df in (17, 18):

        for _ in range(100):

            payload = bytearray(
                rng.randrange(256) for _ in range(11)
            )

            payload[0] = (df << 3) | (payload[0] & 7)

            frame = bytes(payload) + parity_reference(
                payload
            ).to_bytes(3, "big")

            assert calculate(frame) == 0
            assert is_valid(frame)

        print(f"DF{df} direct parity: 100/100 PASS")

    # Zero syndrome alone must not authorize other DFs.
    for df in (0, 4, 5, 11, 16, 20, 21, 24):

        length = 7 if df < 16 else 14

        payload = bytes([df << 3]) + bytes(length - 4)

        frame = payload + parity_reference(
            payload
        ).to_bytes(3, "big")

        assert calculate(frame) == 0
        assert not is_valid(frame)

    print("Unsupported DF rejection: PASS")

    # Synthetic address-parity overlay.
    payload = bytes([4 << 3, 0, 0, 0])

    address = 0xABC123

    parity = parity_reference(payload) ^ address

    frame = payload + parity.to_bytes(3, "big")

    assert calculate(frame) == address
    assert not is_valid(frame)

    print("Address-parity syndrome recovery: PASS")

    # Invalid lengths and null arguments.
    data = (C.c_uint8 * 32)()
    output = C.c_uint32(0xDEADBEEF)

    for length in range(33):

        if length not in (7, 14):

            assert not syndrome(
                data, length, C.byref(output)
            )

            assert not valid(data, length)

    assert not syndrome(None, 14, C.byref(output))
    assert not syndrome(data, 14, None)
    assert not valid(None, 14)

    assert output.value == 0xDEADBEEF

    print("Invalid arguments and lengths: PASS")
    print("Native CRC regression: PASS")


def main():

    gcc = os.environ.get("ADSBIN_HOST_CC")

    if not gcc and os.name == "nt":
        candidate = Path(r"C:\msys64\ucrt64\bin\gcc.exe")
        if candidate.exists():
            gcc = str(candidate)

    gcc = gcc or shutil.which("gcc")

    assert gcc, "Native GCC unavailable"

    env = os.environ.copy()

    env["PATH"] = (
        str(Path(gcc).resolve().parent)
        + os.pathsep + env["PATH"]
    )

    with tempfile.TemporaryDirectory() as directory:

        for optimization in ("-O0", "-O2"):

            suffix = ".dll" if os.name == "nt" else ".so"

            library = Path(directory) / (
                "modes_crc_" + optimization[1:] + suffix
            )

            command = [
                gcc,
                "-std=c11",
                optimization,
                "-Wall",
                "-Wextra",
                "-Werror",
                "-shared",
                "-I", str(COMMON / "include")
            ]

            if os.name == "nt":
                command.append("-Wl,--export-all-symbols")
            else:
                command.append("-fPIC")

            command.extend([
                str(COMMON / "modes_crc.c"),
                "-o", str(library)
            ])

            print(
                "\n=== NATIVE CRC BUILD "
                + optimization + " ===",
                flush=True
            )

            subprocess.run(
                command, env=env, check=True
            )

            subprocess.run([
                sys.executable,
                str(Path(__file__).resolve()),
                "--library",
                str(library)
            ], env=env, check=True)

    print("\nAll native CRC tests passed.")


if __name__ == "__main__":

    if len(sys.argv) == 3 and sys.argv[1] == "--library":
        run_tests(Path(sys.argv[2]))
    else:
        main()
