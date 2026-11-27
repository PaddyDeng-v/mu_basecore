<!-- @file
  Controlled KCS recovery test PEIM and production recovery integration.

  Copyright (c) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
-->

# Controlled KCS recovery test (LAB ONLY)

This PEIM deliberately leaves a harmless IPMI **Get Device ID** exchange
unfinished before the normal PEI IPMI provider initializes. It tests transport
resynchronization, not BMC reset, power control, or arbitrary-command replay.
Do not deploy an injection image outside an explicitly selected lab run.

**Hardware has not been run or verified for this implementation.**
An `INJECTION PASS` message proves only the observed injected KCS state and
local session release; it is not proof of recovery, PPI publication, or a
successful Get Device ID response.

## Opt-in platform build

From the MU_C219B repository root, using the already provisioned environment:

```powershell
$env:PATH = (Join-Path (Get-Location) '.venv\Scripts') + ';' + $env:PATH

# Normal DEBUG image: test PEIM absent; normal provider dispatch unchanged.
.\.venv\Scripts\stuart_build.exe -c Platform/PlatformPkg/PlatformBuild.py TARGET=DEBUG TOOL_CHAIN_TAG=VS2022 MAX_CONCURRENT_THREAD_NUMBER=4 BLD_*_KCS_RECOVERY_TEST_MODE=0

# LAB ONLY: unfinished Write.
.\.venv\Scripts\stuart_build.exe -c Platform/PlatformPkg/PlatformBuild.py TARGET=DEBUG TOOL_CHAIN_TAG=VS2022 MAX_CONCURRENT_THREAD_NUMBER=4 BLD_*_KCS_RECOVERY_TEST_MODE=1

# LAB ONLY: unread Read response.
.\.venv\Scripts\stuart_build.exe -c Platform/PlatformPkg/PlatformBuild.py TARGET=DEBUG TOOL_CHAIN_TAG=VS2022 MAX_CONCURRENT_THREAD_NUMBER=4 BLD_*_KCS_RECOVERY_TEST_MODE=2
```

Preserve any other platform arguments required by the selected build profile.
Omitting the knob defaults to **0/off**. A normal RELEASE image uses mode 0
(or omits the knob). Nonzero modes with any target other than DEBUG are
rejected by `PlatformBuild.py` before scope bootstrap and platform preparation,
as are values other than 0, 1, or 2. All supplied target-specific mode inputs
are checked too: a nonzero `BLD_RELEASE_KCS_RECOVERY_TEST_MODE` is rejected even
when the current target is DEBUG. `BLD_DEBUG_KCS_RECOVERY_TEST_MODE=1/2` is
supported for DEBUG builds using Stuart's normal target-specific precedence.

The existing Stuart `BLD_*_<key>=<value>` command-line mechanism forwards
`KCS_RECOVERY_TEST_MODE` into EDK build macros and ImageValidation's parser
inputs. A plain `KCS_RECOVERY_TEST_MODE=1` Stuart argument is explicitly
rejected; it is not an EDK build macro. The root build entry publishes
`BLD_*_KCS_RECOVERY_TEST_MODE=0` when omitted, without overriding explicit input.
There is no DSC-local default or `!error` gate: the SDK postbuild parser does
not receive the ordinary Stuart `TARGET` variable and cannot safely evaluate
the former DEBUG-only DSC gate.

On 2026-11-27 both mode-1 and mode-2 DEBUG commands completed the full Stuart
build with exit 0, PcdConfigCheck passing, and mandatory Postbuild ImageValidation
verifying 354 images each. Packaged FV checks confirmed one injector immediately
before the provider in APRIORI, with the matching module-local mode PCD.
No pre/postbuild checks were skipped or disabled.
SDK DSC/FDF parser checks passed for modes 0, 1, and 2; focused build-entry
checks confirmed defaults and early rejection of invalid/non-DEBUG inputs.
All 66 X64 host tests passed. The recovery functions and injector C source have
100% coverage of recorded source lines; this is not branch, whole-transport-file,
or whole-package coverage.
Task-owned C/header/test files pass Uncrustify. The full-package formatting gate
still fails on three untouched pre-existing files. Neither injection mode has
been hardware-tested.

`Platform/PlatformPkg/Include/Dsc/ProjectCommon.inc.dsc` consumes the validated
macro, conditionally adds the IA32 PEIM, and sets the module-local fixed PCD
`gManageabilityPkgTokenSpaceGuid.PcdKcsRecoveryTestMode` to that value.
`ProjectCommon.inc.fdf` consumes the same macro, conditionally includes the
PEIM in the pre-memory FV, and adds **injector then provider** to PEI APRIORI
after the existing PCD, PciCfg2, and status-code entries. FV placement alone
does not establish execution order. Mode 0 includes neither the test INF
nor its APRIORI entry, and does not change the provider's normal DEPEX.

`ManageabilityPkg.dsc` unconditionally lists the PEIM for IA32 package compile
checking, including RELEASE, with the real PEI KCS library and null
platform-preparation library. That package DSC has no FDF, produces no platform
image, and leaves the test mode PCD at 0 so the entry point is inert if called.
This listing is not a hardware-test build; the root platform's DEBUG-only gates
for nonzero injection modes are enforced by `PlatformBuild.py`.

## Stages and wire bytes

| Mode | Harmless transfer | Verified stopping point |
| --- | --- | --- |
| 0 | No injector in the normal platform image | Normal boot |
| 1 / Write | `WRITE_START (0x61)`, APP NetFn/LUN byte `0x18` | Write state, IBF clear, OBF clear, before `WRITE_END` and the command byte |
| 2 / Read | `WRITE_START`, `0x18`, `WRITE_END (0x62)`, Get Device ID command `0x01` | Read state, IBF clear, OBF set; first response byte untouched |

Mode 1 is a valid **prefix** of Get Device ID, intentionally not a completed
request. Mode 2 submits exactly that command with LUN 0 and no payload. It
does not consume or validate the Device ID response or completion code.
Optional Write-state dummy output is drained during transfer, not after a
successful injection. SMS_ATN and OEM flag bits are preserved/ignored; raw
status is logged rather than assumed to equal exactly 0x80 or 0x41.

The PEIM calls `IpmiPlatformInitialize()` before acquiring its KCS session,
then the normal transport helper with default hardware information. This uses
the same base/command address PCDs and offsets as the IPMI provider, including
the command-address override for noncontiguous registers. There are no
hardcoded KCS register addresses in the test source. A failed preflight never
claims that an injection was performed.

On the current Gen10 platform, the initialization adapter invokes the existing
SIO KCS setup and BMC-ready GPIO check. The injector and provider each call
that adapter; this deliberate double preparation is lab-only. Existing SIO
setup programs device/decode configuration (and can configure other KCS
channels); it does not submit IPMI commands. No BMC-reset or power-control
commands are issued by this module.

### APRIORI dependency check

APRIORI bypasses DEPEX, including library DEPEX. The selected platform's PCD
PEIM runs first and provides the PCD PPIs required by PeiPcdLib and the dynamic
BMC-ready retry PCDs. The existing PciCfg2 entry remains before the test.
PEI allocation, HOB creation, and PPI lookup are core services available
before permanent memory; Memory Discovered is optional, not a prerequisite.
The PEI TSC timer creates/uses its own frequency HOB and uses CPU services,
not a timer protocol. SIO setup and GPIO access use existing IO/MMIO libraries;
their platform/emulation implementations introduce no additional required
PPI. GPIO configuration is already performed by the SEC module's
CloudUefiGpioInitLib constructor. Status-code router/handler entries remain
ahead of injection. Advanced Logger debug output uses the PEI Core logger
PPI when available; a missing logger suppresses prints, not hardware failures.

This wiring is specific to the inspected platform library mappings. Do not
reuse the APRIORI integration on a different platform without checking its
decode, timer, initialization-library, and logging dependencies.

## Production recovery

`KcsTransportInit()` now configures the hardware and calls
`KcsTransportReset()` before the provider's first transport-status check and
Get Device ID. A healthy Idle/IBF-clear interface does **not** receive ABORT;
any pending Idle output is drained and the state/flags are verified.
Write, Read, and Error states use one GET_STATUS/ABORT handshake:

1. Wait IBF clear and write `0x60` to the configured command register.
2. Wait IBF clear, drain any abort dummy output, verify flags clear, write zero
   to the configured data register.
3. Wait for Read/IBF-clear/OBF-set; read and log the previous KCS error code.
4. Verify Read/IBF-clear/OBF-clear; write `READ (0x68)` to the data register.
5. Wait for Idle/IBF-clear/OBF-set, drain the final dummy, then verify
   Idle/IBF-clear/OBF-clear.

Every poll shares a **single decreasing delay budget** from
`PcdKcsStatusCheckTimeout` (default 5,000,000 microseconds). Poll delay is at most
1ms and the final delay is clipped to the remaining budget; there is no
per-stage timeout restart or abort retry. The bound is the configured total
polling delay plus bounded register/logging/CPU overhead, not a hard real-time
wall-clock guarantee. Normal command-transfer timeouts are unchanged.

Status-register 0xFF fails immediately. Error state after handshake progress
fails once IBF is clear; Error while IBF is set can be transitional. Missing
flags or incomplete state transitions exhaust the shared budget and report
EFI_TIMEOUT. Recognized KCS status codes 0, 1, 2, and 6 describe the previous
exchange and are logged; unspecified/unknown error codes cause EFI_DEVICE_ERROR
even after the final drain. Success is never based on Idle state alone.

The helper's legacy fallback reset is bypassed for KCS because KCS init has
already attempted bounded recovery; errors are propagated, not hidden by a
second reset. `KcsTransportStatus()` remains observational. No submit path
resets and replays an arbitrary IPMI command. Recovery validates the current
phase/memory-generation token before register access, and a session busy flag
prevents reentrant reset, transmit, and release while the synchronous operation
is active. This is local-session serialization, not a cross-phase hardware lock.

## Expected results and controls

- **Normal healthy image:** no `INJECTION` messages; KCS init reports ready
  without `KCS recovery BEGIN`; Get Device ID succeeds and the PPI publishes.
- **Fixed production + injection:** `INJECTION PASS` gives mode/raw status,
  says ownership released and fault NOT cleaned. The provider then logs
  `KCS recovery BEGIN`, previous-exchange status, `KCS recovery PASS`, and its
  separate successful Get Device ID. Confirm actual PPI publication/use.
- **Old/unfixed control + identical test PEIM:** if the fault persists through
  provider initialization, the observational status check returns non-ready;
  Get Device ID fails and the provider does not install its PPI. If the control
  succeeds, first check BMC self-timeout or SIO reinitialization effects; do not
  treat that result as evidence of host recovery.
- **Injection failure:** `INJECTION FAIL` is not a recovery test pass. Only a
  failed partial injection receives a separately logged, bounded cleanup
  attempt. Cleanup success does not replace the original injection failure.
  Local ownership is released on all acquired-session exits; release failure
  is explicit and fails the test.
- **Production recovery failure:** a stage/raw-status error is logged and the
  failure propagates; provider initialization must not publish a ready token
  or PPI merely because injection succeeded.

The BMC can autonomously time out an unfinished transfer. APRIORI adjacency
reduces but cannot eliminate that window, particularly while the provider
repeats SIO/BMC-ready preparation. SIO register reprogramming can also change
device behavior. Inspect both injection raw status and the provider's
**pre-abort** raw status. A provider that sees healthy Idle exercised no abort
and does not establish that the recovery implementation fixed the injected fault.

The test does not cover stuck physical buses, BMC firmware corruption, active
external clients, or interleaving DXE/SMM/OS hardware users. It changes no public
protocol/PPI and installs no ordering PPI. There is no persistent injection
state, automatic fault repetition, generic command replay, or BMC reset.

## Host-test interface

The coordinating test engineer owns the GoogleTest sources and host DSC.
Production/new-module source interfaces are:

- `Library/ManageabilityTransportKcsLib/ManageabilityTransportKcs.c`:
  `KcsTransportReset()` and `KcsWaitForStatus(HardwareInfo, Mask, Value,
  RejectErrorState, RemainingTime, RawStatus)`.
- `ManageabilityTransportKcs.h`: private declarations and the session-local
  `TransportBusy` field; `KcsIsCurrentTransportToken()` validates ownership.
- `Universal/KcsRecoveryTestPei/KcsRecoveryTestPei.c/.h`:
  `KcsRecoveryInjectFault(Token, HardwareInfo, Mode, RawStatus)` and
  `KcsRecoveryTestPeiEntry()`. The injection helper expects the current backend
  hardware pointer and leaves recovery/release to its caller.

Tests can supply phase-backend functions, strict IoLib/MMIO and TimerLib mocks,
and a short fixed timeout without executing hardware. Both KCS library INFs
list `ManageabilityTransportKcs.c`; host tests compiling sources directly use
that same source for recovery and the other transport entry points.
Host tests do not establish recovery on physical hardware.
