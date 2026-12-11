# ADSBin offline host tests

These standard-library Python tests validate the independent
Mode S and CPR reference algorithms using local test data.

No SDR, ESP32, serial port or network connection is required.

## Run all tests

From the repository root:

    python -m unittest discover -s tools/bench/tests -p "test_*.py" -v

On Windows, the existing run_tests.bat launcher may also be used.

## Reference modules

- cpr_ref.py: independent CPR reference calculations.
- canned_msgs.py: offline Mode S test corpus.
- test_cpr.py: CRC corpus and global/local CPR regression tests.
- ../modes_ref.py: additional Mode S and CPR reference algorithms.

## Diagnostic regression tests

test_host_diagnostics.py validates:

- Serial status parsing and backward compatibility.
- Read-only status requests and timeout handling.
- Bounded serial buffering and malformed input recovery.
- Mode S CRC and frame parsing.
- CPR latitude-zone agreement.
- Read-only bench command dispatch.

The tests use simulated serial links and require no
connected receiver. GitHub Actions also runs the suite.
