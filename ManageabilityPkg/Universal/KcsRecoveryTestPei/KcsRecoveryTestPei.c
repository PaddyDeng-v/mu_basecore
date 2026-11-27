/** @file
  TEST ONLY: leave an unfinished Get Device ID exchange before the IPMI PEIM.

  Copyright (c) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiPei.h>
#include <IndustryStandard/IpmiKcs.h>
#include <IndustryStandard/IpmiNetFnApp.h>
#include <Library/DebugLib.h>
#include <Library/IpmiPlatformInitLib.h>
#include <Library/ManageabilityTransportHelperLib.h>
#include <Library/PcdLib.h>

#include "KcsRecoveryTestPei.h"
#include "../../Library/ManageabilityTransportKcsLib/ManageabilityTransportKcs.h"

/**
  Wait for Write state, drain its optional dummy byte, and verify flags clear.

  @param[in]     HardwareInfo   Initialized KCS register configuration.
  @param[in,out] RemainingTime  Shared injection delay budget in microseconds.
  @param[out]    RawStatus      Last observed raw status.
  @retval EFI_SUCCESS       Write state with IBF/OBF clear.
  @retval EFI_DEVICE_ERROR  Inaccessible registers or Error state.
  @retval EFI_TIMEOUT       The shared budget was exhausted.
**/
STATIC
EFI_STATUS
KcsTestWaitWriteReady (
  IN     MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  *HardwareInfo,
  IN OUT UINT64                                     *RemainingTime,
  OUT    UINT8                                      *RawStatus
  )
{
  EFI_STATUS  Status;

  Status = KcsWaitForStatus (
             HardwareInfo,
             IPMI_KCS_S0 | IPMI_KCS_S1 | IPMI_KCS_IBF,
             IPMI_KCS_SET_STATE (IpmiKcsWriteState),
             TRUE,
             RemainingTime,
             RawStatus
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((*RawStatus & IPMI_KCS_OBF) != 0) {
    KcsRegisterRead8 (HardwareInfo->IoDataInAddress, HardwareInfo->MemoryMap);
  }

  return KcsWaitForStatus (
           HardwareInfo,
           IPMI_KCS_S0 | IPMI_KCS_S1 | IPMI_KCS_IBF | IPMI_KCS_OBF,
           IPMI_KCS_SET_STATE (IpmiKcsWriteState),
           TRUE,
           RemainingTime,
           RawStatus
           );
}

/**
  Send only valid Get Device ID bytes, stopping at the selected transfer stage.

  Write mode stops after NetFn/LUN, before WRITE_END and the command byte.
  Read mode submits the complete command and leaves the first response unread.
  Success deliberately leaves the BMC in a non-Idle state.

  @param[in]  TransportToken  Current initialized KCS session.
  @param[in]  HardwareInfo    Current backend's hardware configuration.
  @param[in]  Mode            WRITE or READ.
  @param[out] RawStatus       Final raw status, initialized on all paths.
  @retval EFI_SUCCESS            Injection state and flags verified.
  @retval EFI_INVALID_PARAMETER  Invalid mode, configuration, token, or output.
  @retval EFI_NOT_READY          Session busy.
  @retval EFI_DEVICE_ERROR       Inaccessible registers or failed KCS state.
  @retval EFI_TIMEOUT            Shared injection delay budget exhausted.
**/
EFI_STATUS
EFIAPI
KcsRecoveryInjectFault (
  IN  MANAGEABILITY_TRANSPORT_TOKEN              *TransportToken,
  IN  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  *HardwareInfo,
  IN  UINT8                                      Mode,
  OUT UINT8                                      *RawStatus
  )
{
  EFI_STATUS                   Status;
  MANAGEABILITY_TRANSPORT_KCS  *SessionToken;
  UINT64                       RemainingTime;
  CONST CHAR8                  *Stage;

  if (RawStatus != NULL) {
    *RawStatus = MAX_UINT8;
  }

  if ((RawStatus == NULL) || (HardwareInfo == NULL) ||
      ((Mode != KCS_RECOVERY_TEST_WRITE) && (Mode != KCS_RECOVERY_TEST_READ)) ||
      !KcsIsCurrentTransportToken (TransportToken))
  {
    return EFI_INVALID_PARAMETER;
  }

  // Refuse unrelated caller-supplied addresses; use the initialized backend.
  if (HardwareInfo != KcsGetHardwareInfo ()) {
    return EFI_INVALID_PARAMETER;
  }

  SessionToken = KcsGetSessionToken ();
  if ((SessionToken == NULL) || SessionToken->TransportBusy) {
    return EFI_NOT_READY;
  }

  SessionToken->TransportBusy = TRUE;
  RemainingTime               = PcdGet64 (PcdKcsStatusCheckTimeout);
  Stage                       = "initial Idle";
  Status                      = KcsWaitForStatus (
                                  HardwareInfo,
                                  IPMI_KCS_S0 | IPMI_KCS_S1 | IPMI_KCS_IBF | IPMI_KCS_OBF,
                                  0,
                                  TRUE,
                                  &RemainingTime,
                                  RawStatus
                                  );
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  KcsRegisterWrite8 (HardwareInfo->IoCommandAddress, IPMI_KCS_CONTROL_CODE_WRITE_START, HardwareInfo->MemoryMap);
  Stage  = "WRITE_START";
  Status = KcsTestWaitWriteReady (HardwareInfo, &RemainingTime, RawStatus);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  // APP NetFn, LUN zero. No request payload and no side-effecting IPMI command.
  KcsRegisterWrite8 (HardwareInfo->IoDataOutAddress, IPMI_NETFN_APP << 2, HardwareInfo->MemoryMap);
  Stage  = "Get Device ID NetFn";
  Status = KcsTestWaitWriteReady (HardwareInfo, &RemainingTime, RawStatus);
  if (EFI_ERROR (Status) || (Mode == KCS_RECOVERY_TEST_WRITE)) {
    goto Exit;
  }

  KcsRegisterWrite8 (HardwareInfo->IoCommandAddress, IPMI_KCS_CONTROL_CODE_WRITE_END, HardwareInfo->MemoryMap);
  Stage  = "WRITE_END";
  Status = KcsTestWaitWriteReady (HardwareInfo, &RemainingTime, RawStatus);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  KcsRegisterWrite8 (HardwareInfo->IoDataOutAddress, IPMI_APP_GET_DEVICE_ID, HardwareInfo->MemoryMap);
  Stage  = "Get Device ID unread response";
  Status = KcsWaitForStatus (
             HardwareInfo,
             IPMI_KCS_S0 | IPMI_KCS_S1 | IPMI_KCS_IBF | IPMI_KCS_OBF,
             IPMI_KCS_SET_STATE (IpmiKcsReadState) | IPMI_KCS_OBF,
             TRUE,
             &RemainingTime,
             RawStatus
             );

Exit:
  SessionToken->TransportBusy = FALSE;
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: INJECTION stage=%a mode=%u raw=0x%02x: %r\n", __func__, Stage, Mode, *RawStatus, Status));
  }

  return Status;
}

/**
  Prepare the same hardware as the provider, inject, and release ownership.

  A verified injected fault is never cleaned up here. Failed partial injection
  gets one explicitly logged cleanup attempt; its original failure is retained.

  @param[in] FileHandle   PEIM file handle.
  @param[in] PeiServices  PEI services table.
  @retval EFI_SUCCESS      Verified injection and ownership release.
  @retval EFI_UNSUPPORTED   Test mode off or invalid.
  @retval Other             Platform preparation, injection, or release failed.
**/
EFI_STATUS
EFIAPI
KcsRecoveryTestPeiEntry (
  IN       EFI_PEI_FILE_HANDLE  FileHandle,
  IN CONST EFI_PEI_SERVICES     **PeiServices
  )
{
  EFI_STATUS                                    Status;
  EFI_STATUS                                    CleanupStatus;
  MANAGEABILITY_TRANSPORT_TOKEN                 *TransportToken;
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO     *HardwareInfo;
  MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInformation;
  MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS     AdditionalStatus;
  UINT8                                         Mode;
  UINT8                                         RawStatus;
  CONST CHAR8                                   *Stage;

  Mode = PcdGet8 (PcdKcsRecoveryTestMode);
  if ((Mode != KCS_RECOVERY_TEST_WRITE) && (Mode != KCS_RECOVERY_TEST_READ)) {
    return EFI_UNSUPPORTED;
  }

  TransportToken              = NULL;
  HardwareInformation.Pointer = NULL;
  RawStatus                   = MAX_UINT8;
  Stage                       = "platform preparation";
  DEBUG ((DEBUG_WARN, "%a: TEST ONLY INJECTION BEGIN mode=%u; recovery not evaluated\n", __func__, Mode));
  Status = IpmiPlatformInitialize ();
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Stage  = "session acquisition";
  Status = HelperAcquireManageabilityTransport (&gManageabilityProtocolIpmiGuid, &TransportToken);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  // Same default KCS address PCDs and register-offset helpers as the provider;
  // platform preparation above enables decode and checks BMC readiness.
  Stage  = "healthy preflight";
  Status = HelperInitManageabilityTransport (TransportToken, HardwareInformation, &AdditionalStatus);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  HardwareInfo = KcsGetHardwareInfo ();
  Stage        = "controlled transfer";
  Status       = KcsRecoveryInjectFault (TransportToken, HardwareInfo, Mode, &RawStatus);
  if (EFI_ERROR (Status)) {
    CleanupStatus = TransportToken->Transport->Function.Version1_0->TransportReset (TransportToken, &AdditionalStatus);
    DEBUG ((DEBUG_ERROR, "%a: FAILED injection cleanup: %r additional=0x%x (original=%r)\n", __func__, CleanupStatus, AdditionalStatus, Status));
  }

Exit:
  if (TransportToken != NULL) {
    CleanupStatus = ReleaseTransportSession (TransportToken);
    if (EFI_ERROR (CleanupStatus)) {
      DEBUG ((DEBUG_ERROR, "%a: INJECTION ownership release FAIL: %r\n", __func__, CleanupStatus));
      Status = CleanupStatus;
      Stage  = "ownership release";
    }
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: INJECTION FAIL stage=%a mode=%u raw=0x%02x: %r\n", __func__, Stage, Mode, RawStatus, Status));
  } else {
    DEBUG ((DEBUG_WARN, "%a: INJECTION PASS mode=%u raw=0x%02x; ownership released; fault NOT cleaned; recovery NOT evaluated\n", __func__, Mode, RawStatus));
  }

  return Status;
}
