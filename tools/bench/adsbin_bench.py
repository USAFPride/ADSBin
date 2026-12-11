"""Read-only serial diagnostics for the ADSBin receiver."""

from __future__ import annotations

import argparse
import sys
import time

import cdc_link
from status_query import query_status


COUNTERS = (
    ("PRE", "Preambles"),
    ("FRM", "Candidate frames"),
    ("COK", "CRC passed"),
    ("CFAIL", "CRC failed"),
    ("DFDROP", "DF rejected"),
    ("POS", "Positions"),
)


def format_temperature(value, valid):
    return f"{value:.1f} C" if valid else "Unavailable"


def print_status(status, previous=None, elapsed=None):

    print(f"Health:       {status.health}")
    print(f"SDR count:    {status.dongles}")
    print(f"SDR present:  {'Yes' if status.present else 'No'}")
    print(f"Streaming:    {'Yes' if status.streaming else 'No'}")

    print(
        "Temperature:  "
        + format_temperature(
            status.temp_c, status.temp_valid
        )
    )

    print(
        "Peak temp:    "
        + format_temperature(
            status.peak_c, status.peak_valid
        )
    )

    for key, label in COUNTERS:

        value = status.counter(key)

        if value is None:
            print(f"{label:<18} --")
            continue

        text = f"{value:,}"

        if previous is not None and elapsed and elapsed > 0:

            before = previous.counter(key)

            if before is not None and value >= before:
                rate = (value - before) / elapsed
                text += f"  ({rate:,.1f}/s)"

            elif before is not None:
                text += "  (counter reset/wrap)"

        print(f"{label:<18} {text}")


def cmd_list_ports(args):

    ports = cdc_link.list_ports()

    if not ports:
        print("No serial ports detected.")
        return 0

    for port in ports:

        marker = " [ADSBin candidate]" if port.is_adsbin else ""

        print(
            f"{port.device:<12} "
            f"{port.description}{marker}"
        )

    return 0


def cmd_status(args):

    with cdc_link.open_link(
        args.port, baud=args.baud
    ) as link:

        status = query_status(
            link, timeout=args.timeout
        )

        if status is None:
            print("No valid STATUS response.")
            return 1

        print_status(status)

    return 0


def cmd_monitor(args):

    if args.interval <= 0:
        raise ValueError("Interval must be positive.")

    print("ADSBin serial status monitor")
    print("Press Ctrl+C to stop.")

    previous = None
    previous_time = None

    with cdc_link.open_link(
        args.port, baud=args.baud
    ) as link:

        while True:

            status = query_status(
                link, timeout=args.timeout
            )

            now = time.monotonic()

            print()
            print("=" * 50)
            print(time.strftime("%Y-%m-%d %H:%M:%S"))
            print("=" * 50)

            if status is None:

                print("No valid STATUS response.")
                previous = None
                previous_time = None

            else:

                elapsed = (
                    now - previous_time
                    if previous_time is not None
                    else None
                )

                print_status(
                    status, previous, elapsed
                )

                previous = status
                previous_time = now

            stats = link.buffer_stats()

            if stats["dropped_lines"]:
                print(
                    "Dropped console lines: "
                    f"{stats['dropped_lines']}"
                )

            if stats["oversized_lines"]:
                print(
                    "Oversized console lines: "
                    f"{stats['oversized_lines']}"
                )

            time.sleep(args.interval)


def add_serial_args(parser):

    parser.add_argument("--port", default=None)

    parser.add_argument(
        "--baud",
        type=int,
        default=cdc_link.DEFAULT_BAUD,
    )

    parser.add_argument(
        "--timeout",
        type=float,
        default=2.0,
    )


def build_parser():

    parser = argparse.ArgumentParser(
        description="ADSBin read-only serial diagnostics."
    )

    commands = parser.add_subparsers(
        dest="command",
        required=True,
    )

    ports = commands.add_parser(
        "list-ports",
        help="List available serial ports.",
    )

    ports.set_defaults(func=cmd_list_ports)

    status = commands.add_parser(
        "status",
        help="Read one receiver status snapshot.",
    )

    add_serial_args(status)
    status.set_defaults(func=cmd_status)

    monitor = commands.add_parser(
        "monitor",
        help="Continuously monitor receiver status.",
    )

    add_serial_args(monitor)

    monitor.add_argument(
        "--interval",
        type=float,
        default=2.0,
    )

    monitor.set_defaults(func=cmd_monitor)

    return parser


def main(argv=None):

    args = build_parser().parse_args(argv)

    try:

        if hasattr(args, "timeout") and args.timeout <= 0:
            raise ValueError("Timeout must be positive.")

        return args.func(args)

    except KeyboardInterrupt:
        print("\nMonitor stopped.")
        return 0

    except Exception as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
