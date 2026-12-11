# Disclaimer of Warranty, Liability, and Fitness for Use

**ADSBin — Copyright 2026 D Everett Hinton — Novabox.Works (https://novabox.works/)**

> **READ THIS BEFORE BUILDING, INSTALLING, OR OPERATING ADSBIN.**
>
> This disclaimer is in addition to, and not in place of, the warranty and
> liability terms of the [PolyForm Noncommercial License 1.0.0](LICENSE.md) under
> which the software, firmware, hardware designs, documentation, and all related
> files (collectively, the **"Project"**) are made available. Choosing,
> purchasing, building, flashing, installing, or operating any part of the Project,
> or any device incorporating it, constitutes your acceptance of this disclaimer in
> full. If you do not accept it, do not use the Project.

---

## 1. Experimental Ground-Based Monitoring Only

The Project is an **experimental, receive-only aircraft monitoring
and data-feeding system** intended for ground-based installations,
technical experimentation, and non-safety-critical observation.

The Project receives and processes 1090 MHz Mode S / ADS-B
broadcasts from aircraft and may display aircraft information
locally or forward received messages to a separate feeder service.

The Project is **NOT** intended for airborne installation or
operation. It is **NOT** a flight instrument, navigation system,
collision-avoidance system, traffic advisory or resolution system,
air traffic control system, or substitute for any approved aviation
equipment or procedure.

Its outputs are unverified informational data only and must not
be relied upon for safety-critical or operational aviation decisions.

## 2. Receive-Only ADS-B - Not ADS-B Out

The Project is a receive-only Mode S / ADS-B receiver. It does not
transmit ADS-B Out or Mode S transponder messages and does not make
an aircraft visible to air traffic control or other aircraft.

Ordinary Wi-Fi and network transmissions are used for configuration,
management, and forwarding received data. These transmissions are
not ADS-B Out transmissions.

The Project does not satisfy any aircraft equipage requirement,
transponder requirement, ADS-B Out mandate, or other aviation
equipment requirement.

## 3. Not Certified - No Aviation Approval

The Project is **NOT** certified, approved, qualified, or authorized
by the Federal Aviation Administration (FAA), the European Union
Aviation Safety Agency (EASA), or any other aviation authority,
regulatory body, or standards organization.

It has not been developed, tested, or documented as a certified
aviation system under aviation software, hardware, environmental,
or design-assurance standards.

No representation is made that the Project complies with any
airworthiness, operational aviation, or safety-critical equipment
requirement.

Installation or operation in aircraft is not intended or supported.

You alone are responsible for determining and ensuring compliance
with applicable laws, regulations, installation requirements,
radio-frequency requirements, and network or data-service terms.

## 4. No Warranty of Any Kind

**TO THE MAXIMUM EXTENT PERMITTED BY APPLICABLE LAW, THE PROJECT IS PROVIDED
"AS IS" AND "AS AVAILABLE," WITH ALL FAULTS AND WITHOUT WARRANTY OR CONDITION OF
ANY KIND, WHETHER EXPRESS, IMPLIED, STATUTORY, OR OTHERWISE.** The licensor and any
contributors expressly disclaim all warranties and conditions, including, without
limitation, any implied warranties or conditions of **merchantability, satisfactory
quality, fitness for a particular purpose, accuracy, reliability, availability,
title, and non-infringement**, and any warranties arising out of course of dealing,
course of performance, usage, or trade practice.

Without limiting the foregoing, **no warranty is made** that the Project will meet
your requirements; that it will be accurate, timely, complete, uninterrupted, secure,
or error-free; that any traffic target, position, altitude, or other output will be
correct, present, complete, or on time; or that defects will be corrected. **A wrong,
missing, late, ghost, or misleading target may occur at any time and without
warning, and aircraft may be entirely absent from the display.** You assume the
entire risk as to the quality, performance, accuracy, completeness, and timeliness of
the Project and any device built from it.

## 5. Limitation and Exclusion of Liability

**TO THE MAXIMUM EXTENT PERMITTED BY APPLICABLE LAW, IN NO EVENT SHALL THE LICENSOR,
THE AUTHOR(S), NOVABOX.WORKS, OR ANY CONTRIBUTOR, SUPPLIER, OR DISTRIBUTOR BE LIABLE
TO YOU OR TO ANY THIRD PARTY FOR ANY DAMAGES OF ANY KIND** arising out of or in any
way related to the Project or its use, inability to use, installation, operation, or
performance — including, without limitation, any **direct, indirect, incidental,
special, exemplary, punitive, or consequential damages**; loss of life, personal
injury, or bodily harm; property damage, including damage to or loss of any aircraft;
mid-air collision or loss of separation; loss of use, loss of data, loss of profits,
business interruption, or cost of substitute goods or services — **whether based in
contract, warranty, tort (including negligence), strict liability, product liability,
or any other legal or equitable theory, and whether or not the licensor has been
advised of, or could have foreseen, the possibility of such damages, and even if any
remedy is found to have failed of its essential purpose.**

Where applicable law does not permit the exclusion or limitation of certain damages
or of implied warranties, the disclaimers and limitations in this document shall
apply to the **fullest extent permitted by that law**, and the licensor's aggregate
liability shall be limited to the **greater of the amount you paid (if any) for the
specific copy of the Project giving rise to the claim, or zero**.

## 6. No Safety-Critical or Operational Reliance

The Project must not be used as the basis for aircraft navigation,
traffic separation, collision avoidance, air traffic control,
flight dispatch, emergency response, or any other safety-critical
decision.

The Project is never a substitute for approved aviation equipment,
air traffic control services, established procedures, independent
verification, or a pilot's see-and-avoid responsibilities.

Aircraft information may be missing, delayed, inaccurate,
duplicated, misleading, or entirely unavailable.

An apparently empty aircraft display does not establish that
the corresponding airspace is clear.

Users must remain fully prepared to operate without any reliance
whatsoever on the Project or its outputs.

## 7. Inherent Receiver and Operational Limitations

The Project shows or forwards only the information it can receive
and process. Its limitations include, without limitation:

- **Incomplete aircraft coverage:** Aircraft without compatible
  transmissions, aircraft outside receiving range, and aircraft
  obscured by terrain or interference may be entirely absent.
  The Project does not provide primary radar coverage.

- **Single-band reception:** The receiver operates at 1090 MHz.
  It does not directly receive aircraft transmissions on other
  surveillance frequencies.

- **Broadcast limitations:** Aircraft-reported information may
  be incorrect, incomplete, delayed, duplicated, or misleading.
  Rebroadcast traffic may depend on external coverage.

- **RF and acquisition limitations:** Antenna placement, terrain,
  interference, tuner characteristics, sample loss, USB transfer
  interruptions, decoding errors, and hardware faults can affect
  reception and processing.

- **Position limitations:** CPR decoding and aircraft-reported
  positions may contain errors or latency. Incorrect receiver
  reference coordinates can affect receiver-relative calculations.

- **Experimental MLAT:** Timestamp integrity, sample-clock
  behavior, receiver location accuracy, network participation,
  and external processing affect multilateration results.
  Successful forwarding does not establish MLAT accuracy or
  qualification.

- **Network limitations:** Wi-Fi outages, VPN interruptions,
  TCP reconnections, queue overflow, latency, feeder configuration,
  and downstream service failures may interrupt or discard data.

- **Security limitations:** Authentication, encrypted transport,
  and protected credential storage do not guarantee security.
  Vulnerabilities, configuration errors, or unauthorized access
  may occur.

- **Environmental limitations:** Power interruption, overheating,
  electrical noise, unsuitable installation, equipment failure,
  and software defects can cause incorrect or unavailable output.

Under any of these conditions the Project may report nothing,
omit real aircraft, forward incomplete information, or report
incorrectly, **without warning**.

## 8. Assumption of Risk and Indemnification

**You knowingly and voluntarily assume all risks** associated
with building, installing, operating, distributing, and relying
on the Project.

Experimental electronic equipment and outdoor receiver installations
may involve electrical, thermal, antenna installation, environmental,
network security, and equipment failure risks.

You represent that you are qualified to make your own independent
assessment of the Project's suitability for your intended use.

To the maximum extent permitted by applicable law, you agree to **indemnify, defend,
and hold harmless** the licensor, the author(s), Novabox.Works, and all contributors,
suppliers, and distributors from and against any and all claims, demands, suits,
actions, losses, liabilities, damages, costs, and expenses (including reasonable
attorneys' fees) arising out of or related to your use, installation, distribution,
or operation of the Project, or any device incorporating it, or your breach of this
disclaimer or the [License](LICENSE.md).

## 9. Relationship to the License; Severability

This disclaimer supplements the **[PolyForm Noncommercial License 1.0.0](LICENSE.md)**.
In the event of any conflict between this disclaimer and that license with respect to
warranty or liability, the broadest disclaimer and the greatest limitation of
liability permitted by applicable law shall control. If any provision of this
disclaimer is held to be unenforceable or invalid, that provision shall be modified
or severed to the minimum extent necessary, and the remaining provisions shall remain
in full force and effect.

---

*By using ADSBin you acknowledge that you have read, understood, and agree to this
Disclaimer of Warranty, Liability, and Fitness for Use, and to the
[PolyForm Noncommercial License 1.0.0](LICENSE.md).*
