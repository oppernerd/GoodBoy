# GoodBoy network infrared protocol

**Protocol version: 1**

This document describes GoodBoy's TCP protocol for exchanging infrared
light between emulator instances. It is intended for implementers of
compatible endpoints, as well as contributors working on GoodBoy's
timing model.

The protocol transports timestamped changes of optical output and
synchronizes the emulated progress of the two participants. It does not
transport the contents of the game's infrared messages, decoded game
data, serial bytes, or samples of the display frame.

The reference implementation is [`src/link_ir.cpp`](src/link_ir.cpp)
and its public worker interface is [`src/link_ir.h`](src/link_ir.h).
This document describes the version 1 behavior implemented there, not
a specification of the physical Game Boy Color infrared electronics.

## 1. Transport and session model

- One bidirectional TCP connection connects exactly two emulators.
- One participant listens and the other connects. The transport roles
  have no bearing on the roles chosen by the game: either participant
  can emit or receive light at any time.
- GoodBoy supports IPv4 and IPv6 TCP. Its default infrared endpoint is
  `127.0.0.1:8766`; listeners require a numeric address, and connecting
  peers may use DNS names or bracketed IPv6 literals.
- Both participants send and receive the same record types.
- Disable the TCP Nagle algorithm using `TCP_NODELAY` to minimize delay
  during fine-grained optical synchronization.
- The stream consists of fixed-length records. TCP reads and writes can
  be partial or can combine several records; a receiver must assemble
  each complete record before interpreting it and retain partial data.

There is no application-level message acknowledgment, checksum, heartbeat,
authentication, encryption, automatic reconnection, capability negotiation,
or mechanism for more than two participants in version 1. TCP provides
reliable, ordered delivery within each direction of the stream.

This protocol is independent of the [BGB serial link protocol](BGB-protocol.md).
The two are not wire-compatible, nor does the infrared protocol claim
compatibility with the networking protocols of other emulators.

For use on a single computer, bind to the loopback address. For use over
a LAN, bind to an appropriate local address and connect to that address
from the other emulator. As the protocol is unauthenticated and
unencrypted, use it only with trusted peers and avoid exposing its
listener to the public internet.

## 2. Clock domain and session epoch

All timestamps are unsigned 64-bit counts of Game Boy Color master
oscillator periods, at a nominal frequency of **8,388,608 Hz**.

| Quantity | Protocol ticks |
| --- | ---: |
| One master oscillator period | 1 |
| One DMG T-cycle or PPU dot | 2 |
| One CGB CPU T-cycle in normal speed | 2 |
| One CGB CPU T-cycle in double speed | 1 |
| Nominal 70,224-dot frame | 140,448 |
| Virtual optical propagation delay | 64 |

A master oscillator period is approximately 119.21 ns. The virtual
propagation delay of 64 periods is approximately **7.6294 μs**, or 32
PPU dots. This delay is a synchronization lookahead chosen for the
protocol, not a measurement of the time taken by light to travel between
two physical handhelds.

Each endpoint establishes its own local origin when the TCP connection
is established (by accepting a connection or completing an outgoing
connection) and enters the handshake. Guest execution is held while the
handshake is incomplete. For every guest event:

```text
session_tick = local_master_tick - local_origin
```

Local origins need not have the same absolute value. They are never sent
over the wire. The first instant of both sessions is represented by tick
zero, regardless of each game's previous uptime, model, phase within a
frame, or CPU speed.

In GoodBoy, the CGB master time comes from the hardware oscillator
coordinate. For cartridge infrared on physical DMG models, the local
coordinate is twice the accumulated LCD-dot/frame-clock count.
Changing CGB CPU speed does not change the rate of the protocol clock.

Host wall-clock time, TCP latency, frame presentation time, timer DIV,
RTC calendar time, and audio pacing must not be used as substitutes for
the emulated oscillator coordinate.

The coordinate must be monotonic throughout a connection. Loading a
save state, resetting or replacing the emulated hardware, or rewinding
would invalidate the session epoch. Disconnect before performing these
operations.

## 3. Record format

Every record consists of exactly **12 octets**, with no padding, length
prefix, terminator or native-structure serialization.

| Byte offset | Size | Field | Encoding |
| ---: | ---: | --- | --- |
| 0 | 1 | Type | Unsigned byte |
| 1 | 1 | Value | Type-specific unsigned byte |
| 2 | 1 | Identifier | ASCII `I` (`0x49`) |
| 3 | 1 | Version | `0x01` |
| 4–11 | 8 | Timestamp | Unsigned 64-bit little-endian integer |

The identifier and version bytes occur in **every** record, not only
in the handshake. The timestamp is always little-endian, independently
of the host's native byte order.

For example, the record layout can be expressed with Python's
`struct` module:

```python
import struct

RECORD = struct.Struct("<BBBBQ")

def encode(kind, value, tick):
    return RECORD.pack(kind, value, 0x49, 1, tick)
```

### 3.1 Record types

| Type | Decimal / hex | Value | Timestamp |
| --- | --- | --- | --- |
| HELLO | 1 / `0x01` | Initial LED bit 0; local pause bit 1 | Exactly 0 |
| PROGRESS | 2 / `0x02` | Exactly 0 | Exclusive progress watermark |
| EDGE | 3 / `0x03` | 0 = light off; 1 = light on | Optical emission time |
| PAUSE | 4 / `0x04` | 0 = local resume; 1 = local pause | Exactly 0 |

All other types and versions are unsupported in version 1. Values outside
the specified range are invalid. The timestamp field of a PAUSE record
is not part of the guest clock ordering.

### 3.2 HELLO

The first record sent by **each** participant must be HELLO.
It describes the endpoint's initial optical output and local pause
request at session tick zero.

| Value | Optical output | Local pause request |
| ---: | --- | --- |
| `0x00` | Off | No |
| `0x01` | On | No |
| `0x02` | Off | Yes |
| `0x03` | On | Yes |

All other bits are reserved and must be zero.

An initial illuminated peer is represented by a rising edge with emission
timestamp zero. It reaches the local receiver at tick 64, just like
any other transmitted edge. An initially dark peer introduces no
incoming edge; the external optical source starts dark.

The local pause request is independent of optical input and output.
An initially paused endpoint may still have its optical transmitter on.

### 3.3 PROGRESS

A PROGRESS record with timestamp `P` advertises an **exclusive watermark**:

> All outgoing optical edges with emission timestamps strictly less
> than `P` have already been sent or queued ahead of this record.

An EDGE with timestamp exactly `P` can legally follow that PROGRESS
record. A later EDGE with a timestamp less than `P` cannot.

Progress is tracked independently for the two directions of the
connection. Initialize the last received and sent watermarks to zero
at the beginning of each session.

Successive PROGRESS timestamps in one direction must be strictly
increasing. They must also be greater than or equal to the most recent
EDGE timestamp. In particular, do not send a PROGRESS record with
timestamp zero.

Publish progress even when the optical output remains unchanged.
A silent transmitter still needs to tell the other emulator how far
guest execution has progressed.

### 3.4 EDGE

An EDGE describes the new aggregate state of the emitting endpoint's
optical output. Its timestamp is the **emission** time, not the
receiver arrival time.

The first actual transition can occur at tick zero. Subsequent edges
must have nondecreasing timestamps, and no edge may precede the
most recently sent PROGRESS watermark. Multiple edges at the same tick
are legal and must be processed in their original TCP stream order.
GoodBoy normally emits a record only when the aggregate output changes.

The protocol carries no pulse lengths. A pulse begins with an
illuminated edge and ends with a dark edge; its duration is the
difference between those timestamps.

### 3.5 PAUSE

PAUSE reports only the sender's **local** pause request, not the
sender's combined local and remote pause state. A sender must not
echo remote PAUSE records back as local requests.

Both directions remain open while paused. A user who has paused must be
able to resume or disconnect without advancing guest clocks. See
[section 6](#6-pause-and-resume) for the full state rule.

## 4. Connection setup

The basic state machine is:

```text
DISCONNECTED
    |
    +--> LISTENING ---- accept ------+
    |                                |
    +--> CONNECTING --- connected ---+--> HANDSHAKING
                                            |
                                     valid peer HELLO
                                            |
                                         CONNECTED
                                            |
                                  EOF / cancel / failure
                                            |
                                       DISCONNECTED
```

Cancellation or failure can also return any intermediate state directly
to DISCONNECTED.

For both listener and connector:

1. Establish the TCP connection.
2. Sample the local master-clock origin, record the initial combined
   optical output and local pause request, and suspend guest execution
   while waiting for the peer's handshake.
3. Queue and send the local HELLO without waiting to receive the peer's
   HELLO first.
4. Validate the first complete incoming record as HELLO, including the
   identifier, version, flags, and zero timestamp.
5. Initialize the peer's optical input and pause request from HELLO.
   Install the optical synchronization hooks and enter CONNECTED.
6. Resume guest execution if neither endpoint requests a pause.

The emulated clock can run while listening or attempting an outgoing
TCP connection. It is frozen only after the handshake origin has been
sampled, until the handshake completes (or fails), subject to ordinary
local pause requests. The listening socket is closed after accepting
one peer; no other peers are admitted to that session.

A PAUSE record may follow the local HELLO while the other endpoint is
still completing its handshake. TCP ordering ensures that the HELLO
arrives before subsequent records. A second HELLO after the handshake
is invalid.

## 5. Conservative optical synchronization

The protocol uses deterministic timestamped edges and a small,
constant virtual propagation delay rather than speculative guest
execution, frame-level LED polling, or correction of past reads.

### 5.1 Propagation and the receiver safety condition

For an incoming EDGE emitted by the peer at timestamp `E`, its
virtual arrival at the local optical receiver is:

```text
arrival_tick = E + 64
```

When the local guest is about to observe or change its optical
hardware at session tick `T`, the peer must have completed publication
of all edges with arrival times up to and including `T`.

Let `P` be the latest received PROGRESS watermark. The exact condition
for a synchronized optical access is:

```text
if T < 64:
    safe = true
else:
    safe = P > T - 64
```

Equivalently, if `T >= 64`, the peer has promised that every edge with
emission time less than or equal to `T - 64` has already been
published. Because PROGRESS is exclusive, the comparison must be
strictly greater-than; equality is **not** sufficient.

Using the subtraction form also avoids unsigned overflow near the
maximum timestamp.

Once the condition holds, apply every queued incoming edge for which
`E + 64 <= T`, in stream order, before completing the local guest
access. Each edge must be applied at its virtual arrival tick, not all
at the current access tick. The local optical model can then be settled
to `T` and the read or write completed.

For an endpoint whose hardware-side API uses absolute master ticks,
pass `local_origin + E + 64` as the arrival time.

No participant may execute an optical observation using incomplete
information and later attempt to correct that observation or replay
the input.

### 5.2 Publishing before waiting

Each participant must advertise its available progress **before**
waiting for progress from its peer. Otherwise both could enter an
optical access with neither providing the watermark the other needs.

GoodBoy calls its optical synchronization routine:

- Before a read or write to the native CGB RP register (`$FF56`).
- Before a selected cartridge IR input or output access, and when its
  optical window changes selection.
- At completed emulated frame boundaries, including when a game is not
  currently using infrared.

These synchronization points avoid invoking the network transport on
every oscillator period. Queued LED transitions carry exact guest
timestamps, so normal CPU, PPU and APU quiet intervals remain valid.

The reference publication policy is:

- Publish the current tick whenever it has advanced by at least 64
  since the last sent PROGRESS watermark.
- Also publish the current tick when the peer has not provided the
  watermark necessary for the current access.
- Do not publish a duplicate or earlier watermark.

A compatible implementation may publish more frequently, or use
different safe optical/frame synchronization points. It must preserve
the same ordering, delay and observation-safety rules and must continue
publishing progress even during periods with no optical traffic. Excess
publication increases network and CPU overhead.

### 5.3 Reference endpoint pseudocode

The following pseudocode is equivalent to the main synchronization
logic in `sync_optical()`. It abstracts away nonblocking socket
operations, queue bounds, cancellation and timeout housekeeping.

```text
D = 64
last_sent_progress = 0
peer_progress = 0
pending_edges = []

function publish_progress(t):
    if t > last_sent_progress:
        queue(PROGRESS, 0, t)
        last_sent_progress = t

function peer_is_known_through(t):
    if t < D:
        return true
    return peer_progress > t - D

function synchronize_optical_access(t):
    service_network()
    if disconnected:
        return

    if t - last_sent_progress >= D or not peer_is_known_through(t):
        publish_progress(t)

    service_network()

    while connected:
        if local_pause or remote_pause:
            service_pause_until_both_clear()
            continue

        if peer_is_known_through(t):
            break

        wait_briefly_for_socket_or_cancellation()
        service_network()

    if disconnected:
        return

    while pending_edges is not empty:
        edge = pending_edges.front()
        if edge.tick + D > t:
            break

        pending_edges.pop_front()
        set_incident_light(local_origin + edge.tick + D, edge.light)

    # The guest can now read or write the optical hardware at t.

function on_optical_output_change(t, combined_output):
    if connected and combined_output differs from previous_output:
        previous_output = combined_output
        queue(EDGE, combined_output, t)
```

The outgoing queue must preserve the order of guest output events and
PROGRESS publications. For example, when a register write is about to
turn the LED on at tick `P`, the synchronization preceding that
write may already have queued PROGRESS at tick `P`. Queuing the LED
edge afterward, at that same tick, is valid.

While waiting, continue reading and flushing TCP records. Do not block
on a guest clock that cannot advance because the same thread is waiting
for the peer. Socket service and pause requests are host operations and
must not themselves advance guest time.

### 5.4 Worked example: why the watermark is exclusive

Suppose both HELLO records indicated dark, unpaused endpoints. At
session tick 1000, endpoint A turns on its LED. Its outgoing records
can legally be:

```text
A -> B   PROGRESS 1000
A -> B   EDGE     1000  ON
A -> B   PROGRESS 1024
```

Endpoint B observes its receiver at these guest ticks:

| Local tick in B | Required emission time through | Peer watermark | Result |
| ---: | ---: | ---: | --- |
| 1063 | 999 | 1000 | Safe; the tick-1000 edge has not arrived |
| 1064 | 1000 | 1000 | Not safe; an edge at tick 1000 may still follow |
| 1064 | 1000 | 1024 | Safe; deliver the edge at tick 1064 |

Even if the EDGE has already been received in the second row, another
EDGE at the same timestamp could still follow. The exclusive watermark
greater than 1000 is what closes that timestamp.

This example describes the arrival of incident light. The CGB
receiver's analog envelope may take additional emulated time to report
detection to the guest. The example is not an assertion that the RP
input bit changes immediately at tick 1064.

## 6. Pause and resume

There are two independent pause flags at each endpoint:

- `local_pause`: requested by the local user or interface.
- `remote_pause`: the last pause request received from the peer,
  initialized from the peer's HELLO.

The effective execution state is:

```text
guest_paused = local_pause OR remote_pause
```

Changes of `local_pause` are sent using PAUSE records. Changes of
`remote_pause` are never retransmitted as local pause requests.

For example:

| Event | A local request | B local request | Effective state |
| --- | ---: | ---: | --- |
| A and B running | 0 | 0 | Both running |
| A requests pause | 1 | 0 | Both paused |
| B also requests pause | 1 | 1 | Both paused |
| A releases its request | 0 | 1 | Both still paused |
| B releases its request | 0 | 0 | Both running |

The table shows the state after the relevant PAUSE records have been
processed. PAUSE is a host control message, not a timestamped
optical event or a guarantee of simultaneous wall-clock delivery.

A peer may request a pause while the other endpoint is blocked inside
an optical access. Keep the pending synchronization and its guest
instruction intact, service the pause and socket events without
advancing the emulated oscillator, and complete the original access
after both pause reasons clear.

In GoodBoy, the manual pause and open Preferences window contribute
to the local pause request. The worker services these requests and
the network even when guest execution is paused. The peer-progress
timeout is suspended while a deliberate pause is being serviced and
restarted on resume.

PAUSE does not reset a session's timestamp origin, optical state,
watermarks, queues or LED output. It does not send an implicit EDGE.
An implementation must not advance a paused guest merely to advertise
progress or respond to the peer.

GoodBoy's optional real-time RTC-during-pause policy remains a local
battery-clock policy. It does not advance the infrared protocol clock.
Ordinary network waits do not advance guest clocks or independently
feed the RTC; GoodBoy reanchors its existing RTC host timing after a
peer hold rather than treating the hold as executed guest time.

## 7. Examples of serialized records

Whitespace in the examples is for readability. Each row represents
exactly 12 bytes on the TCP stream.

| Meaning | Hex bytes |
| --- | --- |
| HELLO, dark and running | `01 00 49 01 00 00 00 00 00 00 00 00` |
| HELLO, illuminated and paused | `01 03 49 01 00 00 00 00 00 00 00 00` |
| PROGRESS, tick 1000 | `02 00 49 01 E8 03 00 00 00 00 00 00` |
| EDGE, on at tick 1000 | `03 01 49 01 E8 03 00 00 00 00 00 00` |
| PROGRESS, tick 1024 | `02 00 49 01 00 04 00 00 00 00 00 00` |
| EDGE, off at tick 1256 | `03 00 49 01 E8 04 00 00 00 00 00 00` |
| PAUSE, request pause | `04 01 49 01 00 00 00 00 00 00 00 00` |
| PAUSE, release own pause request | `04 00 49 01 00 00 00 00 00 00 00 00` |

For a pulse emitted at 1000 and extinguished at 1256, the incident
light is on from tick 1064 up to (but not including) tick 1320.
The delay shifts both edges by the same amount, preserving the
256-tick pulse duration.

## 8. Validation, errors and disconnection

The receiver must validate a complete record before processing it.
GoodBoy rejects:

- An incorrect identifier or unsupported protocol version.
- Any first record other than a valid HELLO, or any subsequent HELLO.
- Unsupported record types or invalid value fields.
- A nonzero timestamp on HELLO or PAUSE.
- A timestamp exceeding `UINT64_MAX - 64` after the handshake, to keep
  virtual arrival arithmetic within the timestamp range.
- A PROGRESS timestamp less than or equal to the previous PROGRESS
  timestamp, or less than the most recent EDGE timestamp.
- An EDGE timestamp less than the previous EDGE timestamp or less
  than the current peer PROGRESS watermark.
- Exhausted incoming or outgoing queues.

The reference implementation bounds each of its incoming edge and
outgoing record queues to 65,536 entries. It also uses nonblocking
sockets and short readiness waits (up to 1 ms when synchronizing) so
that cancellation and pause requests can be serviced while waiting.

GoodBoy's current timeout policy is:

| State/operation | Timeout |
| --- | --- |
| Listening for an initial connection | No fixed timeout; user can cancel |
| Outgoing TCP connection attempt | 5 seconds |
| HELLO handshake after TCP connection | 5 seconds |
| Required peer progress while synchronizing | 5 seconds without progress |
| Deliberate pause | No progress timeout while the pause is serviced |

The progress deadline is extended when the peer watermark advances.
EDGE and PAUSE records are not progress watermarks. There is no
separate keepalive deadline for an idle but intentionally paused
connection. The user can always cancel the session.

These timeout and queue sizes are GoodBoy's implementation policy,
rather than additional wire fields or configuration negotiated between
peers.

A normal disconnect is accomplished by closing the TCP connection;
there is no DISCONNECT record. EOF on an established session is a normal
peer departure; EOF before a valid handshake is a connection error.

On local cancellation, EOF, transport failure or protocol violation:

1. Stop synchronization and remove the transport's optical callbacks.
2. Clear the external incident light at the current local guest time.
   This does not forcibly switch off the emulated hardware's own LED.
3. Discard pending optical edges, outgoing records, partial records and
   the session watermarks.
4. Release the remote pause request.
5. Close the socket and return to the disconnected state. Any independent
   local pause still applies.

A new connection starts with a fresh epoch and a new pair of HELLO
records. It does not continue an old session's timestamps, pending
optical events or remote pause state. HELLO advertises the current local
pause request.

## 9. Integration with GoodBoy's optical hardware

Version 1 represents a single shared virtual optical medium. It does
not distinguish CGB RP traffic from HuC1 or HuC3 cartridge traffic on
the wire.

The transmitted LED state is the logical OR of:

- The native CGB RP output LED, including its actual guest register
  transitions.
- The cartridge IR output LED, if the cartridge provides one.

A change to either output causes an EDGE only if the combined light
state changes. Each incoming edge updates the external optical input
of the local native CGB receiver (when present) and the cartridge
optical input (when present).

The guest-visible electrical behavior remains local to the emulator:

- **Native CGB:** The RP register at `$FF56` exposes the existing optical
  receiver model, including detection latency, response to continuous
  illumination, self-reception, and revision-specific register bits.
  Incoming light changes settle the analog envelope at their exact
  virtual arrival times. They are not direct writes of the RP input bit.
- **Cartridge optical endpoints:** HuC1 and HuC3 use the existing
  cartridge selection and digital input model. Their mapper register
  behavior and LED control are not replaced by the network transport.

Relevant implementation files:

- [`src/cgb_infrared.h`](src/cgb_infrared.h) — nominal native CGB receiver
  envelope.
- [`src/memory_bus.cpp`](src/memory_bus.cpp) — RP reads/writes and
  timestamped external-input hooks.
- [`src/cartridge_infrared.cpp`](src/cartridge_infrared.cpp) — cartridge
  optical input/output and master-time conversion.
- [`src/emulator_core.cpp`](src/emulator_core.cpp) — frame synchronization
  and RTC host-timing integration.
- [`src/frontend_session.cpp`](src/frontend_session.cpp) — worker-owned
  connection lifetime, pause and cancellation policy.

GoodBoy's current frontend permits one communication device at a time:
infrared, BGB cable or printer. A supported optical endpoint must be
loaded before starting infrared. In particular, the native RP port
requires native CGB mode, while cartridge IR can also use its own
supported DMG or CGB compatibility hardware mode.

While infrared is listening, connecting, handshaking or connected, the
frontend blocks time-changing execution controls such as fast-forward,
rewind, save-state operations, frame advance and CPU/memory execution
debugging. Disconnect before resetting or loading another cartridge.
These are GoodBoy integration constraints, not extra messages in the
wire protocol.

Transport sockets, watermarks, timestamp origins and pending host
queues are not serialized into save states. When there is no IR
session, the optical transport callbacks are absent, and the normal
clock scheduler and quiet-interval logic remain in effect. The core
hardware state retains its existing optical model.

## 10. Verification and interoperability checklist

Version 1 has been exercised with GoodBoy-to-GoodBoy exchanges in the
local infrared regression environment, including:

- Exact CGB-C and CGB-E pulse arrival and receiver detection timings,
  including documented short transmit pulses with the refined warm threshold.
- Native CGB-0 through E at both speeds: short-pulse detection, fade,
  gate behavior, self-reception, disk state and rewind in offline tests.
- DMG cartridge optical endpoints and mixed CGB/cartridge exchanges.
- A generated guest ROM emitting and receiving repeated optical pulses
  through real CPU instructions in two processes.
- Pause/resume in both directions, including overlapping local pause
  requests, and disconnection.
- Byte-for-byte hardware-state comparisons on MBC3 and HuC3 with and
  without an IR peer, including deliberate peer stalls and the default
  frozen RTC pause policy.

The local audit add-on runs these checks using synthetic ROMs and
localhost TCP, without requiring commercial games or a physical IR
device. The maintainer has also verified a real high-score exchange
between two GoodBoy instances running Pokémon Pinball on Windows.

For a new compatible implementation, verify at least the following:

- HELLO is exchanged in both directions before guest synchronization.
- The local clock runs at 8,388,608 protocol ticks per emulated second
  in both CPU speed modes.
- All records use the version 1 layout and little-endian timestamps.
- LED transitions keep their emission timestamps and stream order.
- PROGRESS is strictly increasing and exclusive, including when the
  LED never changes.
- Each observation waits for `peer_progress > local_tick - 64` when
  `local_tick >= 64`, and applies all due edges before the guest access.
- A participant publishes its own available progress before waiting.
- Both sides independently handle pause requests without echoing the
  remote request or advancing guest clocks while paused.
- Closing either peer releases the optical input and remote pause,
  and a reconnect establishes a fresh session.

An implementation that only exchanges LED levels once per host frame,
or that uses wall-clock arrival times to measure pulses, does not
implement this protocol correctly.

The nominal optical model and artificial propagation delay are not
claims of transistor-level hardware accuracy. Network round-trip
latency can slow the emulation during active exchanges; it must not
change pulse timing in guest ticks. Cross-emulator compatibility
requires another implementation of this protocol and remains to
be independently verified.
