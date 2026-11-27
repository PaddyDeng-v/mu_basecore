/** @file
  Private interface for the controlled, lab-only KCS recovery test PEIM.

  Copyright (c) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include <PiPei.h>
#include <Library/ManageabilityTransportLib.h>

#define KCS_RECOVERY_TEST_OFF    0
#define KCS_RECOVERY_TEST_WRITE  1
#define KCS_RECOVERY_TEST_READ   2

/**
  Leave one harmless Get Device ID exchange unfinished in verified Write/Read.

  HardwareInfo must be the current backend configuration after initialization.
  This synchronous helper never resets or releases the session, on any path.

  @param[in]  TransportToken  Current, initialized KCS session.
  @param[in]  HardwareInfo    Current backend's register configuration.
  @param[in]  Mode            WRITE or READ.
  @param[out] RawStatus       Final observed status; initialized on all paths.
  @retval EFI_SUCCESS            The selected fault state was verified.
  @retval EFI_INVALID_PARAMETER  Invalid mode, configuration, token, or output.
  @retval EFI_NOT_READY          Session busy.
  @retval EFI_DEVICE_ERROR       Inaccessible registers or failed KCS state.
  @retval EFI_TIMEOUT            The injection delay budget was exhausted.
**/
EFI_STATUS
EFIAPI
KcsRecoveryInjectFault (
  IN  MANAGEABILITY_TRANSPORT_TOKEN              *TransportToken,
  IN  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  *HardwareInfo,
  IN  UINT8                                      Mode,
  OUT UINT8                                      *RawStatus
  );

/**
  Prepare platform hardware, inject a fault, and release local ownership.

  @param[in] FileHandle   PEIM file handle.
  @param[in] PeiServices  PEI services table.
  @retval EFI_SUCCESS      Injection verified and ownership released.
  @retval EFI_UNSUPPORTED   Mode is off or invalid.
  @retval Other             Preparation, injection, or ownership release failed.
**/
EFI_STATUS
EFIAPI
KcsRecoveryTestPeiEntry (
  IN       EFI_PEI_FILE_HANDLE  FileHandle,
  IN CONST EFI_PEI_SERVICES     **PeiServices
  );
