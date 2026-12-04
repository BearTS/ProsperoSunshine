# Controller/profile census

Read-only observations of Mbus controller ownership, independently of system logs and Sunshine. This is the C source
of the version 3.2 probe exercised on a PS5 Pro with firmware **10.20** on 2026-12-03. It does not change the host's
admission rules. The profile enumeration and `logged_in` query are kept separate from controller ownership.

**Hardware and firmware coverage is limited to that PS5 Pro on 10.20.** The probe has **not been tested on a standard
PS5**, and has **not been tested on any firmware other than 10.20**, on either model. The results below are not a
compatibility claim for other consoles or firmware versions.

The probe writes `/data/pad-profile-autonomous-<unix-time>-<pid>.txt`. It samples immediately and every 30 seconds
through second 270. An independent deadline thread writes `stop reason=duration_limit action=process_exit` and calls
`_exit` at 300 seconds, without waiting for a blocked observation thread. SIGSEGV/SIGBUS handlers record the signal
and exit. Trace lines surround module lookup/loading, symbol resolution, ABI checks, enumeration and owner queries.
The log contains local profile names and IDs; review it before sharing it.

There is no input file of known device IDs, system-log reader, network query, controller bind/unbind, injected input,
or login/logout operation. Each sample obtains a fresh table. A per-device owner lookup is only a cross-check of an
ID present in that sample; it never brings a missing device back into the inventory.

## Calls and layout

Library: `/system/common/lib/libSceMbus.sprx`, resolved through the payload SDK's dynlib helpers.

| Operation | NID | Signature used |
| --- | --- | --- |
| Initialize | `wRPXMGtkOq0` | `int(uint64_t, uint64_t)`, both arguments zero |
| Enumerate (`sceMbusGetDeviceInfoByCondition_`) | `KRL-S9qBqXw` | `int(const void *condition, int32_t flags, void *entries, int32_t capacity, int32_t *aux_a, int32_t *aux_b, uint32_t entry_size)` |
| Get device information | `RsKVKhSWt28` | `int(uint64_t device_id, void *info, uint32_t info_size)` |

The condition and each returned entry are 256 bytes. The condition is zeroed, then its first 16 bytes and the owner
field at `0xC8` are set to `0xFF`. Selecting type 1 writes a `uint32_t` at **`0x08`**; `0x0C` stays wildcard. Flags are
zero, capacity is 16 and entry size is 256. Once at startup, an unfiltered query prints the raw layout fields; its
buffer is cleared before the filtered query. Its IDs are not reused by subsequent samples.

| Entry offset | Type | Observed field |
| --- | --- | --- |
| `0x00` | `uint64_t` | Device ID |
| `0x08` | `uint32_t` | Device type; 1 selects the controllers observed here |
| `0x0C` | `uint32_t` | Subtype; 22 for the controllers observed here |
| `0xC8` | `uint32_t` | Owner user ID; also read from the individual information query |

The return value is the number of records; negative values are errors. The two auxiliary integers are logged without
interpreting them. In particular, `auxiliary_b` is not used as an owner ID or as proof of a particular event.

The signature was checked against the local 10.20 module: enumeration wrapper at `0x4EF0`, condition initializer at
`0x4EC0`, record-size check at `0x4FCE`; the wrapper has a 16-record buffer. The module itself is not included.
Before enumeration, the probe uses `mdbg_copyout` to read 229 bytes of its **own mapped module code** and checks the
wrapper prologue and the 256-byte size check. It does not directly dereference executable-only pages or read another
process. A mismatch reports `unsupported_enumeration_abi` and leaves controllers unknown.

**13.00 is untested.** Its wrapper may fail that guard. Such a result is an unsupported ABI, not an empty inventory;
the signature and layout need checking before changing the guard for another firmware.

## What the output establishes

`controllers=N` counts associations in the successfully enumerated type-1 table, with a matching second owner query.
Errors, duplicate/invalid IDs, unexpected types, a changed owner within a sample, or a full 16-entry buffer produce
unknown/partial results. IDs and ownership are never cached across samples. Profile names are joined by user ID,
not inferred from which profile is signed in.

`completeness=unverified` and `orphan=unknown` are deliberate: the probe has not established coverage of every possible
controller type. Zero in this scope is not a universal proof that a profile is free. Type/subtype alone do not separate
physical controllers from a host-created virtual controller. The host can account for its own virtual device IDs.
Sampling every 30 seconds can miss shorter disconnect/reconnect intervals.

Observed in the 10.20 live test, without supplying destination profiles or device IDs to the probe:

- One device changed owner from one profile to another; enumeration and the individual lookup agreed.
- The inventory grew from one controller to two, then three, with distinct owners.
- The operator confirmed after detection that the third controller belonged to a remote Moonlight client.
- When that client disconnected (also confirmed afterwards), its device disappeared while its profile remained
  signed in. Three consecutive samples reported zero enumerated controllers for that profile.
- Another profile's device ID later changed, then disappeared while its profile remained signed in.
- A controller remained enumerated over repeated idle waiting rounds.

The operator confirmed these conditions after the blind observation:

- One DualSense alternated several times between USB charging and unplugged operation; this made no difference to
  the observed association.
- Another controller was connected to the console by USB-C throughout its test; this also made no difference to the
  observed association.
- Automatic shutdown from inactivity and turning a controller off through the console's controller power menu were
  both tested. The operator reported no difference between their results, but did not recall which profile's
  controller shut down from inactivity. No particular disappearance above is assigned that cause.
- A remote Moonlight client's controller appeared with its profile, then disappeared after the client disconnected,
  leaving that profile signed in.

Those physical conditions are operator observations; the probe itself does not report charging state, transport, or
the cause of a device disappearing. Do not infer them from the device ID or subtype alone. Profile names and real
user/device IDs are intentionally omitted from this test account. Additional controller types, complete inventory
coverage and firmware 13.00 remain unvalidated. No host policy or profile-card behavior is changed here.

## Build

With the existing payload SDK, configure the repository and build only this target:

```sh
/path/to/ps5-payload-sdk/bin/prospero-cmake -S . -B /path/to/scratch/census-build \
  -DPROSPERO_OUT=/path/to/scratch/census-out
cmake --build /path/to/scratch/census-build --target pad_profile_census
```

Alternatively, `bash src/probes/pad_profile_census/build.sh SDK OUTPUT.elf` compiles only these C files and links
`SceUserService` and `pthread`. Set `TMPDIR` to an existing scratch directory. Neither command launches the payload.
The tested version's log header retains the name `pad_profile_direct version=3.2`.

Portable tests use fake SDK declarations and invented IDs, with no console connection:

```sh
bash src/probes/pad_profile_census/tests/run.sh /path/to/new-test-scratch
```

They cover the exact condition bytes, fresh enumeration, reassignment, removal, owner races, failures, duplicate IDs,
capacity and ABI checks, plus the independent exit deadline with blocked queries, login failures and a fatal signal.
The discovery test uses ASan/UBSan. The timing tests intentionally run in separate processes with a 1-second interval
and 3-second deadline; those settings are not used by the PS5 build. They do not validate Sony's runtime semantics.

Technical references used to cross-check the exports and signatures:
[Mbus NIDs](https://github.com/DNNDHH/PS5-3.20_Libs/blob/main/libSceMbus.c),
[Mbus export declarations](https://github.com/boykopovar/AnyPS5/blob/main/core/libs/prx/libSceMbus/PendingExports.cpp),
[DeviceService declarations](https://github.com/SvenGDK/SharpProspero/blob/5dfdb4b0b166e83dc9ae275001afb695f12c7174/src/SharpProspero/Interop/Device/DeviceService.cs).

Those are technical references, not sources of the live inventory or proof of firmware compatibility.
