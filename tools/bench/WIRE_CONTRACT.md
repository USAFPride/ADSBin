# ADSBin serial diagnostic protocol

ADSBin is a standalone, receive-only 1090 MHz Mode S / ADS-B
receiver. Decoded RF frames are forwarded using the Beast TCP
protocol. Serial communication is used for read-only diagnostics.

## Serial transport

- USB Serial/JTAG or the board's USB serial interface.
- Default console baud: 115200.
- UTF-8 text, with newline-terminated commands and responses.
- Firmware log lines can appear between diagnostic responses.

## STATUS command

Host command:

    +STATUS

Example response:

    === ADSBIN STATUS DONGLES=1 PRESENT=1 STREAMING=1 TEMP=48.5 PEAK=51.2 HEALTH=OK PRE=1200 FRM=400 COK=300 CFAIL=90 DFDROP=10 POS=100 ===

| Field | Meaning |
|---|---|
| DONGLES | Number of adopted SDR devices |
| PRESENT | SDR present, 0 or 1 |
| STREAMING | IQ sample streaming, 0 or 1 |
| TEMP | Current die temperature in Celsius |
| PEAK | Peak die temperature in Celsius |
| HEALTH | Receiver health token |
| PRE | Detected Mode S preambles |
| FRM | Candidate frames emitted |
| COK | Successful CRC validations |
| CFAIL | Failed CRC validations |
| DFDROP | Rejected downlink formats |
| POS | Resolved aircraft positions |

Temperature values may be non-finite when unavailable.

Counters are cumulative and can reset or wrap.

Additional fields may be added in future firmware. Host tools
should tolerate unknown fields.

## Host utilities

Install the serial dependency:

    python -m pip install -r tools/bench/requirements.txt

List serial ports:

    python tools/bench/adsbin_bench.py list-ports

Read receiver status:

    python tools/bench/adsbin_bench.py status --port COM7

Continuously monitor receiver status:

    python tools/bench/adsbin_bench.py monitor --port COM7

The port may be omitted when exactly one matching device is
detected.

## Offline reference testing

The Mode S and CPR reference modules operate on local test data.
They do not transmit aircraft messages to a receiver or feeder.

Run the offline tests with:

    python -m unittest discover -s tools/bench/tests -p "test_*.py"

The receiver's web dashboard is the primary graphical
configuration and monitoring interface.
