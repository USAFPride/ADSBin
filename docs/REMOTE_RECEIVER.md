# Standalone ADS-B receiver deployment

ADSBin is a ground-based 1090 MHz Mode S / ADS-B receiver
running on the ESP32-P4.

The receiver performs USB SDR acquisition, signal demodulation,
message decoding and local aircraft tracking. Received frames
are forwarded using Beast TCP to an existing feeder service.

## Deployment architecture

```text
1090 MHz antenna
    |
RTL-SDR
    |
ESP32-P4 running ADSBin
    |
Wi-Fi
    |
Trusted LAN or WireGuard tunnel
    |
Existing Beast-compatible feeder server
    |
Aircraft tracking services
```

A general-purpose computer is not required at the SDR location.
The downstream feeder server remains responsible for tracking
network submission and any applicable MLAT client processing.

## Build profiles

| Profile | Intended use |
|---|---|
| LAN | Trusted private-network forwarding |
| VPN | Remote forwarding over WireGuard |
| Maintenance | VPN forwarding with permitted remote web management |

The standard validation environment uses ESP-IDF 6.0.3
and ESP32-P4 silicon revision 3.01 or newer.

## Receiver configuration

Configure deployment-specific settings through the receiver's
supported local management interface:

1. Complete device authentication setup.
2. Provision Wi-Fi credentials.
3. Configure the downstream Beast destination.
4. Configure the receiver antenna coordinates and elevation.
5. Configure WireGuard when required by the build and deployment.
6. Set the forwarding and experimental MLAT preferences.
7. Verify receiver health and downstream message reception.

Do not compile deployment credentials or endpoint addresses
into firmware defaults.

## Transport security

Beast TCP does not inherently provide encrypted transport.

Use a trusted private network or a configured WireGuard tunnel.
Do not expose the receiver management interface directly to
the public internet.

VPN forwarding and VPN-based web management are separately
controlled. Preserve the restricted-route and transport
authorization policies.

## Operational verification

Confirm:

- SDR presence and continuous sample streaming.
- Valid Mode S and ADS-B message reception.
- Beast connection and increasing transmitted-frame counters.
- Downstream feeder message reception.
- USB recovery after disconnect and reconnect.
- Wi-Fi and VPN recovery after connectivity interruptions.
- Persistence of runtime settings across normal reboots.
- Acceptable temperature and resource utilization.
- Timestamp integrity when experimental MLAT is enabled.

A working Beast connection does not establish MLAT qualification.

## Related documentation

- [Project overview](../README.md)
- [WireGuard validation](WIREGUARD_VALIDATION.md)
- [WireGuard development history](WIREGUARD_ACTIVATION.md)
- [USB acquisition validation](USB_ACQUISITION_VALIDATION.md)
- [MLAT timestamp integrity](MLAT_TIMESTAMP_INTEGRITY.md)
- [MLAT runtime control](MLAT_RUNTIME_CONTROL.md)
- [Live aircraft map](LIVE_AIRCRAFT_MAP.md)
- [Serial diagnostics](../tools/bench/WIRE_CONTRACT.md)
