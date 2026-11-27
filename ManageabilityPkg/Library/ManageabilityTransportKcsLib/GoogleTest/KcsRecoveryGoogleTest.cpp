/** @file
  Behavior tests for bounded KCS recovery with a phase-local session backend.

  Copyright (c) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/GoogleTestLib.h>
#include <GoogleTest/Library/MockIoLib.h>
#include <GoogleTest/Library/MockTimerLib.h>
#include <vector>

extern "C" {
  #include <Uefi.h>
  #include <IndustryStandard/IpmiKcs.h>
  #include <Library/BaseMemoryLib.h>
  #include <Library/PcdLib.h>
  #include <Library/ManageabilityTransportHelperLib.h>
  #include "../ManageabilityTransportKcs.h"

  EFI_STATUS
  EFIAPI
  KcsTransportInit (
    IN MANAGEABILITY_TRANSPORT_TOKEN                 *TransportToken,
    IN MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo
    );

  EFI_STATUS
  EFIAPI
  KcsTransportReset (
    IN MANAGEABILITY_TRANSPORT_TOKEN               *TransportToken,
    OUT MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  *AdditionalStatus
    );

  EFI_STATUS
  EFIAPI
  KcsTransportStatus (
    IN MANAGEABILITY_TRANSPORT_TOKEN               *TransportToken,
    OUT MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  *AdditionalStatus
    );

  VOID
  EFIAPI
  KcsTransportTransmitReceive (
    IN MANAGEABILITY_TRANSPORT_TOKEN  *TransportToken,
    IN MANAGEABILITY_TRANSFER_TOKEN   *TransferToken
    );
}

using namespace testing;

struct RegisterOperation {
  char     Kind;
  UINTN    Address;
  UINT8    Value;
};

typedef std::vector<RegisterOperation> RegisterScript;

STATIC MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  mHardware;
STATIC MANAGEABILITY_TRANSPORT_KCS                mSession;
STATIC MANAGEABILITY_TRANSPORT_KCS                *mOwner;
STATIC BOOLEAN                                    mHardwareAvailable;

// Substitute only the phase backend, not the register operations or recovery.
extern "C"
MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO *
KcsGetHardwareInfo (
  VOID
  )
{
  return mHardwareAvailable ? &mHardware : NULL;
}

extern "C"
MANAGEABILITY_TRANSPORT_KCS *
KcsGetSessionToken (
  VOID
  )
{
  return mOwner;
}

extern "C"
EFI_STATUS
KcsSetSessionToken (
  IN MANAGEABILITY_TRANSPORT_KCS  *SessionToken
  )
{
  mOwner = SessionToken;
  return EFI_SUCCESS;
}

class KcsRecoveryTest : public Test {
protected:
  StrictMock<MockIoLib> Io;
  StrictMock<MockTimerLib> Timer;

  // Literal register values independently describe the IPMI abort wire flow.
  RegisterScript
  AbortScript (
    UINT8  InitialState,
    UINT8  AbortCode = 1
    )
  {
    return {
      { 'r', 0xCA3, InitialState },
      { 'w', 0xCA3, 0x60 },
      { 'r', 0xCA3, 0x81 },
      { 'r', 0xCA2, 0 },
      { 'r', 0xCA3, 0x80 },
      { 'w', 0xCA2, 0 },
      { 'r', 0xCA3, 0x41 },
      { 'r', 0xCA2, AbortCode },
      { 'r', 0xCA3, 0x40 },
      { 'w', 0xCA2, 0x68 },
      { 'r', 0xCA3, 1 },
      { 'r', 0xCA2, 0 },
      { 'r', 0xCA3, 0 }
    };
  }

  VOID
  ExpectScript (
    CONST RegisterScript  &Script
    )
  {
    for (auto Operation : Script) {
      if (Operation.Kind == 'r') {
        auto  Read = [Operation] (UINTN) -> UINT8 {
                       EXPECT_TRUE (mSession.TransportBusy);
                       return Operation.Value;
                     };
        if (mHardware.MemoryMap) {
          EXPECT_CALL (Io, MmioRead8 (Eq (Operation.Address))).WillOnce (Invoke (Read));
        } else {
          EXPECT_CALL (Io, IoRead8 (Eq (Operation.Address))).WillOnce (Invoke (Read));
        }
      } else {
        auto  Write = [Operation] (UINTN, UINT8) -> UINT8 {
                        EXPECT_TRUE (mSession.TransportBusy);
                        return Operation.Value;
                      };
        if (mHardware.MemoryMap) {
          EXPECT_CALL (Io, MmioWrite8 (Eq (Operation.Address), Eq (Operation.Value))).WillOnce (Invoke (Write));
        } else {
          EXPECT_CALL (Io, IoWrite8 (Eq (Operation.Address), Eq (Operation.Value))).WillOnce (Invoke (Write));
        }
      }
    }
  }

  VOID
  ExpectTimeout (
    UINT8  RawStatus
    )
  {
    for (UINTN Delay : { 1000u, 1000u, 500u }) {
      ExpectScript (
      {
        { 'r', 0xCA3, RawStatus }
      }
        );
      EXPECT_CALL (Timer, MicroSecondDelay (Eq (Delay))).WillOnce (Return (Delay));
    }

    ExpectScript (
    {
      { 'r', 0xCA3, RawStatus }
    }
      );
  }

  VOID
  CheckReset (
    EFI_STATUS                                 ExpectedStatus,
    MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  ExpectedAdditionalStatus,
    BOOLEAN                                    OmitOutput = FALSE
    )
  {
    MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  AdditionalStatus = 0x12345678;
    MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  Before           = mHardware;

    EXPECT_EQ (KcsTransportReset (&mSession.Token, OmitOutput ? NULL : &AdditionalStatus), ExpectedStatus);
    EXPECT_EQ (AdditionalStatus, OmitOutput ? 0x12345678u : ExpectedAdditionalStatus);
    EXPECT_FALSE (mSession.TransportBusy);
    EXPECT_EQ (mOwner, &mSession);
    EXPECT_EQ (CompareMem (&mHardware, &Before, sizeof (Before)), 0);
  }

  VOID
  SetUp (
    ) override
  {
    ZeroMem (&mHardware, sizeof (mHardware));
    ZeroMem (&mSession, sizeof (mSession));
    mHardware.MemoryMap                               = FALSE;
    mHardware.IoBaseAddress.IoAddress16               = 0xCA2;
    mHardware.IoDataInAddress.IoAddress16             = 0xCA2;
    mHardware.IoDataOutAddress.IoAddress16            = 0xCA2;
    mHardware.IoCommandAddress.IoAddress16            = 0xCA3;
    mHardware.IoStatusAddress.IoAddress16             = 0xCA3;
    mSession.Signature                                = MANAGEABILITY_TRANSPORT_KCS_SIGNATURE;
    mSession.Token.ManageabilityProtocolSpecification = &gManageabilityProtocolIpmiGuid;
    mOwner                                            = &mSession;
    mHardwareAvailable                                = TRUE;
  }

  VOID
  TearDown (
    ) override
  {
    mOwner = NULL;
  }
};

// Ownership is checked by pointer comparison before touching the caller token.
TEST_F (KcsRecoveryTest, Reset_InvalidTokens_InitializesOutputWithoutIo) {
  MANAGEABILITY_TRANSPORT_TOKEN              Other     = { 0 };
  MANAGEABILITY_TRANSPORT_TOKEN              *Tokens[] = { NULL, &Other, reinterpret_cast<MANAGEABILITY_TRANSPORT_TOKEN *>(1) };
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  Before    = mHardware;
  MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  AdditionalStatus;

  for (auto Token : Tokens) {
    AdditionalStatus = 0x12345678;
    EXPECT_EQ (KcsTransportReset (Token, &AdditionalStatus), EFI_INVALID_PARAMETER);
    EXPECT_EQ (AdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
    EXPECT_EQ (mOwner, &mSession);
    EXPECT_EQ (CompareMem (&mHardware, &Before, sizeof (Before)), 0);
  }
}

// A detached owner models a stale generation; its previous token is not read.
TEST_F (KcsRecoveryTest, Reset_UnownedToken_RejectsWithoutIo) {
  MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  AdditionalStatus = 0x12345678;

  mOwner = NULL;
  EXPECT_EQ (KcsTransportReset (&mSession.Token, &AdditionalStatus), EFI_INVALID_PARAMETER);
  EXPECT_EQ (AdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
  EXPECT_EQ (mOwner, nullptr);
  EXPECT_EQ (KcsTransportReset (&mSession.Token, NULL), EFI_INVALID_PARAMETER);
  EXPECT_EQ (mOwner, nullptr);
}

// A valid owner without register storage must not claim reset succeeded.
TEST_F (KcsRecoveryTest, Reset_MissingHardware_ReportsUnavailableWithoutIo) {
  MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  AdditionalStatus = 0x12345678;

  mHardwareAvailable = FALSE;
  EXPECT_EQ (KcsTransportReset (&mSession.Token, &AdditionalStatus), EFI_OUT_OF_RESOURCES);
  EXPECT_EQ (AdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
  EXPECT_EQ (mOwner, &mSession);
}

// Recovery ownership must prevent a reentrant transfer from changing its buffer.
TEST_F (KcsRecoveryTest, Transmit_BusyOwner_PreservesResponseWithoutIo) {
  MANAGEABILITY_TRANSFER_TOKEN  Transfer   = { 0 };
  UINT8                         Response[] = { 0xA5, 0x5A };
  CONST UINT8                   Before[]   = { 0xA5, 0x5A };

  Transfer.ReceivePackage.ReceiveBuffer     = Response;
  Transfer.ReceivePackage.ReceiveSizeInByte = sizeof (Response);
  mSession.TransportBusy                    = TRUE;
  KcsTransportTransmitReceive (&mSession.Token, &Transfer);

  EXPECT_EQ (Transfer.TransferStatus, EFI_NOT_READY);
  EXPECT_EQ (Transfer.TransportAdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
  EXPECT_EQ (Transfer.ReceivePackage.ReceiveSizeInByte, UINT32 (sizeof (Response)));
  EXPECT_EQ (CompareMem (Response, Before, sizeof (Before)), 0);
  EXPECT_TRUE (mSession.TransportBusy);
  EXPECT_EQ (mOwner, &mSession);
}

// A stale transfer token is compared, not dereferenced, and cannot disturb KCS.
TEST_F (KcsRecoveryTest, Transmit_StaleOwner_InitializesFailureWithoutIo) {
  MANAGEABILITY_TRANSFER_TOKEN  Transfer   = { 0 };
  UINT8                         Response[] = { 0xA5, 0x5A };
  CONST UINT8                   Before[]   = { 0xA5, 0x5A };

  Transfer.ReceivePackage.ReceiveBuffer     = Response;
  Transfer.ReceivePackage.ReceiveSizeInByte = sizeof (Response);
  KcsTransportTransmitReceive (reinterpret_cast<MANAGEABILITY_TRANSPORT_TOKEN *>(1), &Transfer);

  EXPECT_EQ (Transfer.TransferStatus, EFI_INVALID_PARAMETER);
  EXPECT_EQ (Transfer.TransportAdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
  EXPECT_EQ (Transfer.ReceivePackage.ReceiveSizeInByte, UINT32 (sizeof (Response)));
  EXPECT_EQ (CompareMem (Response, Before, sizeof (Before)), 0);
  EXPECT_FALSE (mSession.TransportBusy);
  EXPECT_EQ (mOwner, &mSession);
}

// Reentrant release must retain the owner rather than detach or free its graph.
TEST_F (KcsRecoveryTest, Release_BusyOwner_PreservesOwnershipWithoutIo) {
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  Before = mHardware;

  mSession.TransportBusy = TRUE;
  EXPECT_EQ (ReleaseTransportSession (&mSession.Token), EFI_NOT_READY);
  EXPECT_EQ (mOwner, &mSession);
  EXPECT_TRUE (mSession.TransportBusy);
  EXPECT_EQ (CompareMem (&mHardware, &Before, sizeof (Before)), 0);
}

// Initialization must not update addresses when the caller does not own KCS.
TEST_F (KcsRecoveryTest, Init_UnownedToken_PreservesHardwareWithoutIo) {
  MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo = { 0 };
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO     Before       = mHardware;

  mOwner = NULL;
  EXPECT_EQ (KcsTransportInit (&mSession.Token, HardwareInfo), EFI_INVALID_PARAMETER);
  EXPECT_EQ (CompareMem (&mHardware, &Before, sizeof (Before)), 0);
  EXPECT_EQ (mOwner, nullptr);
}

// Neither a busy session nor missing storage may initialize or touch registers.
TEST_F (KcsRecoveryTest, Init_BusyOrMissingHardware_PreservesConfigurationWithoutIo) {
  MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo = { 0 };
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO     Before       = mHardware;

  mSession.TransportBusy = TRUE;
  EXPECT_EQ (KcsTransportInit (&mSession.Token, HardwareInfo), EFI_NOT_READY);
  EXPECT_TRUE (mSession.TransportBusy);
  EXPECT_EQ (CompareMem (&mHardware, &Before, sizeof (Before)), 0);
  mSession.TransportBusy = FALSE;
  mHardwareAvailable     = FALSE;
  EXPECT_EQ (KcsTransportInit (&mSession.Token, HardwareInfo), EFI_OUT_OF_RESOURCES);
  EXPECT_EQ (CompareMem (&mHardware, &Before, sizeof (Before)), 0);
  EXPECT_FALSE (mSession.TransportBusy);
  EXPECT_EQ (mOwner, &mSession);
}

// An already idle port is observed twice, without abort, writes, or delays.
TEST_F (KcsRecoveryTest, Reset_Idle_NoAbortAndNoErrors) {
  InSequence  Ordered;

  ExpectScript (
  {
    { 'r', 0xCA3, 0 }, { 'r', 0xCA3, 0 }
  }
    );
  CheckReset (EFI_SUCCESS, 0);
}

// Idle output must be drained and the final state/flags proven again.
TEST_F (KcsRecoveryTest, Reset_IdleWithOutput_DrainsWithoutAbort) {
  InSequence  Ordered;

  ExpectScript (
  {
    { 'r', 0xCA3, 1 }, { 'r', 0xCA2, 0xA5 }, { 'r', 0xCA3, 0 }
  }
    );
  CheckReset (EFI_SUCCESS, 0);
}

// Write, Read, and Error can all be stale; recognized previous errors are not
// command responses. Every successful flow ends with a drained Idle port.
TEST_F (KcsRecoveryTest, Reset_StaleStates_ExactAbortHandshakeAndInitializedOutput) {
  CONST UINT8  States[] = { 0x80, 0x41, 0xC0, 0x80 };
  CONST UINT8  Codes[]  = { 0, 1, 2, 6 };

  for (UINTN Index = 0; Index < ARRAY_SIZE (States); ++Index) {
    InSequence  Ordered;
    ExpectScript (AbortScript (States[Index], Codes[Index]));
    CheckReset (EFI_SUCCESS, 0);
    ASSERT_TRUE (Mock::VerifyAndClearExpectations (&Io));
  }
}

// An omitted status output must not suppress the actual abort handshake.
TEST_F (KcsRecoveryTest, Reset_NullAdditionalStatus_StillRecovers) {
  InSequence  Ordered;

  ExpectScript (AbortScript (0x80));
  CheckReset (EFI_SUCCESS, 0, TRUE);
}

// Abort controllers need not produce an initial dummy output byte.
TEST_F (KcsRecoveryTest, Reset_NoAbortDummy_StillCompletesHandshake) {
  InSequence      Ordered;
  RegisterScript  Script = AbortScript (0xC0);

  Script[2].Value = 0x80;
  Script.erase (Script.begin () + 3);
  ExpectScript (Script);
  CheckReset (EFI_SUCCESS, 0);
}

// MMIO uses the same handshake, but must never issue port IO.
TEST_F (KcsRecoveryTest, Reset_Mmio_UsesConfiguredRegisters) {
  InSequence  Ordered;

  mHardware.MemoryMap = TRUE;
  ExpectScript (AbortScript (0x40));
  CheckReset (EFI_SUCCESS, 0);
}

// Unrecognized abort codes fail only after completing the final Idle drain.
TEST_F (KcsRecoveryTest, Reset_UnknownAbortStatus_DrainsButReportsFailure) {
  InSequence  Ordered;

  ExpectScript (AbortScript (0x80, 0xFF));
  CheckReset (EFI_DEVICE_ERROR, 1);
}

// Each wait is bounded by the shared 2500us budget, including the last 500us.
// Prefixes cover stuck IBF, stuck dummy/status OBF and missing Read/Idle OBF.
TEST_F (KcsRecoveryTest, Reset_StalledStages_ExactTimeoutBoundaryAndBusyStatus) {
  CONST UINTN     Stages[]  = { 0, 2, 4, 6, 8, 10, 12 };
  CONST UINT8     Stalled[] = { 0x82, 0x82, 0x81, 0x40, 0x41, 0x40, 1 };
  CONST UINT32    Errors[]  = { 5, 5, 5, 3, 3, 3, 1 };
  RegisterScript  Script    = AbortScript (0x80);

  for (UINTN Index = 0; Index < ARRAY_SIZE (Stages); ++Index) {
    InSequence  Ordered;
    ExpectScript (RegisterScript (Script.begin (), Script.begin () + Stages[Index]));
    ExpectTimeout (Stalled[Index]);
    CheckReset (EFI_TIMEOUT, Errors[Index]);
    ASSERT_TRUE (Mock::VerifyAndClearExpectations (&Io));
    ASSERT_TRUE (Mock::VerifyAndClearExpectations (&Timer));
  }
}

// The budget is not renewed when initial IBF, abort IBF, and Read polling
// each consume part of it. The final wait receives only the remaining 500us.
TEST_F (KcsRecoveryTest, Reset_DelaysAcrossStages_SharesOneTimeoutBudget) {
  InSequence      Ordered;
  RegisterScript  Script = AbortScript (0x80);

  ExpectScript (
  {
    { 'r', 0xCA3, 0x82 }
  }
    );
  EXPECT_CALL (Timer, MicroSecondDelay (Eq (static_cast<UINTN> (1000)))).WillOnce (Return (1000));
  ExpectScript (RegisterScript (Script.begin (), Script.begin () + 2));
  ExpectScript (
  {
    { 'r', 0xCA3, 0x82 }
  }
    );
  EXPECT_CALL (Timer, MicroSecondDelay (Eq (static_cast<UINTN> (1000)))).WillOnce (Return (1000));
  ExpectScript (RegisterScript (Script.begin () + 2, Script.begin () + 6));
  ExpectScript (
  {
    { 'r', 0xCA3, 0x40 }
  }
    );
  EXPECT_CALL (Timer, MicroSecondDelay (Eq (static_cast<UINTN> (500)))).WillOnce (Return (500));
  ExpectScript (
  {
    { 'r', 0xCA3, 0x40 }
  }
    );
  CheckReset (EFI_TIMEOUT, 3);
}

// A nonexistent FF register or a post-abort Error state is not a timeout.
TEST_F (KcsRecoveryTest, Reset_InaccessibleOrErrorState_FailsWithoutFurtherIo) {
  RegisterScript  Script    = AbortScript (0x80);
  CONST UINTN     Stages[]  = { 0, 6 };
  CONST UINT8     Failure[] = { 0xFF, 0xC0 };

  for (UINTN Index = 0; Index < ARRAY_SIZE (Stages); ++Index) {
    InSequence  Ordered;
    ExpectScript (RegisterScript (Script.begin (), Script.begin () + Stages[Index]));
    ExpectScript (
    {
      { 'r', 0xCA3, Failure[Index] }
    }
      );
    CheckReset (EFI_DEVICE_ERROR, 1);
    ASSERT_TRUE (Mock::VerifyAndClearExpectations (&Io));
  }
}

// Busy sessions and zero register configurations are rejected before IO.
TEST_F (KcsRecoveryTest, Reset_BusyOrUnconfigured_ReportsUnavailableWithoutIo) {
  MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  AdditionalStatus = 0x12345678;

  mSession.TransportBusy = TRUE;
  EXPECT_EQ (KcsTransportReset (&mSession.Token, &AdditionalStatus), EFI_NOT_READY);
  EXPECT_EQ (AdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
  EXPECT_TRUE (mSession.TransportBusy);
  mSession.TransportBusy = FALSE;

  for (BOOLEAN Mmio : { FALSE, TRUE }) {
    mHardware.MemoryMap                    = Mmio;
    mHardware.IoCommandAddress.IoAddress32 = 0;
    AdditionalStatus                       = 0x12345678;
    EXPECT_EQ (KcsTransportReset (&mSession.Token, &AdditionalStatus), EFI_NOT_READY);
    EXPECT_EQ (AdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
    EXPECT_FALSE (mSession.TransportBusy);
    EXPECT_EQ (mOwner, &mSession);
  }
}

// Initial recovery must happen before the provider's healthy status check.
TEST_F (KcsRecoveryTest, Init_StaleState_RecoversBeforeHealthyStatus) {
  InSequence                                    Ordered;
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO     Config = mHardware;
  MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo;
  MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS     AdditionalStatus = 0x12345678;

  HardwareInfo.Kcs = &Config;
  ExpectScript (AbortScript (0x80));
  EXPECT_EQ (KcsTransportInit (&mSession.Token, HardwareInfo), EFI_SUCCESS);
  EXPECT_EQ (CompareMem (&mHardware, &Config, sizeof (Config)), 0);
  EXPECT_FALSE (mSession.TransportBusy);
  EXPECT_CALL (Io, IoRead8 (Eq (static_cast<UINTN> (0xCA3)))).WillOnce (Return (0));
  EXPECT_EQ (KcsTransportStatus (&mSession.Token, &AdditionalStatus), EFI_SUCCESS);
  EXPECT_EQ (AdditionalStatus, 0u);
  EXPECT_EQ (mOwner, &mSession);
}

// Default addresses are set before recovery; no false success on an FF port.
TEST_F (KcsRecoveryTest, Init_DefaultAddresses_PropagatesRecoveryFailure) {
  InSequence                                    Ordered;
  MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo = { 0 };

  ZeroMem (&mHardware, sizeof (mHardware));
  ExpectScript (
  {
    { 'r', 0xCA3, 0xFF }
  }
    );
  EXPECT_EQ (KcsTransportInit (&mSession.Token, HardwareInfo), EFI_DEVICE_ERROR);
  EXPECT_EQ (mHardware.MemoryMap, FALSE);
  EXPECT_EQ (mHardware.IoBaseAddress.IoAddress16, 0xCA2);
  EXPECT_EQ (mHardware.IoDataInAddress.IoAddress16, 0xCA2);
  EXPECT_EQ (mHardware.IoDataOutAddress.IoAddress16, 0xCA2);
  EXPECT_EQ (mHardware.IoCommandAddress.IoAddress16, 0xCA3);
  EXPECT_EQ (mHardware.IoStatusAddress.IoAddress16, 0xCA3);
  EXPECT_FALSE (mSession.TransportBusy);
  EXPECT_EQ (mOwner, &mSession);
}

// The public helper must neither fall back to a second reset nor mask failures.
TEST_F (KcsRecoveryTest, HelperInit_Kcs_PerformsOneRecoveryAndPropagatesOutcome) {
  MANAGEABILITY_TRANSPORT                       Transport    = { 0 };
  MANAGEABILITY_TRANSPORT_FUNCTION_V1_0         Functions    = { 0 };
  MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo = { 0 };
  MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS     AdditionalStatus;

  Functions.TransportInit                       = KcsTransportInit;
  Functions.TransportReset                      = KcsTransportReset;
  Functions.TransportStatus                     = KcsTransportStatus;
  Transport.ManageabilityTransportSpecification = &gManageabilityTransportKcsGuid;
  Transport.Function.Version1_0                 = &Functions;
  mSession.Token.Transport                      = &Transport;

  {
    InSequence  Ordered;
    AdditionalStatus = 0x12345678;
    ExpectScript (AbortScript (0x80));
    EXPECT_EQ (HelperInitManageabilityTransport (&mSession.Token, HardwareInfo, &AdditionalStatus), EFI_SUCCESS);
    EXPECT_EQ (AdditionalStatus, 0u);
    EXPECT_FALSE (mSession.TransportBusy);
    EXPECT_EQ (mOwner, &mSession);
  }

  ASSERT_TRUE (Mock::VerifyAndClearExpectations (&Io));
  {
    InSequence  Ordered;
    AdditionalStatus = 0x12345678;
    ExpectScript (
    {
      { 'r', 0xCA3, 0xFF }
    }
      );
    EXPECT_EQ (HelperInitManageabilityTransport (&mSession.Token, HardwareInfo, &AdditionalStatus), EFI_DEVICE_ERROR);
    EXPECT_EQ (AdditionalStatus, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE);
    EXPECT_FALSE (mSession.TransportBusy);
    EXPECT_EQ (mOwner, &mSession);
    EXPECT_EQ (mSession.Token.Transport, &Transport);
  }
}

// A wait matches even at zero remaining budget; exhaustion never adds a delay.
TEST_F (KcsRecoveryTest, Wait_ZeroBudget_ObservesOnceAndInitializesOutputs) {
  UINT64  Budget    = 0;
  UINT8   RawStatus = 0;

  EXPECT_CALL (Io, IoRead8 (Eq (static_cast<UINTN> (0xCA3)))).WillOnce (Return (0x80));
  EXPECT_EQ (KcsWaitForStatus (&mHardware, 2, 0, FALSE, &Budget, &RawStatus), EFI_SUCCESS);
  EXPECT_EQ (Budget, 0u);
  EXPECT_EQ (RawStatus, 0x80);
  EXPECT_CALL (Io, IoRead8 (Eq (static_cast<UINTN> (0xCA3)))).WillOnce (Return (0x82));
  EXPECT_EQ (KcsWaitForStatus (&mHardware, 2, 0, FALSE, &Budget, &RawStatus), EFI_TIMEOUT);
  EXPECT_EQ (Budget, 0u);
  EXPECT_EQ (RawStatus, 0x82);
}

// Invalid pointers initialize the provided raw output and do not touch IO.
TEST_F (KcsRecoveryTest, Wait_InvalidArguments_InitializesRawStatusWithoutIo) {
  UINT64  Budget    = 2500;
  UINT8   RawStatus = 0;

  EXPECT_EQ (KcsWaitForStatus (NULL, 2, 0, FALSE, &Budget, &RawStatus), EFI_INVALID_PARAMETER);
  EXPECT_EQ (RawStatus, 0xFF);
  EXPECT_EQ (Budget, 2500u);
  RawStatus = 0;
  EXPECT_EQ (KcsWaitForStatus (&mHardware, 2, 0, FALSE, NULL, &RawStatus), EFI_INVALID_PARAMETER);
  EXPECT_EQ (RawStatus, 0xFF);
  EXPECT_EQ (KcsWaitForStatus (&mHardware, 2, 0, FALSE, &Budget, NULL), EFI_INVALID_PARAMETER);
  EXPECT_EQ (Budget, 2500u);
}

int
main (
  int   argc,
  char  *argv[]
  )
{
  InitGoogleTest (&argc, argv);
  return RUN_ALL_TESTS ();
}
