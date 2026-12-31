# BGB link protocol: synchronization and timing interoperability

> Configuration note: the current GoodBoy uses command-line switches. Earlier experiments used environment variables with the same option semantics; the switch spellings are shown here for reproducibility.

**Unofficial implementation notes — findings from GoodBoy ↔ BGB testing**  
23 December 2026 (updated 27 December 2026) · Protocol version 1.4 · Normal-speed DMG serial

This reference covers the clock arithmetic, timing and synchronization policies
developed through local GoodBoy–BGB interoperability tests, independent
socket and replay tests, and controlled GoodBoy–GoodBoy network stress tests.
The latter are not direct BGB WAN tests.

This document supplements the [official BGB 1.4 link protocol specification](https://bgb.bircd.org/bgblink.html). The official specification defines the wire format and explains that timestamps are used to track the difference between the two emulators' clocks. It does not define a complete synchronization policy: when to acquire that difference, when it may change, how frequently to deliver timestamps, or how to reconcile host pacing with serial waits.

The notes below describe a working interoperability strategy developed during testing of [GoodBoy](https://github.com/oppernerd/GoodBoy) against BGB. They are intended to help other emulator developers avoid a mutual slowdown that can occur even when the network transport and every serial byte are correct.

**Scope and evidence.** Field-test numbers identify individual experimental sessions and are defined in §9. The protocol version was verified on the wire. Earlier test sessions did not record the exact BGB executable version. A recovery savestate examined during the final upper-half experiment identified `bgb1.6.7.w64` in normal-speed DMG mode; this does not retroactively identify every earlier executable. We did not inspect BGB's implementation; its internal synchronization algorithm is inferred from externally observable behaviour. The reference acquisition and pacing constants presented here are tested GoodBoy policies, not additional normative requirements of the BGB protocol.

## 1. Executive summary

If your emulator interoperates with itself but runs extremely slowly when connected to BGB:

- Do not require the two absolute emulated clocks to be equal. Track their **relative offset**, including 31-bit timestamp wraparound.
- Schedule normal timestamp publications at a reasonably uniform host cadence, even if the CPU executes an entire frame in one short burst. Advertise only time that has actually been emulated.
- Regard an initial running-clock reference as provisional. An accepted, real serial-byte exchange can identify a new useful synchronization reference.
- Acquire that serial reference once at the beginning of a serial session, confirm it with fresh peer timestamps, and keep it fixed throughout continuing byte traffic.
- Allow a new acquisition after sufficiently long inactivity measured on **both emulated clocks**; invalidate references when a peer stops, pauses, resets through a status transition, or disconnects.
- Distinguish **serial-event timestamps (SYNC1)** from **continuous clock observations (SYNC3 with byte 1 = 0)**. Both carry real guest time, but an event timestamp's silence does not tell us that a peer clock has stopped. Establish and maintain separate evidence of a live continuous stream before imposing host pacing limits.
- Separate a restriction on accelerated host catch-up from a hard peer-lead stall threshold. Normal-speed emulation need not stop just because catch-up is no longer permitted. Without a qualified live clock stream, retain ordinary frame pacing but withhold peer-authorized extra recovery; do not hard-stall against stale event timestamps.
- For a passive peer, allow one bounded deferred request if the next SYNC1 arrives while the preceding local byte is still shifting. If the frame gate prevents completion and rearming, permit bounded real guest execution for that request, then return to the same gate.
- Keep network waits separate from hardware timing. Continue servicing TCP **and the paced SYNC3(0) publisher** while the guest clock is held, including mandatory serial-reply waits. A repeated truthful timestamp keeps a qualified stream live without implying progress; silence can revoke pacing authority. Never synthesize guest time to satisfy the peer. See §4.1 and §9.8.

The original decisive experiment changed only reference acquisition, leaving timestamp delivery pacing and the frame/audio pacing systems intact. Average speed during the measured serial period rose from approximately **20.5% to 98.2%**, with no added peer-gate waits in that period. Subsequent testing confirmed three successful reacquisitions after idle periods and correct handling of peer clock resets.

Reverse-role testing revealed a second, independent problem: BGB may supply frequent standalone timestamps in one session and none at all in another. In the latter case, the last real serial request timestamp is not an authoritative measurement of its current clock. Separating clock-stream authority from the serial reference eliminated false stalls in a controlled replay of the event-only session (Test 11). A separate real BGB master session achieved 97.4% nominal speed over 165.5 seconds, with a continuous incoming clock stream; Test 12 predates (or lacks diagnostics for) the latest stream-authority patch, so it is not direct validation of that patch. See §9.5–9.7. The subsequent level-3 field experiments completed all four combinations of lower/upper-half BGB clock and lower/upper-half GoodBoy wire origin. A continuous stream was present with low BGB clocks regardless of GoodBoy's origin, and absent with high BGB clocks regardless of GoodBoy's origin. A previously established stream continued across the 512-second boundary; natural rollover in Test 10 and a reset in Test 15 restored publication without reconnecting. The final recovery savestate independently corroborates that BGB's internal clock advanced at approximately nominal speed even while standalone clock packets were entirely absent. These observations strongly favour a BGB-side clock-position-dependent publication-initialization or deadline defect over a deliberate protocol mode switch or a simple relative-clock-distance rule. The exact threshold and implementation cause remain unconfirmed (§9.6.1–9.6.3).

A later network stress audit exposed an independent sender-side failure: an otherwise correct continuous-clock receiver withdrew its pacing authority when the serial master stopped sending standalone timestamps during mandatory reply waits. The small publisher-service fix (§4.1) kept the sampled slave lead near six frames at nominal 75 ms RTT with ±20 ms jitter (previously 52 frames); in an isolated 20-second 100 ms RTT / ±30 ms trial, it reduced the peak from 347 to 8 frames. This preserved synchronization despite necessarily slower serial gameplay. Genuine transport silence and serial timeouts still impose limits. See §9.8 for measurements, failed trials and experimental scope.

The reconnect tests also expose an important distinction between two ways of
ending a real BGB session on Windows: closing the application produced a
stopped STATUS and TCP reset, without a received WANTDISCONNECT, whereas
explicitly disconnecting through BGB's link menu delivered WANTDISCONNECT
immediately before a TCP reset. GoodBoy retried only the former connection.
Do not infer disconnect intent from STATUS flags or socket error codes alone.
See §2.2 and §9.9.

## 2. Wire-format essentials

See the official specification for the complete packet definitions, feature negotiation and reconnect rules. The following is the subset relevant to synchronization.

TCP carries fixed eight-byte commands, so retain incomplete reads and parse complete commands in order. Disable Nagle's algorithm using `TCP_NODELAY`. One side listens and the other connects; TCP client/server roles are independent of the Game Boy's serial master/slave roles.

| Byte offset | Meaning |
|---|---|
| 0 | Command |
| 1–3 | Command-dependent bytes (`b2`, `b3`, `b4` in the official specification) |
| 4–7 | Little-endian command-dependent 32-bit field (`i1`) |

| Command | Hex | Synchronization use |
|---|---:|---|
| VERSION / 1 | `01` | Negotiate protocol 1.4: `01 01 04 00 00 00 00 00`. |
| SYNC1 / 104 | `68` | Internally clocked serial request. Byte 1 = data; byte 2 = control (`81` for standard DMG); `i1` = timestamp of that serial event, not a periodic heartbeat. |
| SYNC2 / 105 | `69` | Accepted externally clocked byte reply. Byte 1 = data; byte 2 = `80`; `i1` is **not a timestamp**. |
| SYNC3 / 106 | `6A` | Byte 1 = 0: standalone timestamp in `i1`, eligible as a continuous clock observation when a live stream is established. Byte 1 = 1: inactive serial response, not a timestamp. |
| STATUS / 108 | `6C` | Byte 1: running (bit 0), paused (bit 1), reconnect support (bit 2). Send after VERSION and on state transitions, not in reply to STATUS. |
| WANTDISCONNECT / 109 | `6D` | Voluntary disconnect notification when negotiated reconnect support permits it. |

The unused fields should be zero when transmitted; tolerate irrelevant receive fields according to the specification. During testing BGB sometimes returned `b4 = 1` in SYNC2. In particular, do not interpret SYNC2's zero `i1` field as a clock reset. SYNC3 with byte 1 equal to 1 must not update clock tracking either.

Example from the first accepted serial exchange in Test 6:

```text
TX  68 29 81 00 86 EE 46 01    master byte 29, timestamp 0x0146EE86
RX  69 55 80 01 00 00 00 00    slave byte 55; NO timestamp
```

Test 6 also contained unsolicited SYNC2 packets shortly after connection. An unsolicited reply does not complete a serial exchange and must not initiate serial reference acquisition.

### 2.1 Same clock, different meaning

SYNC1 and SYNC3(0) use the same timestamp units and modular clock domain; there is no second hardware clock. Their different meanings arise from *when the samples are generated*:

| Observation | What it establishes | What it does not establish |
|---|---|---|
| Fresh SYNC1 | Peer time at initiation of a serial transaction; usable for serial reference acquisition and genuine event progress | That the peer is still reporting its current clock continuously, or has stopped advancing between transactions |
| Advancing SYNC3(0) | Standalone observed clock progress; a qualified stream can constrain host pacing | An accepted serial byte or a new serial epoch by itself |
| Duplicate SYNC3(0) in an already qualified stream | Continued reports of the same peer clock value | Forward progress or extra catch-up credit |
| No SYNC3(0) for a sufficiently long host interval | Loss of continuous-clock evidence | A frozen peer: the peer may still be emulating normally |
| SYNC2 or SYNC3(1) | Accepted data reply or inactive response respectively | A timestamp |

This is a receiver-side interpretation motivated by observed traffic, not a new packet type, new clock frequency, or negotiated BGB feature. Do not equate packet silence with a duplicate heartbeat. Equally, a serial master can send frequent SYNC1 requests without sending any SYNC3(0); those serial requests still must be processed correctly.

### 2.2 Intentional disconnect and automatic reconnect

The reconnect extension introduced in BGB 1.5.2 is part of protocol 1.4
feature negotiation, not a new protocol version. GoodBoy now implements both
the advertised capability and its transport behavior. A running endpoint
sends the following STATUS immediately after validating VERSION:

```text
6C 05 00 00 00 00 00 00    running + supports reconnect
```

The intentional disconnect notice is a separate command, not part of the
initial handshake:

```text
6D 00 00 00 00 00 00 00    intentional disconnect notice
```

GoodBoy sends the latter packet only on an explicit local close if the peer has
previously advertised STATUS bit 2 in this TCP session. Remember the
capability even if later STATUS packets omit it. Do not send STATUS in
response to STATUS, or acknowledge WANTDISCONNECT with a serial response.
Reserved payload bytes in a received WANTDISCONNECT are ignored.

A received WANTDISCONNECT records the peer's intent pending actual TCP
closure. It is not a new clock sample, serial event, or instruction to
rewind the emulator. On unexpected transport failure, check any immediately
available complete packets for a final notice before deciding to retry.
A new TCP handshake must negotiate the capability again. In particular,
a stopped STATUS (`0x04` when reconnect support is advertised) is not
WANTDISCONNECT. Neither a reset nor an orderly socket EOF establishes
the user's intention by itself. A real Windows comparison confirmed that
BGB's application-close and link-menu disconnect paths can both report
Winsock 10054 at GoodBoy, with different received protocol notifications
(§9.9).

| Established session ends because of… | Outgoing connection | Listening endpoint |
|---|---|---|
| Local deliberate close / application quit | Send WANTDISCONNECT if negotiated; cancel retry | Send WANTDISCONNECT if negotiated; close listener |
| Peer sent WANTDISCONNECT before losing connection | Do not reconnect | Do not re-listen |
| Transport loss, peer advertised reconnect | Retry original destination | Retain listener for another client |
| Transport loss, peer did not advertise reconnect | Do not retry | Close listener |

These are GoodBoy's local transport policies implementing the
[official reconnect rules](https://bgb.bircd.org/bgblink.html).
The additional one-second interval between outgoing attempts is a
GoodBoy host policy, not a protocol timing requirement. Each attempt is
nonblocking, uses the existing separate connect and handshake deadlines,
and is serviced by ordinary frame polling. An initial failed connection
without a negotiated session retains the original behavior. A retry in
progress can be cancelled by an explicit close; incompatible VERSION
stops outgoing retry attempts. An initial malformed incoming handshake
does not destroy the listener.

On a negotiated local close, queue the notice behind any unfinished
packet using the existing TCP FIFO. Complete the write, shut down the
send direction, and drain incoming transport data without processing
guest serial events. The entire graceful-close operation is bounded by
the smaller of the send timeout and 250 ms. A failed transport cannot
guarantee delivery of the notice; never wait indefinitely for it.
POSIX listeners use address reuse to permit an explicit re-listen on the
same port following a clean close.

Transport teardown removes the serial callbacks and discards any
unanswered master request, deferred slave request, partial packet,
serial reference, continuous-clock authority, and timestamp-delivery
state. It does not reset guest serial registers, CPU clocks, or the
cartridge RTC. On a new connection, VERSION/STATUS and the first
timestamp establish a new session. The existing frame-pacer link
transition resets the host pacing epoch, so no recovery debt is carried
from a previous connection. The APU and serial clock periods are
unchanged.

Automatic reconnect restores the cable transport, **not** a game-specific
multiplayer session. Games that have already timed out or left their
link state may still require the players to restart the link procedure.

## 3. Clock arithmetic

A protocol timestamp counts half of a normal-speed DMG T-clock:

| Quantity | Value |
|---|---:|
| DMG clock | 4,194,304 T-clocks/s |
| Protocol timestamp clock | 2,097,152 ticks/s |
| Timestamp modulus | 2³¹ ticks |
| Timestamp rollover | 1,024 guest seconds (17 min 4 s) |
| Half-range for modular ordering | 2³⁰ ticks (512 guest seconds) |
| One LCD frame | 70,224 T-clocks = 35,112 timestamp ticks |
| One frame duration | 16.742706 ms |
| Nominal frame rate | 59.727501 Hz |

Use the physical emulated timebase, not the host clock or instruction count, to generate protocol timestamps. For normal-speed DMG:

```text
actual_local = total_emulated_T_clocks // 2
wire_timestamp = actual_local & 0x7FFFFFFF
```

For CGB double speed, a comparable fixed-rate timestamp clock must be maintained independently of raw CPU cycles. This investigation did not validate CGB high-speed or double-speed serial.

### 3.1 Unwrap the peer clock

Track the actual local timestamp in a wide integer. Maintain an independent unwrapped elapsed count for the peer. Initialize a new running epoch on the first valid timestamp, and thereafter:

```text
step = (incoming - previous_remote) & 0x7FFFFFFF

if 0 < step < 0x40000000:
    remote_elapsed += step
    previous_remote = incoming
    // real forward progress
else if step == 0:
    // duplicate; the peer has not advanced
else:
    // stale, ambiguous, or out of order; do not change clock state
```

For example, the change from `0x7FFFFFF0` to `0x00000010` is a forward step of 32 ticks. A subsequent old `0x7FFFFFF0` is backwards by 32 ticks, not a further 31-bit forward jump.

This assumes consecutive accepted timestamps are less than half the modulus apart. A disconnected peer or a peer restarting its clock must start a new epoch rather than being unwrapped as ordinary progress.

For diagnostics, a signed modular difference is useful:

```text
d = (local_wire - remote_wire) & 0x7FFFFFFF
signed_delta = d if d < 0x40000000 else d - 0x80000000
```

Do not use that signed modular diagnostic as the sole long-session lead counter. The wide elapsed-clock model remains meaningful across rollovers and is less likely to create spurious catch-up credit.

### 3.2 Measure change in the offset, not the offset itself

At the first accepted running timestamp, record the local origin `L0` and remote wire origin `R0`. Set `remote_elapsed = 0` and initially set the correction `C = 0`.

```text
raw_elapsed_lead = (actual_local - L0) - remote_elapsed
normalized_lead = raw_elapsed_lead - C

reference_offset = signed_mod31(L0 + C - R0)
```

All calculations use timestamp ticks, not T-clocks or milliseconds. `C` changes only on a successful reference acquisition. A positive normalized lead means the local emulator is ahead **relative to the established phase**. An absolute offset of seconds or minutes does not imply a problem.

A reference acquisition changes a host/link synchronization anchor, not either emulator's hardware clock. It does not reset DIV, reschedule a serial bit, shift PPU timing, or restart the host frame pacer's wall-clock target.

### 3.3 Maintain an independent continuous-clock watermark

Let `remote_elapsed` and `previous_remote` above describe the latest accepted timestamp of either timestamp-bearing command. Preserve that existing estimator for reference acquisition and serial-event progress. Maintain a second watermark, `clock_elapsed`, **updated only by SYNC3(0)** and expressed in the same unwrapped running epoch.

For each standalone timestamp, first apply the shared observation rule in §3.1, then map the received sample into that epoch:

```text
sample = remote_elapsed + signed_mod31(incoming - previous_remote)

if clock_seen && sample < clock_elapsed:
    ignore_for_clock_stream()  // older than the last standalone observation
else:
    observe_clock_stream(sample, host_now)  // see §7.1

raw_elapsed_lead = (actual_local - L0) - remote_elapsed
normalized_lead = raw_elapsed_lead - C
pacing_lead = (actual_local - L0) - clock_elapsed - C
            = normalized_lead + remote_elapsed - clock_elapsed
```

All values are in protocol timestamp ticks. A standalone timestamp can trail a newer serial-event timestamp while still being newer than the previous standalone timestamp. Rejecting that heartbeat merely because the shared watermark is ahead of it loses valid pacing evidence. Conversely, an advancing SYNC1 must not artificially move the continuous watermark or refresh its liveness. For example, with a shared watermark at 1,000 and previous heartbeat at 900, a heartbeat at 950 advances the continuous clock to 950 without moving the shared watermark backwards. The signed modular mapping handles the same case across rollover, subject to the half-range/epoch assumptions in §3.1.

Use the same reference correction `C` for both leads. Retain the combined `normalized_lead` for reference/event diagnostics; use `pacing_lead` for host lead limits *only while the stream and phase are confirmed*. Neither lead should be extrapolated from host time.

## 4. Timestamp publication: avoid frame bursts

### Observation

A frame-based emulator may execute 70,224 T-clocks in a few milliseconds, transmit roughly 17 advancing timestamps immediately, and then sleep. Correct guest-clock values can therefore be delivered at very irregular host intervals.

An earlier GoodBoy revision batched timestamps this way. In a diagnostic test with a 5,000 ms permissive stall limit (Test 4), GoodBoy ran at nominal speed while BGB's observed timestamp progression was often approximately 70–77% of nominal during idle periods. The relative lead accumulated to 4,676.849 ms by disconnect. Valid serial communication temporarily stabilized the raw offset, but idle drift resumed.

This suggests that BGB's progression can be sensitive to the delivery of synchronization packets. It does not establish a private BGB packet-rate algorithm or prove that packet cadence is the only factor.

### Tested delivery policy

GoodBoy's improved scheduler separates the actual guest clock from the last published clock:

- Nominal publish quantum: **2,048 timestamp ticks** (4,096 DMG T-clocks).
- Nominal wall-clock cadence: **976.5625 µs** (approximately 1,024 packets per second at full speed).
- Keep a wide, monotonic timestamp publication watermark, `published`, which is never greater than `actual_local`.
- At a due publication, advance the watermark towards actual guest time. Normally send the next quantum; the exact last partial quantum is permitted.
- During a late host wake or catch-up burst, use separately spaced sends, at least half the nominal interval apart. Keep the remaining publication lag to no more than one frame at a dispatch, rather than building an unlimited historical backlog.
- During host frame waits and discretionary peer-gate waits, if guest time is frozen, continue the same nominal cadence using truthful duplicate timestamps. Do not send future timestamps. Do not treat duplicates received from the peer as evidence of progress.
- Use the existing host sleeping intervals to service scheduled publication and incoming packets. A network hold need not be a hold on socket processing.

The core of this policy, abstracted from GoodBoy:

```text
on_due_publication(now):
    if transport_has_unsent_packets:
        return  // retain FIFO order; do not pile up heartbeat backlog

    available = actual_local - published
    advance = min(available, max(2048, available - 35112))
    published += advance
    send_SYNC3_timestamp(published & 0x7FFFFFFF)

    update_nominal_due_time()
    next_due = max(nominal_due, now + nominal_interval / 2)
```

Here `available - 35112` must be a signed or saturating subtraction. Even without guest progress this publishes a valid duplicate. Bound recovery of host scheduling lateness; do not replay all missed frozen slots in a single burst.

**Serial requests have priority over historical timestamp publication.** On SC assertion for an internal-clock byte, send SYNC1 with the exact current guest timestamp immediately (preserving TCP FIFO order). Set the publication watermark to that actual timestamp and schedule subsequent standalone timestamps after it. Never send an older historical heartbeat after advertising a newer SYNC1.

These are scheduler send deadlines, not guarantees of TCP arrival spacing on the remote host. The cadence, quantum and backlog bound are interoperability choices that worked in GoodBoy. The official wire specification does not mandate them. A different emulator scheduler may already provide well-distributed timestamps without a separate host publisher.

### 4.1 Keep the continuous publisher alive during mandatory serial-reply waits

A mandatory host wait at a serial edge is not a request to pause or disconnect the guest. The endpoint must wait for the byte data before advancing the required edge. That is necessary for hardware correctness, but it does not mean that standalone clock publication should stop.

The earlier GoodBoy sender called the paced publisher from guest execution and ordinary host pacing/gate service, but `service_reply()` only pumped the socket. The serial master could therefore leave an otherwise functioning TCP connection without SYNC3(0) for longer than the receiver's 50 ms stream freshness window. The failure sequence observed in the network tests was:

1. The master sends SYNC1 with its exact guest-clock timestamp and waits for the response. At the mandatory edge the guest clock is held.
2. Before the fix, TCP reads/writes were serviced, but no scheduled standalone timestamps were emitted from the reply wait.
3. The slave receives no further continuous evidence, its qualified clock stream expires, and its six-frame lead gate is withdrawn by design (§7.1). A SYNC1 event alone cannot retain that authority.
4. The slave can execute ahead under its own ordinary host frame pacer while the master spends wall time waiting for serial replies. The next reply/request cycle can repeat the gap. A still-open connection and correct serial byte counts during the impairment do not imply the two games remain synchronized.
5. When continuous publication resumes, the confirmed relative reference is still valid. Requalification exposes the accumulated lead; peer-gate waits, mismatched game readiness, inactive responses and long audio holds can follow, particularly when the delay is removed.

The receiver's distinction between silence and duplicate packets is correct and is **not** to be relaxed to hide this sender-side failure. The missing information is a truthful report of the current held clock, not a later guest time. Repeated SYNC3(0) values are useful even when they contain identical timestamp bits:

- They refresh the packet-liveness timer of an already qualified clock stream.
- They do not advance the receiver's clock watermark, earn additional recovery credit, create a serial reference, requalify a previously unqualified stream, or renew the genuine-progress watchdog.
- With a live stream and confirmed reference, the receiver can enforce its ordinary relative-lead gate against the last real guest time. There is no need to extrapolate elapsed host time into guest progression.
- SYNC2 remains the actual data reply; heartbeats must never complete, postpone or acknowledge the serial transaction.

**Implementation:** reuse the existing paced publisher in every mandatory reply-wait service iteration. Honour its original scheduling, watermark, wire-origin mapping, pending-send handling and pause/stop eligibility. In the GoodBoy implementation, `paced_timestamps()` requires host frame pacing, a running remote and no remote pause. Do not accumulate a backlog of overdue heartbeat packets behind a pending send.

The essential addition to `service_reply()` (both the instruction-boundary service and exact-edge fallback use this function) is:

```cpp
const auto service_now = clock_type::now();
if (service_now >= master_deadline) break;

const bool paced = paced_timestamps();
if (paced && !publish_due_timestamp(service_now)) return false;

auto read_until = i == 0 ? slice : service_now;
if (paced && !stream.tx_count)
    read_until = (std::min)(read_until, delivery.next_due);
if (!pump(read_until)) break;
```

Here the existing `slice` is already bounded by the absolute reply deadline. The first read may block until the earlier of that slice and the next scheduled publish time; later reads in the bounded poll loop are nonblocking. If the transmit queue is occupied, do not spin waiting on an overdue publisher deadline; service that queue normally. On each due publication the existing publisher may catch up to **already executed** guest time, but once its watermark reaches that time the packets are duplicates. In particular, never infer a newer timestamp from the duration of a blocked socket read.

The original 250 ms absolute reply deadline is shared by the instruction-boundary and exact-edge paths. Publishing or receiving a heartbeat never extends it. No hardware clock, serial edge, interrupt, frame target, reference acquisition, wire epoch, two/six-frame policy, bounded turnaround or host audio algorithm changes. No separate publisher thread is required. The source change is confined to `src/link_bgb.cpp`; the other 44 files in the tested source tree are byte-for-byte identical.

An established stream can still expire if actual transport or host scheduling silence exceeds its freshness window (or if the stream never qualifies in the first place). The six-frame threshold is still a frame-boundary policy with the existing watchdog/turnaround exceptions, not an unconditional per-clock bound. This change addresses avoidable sender silence, not all forms of missing packets. Section 9.8 quantifies the effect using GoodBoy on both ends; a corresponding improvement in native BGB sessions remains to be tested.

## 5. Acquire a running-clock reference

A single initial packet might arrive during debugger resume, initial catch-up, a fast execution burst or a host sleep. It need not describe the phase at which both emulators subsequently run.

GoodBoy uses a bounded startup calibration:

1. On a new active STATUS epoch, record the first genuine timestamp as a provisional origin.
2. Collect samples of `raw_elapsed_lead` at frame service boundaries (after normal host time has been serviced), not repeatedly at the same guest clock.
3. Require eight samples. Consecutive accepted local samples are at least half a frame apart; both clocks must advance at least four frames across the sample window, and the maximum offset spread must be no more than half a frame.
4. Lock the median offset sample as `C`.
5. If the samples do not settle within one host second, or the provisional lead reaches the six-frame stall boundary first, fall back to the current provisional offset **only if continuing timestamp progress has been observed** (two forward observations after the anchor without a 50 ms quiet gap).
6. If evidence is isolated or absent, retain an unconfirmed/provisional phase rather than enforcing an obsolete startup anchor. When a new advancing observation follows a quiet gap of at least 50 ms while the phase is still tentative, renew the provisional candidate using its actual raw lead and start the bounded estimator again. Do not reset the shared unwrapped epoch. Once the phase is confirmed, mere drift or a quiet gap must not renew it; only the bounded serial acquisition or a new running epoch can establish a different reference.

Do not give additional host catch-up credit during acquisition or while the phase remains unconfirmed. This optional startup estimator improves initial alignment, but **startup calibration alone did not solve BGB's serial slowdown**. The serial epoch described below is the important extra step.

Phase confirmation and continuous-stream qualification are independent. The existing startup estimator can confirm a reference on SYNC1 progress, and a real serial exchange can lock a reference. Neither proves that standalone SYNC3(0) messages are currently arriving. Even a confirmed or fallback phase needs a live continuous stream before it can authorize host pacing adjustments (§7.1).

## 6. Serial-synchronized reference acquisition

### 6.1 What the tests revealed

Even with smoother timestamp delivery and a calibrated startup reference, BGB and GoodBoy slowed down together once actual serial exchanges began. The peer continued sending timestamps and returning serial bytes; the problem was not unanswered TCP packets. The normalized lead became pinned immediately below GoodBoy's six-frame stall boundary.

For example, Test 5 reports a lead of 210,656 ticks (100.448608 ms), just 16 ticks below the configured 210,672-tick boundary (100.456238 ms). During some sustained byte traffic both emulators progressed at only 13–20% speed.

The working hypothesis is that BGB's effective clock relationship around real serial activity need not equal the offset at connection time or during idle. If GoodBoy holds the guest at the boundary of an obsolete reference and the peer in turn requires local clock progress, the two endpoints can sustain a mutual wait. This is consistent with the data, but BGB's actual private synchronization logic is unknown.

### 6.2 Qualify genuine serial exchanges

Establish a serial epoch on a valid accepted exchange, not merely on any packet:

- **Local master:** an outstanding SYNC1 is answered by a valid SYNC2 (control `80`). An unsolicited SYNC2 is ignored for acquisition. SYNC2 has no usable timestamp; capture subsequent advancing standalone timestamps.
- **Local slave:** accept a supported SYNC1 only when the guest has really armed an external-clock transfer and can accept the byte. Send the actual outgoing byte in SYNC2. A fresh SYNC1 timestamp may be the first reference sample. If a previous local slave byte is still shifting, defer a single request instead of prematurely accepting or rejecting it (§6.5); at delayed acceptance the historical request timestamp is not a fresh reference sample.
- A declined request, inactive SYNC3 response, mandatory reply timeout or status packet does not establish a serial epoch. Continue processing correctly framed timestamps on other timestamp-bearing commands as usual.

### 6.3 When to permit a new acquisition

Track the actual local timestamp and the unwrapped peer time of the **most recent accepted exchange**. In the tested implementation, a new acquisition is permitted on the first accepted exchange of a running epoch or when both clocks have advanced by at least 60 frames (1.004562 guest seconds) since the last accepted exchange.

```text
new_epoch = !have_previous_exchange ||
    (actual_local - previous_exchange_local >= 60 * 35112 &&
     remote_elapsed - previous_exchange_remote >= 60 * 35112)

previous_exchange_local = actual_local
previous_exchange_remote = remote_elapsed
have_previous_exchange = true

if new_epoch:
    begin_bounded_serial_acquisition()
```

Update the last-exchange markers for every successful exchange, even when acquisition is not allowed. Do not use wall-clock idle time: a long host stall or a genuinely slow peer is not evidence that both guests passed through an idle epoch.

The 60-frame rule was selected to distinguish observed active-traffic gaps (up to about 29 frames in early sessions) from a new session. It is not a documented BGB timeout.

### 6.4 Measure, confirm and lock

Use the following bounded state machine:

```text
on_begin_serial_acquisition:
    keep_previous_reference()
    start_local = actual_local
    deadline = host_now + 50 ms
    sample_remote = remote_elapsed
    first_sample = none

    if accepted_passive_SYNC1_carried_fresh_timestamp:
        first_sample = raw_elapsed_lead

on_new_advancing_SYNC3_timestamp:
    if not acquiring:
        return

    if host_now >= deadline ||
       actual_local - start_local > 2 * 35112:
        fallback_to_previous_reference()
        return

    if remote_elapsed <= sample_remote:
        return                    // duplicate/stale, not new evidence

    candidate = raw_elapsed_lead
    stable = first_sample exists &&
             abs(candidate - first_sample) <= 35112 / 2

    first_sample = candidate
    sample_remote = remote_elapsed

    if not stable:
        return                    // seek a pair inside the same window

    if abs(candidate - C) > (stall_limit + 35112):
        fallback_to_previous_reference()
        return

    C = candidate
    lock_reference()
```

This uses two advancing SYNC3 timestamps **after** an accepted master reply; on the passive side a fresh, accepted SYNC1 can provide the first sample, followed by advancing SYNC3. Expire the pending state during frame/gate service even if no valid new timestamp arrives. A later successful byte in the same epoch does not slide the deadline forward or start another acquisition.

During acquisition, retain the old reference; temporarily withhold accelerated recovery credit. If that reference is confirmed **and** the continuous clock stream is live, retain the old six-frame gate (including the finite startup fallback). Sending and receiving timestamps while held allows the new reference to be confirmed without advancing a guest clock. If the stream is absent or unqualified, the old event lead alone must not hold ordinary execution; a serial acquisition may then time out and retain its previous reference without stalling the guest.

The maximum permitted change is the configured stall limit plus one frame (117.198944 ms with the defaults). This is a **bound on reference changes**, not an extension of the hard stall limit. It accommodates a frame-boundary overshoot or sampling latency without treating an arbitrarily far-behind peer as synchronized. On timeout, unstable samples or an excessive candidate shift, keep the previous reference. No per-byte recalibration.

The committed reference uses the latest of two sufficiently close genuine clock samples, not a predicted peer clock or the meaningless timestamp field in SYNC2. It sets normalized lead to zero at the instant of acquisition. It can later be positive or negative as the clocks progress. This is normal.

### 6.5 Passive transfers: defer an early next request

The wire reply and the local guest's completion of its eight serial bits are distinct events. If BGB is the serial master, it may receive the SYNC2 reply, finish that byte on its own guest, and initiate the next SYNC1 while GoodBoy's external-clock byte is still shifting. This is especially likely if GoodBoy is held at a host boundary. An immediate inactive response to every such overlap is incorrect as a general interoperability strategy; immediately completing the previous byte to accept the next one would instead violate guest timing.

GoodBoy's deferred passive policy is deliberately narrow:

- Observe the incoming SYNC1 timestamp immediately, including when a byte is deferred or rejected. Validate normal-speed control and local role as usual.
- If the previous accepted local slave byte still has edges remaining, retain one unresolved SYNC1. Do not yet send SYNC2 or advance the guest.
- Wait for the old byte's real remaining edges, its IRQ, and the guest CPU to re-arm external SC. Bound the opportunity by the last scheduled edge of that byte plus 4,096 T-clocks of guest rearm time, and an independent 50 ms host deadline from request arrival.
- As soon as the old byte has completed and the local guest has actually armed the external port, send the real outgoing byte in SYNC2 and schedule the new eight 512-T-clock pulses beginning at acceptance. Do not reuse the historical incoming timestamp as a fresh serial-reference sample; use later advancing SYNC3(0) observations if acquisition is needed.
- If a supported SYNC1 arrives when there is no in-flight slave byte and the external port is unarmed, respond inactive immediately. If a deferred request expires, the guest changes to master, or a peer STATUS transition invalidates its epoch, decline it. Do not invent a reply byte or complete an IRQ early.
- Do not overwrite a pending request with a pipelined one. The wire has no request ID; resolve/decline in FIFO order. Continue pumping the transport during guest holds.

These bounds are GoodBoy choices, not a BGB guarantee regarding overlap or rearm latency. They protect the mandatory request/reply path rather than changing the physical serial clock.

### 6.6 Bounded turnaround while the six-frame gate holds

Deferral alone can introduce a circular wait: with an authoritative continuous stream and excessive local lead, GoodBoy is held at its frame gate; BGB waits for the unresolved passive reply; GoodBoy cannot finish the previous byte or re-arm SC without running its guest. Waiting for the 50 ms deferral deadline merely converts the circular wait into inactive replies.

Allow a *bounded serial turnaround* only for an unresolved deferred request while the enforced host frame gate is holding. Yield to the existing CPU/scheduler loop to execute real guest clocks, with the original hardware observation boundaries, rather than recursing into guest execution from the frame callback.

Anchor a turnaround episode to the actual local T-clock `G0` and shared unwrapped remote timestamp `R0_turn` at its first grant. The maximum net guest-only allowance is 8,192 T-clocks (one 4,096-T-clock serial byte plus 4,096 T-clocks for guest rearm, about 1.953 ms of DMG time).

```text
borrowed_T = (actual_local_T - G0) - 2 * (remote_elapsed - R0_turn)
room_T = min(8192, 8192 - borrowed_T)

if room_T <= 0 or (not first_grant and remote_elapsed <= last_grant_remote):
    decline_deferred_request()
else:
    grant_end_T = min(actual_local_T + room_T, deferred_guest_deadline)
    last_grant_remote = remote_elapsed
    run_existing_scheduler_until_request_resolves_or_grant_ends()
    recheck_same_peer_gate()
```

The first grant has the full allowance; subsequent grants within the same hold require genuine observed peer advancement and available net credit. Duplicate timestamps cannot replenish it. Serial-event advancement can replenish this **serial-specific** allowance, since it is real event progress; it cannot grant general catch-up credit, move the continuous-clock watermark or renew the continuous no-progress watchdog. The allowance is not a general increase of the six-frame limit.

Expire the pending request at its exact guest/host/credit boundary; on returning to the frame gate, preserve the original no-progress watchdog. An already executing CPU instruction may complete after the exact grant boundary before the scheduler returns to the host gate, so distinguish the granted limit from end-of-instruction accounting. The episode ends when the gate is no longer required, when the request is resolved and gating has been serviced, or on epoch invalidation. Do not modify the frame pacer's wall-clock target, clear its debt, send artificial timestamps, or stretch hardware clocks.

## 7. Host pacing and hardware serial timing

Peer headroom must not become an alternative emulation clock.

### 7.1 Qualify pacing authority independently from the reference

The reference describes **which relative clock phase to preserve**. A live continuous stream determines **whether we have current evidence with which to enforce that phase**. An accepted or even calibrated serial reference is not sufficient on its own.

In the latest GoodBoy implementation, begin with no continuous stream. For standalone SYNC3(0) samples mapped as in §3.3:

```text
if clock_seen and sample < clock_elapsed:
    return                         // stale relative to standalone history

if not clock_seen or now - last_packet >= 50 ms or
   (not qualified and now - last_forward >= 50 ms):
    clock_seen = true
    advances = 0
    clock_elapsed = sample
    last_packet = last_forward = now
    return                         // anchor; no authority yet

last_packet = now
if sample > clock_elapsed:
    clock_elapsed = sample
    last_forward = now
    advances = min(advances + 1, 2)

qualified = advances >= 2
live = clock_seen and qualified and now - last_packet < 50 ms
```

Here `qualified` is derived from the current advance count, including after resetting the anchor. Two genuine advancing standalone observations after the initial anchor are required, with no silent gap or unqualified forward-progress gap of 50 ms or more. Duplicates before qualification cannot create authority. After qualification, duplicates maintain liveness but not progress. SYNC1 observations never execute this state machine. A stale standalone observation does not refresh its timers.

| Stream state | Pacing consequence (active linked peer) |
|---|---|
| None / acquiring | Ordinary frame pacing; no extra catch-up credit and no peer-lead hold |
| Live, confirmed reference | Two-frame catch-up limit and six-frame stall threshold apply to `pacing_lead` |
| Live, unconfirmed reference | Ordinary frame pacing; no catch-up credit or peer hold until phase confirmed |
| Live, repeated identical timestamps | A known non-advancing clock; keep the gate when needed, do not renew the progress watchdog |
| Silent for at least 50 ms | Withdraw pacing authority; normal speed, no extra catch-up credit; require qualification on resumed stream |

On loss or requalification of the stream, **do not** invalidate/rebase a confirmed reference, reset the host frame target, reset the shared timestamp epoch, synthesize peer clocks, or change serial state. It is the evidence for enforcing the reference that has changed. A STATUS epoch transition or disconnect still invalidates both kinds of state (§8).

The 50 ms freshness window (roughly three nominal DMG frames or 51 nominal publication slots) and two-advance qualification are implementation parameters. They are not documented BGB timeouts. This policy deliberately lets an otherwise active silent/serial-only peer run at normal host speed without a hard lead guarantee: without current peer clocks, that guarantee cannot safely be enforced by this estimator. Do not replace missing evidence with an extrapolated peer clock. Serial request/reply deadlines and hardware timing remain enforced even when clock-stream authority has been withdrawn.

### 7.2 Enforce two distinct limits

GoodBoy uses separate policies (not protocol constants):

| Policy | Stamp ticks | Equivalent time |
|---|---:|---:|
| Recovery/catch-up lead allowance | 70,224 (2 frames) | 33.485413 ms |
| Ordinary-speed stall threshold | 210,672 (6 frames) | 100.456238 ms |
| Reserved ordinary next frame | 35,112 | 16.742706 ms |
| No-progress watchdog | — | 250 ms host time |

When the host frame pacer has genuine outstanding wall-clock debt, limit the additional recovery budget to the available peer credit:

```text
spare_ticks = catchup_limit - pacing_lead - one_frame_ticks
peer_recovery_budget_ms = floor(max(0, spare_ticks) * 1000 / 2097152)
actual_recovery_budget = min(host_audio_recovery_budget,
                             peer_recovery_budget_ms)
```

Use observed peer time only, never extrapolate from wall time. While a linked peer has no usable reference, a pending serial acquisition, or no live continuous stream, do not grant accelerated recovery. An unlinked emulator follows its normal host budget. A connected paused/stopped peer need not throttle ordinary speed; GoodBoy conservatively withholds linked catch-up credit in that state.

No extra delivery floor or sleep is imposed on ordinary-speed execution just because the two-frame catch-up threshold is reached. Only the six-frame lead gate holds ordinary emulation. This distinction matters: an observed steady lead of 38 ms is above the two-frame threshold but below the hard gate, and normal speed remains correct.

At a host frame service boundary:

1. Run the usual frame-pacer timing and service link traffic during the wait.
2. Reevaluate the peer lead using the latest actual clocks.
3. If an active peer has a confirmed phase, a live continuous stream, and `pacing_lead` at/above the hard threshold, hold guest time and continue receiving and publishing timestamps in short host-service slices. The bounded serial turnaround in §6.6 is an explicit exception for a deferred active byte request.
4. Release when the pacing lead falls below the threshold, the stream expires, or on pause, disconnect or host shutdown. Bound host service waits by the stream freshness deadline. For a still-live stream that explicitly reports no progress, the GoodBoy watchdog also permits **one** frame after 250 ms without genuine periodic clock advancement, then rechecks at the next frame. Only advancing SYNC3(0) renews this watchdog, not SYNC1 or duplicate heartbeat chatter.

This is a frame-boundary gate, not a strict per-T-clock distance cap. The watchdog escape is an explicit liveness exception, not unlimited permission to ignore the peer. Neither the gate nor a serial reference commit shifts the host wall-clock frame target. Connection/disconnection may establish a fresh host pacing epoch as a separate policy so that host debt from a previous mode does not spill into the new one.

### 7.3 Hardware serial and host audio remain separate

A normal-speed DMG internal-clock byte has eight bits at a nominal bit period of 512 T-clocks; preserve the guest’s actual serial edge phase and interrupt timing. Send the request on the actual SC start and wait for the byte reply before the first necessary bit edge. It is possible for a single CPU instruction to cross that edge: provide an exact-edge fallback that waits on the host without consuming guest clocks. A passive accepted request schedules eight external-clock pulses rather than completing the hardware byte and IRQ immediately on TCP receipt. A reply is required for byte data; timestamp publication is not a substitute for a reply. Continue the existing paced continuous-clock publisher even at the exact-edge host wait (§4.1). Use one bounded absolute host reply deadline (GoodBoy: 250 ms from the first mandatory reply wait), not a newly extended timeout on every packet.

If audio output must remain continuous during real host stalls or low host frame rates, handle it through an independent host audio buffering/time-stretch policy. Do not scale hardware APU, CPU, timer or PPU clocks to compensate for network waits. The final clock-stream authority patch changes only `src/link_bgb.cpp`: it preserves the reference/reacquisition estimator, timestamp publisher, deferred and turnaround logic, hardware serial, frame pacer and pitch-preserving audio implementation. The user-facing core, APU and other hardware source files are byte-for-byte unchanged.

## 8. Pause, reset, and disconnect

A STATUS transition between active and non-active states defines a new running-clock epoch for GoodBoy. Active means running and not paused.

- When becoming inactive, discard the remote origin, accumulated remote elapsed count, reference correction, serial idle/acquisition state, continuous-clock watermark and qualification, and turnaround state. Resolve a pending deferred request with an inactive response before invalidating the epoch. The peer gate should no longer hold ordinary emulation.
- Ignore received timestamps as running-clock evidence while the peer is stopped or paused.
- When becoming active again, establish a fresh origin from the first valid timestamp and perform bounded startup acquisition. The new peer count may be much smaller after a reset.
- Repeated identical active STATUS packets are not new epochs. Preserve existing reference and serial state.
- Disconnect invalidates everything associated with that connection, including partial transport packets. Negotiate anew when reconnecting.

An arbitrary backwards timestamp *without* a corresponding STATUS or connection epoch is ambiguous with an old or reordered packet. Do not assume it means reset, or grant a huge clock correction based on it. Silent peer clock resets with no status transition were not tested.

## 9. Experimental results

**Test numbering.** Tests 1–20 are the chronological real-BGB field
sessions. Their numbers identify the same experiments throughout this
document, not filenames or downloadable test inputs. The first twelve
sessions are summarized in §9.6.1; the later clock-range experiments are
described in §9.6.2, including the reset observation (Test 15).
Tests 18–20 investigate reconnect capability and intentional disconnect
on Windows (§9.9). Controlled replays, socket checks and GoodBoy-to-GoodBoy
stress trials are described separately in §9.7–9.9.

### 9.1 Isolating the decisive change

Tests 5 and 6 used the same six-frame stall limit, two-frame catch-up allowance, paced timestamp publisher and host/audio systems. The difference is serial reference acquisition.

| Metric, during serial communication | Before: Test 5 | After: Test 6 |
|---|---:|---:|
| GoodBoy nominal clock speed | 20.52% | 98.19% |
| BGB observed timestamp speed | 20.51% | 98.10% |
| Measurement interval (host seconds) | 19.279–50.287 | 11.100–50.455 |
| Additional peer-gate waits inside interval | 338 | 0 |
| Additional cumulative gate-hold time | 27,956.923 ms | 0 ms |
| Successful replies / requested bytes (whole session) | 550/551 | 1,597/1,597 |

These speed figures are elapsed-clock rates across the first and last complete periodic diagnostic samples inside serial activity, not an average of rounded instantaneous rate percentages. Peer rates are inferred from received timestamps, not BGB's internal profiler. Test 5 eventually timed out during a peer pause; Test 6 closed after the peer reported stopped.

The decisive new event at the first successful exchange, host time 10.873969 s, was:

```text
serial reference acquiring role=master offset=-30559732 lead=215796
serial reference calibrated offset=-30336192 correction=244240 shift=223540 lead=0
```

The measured change was 223,540 timestamp ticks, or **106.592178 ms**. There was no further reference acquisition throughout the entire 1,597-byte serial session. Between 25.224 and 32.271 seconds the sampled normalized lead varied by just 48 ticks (22.888 µs); it settled near 38.26 ms, safely below the unchanged hard gate. Both clocks progressed at close to nominal speed. After serial activity stopped, idle lead again increased and the original six-frame gate resumed operation.

### 9.2 Repeated sessions and reacquisition

Test 7 (239.698 seconds) exercised long inactivity, a prolonged game session, smaller bursts, and reset/pause transitions on BGB.

| Acquisition, host time | Reference shift (ticks) | Shift (ms) | Idle since previous successful exchange | Successful replies in epoch |
|---:|---:|---:|---:|---:|
| 78.503 s | 219,428 | 104.631 | First accepted exchange in this running epoch | 3,183 |
| 152.029 s | 215,040 | 102.539 | 2.332 s | 4 |
| 173.263 s | 234,304 | 111.725 | 21.157 s | 598 |
| 185.472 s | 209,984 | 100.128 | 2.324 s | 4 |

Each acquisition locked with zero normalized lead. All three reacquisitions occurred after both guest counters had advanced beyond the 60-frame inactivity threshold. The two short idle gaps represented roughly 134 GoodBoy frames; conservative reconstructed lower bounds on BGB progress were 97.9 and 109.5 frames respectively. For the long gap they were 1,177.8 and 1,159.7 frames.

The first sustained epoch achieved 98.49% and 98.42% nominal clock progression, respectively, across host time 78.675–149.289 s, with no additional peer-gate holds between those samples. The third sustained epoch achieved 98.42%/97.76% across 173.463–182.530 s, again with no additional holds. The four-byte bursts are too short for a meaningful sustained-speed measurement.

Across the whole session: **3,789 successful replies, one legitimate inactive reply, zero unanswered requests, zero reported stale timestamps, and four successful serial acquisitions**. A legitimate inactive response at 71.095 s did not initiate acquisition. The first accepted exchange at 78.503 s did.

### 9.3 Reset evidence (Test 7)

At host time 65.070 s BGB reported paused; on resuming at 68.063 s its timestamp had returned to an early value (`0x00B35600`). GoodBoy invalidated the old reference and acquired an entirely new one. The prolonged serial session subsequently worked.

After the serial sessions, BGB reported paused at 211.585 s and resumed at 213.725 s with another early timestamp (`0x00B35E00`). The newly calibrated signed reference offset was 420,264,372 ticks — about **200.398 seconds** of relative clock offset — but the normalized lead was just −1,012 ticks (−0.483 ms). This is precisely why synchronizing absolute clock values is inappropriate.

BGB paused again at 214.461 s, with no further serial activity; GoodBoy kept running at approximately 99.3% nominal speed over the final paused periodic-sample interval, with no new peer-gate waits. TCP ended cleanly on peer closure. No full serial session was attempted after the final reset.

### 9.4 Other validation

The tested implementation was additionally subjected to 273,440 quiet-clock boundary checks, 20,000 advancing timestamp checks across eight remote rollovers, 10,055 catch-up boundary checks, and 200,000 modern host-pacer target checks. Six real local TCP sessions between old/new GoodBoy link implementations passed 768/768 bidirectional byte-and-interrupt checks, including a 50 ms delayed responder.

A constructed socketpair model (not BGB) showed peer-gate wait falling from 69.720 ms to 2.840 ms after a successful serial reference lock with actual guest clocks held in both cases. This demonstrates the proposed mechanism in a controllable test; the real BGB results above are the stronger interoperability evidence.

The independent slow-peer audio test also retained stable pitch (~439.83–439.85 Hz at nominal and half host speed respectively) and reported zero missing PCM frames. Packet timing measurements alone cannot establish subjective audio quality.

### 9.5 BGB as serial master: passive overlap and turnaround

The direction reversal exposed the transport-reply versus guest-byte-completion distinction in §6.5. The following counts are from the final cumulative reports, not duplicate packet-history dumps. These were successive experimental revisions, not controlled runs of the same game state or host workload.

| Field test | Passive requests | Declined | Deferred accepted / queued | Local sampled speed range |
|---|---:|---:|---:|---:|
| Test 8, early passive implementation | 2,614 | 774 | — | 86.9–101.4% |
| Test 9, deferred passive | 902 | 313 | 56/367 | 5.7–100.0% |
| Test 10, bounded turnaround | 1,113 | 3 | 300/301 | 6.6–650.3% |
| Test 11, provisional reference | 887 | 40 | 153/153 | 6.6–135.4% |
| Test 12, sustained BGB master session | 4,811 | 17 | 481/484 | 86.6–100.8% |

Turnaround resolved most deferred-response failures in Test 10, but the transient host slowdown and large recovery burst were still unacceptable. The important observation in Test 11 was that all 153 deferred transfers succeeded, yet prolonged peer-gate stalls remained. This isolated a new host-pacing/evidence problem, rather than a failure to shift the deferred byte or to return serial data in time.

### 9.6 Two distinct observed BGB clock-reporting behaviours

The diagnostic logging level matters: GoodBoy's `-bgb-trace 2` prints serial/control events but deliberately suppresses ordinary standalone SYNC3(0) lines, even though its cumulative RX/TX counters include every complete packet. A teardown history dump can also repeat the last events and include timestamps omitted in the live log. Thus **zero printed RX TIMESTAMP lines alone does not prove that BGB sent none**.

Use unique packet events (direction, wall time, guest clock and bytes), aligned to the same cumulative counter boundary. Level 3 prints all routine clock packets at the cost of more host logging overhead. In Tests 11 and 12 below, the level-2 accounting is sufficient to distinguish the traffic patterns.

**Event-only session — Test 11.** The final RX count is 892, exactly accounted for by 887 unique SYNC1 requests, one SYNC2, three STATUS and one VERSION; there is no room for any standalone SYNC3(0). Its last SYNC1 arrived at 23.352822 s; no packet arrived before STATUS at 39.505834 s, a 16.153012 s gap. The startup reference had become calibrated despite the absence of standalone clock packets. Using the last serial timestamp to hold ordinary emulation therefore produced a false continuous-clock gate: 72 reported 250 ms no-progress escapes, 18.533 s cumulative peer-gate wait across the whole session. The 40 declines were ordinary external-port-unarmed replies; none were deferred timeouts. This demonstrates that a provisional-reference state alone is insufficient even when it correctly distinguishes tentative and established phases.

**Continuous-stream session — Test 12.** By the last complete periodic report at 165.505210 s, cumulative RX = 168,552. Of these, 4,815 distinct explicitly logged incoming packets precede that boundary (4,811 SYNC1, two STATUS, one VERSION, one SYNC2). With the logging-filter semantics above, the remaining 163,737 packets are routine standalone timestamps: approximately 989/s across the interval, close to the expected full-speed cadence. The final stopped STATUS after this reporting boundary is excluded. Both tests have BGB as serial master; the difference is not merely master versus slave. A clock-range correlation and a within-session transition provide a stronger hypothesis for the differing reporting behaviour (§9.6.1), but its cause is not yet demonstrated.

| Metric, pre-offset real BGB master session (Test 12) | Value |
|---|---:|
| Interval from connection epoch to last complete sample | 165.505 s |
| Actual GoodBoy T-clocks elapsed | 676,186,896 |
| Nominal local clock rate (elapsed clocks / host time) | 97.408% |
| Sampled local rate min/max | 86.6% / 100.8% |
| Successful replies / unique requests | 4,794 / 4,811 (99.647%) |
| Deferred accepted / queued | 481 / 484 |
| Deferred declines | 3 (guest external port did not re-arm before guest deadline) |
| Ordinary inactive replies | 14 (external port not armed) |
| Successful slave-role serial reference acquisitions | 5 |
| Reported stale stamps / TCP write congestion | 0 / 0 |
| Watchdog escapes | 0 |
| Cumulative peer-gate waits / time | 8,677 / 87,524.431 ms |

There is one repeated request and response in the teardown history; counting printed lines instead of unique packets incorrectly reports 4,795/4,812. The gate time above is a cumulative diagnostic, not equivalent to lost nominal emulation time: a fast guest can execute frames in less than real time and still spend substantial host time servicing a gate. Test 12 shows residual gating but no extreme host-speed oscillation. The turnaround log recorded 393 grants, 0 denied, and a maximum end-of-instruction accounting value of 8,196 T-clocks; the intended net grant cap remains 8,192 T-clocks (see §6.6 regarding finishing the current instruction). This is not a claim of zero declined transfers or zero pacing overhead.

Test 12 did **not** record the `clock_stream` diagnostics added by the separate clock-watermark patch, so it is evidence of BGB's continuous traffic and improved reverse-role interoperability, rather than confirmed execution of that patch. For later direct field evidence with the stream diagnostics present, see §9.6.2.

#### 9.6.1 Suspected BGB clock-wrap/publication defect: Test 10

**Status: strong black-box evidence of a clock-position-dependent publication failure, not identification of the internal BGB bug.** The protocol specifies modular timestamps but does not specify a switch between event-only and continuous synchronization, a particular periodic publication deadline, or a dependence on absolute timestamp position. We do not have BGB's source code or a finely bracketed connection-boundary experiment. The historical correlation below motivated the subsequent four-configuration test (§9.6.2).

**Clock-range correlation.** At the protocol frequency of 2,097,152 ticks/s, the 31-bit wire clock rolls over every 1,024 guest seconds (17 min 4 s). Bit 30 divides this range at `0x40000000`, corresponding to 512 guest seconds (8 min 32 s). The table records the first observed valid BGB timestamp in the first running epoch of each of the first twelve field tests, not necessarily the exact time at TCP connection (notably Tests 10 and 11 only received their first timestamps on later serial events). Values show the clock's position modulo 1,024 seconds, not BGB's total process uptime.

| Field test | First BGB timestamp | Clock position (guest s) | Initial running-epoch standalone stream |
|---|---:|---:|---|
| Test 1 | `0x080E2760` | 64.442 | Present |
| Test 2 | `0x00B2D600` | 5.589 | Present |
| Test 3 | `0x01CBA7C0` | 14.364 | Present |
| Test 4 | `0x026CE500` | 19.403 | Present |
| Test 5 | `0x020C74E0` | 16.389 | Present |
| Test 6 | `0x01D3B120` | 14.615 | Present |
| Test 7 | `0x00B2D600` | 5.589 | Present |
| Test 8 | `0x04547120` | 34.639 | Present |
| Test 9 | `0x01872A20` | 12.224 | Present |
| Test 10 | `0x7F047F0A` | **1,016.141** | **Absent initially; resumes after rollover** |
| Test 11 | `0x740BFD00` | **928.375** | **Absent throughout** |
| Test 12 | `0x0F343C00` | 121.632 | Present |

In this original set, the only two sampled first running epochs lacking ongoing standalone clock packets began with bit 30 set; the other ten began with bit 30 clear. Tests 8–12 all had BGB acting as serial master, so serial role alone cannot explain this pattern. The sample set is small and drawn from successive experimental revisions, not a controlled experiment. The largest initial observed timestamp with a stream in this original set was 121.632 s, and the smallest first timestamp without one was 928.375 s. The later level-3 reconnect lowered the latter observed value to 697.374 s (§9.6.2); neither result locates the precise threshold near 512 s.

**Within-session evidence — Test 10.** This test is particularly useful because the transport connection, protocol version, GoodBoy revision and observed serial role remain the same when the continuous stream appears. Apart from three initial incoming control packets (VERSION, running STATUS and unsolicited SYNC2), all early incoming packets are serial requests. The following checkpoints are taken directly from the logged counters. Before the later pause/status transition, cumulative standalone timestamps = cumulative RX minus cumulative passive requests minus those three control packets.

| Host time (s) | Most recent BGB timestamp | RX total | SYNC1 total | Inferred SYNC3(0) total | Observation |
|---:|---|---:|---:|---:|---|
| 1.004775 | Unknown | 3 | 0 | 0 | Running peer; GoodBoy transmitting its own clock stream |
| 13.239172 | `0x7F047F0A` | 4 | 1 | 0 | First received SYNC1 was at 3.810975 s, clock 1,016.141 s |
| 14.240392 | `0x004BD116` | 5 | 2 | 0 | First post-wrap SYNC1 arrived at 14.035588 s, clock 2.369 s; wrap counter = 1 |
| 19.455237 | `0x00F8D7A4` | 38 | 35 | 0 | Serial traffic has resumed, still no standalone clock stream |
| 20.459800 | `0x01195E00` | 108 | 95 | **10** | First report with standalone clock packets |
| 21.464372 | `0x01390920` | 1,172 | 154 | **1,015** | 1,005 new standalone observations in 1.004572 s (~1,000/s) |
| 41.563782 | `0x03B29900` | 22,156 | 1,113 | 21,040 | Serial activity ending; standalone stream still present |
| 45.582031 | `0x04323100` | 26,239 | 1,113 | 25,123 | Continuous clock traffic continues through idle |

This places the onset of the stream within host time 19.455237–20.459800 s, corresponding to observed BGB clock positions approximately 7.776–8.793 s after rollover. The exact first standalone packet was suppressed by trace level 2. The actual rollover occurred between the two received SYNC1 samples at 3.810975 and 14.035588 s; 14.035588 s is **the first observed post-wrap timestamp**, not the precisely measured time of wrap.

There was **no TCP reconnection, new VERSION negotiation or STATUS transition** at the stream onset. BGB continued sending repeated `0x1C` serial requests across the change. The GoodBoy reference was still in its fallback state at the 20.459800 s report, and peer-gate waits had already stopped increasing after 19.455237 s. Thus neither a new successful serial-phase lock nor a GoodBoy parser replacement explains the appearance of the standalone packets. The actual next pause STATUS occurs much later, at 45.911 s; after a reset/resume at 51.720 s the BGB clock is low again and standalone traffic resumes.

Test 11 instead remains within the upper range: its first SYNC1 reports 928.375 s and its final SYNC1 reports 945.921 s; no wrap is observed. Across the complete test there are exactly 892 incoming complete packets and no standalone clock packet, even following a brief pause/resume at 39.506–39.521 s. A pause/resume without a demonstrated clock reset or rollover is therefore not sufficient, in this case, to restore publication. Test 9 also began with an already-running STATUS (`0x05`) but did supply standalone timestamps immediately, so that handshake state alone is not sufficient to explain the absence.

**Could GoodBoy have failed to recognize the continuous timestamps?** Comparison of `tcp_stream::try_receive()` and `record_packet()` in the bounded-turnaround, provisional-reference and separate-clock-stream revisions shows those functions are identical. Complete eight-byte commands are recorded before dispatch, phase estimation, stale-timestamp rejection or clock-stream qualification:

```cpp
// From try_receive(), once a whole eight-byte command has arrived:
p = rx;
used = 0;
record_packet(false, p);
return 1;
```

The receive diagnostic increments for every completed packet, including ordinary standalone timestamps omitted from live trace-level-2 logging. In Test 11, 887 SYNC1 + 1 SYNC2 + 3 STATUS + 1 VERSION exactly exhaust the RX count of 892. No unrecognized or stale timestamp can be hidden from that count by later command handling. In Test 10, the same receiver parses tens of thousands of standalone packets once they begin arriving; the reported stale counter stays zero and the wrap counter increments correctly. Buffered partial commands cannot account for seconds of missing complete packets. These observations make a GoodBoy classification or timestamp-validation regression highly unlikely. They establish absence at its complete-packet receive boundary, not a capture of the sender's network interface: a reassembled TCP capture would independently verify whether the packets were transmitted.

**Leading hypothesis.** BGB may have an error in the state or arithmetic of its periodic timestamp publisher when establishing a connection far into its clock epoch. Examples include an incorrectly initialized or retained next-publication deadline, a raw/signed comparison that misorders the upper part of the 31-bit range with respect to a new anchor, or a rollover-dependent scheduler calculation. Because SYNC1 timestamps are carried by real serial initiation rather than relying on that periodic publisher, serial events can still expose correct clock progression when the standalone stream is absent.

The recovery in Test 10 after rollover is consistent with that class of defect. However, it occurs several guest seconds after wrap rather than exactly at the boundary, and also follows changes in local clock progress and peer-gate behavior. A simple unconditional rule such as "suppress SYNC3 whenever bit 30 is set" cannot by itself explain the delayed recovery. A stale/relative deadline, a peer-dependent gating condition, an undocumented mode or other BGB state may be involved. The observed association does not identify a particular signedness error, code path, or intentional behavior.

**Further boundary verification (still open).** The four wire-origin configurations have now been observed (§9.6.2), and an established connection has been held across bit 30. A finer experiment is still needed to find the connection-time threshold. Use the same BGB executable, game/guest state, GoodBoy revision, transport settings, serial role and nominal emulation speed, changing only the clock position at connection. Run repeated local TCP sessions at positions just below and above 512 s and just below and above the 1,024 s rollover. Let the guest cross the boundary in the same live connection; do not reconnect when looking for spontaneous recovery. Verify actual wire timestamp position (a wall-clock wait alone does not establish guest elapsed time; a saved state or reset can change the epoch). If using fast-forward before a connection to reach a target, restore nominal speed for the test and repeat without fast-forward where possible.

| Test clock position at connection | Prediction under a half-range/deadline hypothesis |
|---|---|
| Low timestamp after true guest reset | Continuous publication likely available (baseline observed) |
| Just below 512 s (`0x40000000`) | Stream may be available; precise threshold untested |
| Just above 512 s | Possible suppression if the half-range boundary is involved |
| Near 1,024 s in upper range | Possible event-only session; observe through wrap |
| Low timestamp just after rollover | Check if/when publication recovers; distinguish delayed deadline recovery from immediate bit-boundary recovery |

These are predictions to discriminate hypotheses, **not additional BGB measurements or known protocol rules**. Level 3 (`-bgb-trace 3`) logs routine timestamps directly; preferably corroborate using an independent local TCP capture filtered to the link port (e.g. `tcp.port == 8765`), reassembling the byte stream into eight-byte protocol commands rather than equating TCP segments with commands. Count SYNC3(0) separately from inactive SYNC3(1), and record the actual clock values immediately before and after the relevant transitions. Repeat upper-half tests at closely matched BGB clock positions with alternated GoodBoy origins to isolate any remaining relative-clock or connection-history dependence.

**Interoperability consequence.** Regardless of whether the missing stream is a BGB defect or an intentionally silent peer, the receiver should not require knowledge of its cause to keep emulating correctly. Use live standalone observations for pacing authority (§7.1), use genuine serial events for their serial/reference roles, and do not infer a stopped clock from absent samples. Do not introduce an absolute timestamp-range exception, force a rollover/reset, or remove the normal lead limits when a stream is live. This preserves the existing pacing decision even if the hypothesis is later disproved.

#### 9.6.2 Level-3 boundary and wire-origin experiments

**Purpose.** Determine whether the missing BGB standalone stream follows BGB's own modular clock position or the relative offset between peer clocks. The diagnostic GoodBoy patch adds a constant to the outgoing wire representation only:

```cpp
return (static_cast<uint32_t>(guest_stamp_ticks)
        + wire_timestamp_offset) & 0x7FFFFFFFu;
```

With `-bgb-wire-offset-512 1`, the offset is `0x40000000` (512 guest seconds); with `0` or unset it is zero. It is fixed for the TCP session. The initial handshake SYNC3(0), scheduled/frozen standalone timestamps and real SC-start SYNC1 timestamps all use that map. The actual unwrapped guest counters, publication watermark, incoming timestamp interpretation, serial timing, reference estimation and reacquisition, frame pacer, both lead limits, turnaround and audio policy are unchanged. Only the diagnostic raw/reference offsets are reported in the advertised wire epoch. This is a test instrument, **not a recommended production workaround**.

**Four observed configurations.** Values are the first complete timestamp observed from BGB (in silent sessions it necessarily comes later, on the first serial event), not necessarily the exact clock at connect. GoodBoy begins these sessions at guest T=0. All four tests have BGB acting as serial master. Packet counts include only the live complete-packet records before the teardown history; final cumulative RX counters corroborate the counts.

| BGB clock half | GoodBoy initial wire origin | Field test | First observed BGB stamp / seconds | Incoming SYNC3(0) | Incoming SYNC1 | Stream |
|---|---|---|---|---:|---:|---|
| Lower | `0x00000000` | Test 13 | `0x0D251B40` / 105.160 s | 438,456 | 10,724 | Present |
| Upper | `0x00000000` | Test 14 | `0x572BF51C` / 697.374 s | 0 | 870 | Absent |
| Lower | `0x40000000` | Test 16 | `0x0713F380` / 56.623 s | 83,542 | 2,709 | Present |
| Upper | `0x40000000` | Test 17 | `0x60E9DA0E` / 775.308 s | 0 | 2,577 | Absent |

Test 16 began with BGB reporting paused; its first running-epoch timestamp was `0x07148380` (56.641 s). The two upper-half starts reported running STATUS. Earlier low-clock Test 9 also started with running STATUS and published normally, so that status alone does not explain the difference. These four field configurations are strong comparative evidence, not repetitions at exactly identical guest/game states or builds: a controlled threshold/direction sweep remains desirable.

**Established connection across the 512-second boundary (Test 13).** The unshifted session first received a standalone stamp of `0x0D251B40` at 21.260 ms host time. It continued to receive standalone packets across bit 30, with first upper-half timestamp `0x40000120` at 410.480881 s host time and last timestamp `0x430CAE20` (536.396 guest s) at 434.966688 s. Exactly 24,890 standalone samples had bit 30 set. A blanket rule suppressing publication whenever BGB's bit 30 is set is therefore disproved. The connection's history or initialization is relevant.

**Reconnect above the boundary without offset (Test 14).** The first BGB timestamp, received in SYNC1 at host 5.650706 s, was 697.374 guest s. Across the 47.173 s session, all 873 incoming complete packets are accounted for by 870 SYNC1, one VERSION, one STATUS and one SYNC2. There were 48,277 outgoing continuous timestamps and no incoming continuous timestamps. No parser filtering or stale rejection is required to explain their absence.

**Reset recovery and invalid experimental setting (Test 15).** This run was initially intended to enable the offset, but its header explicitly logs an invalid environment value and `wire_timestamp_offset=00000000 (0 seconds)`. The first TX TIMESTAMP is zero. It is therefore an unshifted reset observation, not an offset=1 test. The first 59.799587 s had no incoming standalone clock packet or SYNC1; pause/resume at 7.099–10.110 s did not restore publication. After the later pause and reported BGB reset, the first standalone stamp is `0x00B2D600` (5.589 guest s) at 59.799587 s, before running STATUS at 59.804175 s. The TCP connection stayed open; no new VERSION handshake occurred. The remaining records contain 99,284 standalone timestamps and 3,176 SYNC1 requests (102,470 total RX including eight STATUS, one VERSION and one SYNC2). The pre-reset modular clock position is unknown in Test 15, since no timestamp-bearing packet arrived then. Reset-specific state may change alongside the clock; the reset is corroborating evidence, not isolation of bit 30.

**Fresh/low-clock BGB with shifted GoodBoy (Test 16).** The log explicitly records `wire_timestamp_offset=40000000 (512 seconds)` and `TX TIMESTAMP  6A 00 00 00 00 00 00 40` at T=0. BGB's first RX TIMESTAMP arrives 4.077 ms into the connection, with `6A 00 00 00 80 F3 13 07`. At that instant the real GoodBoy guest had executed 70,224 T-clocks; its advertised current clock was 512.017 s, about 455.393 s ahead of BGB. BGB sent 2,025 standalone timestamps before its first SYNC1. The session lasted 85.041 s with 83,542 incoming standalone timestamps (median interarrival 0.977 ms; the sole gap exceeding 50 ms matches a pause), 2,709 SYNC1, four STATUS, one VERSION and one SYNC2 (86,257 RX total). All 87,023 outgoing standalone stamps corresponded to already executed guest clocks. The 82 sampled running periods with a qualified clock stream, ten successful serial-reference calibrations (plus two ordinary reference calibrations), zero stale timestamps, median sampled local speed 100%, and 15.036 ms final normalized lead show real reverse-role operation without artificial debt from the shifted origin. The maximum turnaround grant was 8,192 T-clocks; 21 requests received inactive responses, so this is not a claim of perfect gameplay exchanges.

**Long-running/upper-half BGB with shifted GoodBoy (Test 17).** The first handshake packet again advertises `0x40000000`. At the first SYNC1 (host 5.604636 s), BGB reports `0x60E9DA0E` (775.307868 s) and the current GoodBoy wire clock is `0x40B37B58` (517.608807 s). The signed modular local-minus-peer offset is −257.699061 s. The last SYNC1 at host 62.405013 s reports `0x68033604` (832.100344 s); every one of the 2,577 serial timestamps is in the upper half. All 2,581 incoming complete packets are accounted for by 2,577 SYNC1, two STATUS, one VERSION and one SYNC2. No SYNC3(0) arrives in 75.018 s despite 76,816 ordinary outgoing timestamps. All those transmitted values refer to already executed guest time after removing the constant bias. Normal-speed emulation continues: `clock_stream=none` in all 74 periodic reports, and cumulative peer-gate waits = 0 (`pace_ms=0.000`). A calibrated serial reference is not sufficient to make the stream live. During the final idle period a diagnostic combined lead grows above 11 s because the last event stamp is old; this does **not** establish that the real peer is 11 s behind. Section 9.6.3 independently illustrates why. Test 17 ends with a stopped STATUS (`0x04`) at 74.907126 s, then TCP reset (Winsock 10054) at 75.018245 s. Serial replies included 2,447 SYNC2 and 130 inactive responses, and the transport ending is not evidence that the publisher defect itself crashed BGB.

**Interpretation.** The observed stream outcome follows BGB's high/low clock position, not whether the peer advertises bit 30 or whether the two bits agree. A simple relative-separation threshold also fails to explain why approximately 455 s separation works whereas approximately 258 s does not. The two silent upper-half runs have opposite signed modular ordering of BGB versus GoodBoy at the first event (approximately −332.285 s and +257.699 s, respectively, in peer-minus-local convention). This disfavors a simple one-sided modular sign comparison. It does not exclude relative comparisons involving an internal deadline or another state variable, more complex arithmetic, or a connection-history effect. Together with the established-stream crossing and Test 10's delayed post-wrap recovery, the leading explanation is a clock-position-sensitive initialization, retained deadline or scheduling comparison inside BGB's periodic publisher; SYNC1 serialization remains functional independently. Neither the precise boundary of failure nor the exact implementation is established.

#### 9.6.3 Independent clock evidence from the recovery savestate

During Test 17, examination of a BGB recovery savestate provided an
independent observation of the guest clock. This was not a dump of host-side
link-scheduler variables. The `BGB1.0` header and tagged fields identified
the emulator version, normal-speed DMG mode and the two saved clock counters.
The ROM identity was confirmed as Tetris v1.1. The relevant observed values
are reproduced below, so the original savestate is not needed to follow
this comparison.

| Field | Saved value |
|---|---|
| Version | `bgb1.6.7.w64` |
| Game | Tetris v1.1 |
| `gbcmode`, `gbamode`, `gbchw`, `sgbmode` | All zero (DMG) |
| `divider64` | `0x000000006993547C` |
| `totalclks` | `0x000000006993547C` |

Both saved 64-bit counters have the same value, 1,771,263,100. Interpreting that value in the wire timestamp's 2,097,152 Hz units is strongly corroborated by the comparison with the clock progression recorded in Test 17:

| Measurement | Value |
|---|---:|
| Last SYNC1 in Test 17 (host 62.405013 s) | `0x68033604` / 832.100343704 s |
| Saved `totalclks` / 2,097,152 | 844.604063034 s |
| Counter progression | 26,222,200 ticks / **12.503719330 s** |
| Host elapsed from last SYNC1 to stopped STATUS (74.907126 s) | **12.502113 s** |
| Difference between counter elapsed and host elapsed | **+1.606330 ms** |

The saved state is consistent to within about 1.6 ms with BGB advancing its clock at nominal speed from its final serial event to the stopped status. Exact snapshot-capture time is not given, so it is not evidence of sub-millisecond synchronization or an exact internal scheduler formula. It is, however, strong independent corroboration that BGB's guest clock continued advancing during the long complete absence of standalone timestamps. The last serial stamp was stale as a measurement of current clock progress, not evidence of a slow/frozen peer. This also explains why GoodBoy's combined normalized diagnostic lead grew while actual host pacing stayed nominal.

The recovery snapshot does not reveal the host-side next-publication deadline, link timer, or error/debug messages. A separate BGB debugger/runtime log or source inspection is needed to identify the internal defective expression, and a reassembled TCP capture could further confirm the emission boundary. Do not prescribe an offset, reset, guessed bit-30 exception or synthetic peer progress as a production requirement. The safe policy remains the independent continuous-clock authority in §7.1, the original exact serial edge scheduling, and independent catch-up and stall limits.

### 9.7 Isolating continuous-clock authority: controlled replay

The clock-stream patch was tested against the immediately preceding provisional-reference revision with actual GoodBoy CPU, serial hardware, frame pacer and host audio logic in a Linux portability/mock-host build. The peer replayed previously observed protocol events using a custom test program, **not the BGB executable**.

Replayed the last 95 SYNC1 requests from Test 11, retaining byte payloads, timestamp values and relative host arrival intervals (18.053280–23.352822 s in Test 11). Waited 16.153012 seconds after the last request before sending the recorded-type pause event. Did not invent standalone timestamps. The synthetic passive ROM verifies the actual guest bytes and serial edge/IRQ behavior, but does not reproduce game-specific SC rearming or user interaction.

| Metric | Previous provisional-reference revision | Separate continuous-clock stream |
|---|---:|---:|
| Successful replies | 95/95 | 95/95 |
| Inactive replies | 0 | 0 |
| Elapsed time | 21.472 s | 21.490 s |
| Peer-gate wait | 17,770.846 ms | **0.000 ms** |
| Min sampled local speed (~1 s intervals) | 6.549% | 96.353% |
| Max sampled local speed (~1 s intervals) | 213.664% | 101.175% |
| Guest frames | 389 | 1,281 |
| Guest byte and IRQ checks | PASS | PASS |

This establishes that the prior gate incorrectly treats serial-event silence as a frozen clock, and that withholding pacing authority in the absence of standalone samples removes that mechanism in the replay. A first patched run under concurrent build load had the same zero gate waits and all 95 bytes/IRQs correct but failed the strict host-rate check (78.965% minimum); the isolated rerun above passed.

Dedicated stream tests used actual SYNC3(0) dispatch and verified:

- Serial-only calibrated reference: neither a hard gate nor extra catch-up despite large diagnostic event lead.
- Independent watermark across delayed-but-advancing heartbeats, stale observations and 20,000 interleaved samples across eight rollovers.
- SYNC1 cannot grant general recovery credit, renew the periodic watchdog or release the six-frame gate.
- Qualified duplicate heartbeats preserve the gate and original 250 ms no-progress watchdog; standalone silence releases authority at 50 ms, without rebase. Two advancing observations requalify the resumed stream; STATUS resets it.
- Original bounded serial reacquisition, 757 historical passive-overlap cases, exact turnaround credit/deadline and watchdog checks, 200,000 host pacing targets, 10,055 catch-up boundary cases and six mixed-revision TCP sessions (384 transfers, both ends verified) passed. Timestamp delivery and hardware quiet-boundary checks also passed.
- Two isolated ordinary passive-master model runs accepted 128/128 bytes each. A first run under concurrent build load failed a strict assertion. In established-turnaround stress, two patched runs accepted 128/128 and 124/128; the four declines were ordinary unarmed responses. All 189 deferred requests in those runs succeeded. Pitch/continuity checks in seven linked audio recordings reported no missing device frames.

These test results support the mechanism and preservation of the unchanged subsystems, not universal compatibility. The full unrelated hardware ROM suite and actual Windows BGB interoperability were not rerun in this controlled replay audit. The later serial-wait heartbeat revision has separate offline ROM regression evidence in §9.8.5; its native BGB interoperability remains untested.

### 9.8 Network stress: continuous timestamp publication during serial reply waits

#### 9.8.1 Method, baseline and failure mechanism

The network-only audit used the 115% host recovery revision, then repeated the tests with only the serial-wait publisher service change (§4.1). Two separate Linux headless GoodBoy processes ran Tetris with the real guest CPU/PPU/APU/serial implementation, worker and frame pacer, through distinct TCP connections via an ordered user-space relay. Both players' gameplay screens and byte activity were checked before injecting impairment. The input driver exercised both players; the runs were finite gameplay windows, not necessarily completed matches.

For nominal RTT R and jitter J, each direction independently selected a uniform one-way delay in [(R−J)/2, (R+J)/2] ms every 20 ms, preserving TCP stream order. Actual delivery could be later due to scheduling and head-of-line effects. No random packet loss, bandwidth cap, reordering or duplicate injection was applied. Actual receive-to-forward delays were logged. Each established-link trial had approximately 2.5 seconds of baseline, 12 seconds of impairment (20 seconds in extended trials), and five seconds after removal. Some trials ran alongside another pair; the isolated 100 ms retry was run separately.

Both revisions used the existing two-frame recovery limit, six-frame stall threshold, 50 ms continuous-stream freshness requirement, 250 ms absolute serial reply timeout and general host audio policy. The host overspeed setting was `-max-recovery-overspeed 15` (maximum recovery speed 115% of nominal, not 15% total speed). Neither the link gate nor the recovery cap changes hardware clock frequencies. Audio device callbacks used SDL2's dummy backend at 48 kHz. No subjective listening, Windows device testing or real BGB executable was involved.

The original 17 valid network runs showed near-nominal 59.7 Hz operation at low latency, actual serial throughput limitation at higher latency, and severe relative drift at long reply waits. A fixed 50 ms RTT run achieved 26.6/26.5 FPS. At 75 and 100 ms with jitter, all measured impairment replies could still be accepted while the slave acquired tens or hundreds of frames of normalized lead. In a fixed 150 ms RTT run the slave reached 587.38 frames of lead despite all 117 impairment requests being answered. Only 0.37% of its sampled frame releases reported a live peer stream. This was not an original-reference or wraparound failure: the active sender's reply service path did not publish heartbeats. Large post-impairment lead corrections produced inactive replies and held audio grains.

The original audit also had 240 ms / ±30 ms and 300 ms fixed profiles that timed out within roughly 0.3 seconds. Those profiles were not rerun with the heartbeat patch. Separate pre-patch startup-impairment trials produced 15 inactive of 535 requests at 10 ms / ±3 ms and 23 of 397 at 20 ms / ±5 ms; the latter averaged approximately 24.5 FPS per peer. A 50 ms startup attempt could not establish matched menus and was inconclusive. The successful patched established-link tests do **not** resolve every connection-start/reference-acquisition issue under latency.

#### 9.8.2 Isolate the sender bug

A real socketpair regression delayed the byte response about 125 ms, while checking the actual guest-clock watermark and serial edge/IRQ behavior. The old code emitted zero standalone timestamps and failed the new heartbeat assertion. The patched code emits 127–128 packets in the equivalent wait, consistent with the existing ~1,024/s publisher.

| Focused check | Result |
|---|---|
| 125 ms mandatory service wait (old) | 0 heartbeats; intentionally failing baseline test |
| 125 ms mandatory service wait (new) | 127–128 heartbeats, both wire origins and both wait paths |
| Test-specific shortened 100 ms reply timeout | Disconnect at 100.20–100.26 ms; 102 heartbeats; deadline not extended |
| Guest timestamp/serial edge and IRQ | Bounded by real executed clocks; expected byte, exact edge and IRQ |
| Unpaced or remotely paused case | 0 added heartbeats, unchanged eligibility |

The test exercises the normal and shifted (+2³⁰ ticks) wire origins near the rollover, verifies real-clock bounds, and includes the exact-edge wait fallback. It proves that the original sender omitted publication while the socket and guest timing logic otherwise remained functional. The normal production timeout remains 250 ms.

#### 9.8.3 Patched established-link results

Eight 12-second latency profiles and one isolated 20-second retry were measured. FPS is the average core-released frames per wall-clock second over the steady impairment portion (after approximately the first two seconds); an early disconnect does not provide a meaningful steady-state measure. Transfers are scored during the impairment, excluding incomplete measurement-boundary transactions. The relay mean is the sum of measured per-direction mean residence times, not an exact end-to-end wire RTT.

| Nominal RTT / jitter (ms) | Patched measured relay mean (ms) | Patched FPS P1/P2 | Active replies / requests | Outcome |
|---|---:|---:|---:|---|
| 0 / 0 | 0.16 | 59.7 / 59.7 | 361 / 361 | Stable |
| 10 / ±3 | 11.23 | 58.8 / 58.7 | 355 / 355 | Near nominal |
| 20 / ±5 | 21.53 | 47.6 / 47.7 | 289 / 289 | Both slow together |
| 50 / ±15 | 53.87 | 25.5 / 25.6 | 151 / 154 | Connected; three inactive replies |
| 75 / ±20 | 78.17 | 20.1 / 20.2 | 122 / 122 | Connected, ~six-frame sampled slave lead |
| 100 / ±30 (12 s target) | 109.03 | — | 21 / 21 before failure | Disconnected at ~3.1 s on serial deadline |
| 100 / ±30 (isolated 20 s) | 105.45 | 16.1 / 16.1 | 161 / 161 | Connected; clean recovery |
| 150 / ±50 | 161.11 | 10.7 / 10.9 | 65 / 65 | Connected throughout 12 s |
| 150 / 0 | 151.06 | 11.8 / 11.6 | 70 / 70 | Connected throughout 12 s |

The failed 100 ms jitter trial had individual relay delays reaching about 148 ms; scheduler/relay delivery spikes and the unchanged serial deadline constrain the result. The precise cause of that particular deadline overrun cannot be identified from nominal RTT alone. The isolated retry succeeding does not erase the failed trial. The pre-patch 150 ms / ±50 ms case timed out after about 2.3 s; the patched run survived its full 12 s, with a peak sampled slave lead of 13.98 frames and 83.94% live-stream observations.

The main improvement is synchronization, not throughput across an intrinsically latency-bound byte protocol. At severe latency both endpoints can now run at approximately the speed supported by the actual serial exchanges. A much faster slave during the original tests was a symptom of divergence, not better synchronized gameplay.

#### 9.8.4 Before/after comparison

Lead below means **maximum sampled slave continuous-clock lead in frame units** (the worker’s `peer_clock_lead()`, divided by 35,112 ticks/frame), measured relative to the adopted phase reference, not the difference between absolute emulator clocks. The diagnostic can report lead while stream authority is unavailable; the hard gate only applies when the stream and phase qualify. Live percentages below are fractions of sampled slave frame releases, not fractions of continuous wall time. Compare runs at the same nominal impairment, not identical guest states or identical realized delivery schedules.

| Nominal RTT / jitter (ms) | Peak slave lead old → patched (frames) | Live clock samples old → patched | Inactive replies during 5 s recovery old → patched |
|---|---:|---:|---:|
| 75 / ±20 (12 s both) | 52.22 → 6.00 | 3.11% → 100% | 17 → 0 |
| 100 / ±30 (isolated 20 s comparison) | 347.37 → 8.01 | 0.77% → 98.78% | 141 → 0 |
| 150 / 0 (old 20 s, new 12 s) | 587.38 → 6.00 | 0.37% → 99.31% | 164 → 0 |

At 100 ms / ±30 ms in the extended comparison, old FPS was 32.4/15.1 versus 16.1/16.1 patched. The slave released only ~2.4 FPS over the first five seconds of clean-latency recovery before the fix, versus 66.3 FPS after it. The old 150 ms fixed trial recovered at ~0.6 slave FPS versus 63.8 after the patch (different impairment durations, so not a matched-duration comparison). Recovery rates exceeding nominal reflect existing frame-pacer debt repayment; they do not scale guest clocks. No surviving patched run recorded new inactive replies in its five-second recovery window.

The 50 ms / ±15 ms run still reached ~20 frames of sampled slave lead, comparable to the old run, and produced three inactive replies during impairment (old: none). Its sampled stream liveness improved from 50.94% to 93.33%. The patch removes avoidable sender gaps; even a uniformly scheduled publisher cannot guarantee packet delivery under arbitrary real scheduling or network jitter.

**Audio:** Both revisions recorded zero missing dummy-device callback samples in the measured windows. That metric is not proof of artifact-free audio: repeated/held WSOLA source grains can produce output without new guest audio. At 100 ms / ±30 ms in the isolated comparison, the slave's recovery held-grain count fell from 189 to zero (10 ms output grains with less than 1% of the normal source hop). The APU time-stretch and crossfade implementation itself was not changed. Host-only slowdown is still audible in principle; no listening assessment or native audio quality claim follows from these statistics.

#### 9.8.5 Regression and scope

The one-file fix passed the delayed-reply socket test, 19 existing BGB unit/policy invocations (including both wire origins), and four real TCP 64-byte loopback sessions verifying all 256 transfers and exact serial IRQ behavior. The 95-event replay of Test 11 at the shifted wire origin had 95/95 valid replies, no inactive replies, a maximum reply time of 1.874 ms, no peer-gate waits and measured replay speed 99.69–101.20% of nominal. That playback is not a new live BGB session. The linked worker recovery-cap check observed a minimum frame delivery interval of 14.560604 ms, above the 115% lower limit of 14.558876 ms, repaid the debt and completed the APU splice/recovery path. A linked tone test at 50% host throughput, freeze and recovery had no missing callback frames.

All seven groups of recorded results from 2,594 hardware ROM executions matched the earlier regression exactly: 1,873 Gambatte DMG, 24 Mealybug + 24 debug, 513 rebuilt GBMicrotest (481 pass, two known failures, 30 manual), 94 Mooneye, 44 Blargg, 5 SameSuite, 14 AGE and 3 RTC3test pages. Existing discrepancies remained unchanged. The accelerated ROM tests used a stubbed link and checked unrelated guest hardware, not the new serial-wait path. The live socket, loopback and worker tests provided that coverage. See [TESTING.md](TESTING.md) for the suite sources, result conventions and historical regression context.

This investigation verifies the usefulness of truthful periodic timestamps throughout a mandatory wait in an emulator using BGB protocol 1.4 and GoodBoy's continuous-stream policy. It does not show that BGB uses the same freshness timer, that the earlier suspected BGB rollover/publication defect and this GoodBoy wait-path defect share an internal cause, or that BGB has identical WAN tolerance. Native GoodBoy ↔ BGB testing with this patch, startup latency, true packet loss/retransmission and long-duration WAN play remain separate coverage.

### 9.9 Reconnect capability and intentional disconnect on real BGB

On 27 December 2026, three additional direct local TCP sessions on Windows
tested the reconnect extension. GoodBoy was the outgoing TCP client,
BGB was the listening endpoint and acted as the serial master, and the
guest was normal-speed DMG (GoodBoy DMG-B). All three sessions negotiated
VERSION 1.4 on the wire. The exact BGB executable version was not captured.
Times below are host elapsed times reported by GoodBoy's full packet log;
disconnect times are detection times, not independent wire-capture timestamps.

| Test | GoodBoy initial STATUS | BGB initial STATUS | Termination | Final received notification | TCP reset detected | GoodBoy retry outcome |
|---|---|---|---|---|---:|---|
| 18 | `0x01` | `0x07`, then `0x05` | Initial capability check, older GoodBoy build | `STATUS 0x04` at 29.379219 s; no WANTDISCONNECT received | 29.475114 s | No retry recorded |
| 19 | `0x05` | `0x05` | Close BGB application | `STATUS 0x04` at 26.565362 s; no WANTDISCONNECT received | 26.743754 s | Retry scheduled after 1,000 ms; TCP attempt observed |
| 20 | `0x05` | `0x05` | Disconnect through BGB link menu | WANTDISCONNECT at 43.262901 s | 43.263408 s | No retry scheduled or attempted in the recorded session |

**Test 18: capability negotiation matters.** The older executable sent
`6C 01 00 00 00 00 00 00`; it advertised running status but not
reconnect support. BGB's running/paused STATUS values retained its own
capability bit. After receiving the stopped STATUS, no more complete
incoming packets were logged before the reset. This is consistent with
the official feature-negotiation rule: a peer that has not seen the
other endpoint advertise reconnect support must not send WANTDISCONNECT.
This control session does not test the new automatic reconnect code.

**Test 19: closing the application.** After rebuilding GoodBoy, both
endpoints advertised `6C 05 00 00 00 00 00 00`. The user closed BGB
entirely. The final incoming command was:

```text
+26565.362 ms RX STATUS  6C 04 00 00 00 00 00 00
peer status=0x04 running=0 paused=0 reconnect=1
```

No subsequent complete RX command was recorded before the socket reset
178.392 ms later. No partially received command was left in GoodBoy's
parser. The reconnect capability persisted, so GoodBoy scheduled a retry
after one second and started another connection attempt. The recorded
session ends at that attempt; a successful BGB reconnection is not
established by this test.

**Test 20: explicit link-menu disconnect.** Both peers again advertised
running and reconnect support. The receiver also observed normal pause
and resume STATUS transitions. BGB was paused when the user selected
the link-menu disconnect operation. This time the exact notification
arrived before the transport failed:

```text
+43262.901 ms RX WANTDISCONNECT 6D 00 00 00 00 00 00 00
peer requested no reconnect (command 109)
+43263.051 ms TX TIMESTAMP  6A 00 00 00 00 70 5A 05
connection lost
transport: recv: system call failed (Winsock 10054)
```

The disconnect report was emitted at 43.263408 s, just 0.507 ms after
receipt of the notification. GoodBoy recorded the peer's explicit intent
but continued normal transport service until closure. No reconnect was
scheduled or attempted in the recorded session. The repeated notice in
the final packet-history dump is the same command, not a second reception.

**Interpretation.** Both shutdown paths produced Windows socket error
10054 (connection reset by peer), so the error code cannot distinguish
intent. The stopped STATUS in Test 19 also cannot be treated as an
implicit WANTDISCONNECT: it conveys emulation state and the capability
bit, not the user's wish about reconnecting. The link-menu operation in
Test 20 positively verifies both BGB's transmission of command 109 and
GoodBoy's decision to suppress automatic reconnect. The application-close
test establishes only that no complete WANTDISCONNECT reached GoodBoy;
without an independent wire capture, it cannot distinguish a notice
not sent by BGB from one lost during abortive TCP shutdown. Do not
generalize this observation to all BGB versions or every way of quitting.

The adopted receiver policy remains that of §2.2: remember negotiated
capability and explicit intent, handle any final complete packet before
teardown, and base the retry decision on those protocol observations,
not on Windows-specific errors. While attempting reconnect GoodBoy
continues offline; a new session starts a fresh host pacing epoch and
does not inherit the previous connection's wall-clock debt. The existing
guest clock rates, peer lead limits, frame pacer and APU recovery are
unchanged.

Separate GoodBoy-to-GoodBoy tests verified actual recovery of the
transport and resumed serial traffic during three established multiplayer
sessions (Tetris with each TCP/serial-master arrangement, and Dr. Mario).
Each session endured three forced resets with outages of 0.15, 2.5 and
6 seconds, for nine successful reconnections. These were local relay
experiments, not BGB reconnection trials; the Windows field tests above
verify capability negotiation, retry initiation and explicit disconnect
handling, not recovery of a BGB multiplayer game after a network outage.

## 10. Debugging checklist

Log at least these values per periodic report:

| Field | Meaning |
|---|---|
| Host elapsed time | Monotonic time since link setup |
| Actual local T-clocks and wire timestamp | True guest progress |
| Last valid peer timestamp and unwrapped progress | Received guest progress, independent of packet count |
| Raw modular offset | Local minus peer |
| Reference offset and acquisition state | Anchor currently used for lead calculations |
| Combined normalized lead | Change relative to that anchor using the shared event/clock watermark; diagnostic, not continuous pacing evidence |
| Continuous stream state (`clock_stream=none/acquiring/live/silent`) and `clock_stamp_age` | Is the most recent independent standalone clock evidence qualified and fresh? |
| `pacing_lead` | Lead relative to the same reference but using the independent standalone watermark; reported only with live stream and confirmed phase |
| Combined peer timestamp rate | Observed event/clock watermark progression, not continuous peer speed during event-only traffic |
| Deferred requests and turnaround grants/deadlines | Separate unarmed/declined replies, pending overlaps, and guest-credit limits |
| Timestamp publication lag | Actual local time minus last published watermark, never negative |
| Continuous TX/RX packet spacing during mandatory byte-reply waits | Distinguish a truthful held timestamp from absent publication; correlate with reply-wait boundaries and stream expiry |
| Serial requests, successful/inactive/unexpected replies | Distinguish genuine serial activity from chatter |
| Peer-gate count and duration | Distinguish synchronization throttling from nominal host sleeps |
| Reply latency, receive age, partial reads, queued writes | Diagnose actual transport problems |
| Initial and subsequent STATUS flags, received WANTDISCONNECT, close/reset error, retry decision | Distinguish negotiated capability and explicit user intent from transport failure (§9.9) |

Useful failure signatures:

| Symptom | Check |
|---|---|
| Peer slows even though local emulator runs at nominal speed | Advancing timestamps bunched inside a fast guest-frame burst; long host gaps; wire watermark lag. |
| Both peers slow together, lead stuck immediately below gate, serial replies still arrive | Stale phase reference at onset of serial activity; try bounded serial-synchronized acquisition. |
| Reference changes on every serial byte | Missing serial-epoch/idle qualification; this can conceal genuine drift. |
| Lead suddenly billions of ticks after byte reply | Incorrectly treating SYNC2 or inactive SYNC3 as a timestamp. |
| Lead jumps on wrap | Raw subtraction or signed 32-bit arithmetic instead of 31-bit modular unwrapping. |
| No standalone clock packets when connecting to a long-running BGB, but serial traffic works or a clock stream reappears after rollover | Record the initial modular clock position and exact RX command counts; compare low, upper-half and post-wrap starts (§9.6.1). The four wire-origin configurations strongly implicate BGB clock-position-dependent publication initialization; the precise internal cause is not proven. Do not assume a GoodBoy stale-rejection problem from a suppressed timestamp log. |
| Reference never settles after debugger resume/reset | Missing running-epoch invalidation, or treating the restarted peer clock as stale indefinitely. |
| Huge diagnostic lead during serial inactivity or repeated watchdog frame escapes, even with a calibrated reference | Shared serial-event watermark is being mistaken for a live clock; confirm periodic RX traffic using counters or full packet logging; withdraw continuous pacing authority on silence. |
| A real advancing heartbeat is classified stale after a newer serial request | Preserve shared ordering, but unwrap and compare independently against the preceding continuous heartbeat. |
| Duplicate packets extend a watchdog forever | Watchdog uses receive activity rather than genuine periodic timestamp progress. Duplicates maintain stream liveness but cannot renew the watchdog. |
| Master slows under latency while slave runs ahead, link stays connected; large stalls/inactive replies on recovery | Check whether mandatory serial reply waits service the paced publisher as well as TCP. Verify truthful duplicate TX SYNC3(0) during the wait and corresponding live RX stream (§4.1, §9.8); do not extend the byte deadline or fabricate guest progress. |
| Passive byte declines during overlapping transactions, or both emulators freeze at gameplay onset | Previous slave byte still shifting; defer one unresolved request, then allow bounded turnaround for real completion/rearm if a live peer gate holds. |
| Normal play becomes slower merely above catch-up limit | Conflating accelerated recovery eligibility with ordinary-speed stall enforcement. |
| BGB closes or resets TCP and no WANTDISCONNECT appears | Check that both peers advertised STATUS bit 2; distinguish quitting BGB from the link-menu operation. A stopped STATUS or reset alone is not a no-reconnect notice (§9.9). |

GoodBoy's diagnostic knobs include `-bgb-trace 2` for serial/reference events and periodic diagnostics; it omits ordinary SYNC3(0) from per-packet logging. Level 3 prints the timestamp traffic, which may itself affect timing. Inspect cumulative packet counters and align them with unique explicitly logged packets before concluding that no heartbeat stream exists; see §9.6. Avoid retaining the earlier diagnostic 5,000 ms stall override when verifying the normal policy.

Suggested interoperability tests for another emulator:

- Connect while BGB is stopped or paused, then start/resume. Repeat with a large initial absolute clock offset.
- Run a prolonged internally clocked serial game session, measuring both guest clock rates and count of discretionary stalls.
- End serial activity, let **both** emulators advance through several seconds of idle, then start serial again repeatedly.
- Pause and reset BGB without disconnecting TCP, then play another round.
- Reverse serial clock roles; test inactive responses, unsolicited replies, and overlapping passive requests both with and without a peer gate. Verify eight real edges and rearm behavior, not merely TCP response bytes.
- Test a master sending serial events only, then going silent for seconds without a STATUS change. Confirm ordinary host speed, no extra catch-up permission and no repeated stale-clock gate waits.
- Test a qualified continuous stream that stops advancing but continues sending duplicates; the gate and no-progress watchdog should still apply. Then stop those packets altogether and verify stream expiry without a reference or frame-target reset; requalify only after new advancing observations.
- Mix SYNC1 and SYNC3(0) samples across rollover, including a standalone sample newer than the last heartbeat but older than the last event. Verify independent watermarks and no serial-event-only recovery credit. Repeat actual BGB gameplay with both roles, logging stream state, periodic pacing lead and guest rates.
- Test modular rollover, partial/coalesced TCP commands, a genuinely slow/frozen peer, and delayed/lost transport independently.
- Repeat the observed four wire-origin configurations at matched game/build/clock positions, bracketing the exact connection-time threshold just below and above 512 s and 1,024 s. Maintain the connection through a natural wrap; independently capture actual RX command types and compare whether the stream recovers. Verify stopped-clock claims against independent state counters if available (§9.6.1–9.6.3).
- Force a real delayed serial reply longer than the stream freshness window; verify the master continues sending appropriately spaced truthful timestamps at the mandatory edge, the byte/IRQ timing is unchanged, and the original absolute timeout still fires when no reply arrives. Then inject actual transport silence separately.
- Stress established two-player gameplay at rising delay/jitter, then restore low latency and measure both frame rates, normalized lead, stream authority, inactive responses and audio held grains; perform connection-start impairment separately. Do not infer lockstep or audio quality from TCP survival alone.
- Verify that host catch-up, watchdog behaviour and audio buffering do not modify guest hardware clocks.
- With both peers advertising reconnect support, deliberately disconnect
  through BGB's link menu, close the BGB application in a separate
  session, and interrupt TCP independently. Verify receipt or absence
  of command 109 and observe the retry decision separately from the
  socket error. Repeat in both TCP roles; use an independent packet
  capture if a final notification is missing (§9.9).

## 11. What is known and what remains uncertain

The official document already specifies relative timestamps and modular wraparound; this work clarifies an interoperable policy for making that synchronization succeed in practice. The experimental evidence establishes that paced publication plus bounded serial-epoch reference acquisition solved the original observed mutual throttling problem with real BGB acting as serial slave. Reverse-role tests demonstrate the need to accommodate passive overlap/rearm and the existence of both continuous-source and event-only traffic patterns. The controlled replay establishes the stale-event-pacing failure mechanism and verifies the separate-clock-stream fix under those recorded inputs. The subsequent shifted-origin master-role sessions contain the independent clock-stream diagnostics: a qualified live stream with ordinary-speed execution at low BGB clock positions, and no peer-gate waits despite event-only traffic at high BGB clock positions. These are direct real-BGB field observations of the clock-stream policy, not a paired A/B comparison of identical workloads against the previous patch.

It does **not** establish that BGB itself uses GoodBoy's 60-frame idle condition, two-sample estimator, 50 ms acquisition or freshness windows, two-advance stream qualification, 2/6-frame limits, 250 ms watchdog, 4,096-T rearm allowance, 8,192-T turnaround credit, or 2,048-tick nominal publication quantum. Those are implementation choices. Nor does zero normalized lead prove BGB's own internal reference equals GoodBoy's measured reference; it means the observed external relationship was adopted successfully. The complete-packet accounting in Test 10 establishes that standalone clock publication can begin during the same running connection after a period of genuine absence. The four later configurations show that the absent stream tracks BGB's high modular clock position, not GoodBoy's chosen wire half. Established streams can pass bit 30 normally, and the final recovery snapshot independently supports nominal guest-clock progression throughout a prolonged event-only idle interval. The leading hypothesis is a BGB-side publication/deadline initialization defect (§9.6.1–9.6.3), rather than two deliberate synchronization modes or a simple relative-distance/sign rule. The precise threshold, internal expression and any subtler relative-clock or history dependence remain unverified; no BGB source inspection or finely bracketed counter-boundary test has established them.

Remaining coverage includes version-specific replication beyond the recovery-identified BGB 1.6.7 w64, direct BGB slave-role testing of the final clock-stream patch (and repeated live-stream disappearance/requalification in both roles), finely bracketed clock-boundary tests and matched-state offset alternation to investigate the suspected publication defect, the remaining inactive responses under actual gameplay, CGB high-speed/double-speed modes, silent clock resets, multi-peer configurations, WAN latency/loss, and broader version-specific compatibility. The real-world BGB tests used a local TCP connection. The later GoodBoy-to-GoodBoy relay experiments (§9.8) demonstrate tolerance to substantial artificial RTT and jitter in established gameplay after repairing heartbeat publication inside mandatory serial waits, but also expose deadline failures and temporary loss of pacing authority. Native BGB stress, true WAN conditions and connection-start jitter remain unverified. These experiments do not establish that different acquisition windows or timeouts are required; the tested improvement came without changing them.

The Windows reconnect experiments verify BGB's advertised reconnect
capability, receipt of its link-menu WANTDISCONNECT and suppression of
GoodBoy's retries on that notice. Closing BGB instead produced no
received notice and triggered a GoodBoy retry. The tests do not establish
whether BGB transmitted an unreceived final notice on application exit,
whether other versions behave identically, or whether a real BGB game
can resume after a failed connection. Successful repeated reconnects have
been demonstrated separately between GoodBoy instances (§9.9).

The new sender-side evidence confirms that continuity of **reporting** is different from continuity of **guest-clock advancement**. A mandatory serial wait should leave the running peer informed of actual frozen guest time. Repeated truthful heartbeats preserve qualified stream authority, not progress; genuine silence must still expire that authority.

Do not remove the stall limit for a peer with a qualified continuous stream, continuously rebase on drift, or stretch the emulated hardware clock to hide those unknowns. Keep separate the synchronization anchor adopted at a genuine event, the evidence of a continuously observed slower peer, and the absence of current clock evidence. In the last case, ordinary frame pacing and independent serial deadlines remain meaningful; enforcing a hard relative distance against an old event sample does not.

## 12. Sources and reproducibility

- [Official BGB 1.4 link protocol](https://bgb.bircd.org/bgblink.html) —
  wire semantics, timestamp units, version/status/reconnect rules.
  Consult this for complete packet layouts.
- [GoodBoy fork](https://github.com/oppernerd/GoodBoy) — the current
  implementation is in [src/link_bgb.cpp](src/link_bgb.cpp), with the guest
  serial hardware in [src/serial.cpp](src/serial.cpp) and host frame pacing
  in [src/host_pacing.h](src/host_pacing.h). The findings refer to the
  experimental revisions described here; publication of every intermediate
  revision is not assumed.
- [README.md](README.md) — current CMake build, installation, command-line
  options and practical link setup.
- [TESTING.md](TESTING.md) — test methodology, upstream hardware test suites
  and recorded regression results.

### Repeating the experiments

The numbered field sessions and the controlled test results are historical
black-box observations. The relevant packet examples, measurements and
conditions are recorded in the document itself. GoodBoy's source-only
repository does not include original traces, savestates, experimental
builds, test programs or raw result tables. Use the procedures below to
record new observations independently rather than looking for a bundled
conformance suite.

Build GoodBoy with CMake as described in [README.md](README.md#building-from-source).
For example, start a listener using your own multiplayer ROM and full
packet logging (from the directory containing the built executable):

```sh
./GoodBoy -rom "/path/to/game.gb" -bgb-listen 127.0.0.1:8765 -bgb-trace 3
```

Connect BGB to that endpoint. To reverse TCP roles, start BGB's listener
first and launch GoodBoy with `-bgb-connect 127.0.0.1:8765` instead of
`-bgb-listen`. On Windows use `.\GoodBoy.exe` in place of `./GoodBoy`.
The game, not the TCP role, decides which peer starts a serial exchange.
Use an independent capture or your own scripted peer or relay for
experiments that require delayed or synthetic protocol traffic.

To investigate the mechanism independently:

1. Establish a direct local TCP link between your emulator and BGB and test
   serial communication in both roles. Start the listening endpoint before
   initiating the connection. Compare ordinary frame pacing, packet counts,
   and serial replies during idle, active transfers and after a reset.
2. Repeat the clock-range experiment in §9.6.1–9.6.2 with both low and high
   peer clock positions and both local wire origins. Record the initial
   clock positions, actual advancing samples, standalone timestamps and
   serial-event timestamps. Keep the hardware clock and reference policies
   unchanged when applying a diagnostic wire-origin bias.
3. Exercise event-only and continuous-clock traffic separately. A scripted
   peer can send valid SYNC1 requests followed by a period with no SYNC3(0),
   or deliberately repeat truthful SYNC3(0) packets while holding its
   guest clock. The independent stream policy should not infer progress
   from duplicate samples or enforce a gate against an expired stream.
   Verify the byte values, serial edges and interrupt timing.
4. To reproduce the mandatory-reply heartbeat issue, delay an otherwise
   valid peer response for roughly 125 ms and compare standalone timestamp
   traffic while the guest waits. With the publisher serviced during the
   wait, duplicate truthful clock reports should continue without adding
   guest clocks or extending the absolute reply deadline (§9.8.2).
5. For network stress tests, use the established-link method in §9.8.1.
   Measure actual relay delay, completed transfers, frame throughput,
   relative lead and recovery after removing the impairment. Distinguish
   device callback continuity from subjective audio quality; results from
   a headless GoodBoy-to-GoodBoy run are not evidence of native BGB
   performance or arbitrary WAN compatibility.
6. To reproduce the reconnect observations in §9.9, confirm the
   initial STATUS capability bit on both peers. Disconnect through BGB's
   link menu and verify command 109 before transport closure; establish
   a separate session and close BGB entirely. Record the last incoming
   command, socket error, and any retry. Test unexpected transport loss
   separately, and do not assume that a missing final notice proves it
   was never transmitted.

When measuring a repeat test, calculate a local interval rate as `(T_end − T_start) / (4,194,304 × host_seconds)`. For a peer within the same running epoch, compute its unwrapped timestamp progression and divide by `2,097,152 × host_seconds`. Where raw signed offsets do not cross a modular discontinuity, peer progression is also local timestamp progression minus the change in raw offset. Compare cumulative stall counters at the two interval boundaries. Exclude duplicated last-packet history printed at disconnect when counting actual serial transactions. With trace level 2, subtract unique explicitly logged RX packets up to the exact report boundary from the cumulative RX counter to account for suppressed routine standalone timestamps; this is valid only when the log is otherwise complete. Treat combined peer-timestamp rates during event-only periods as sample progression rather than a measured continuously running peer speed.

---

These findings are an interoperability note developed through black-box tests, not an official extension to the BGB specification.
