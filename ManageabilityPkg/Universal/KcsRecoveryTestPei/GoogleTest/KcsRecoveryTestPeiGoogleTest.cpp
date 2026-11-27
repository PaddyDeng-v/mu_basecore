/** @file
  Host behavior tests for the controlled KCS fault injector and its PEIM entry.

  Copyright (c) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/GoogleTestLib.h>
#include <Library/FunctionMockLib.h>
#include <GoogleTest/Library/MockIoLib.h>
#include <GoogleTest/Library/MockTimerLib.h>
#include <GoogleTest/Library/MockMemoryAllocationLib.h>
#include <vector>

extern "C" {
  #include <PiPei.h>
  #include <Library/BaseMemoryLib.h>
  #include <Library/IpmiPlatformInitLib.h>
  #include <Library/PcdLib.h>
  #include "../KcsRecoveryTestPei.h"
  #include "../../../Library/ManageabilityTransportKcsLib/ManageabilityTransportKcs.h"
}

using namespace testing;

// Do not write a const AutoGen PCD or broaden its DEC type. Only the injector
// mode read uses fixture-owned storage; the timeout and address PCDs stay real.
STATIC UINT8  mTestMode;

extern "C" {
  #undef _PCD_GET_MODE_8_PcdKcsRecoveryTestMode
  #define _PCD_GET_MODE_8_PcdKcsRecoveryTestMode  mTestMode
  #include "../KcsRecoveryTestPei.c"
}

struct MockInjectorPlatform {
  MOCK_INTERFACE_DECLARATION (MockInjectorPlatform);

  MOCK_FUNCTION_DECLARATION (
    EFI_STATUS,
    IpmiPlatformInitialize,
    ()
    );

  MOCK_FUNCTION_DECLARATION (
    EFI_STATUS,
    InjectorCleanupReset,
    (IN MANAGEABILITY_TRANSPORT_TOKEN               *Token,
     OUT MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  *AdditionalStatus)
    );
};

MOCK_INTERFACE_DEFINITION (MockInjectorPlatform);
MOCK_FUNCTION_DEFINITION (MockInjectorPlatform, IpmiPlatformInitialize, 0, EFIAPI);
MOCK_FUNCTION_DEFINITION (MockInjectorPlatform, InjectorCleanupReset, 2, EFIAPI);

STATIC MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  mHardware;
STATIC MANAGEABILITY_TRANSPORT_KCS                mSession;
STATIC MANAGEABILITY_TRANSPORT                    mTransport;
STATIC MANAGEABILITY_TRANSPORT_FUNCTION_V1_0      mFunctions;
STATIC MANAGEABILITY_TRANSPORT_KCS                *mOwner;
STATIC BOOLEAN                                    mHardwareAvailable;
STATIC EFI_STATUS                                 mDetachStatus;
STATIC UINTN                                      mAttachCount;
STATIC UINTN                                      mDetachCount;
STATIC UINT8                                      mLastObservedStatus;

// Substitute the phase-local owner storage only. Acquisition, initialization,
// token validation, polling, register access and release use production code.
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
  if (SessionToken == NULL) {
    ++mDetachCount;
    EXPECT_EQ (mOwner, &mSession);
    EXPECT_FALSE (mSession.TransportBusy);
    if (EFI_ERROR (mDetachStatus)) {
      return mDetachStatus;
    }
  } else {
    ++mAttachCount;
    EXPECT_EQ (mOwner, nullptr);
    EXPECT_EQ (SessionToken, &mSession);
    EXPECT_FALSE (SessionToken->TransportBusy);
    EXPECT_EQ (SessionToken->Token.ManageabilityProtocolSpecification, &gManageabilityProtocolIpmiGuid);
    EXPECT_EQ (SessionToken->Token.Transport, &mTransport);
    EXPECT_EQ (mTransport.Function.Version1_0, &mFunctions);
    // Observe only the entry's separate cleanup call. Healthy preflight calls
    // the real KcsTransportReset directly, not this vtable callback.
    mFunctions.TransportReset = InjectorCleanupReset;
  }

  mOwner = SessionToken;
  return EFI_SUCCESS;
}

struct InjectorRegisterOperation {
  char     Kind;
  UINTN    Address;
  UINT8    Value;
};

typedef std::vector<InjectorRegisterOperation> InjectorRegisterScript;

class KcsRecoveryInjectorTest : public Test {
protected:
  StrictMock<MockIoLib> Io;
  StrictMock<MockTimerLib> Timer;
  StrictMock<MockMemoryAllocationLib> Memory;
  StrictMock<MockInjectorPlatform> Platform;
  Sequence Calls;

  void
  SetUp (
    ) override
  {
    ZeroMem (&mHardware, sizeof (mHardware));
    ZeroMem (&mSession, sizeof (mSession));
    ZeroMem (&mTransport, sizeof (mTransport));
    ZeroMem (&mFunctions, sizeof (mFunctions));
    mHardware.IoBaseAddress.IoAddress16               = 0xCA2;
    mHardware.IoDataInAddress.IoAddress16             = 0xCA2;
    mHardware.IoDataOutAddress.IoAddress16            = 0xCA2;
    mHardware.IoCommandAddress.IoAddress16            = 0xCA3;
    mHardware.IoStatusAddress.IoAddress16             = 0xCA3;
    mSession.Signature                                = MANAGEABILITY_TRANSPORT_KCS_SIGNATURE;
    mSession.Token.ManageabilityProtocolSpecification = &gManageabilityProtocolIpmiGuid;
    mSession.Token.Transport                          = &mTransport;
    mTransport.ManageabilityTransportSpecification    = &gManageabilityTransportKcsGuid;
    mTransport.Function.Version1_0                    = &mFunctions;
    mFunctions.TransportReset                         = InjectorCleanupReset;
    mOwner                                            = &mSession;
    mHardwareAvailable                                = TRUE;
    mDetachStatus                                     = EFI_SUCCESS;
    mAttachCount                                      = 0;
    mDetachCount                                      = 0;
    mLastObservedStatus                               = 0xA5;
    mTestMode                                         = 0;
  }

  void
  TearDown (
    ) override
  {
    // Mock allocations point to fixture storage; never free or abort on behalf
    // of the injector. Reset the test-only owner after all result assertions.
    mOwner = NULL;
  }

  VOID
  UseMmio (
    VOID
    )
  {
    mHardware.MemoryMap                    = TRUE;
    mHardware.IoBaseAddress.IoAddress32    = 0xFEDCBA02;
    mHardware.IoDataInAddress.IoAddress32  = 0xFEDCBA02;
    mHardware.IoDataOutAddress.IoAddress32 = 0xFEDCBA02;
    mHardware.IoCommandAddress.IoAddress32 = 0xFEDCBA03;
    mHardware.IoStatusAddress.IoAddress32  = 0xFEDCBA03;
  }

  // Literal wire bytes are independent of the production command constants.
  // No abort, READ acknowledgement or other IPMI command is in these scripts.
  InjectorRegisterScript
  InjectionScript (
    UINT8    Mode,
    BOOLEAN  Dummy = FALSE
    )
  {
    UINTN                   StatusAddress = mHardware.MemoryMap ? 0xFEDCBA03 : 0xCA3;
    UINTN                   DataAddress   = mHardware.MemoryMap ? 0xFEDCBA02 : 0xCA2;
    InjectorRegisterScript  Script        = {
      { 'r', StatusAddress, 0    },
      { 'w', StatusAddress, 0x61 }
    };

    auto  WriteReady = [&] () {
                         Script.push_back ({ 'r', StatusAddress, Dummy ? UINT8 (0x81) : UINT8 (0x80) });
                         if (Dummy) {
                           Script.push_back ({ 'r', DataAddress, 0 });
                         }

                         Script.push_back ({ 'r', StatusAddress, 0x80 });
                       };

    WriteReady ();
    Script.push_back ({ 'w', DataAddress, 0x18 });
    WriteReady ();
    if (Mode == 2) {
      Script.push_back ({ 'w', StatusAddress, 0x62 });
      WriteReady ();
      Script.push_back ({ 'w', DataAddress, 0x01 });
      Script.push_back ({ 'r', StatusAddress, 0x41 });
    }

    return Script;
  }

  VOID
  ExpectScript (
    CONST InjectorRegisterScript  &Script
    )
  {
    for (auto Operation : Script) {
      if (Operation.Kind == 'd') {
        EXPECT_CALL (Timer, MicroSecondDelay (Eq (Operation.Address)))
          .InSequence (Calls)
          .WillOnce (
             Invoke (
               [Operation] (UINTN) -> UINTN {
          EXPECT_EQ (mOwner, &mSession);
          EXPECT_TRUE (mSession.TransportBusy);
          return Operation.Address;
        }
               )
             );
      } else if (Operation.Kind == 'r') {
        auto  Read = [Operation] (UINTN) -> UINT8 {
                       EXPECT_EQ (mOwner, &mSession);
                       EXPECT_TRUE (mSession.TransportBusy);
                       if ((Operation.Address == 0xCA3) || (Operation.Address == 0xFEDCBA03)) {
                         mLastObservedStatus = Operation.Value;
                       }

                       return Operation.Value;
                     };
        if (mHardware.MemoryMap) {
          EXPECT_CALL (Io, MmioRead8 (Eq (Operation.Address))).InSequence (Calls).WillOnce (Invoke (Read));
        } else {
          EXPECT_CALL (Io, IoRead8 (Eq (Operation.Address))).InSequence (Calls).WillOnce (Invoke (Read));
        }
      } else {
        auto  Write = [Operation] (UINTN, UINT8) -> UINT8 {
                        EXPECT_EQ (mOwner, &mSession);
                        EXPECT_TRUE (mSession.TransportBusy);
                        return Operation.Value;
                      };
        if (mHardware.MemoryMap) {
          EXPECT_CALL (Io, MmioWrite8 (Eq (Operation.Address), Eq (Operation.Value)))
            .InSequence (Calls).WillOnce (Invoke (Write));
        } else {
          EXPECT_CALL (Io, IoWrite8 (Eq (Operation.Address), Eq (Operation.Value)))
            .InSequence (Calls).WillOnce (Invoke (Write));
        }
      }
    }
  }

  // Stop at a specific status poll, proving that later writes/drains do not
  // happen after an error. Dummy reads do not count as status polls.
  VOID
  ExpectPollFailure (
    UINT8    Mode,
    UINTN    PollIndex,
    UINT8    RawStatus,
    BOOLEAN  Dummy = FALSE
    )
  {
    InjectorRegisterScript  Script = InjectionScript (Mode, Dummy);
    UINTN                   Index  = 0;

    for (UINTN Position = 0; Position < Script.size (); ++Position) {
      if ((Script[Position].Kind == 'r') &&
          ((Script[Position].Address == 0xCA3) || (Script[Position].Address == 0xFEDCBA03)))
      {
        if (Index++ == PollIndex) {
          Script[Position].Value = RawStatus;
          Script.resize (Position + 1);
          ExpectScript (Script);
          return;
        }
      }
    }

    FAIL () << "Invalid injector status-poll index";
  }

  VOID
  CheckDirectResult (
    UINT8                                      Mode,
    EFI_STATUS                                 ExpectedStatus,
    UINT8                                      ExpectedRaw,
    MANAGEABILITY_TRANSPORT_TOKEN              *Token,
    MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  *HardwareInfo
    )
  {
    UINT8                                      RawStatus      = 0xA5;
    MANAGEABILITY_TRANSPORT_KCS                BeforeSession  = mSession;
    MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  BeforeHardware = mHardware;

    EXPECT_EQ (KcsRecoveryInjectFault (Token, HardwareInfo, Mode, &RawStatus), ExpectedStatus);
    EXPECT_EQ (RawStatus, ExpectedRaw);
    EXPECT_EQ (CompareMem (&mSession, &BeforeSession, sizeof (mSession)), 0);
    EXPECT_EQ (CompareMem (&mHardware, &BeforeHardware, sizeof (mHardware)), 0);
    EXPECT_EQ (mAttachCount, 0u);
    EXPECT_EQ (mDetachCount, 0u);
  }

  VOID
  CheckInjection (
    UINT8       Mode,
    EFI_STATUS  ExpectedStatus,
    UINT8       ExpectedRaw
    )
  {
    MANAGEABILITY_TRANSPORT_KCS  *BeforeOwner = mOwner;

    CheckDirectResult (Mode, ExpectedStatus, ExpectedRaw, &mSession.Token, &mHardware);
    EXPECT_EQ (mOwner, BeforeOwner);
  }

  VOID
  BeginEntry (
    UINT8  Mode
    )
  {
    mTestMode = Mode;
    mOwner    = NULL;
    ZeroMem (&mSession, sizeof (mSession));
    ZeroMem (&mTransport, sizeof (mTransport));
    ZeroMem (&mFunctions, sizeof (mFunctions));
  }

  VOID
  ExpectPlatform (
    EFI_STATUS  Status = EFI_SUCCESS
    )
  {
    EXPECT_CALL (Platform, IpmiPlatformInitialize ())
      .InSequence (Calls)
      .WillOnce (
         Invoke (
           [Status] () -> EFI_STATUS {
      EXPECT_EQ (mOwner, nullptr);
      EXPECT_FALSE (mSession.TransportBusy);
      return Status;
    }
           )
         );
  }

  VOID
  ExpectAcquisition (
    VOID
    )
  {
    EXPECT_CALL (Memory, AllocateZeroPool (Eq (sizeof (MANAGEABILITY_TRANSPORT_KCS))))
      .InSequence (Calls).WillOnce (Return (static_cast<VOID *> (&mSession)));
    EXPECT_CALL (Memory, AllocateZeroPool (Eq (sizeof (MANAGEABILITY_TRANSPORT))))
      .InSequence (Calls).WillOnce (Return (static_cast<VOID *> (&mTransport)));
    EXPECT_CALL (Memory, AllocateZeroPool (Eq (sizeof (MANAGEABILITY_TRANSPORT_FUNCTION_V1_0))))
      .InSequence (Calls).WillOnce (Return (static_cast<VOID *> (&mFunctions)));
  }

  VOID
  ExpectPreflight (
    VOID
    )
  {
    // Healthy initialization has no abort or IPMI command: two Idle polls.
    ExpectScript (
    {
      { 'r', 0xCA3, 0 }, { 'r', 0xCA3, 0 }
    }
      );
  }

  VOID
  ExpectRelease (
    VOID
    )
  {
    for (VOID *Buffer : { static_cast<VOID *> (&mFunctions), static_cast<VOID *> (&mTransport), static_cast<VOID *> (&mSession) }) {
      EXPECT_CALL (Memory, FreePool (Eq (Buffer))).InSequence (Calls).WillOnce (
                                                                        Invoke (
                                                                          [] (VOID *) {
        EXPECT_EQ (mOwner, nullptr);
        EXPECT_FALSE (mSession.TransportBusy);
      }
                                                                          )
                                                                        );
    }
  }

  VOID
  ExpectFailedInjectionCleanup (
    EFI_STATUS                                 Status,
    MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  AdditionalStatus
    )
  {
    EXPECT_CALL (Platform, InjectorCleanupReset (Eq (&mSession.Token), NotNull ()))
      .InSequence (Calls).WillOnce (
                            Invoke (
                              [Status, AdditionalStatus] (
                                                          MANAGEABILITY_TRANSPORT_TOKEN *,
                                                          MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS *Output
                              ) -> EFI_STATUS {
      EXPECT_EQ (mOwner, &mSession);
      EXPECT_FALSE (mSession.TransportBusy);
      *Output = AdditionalStatus;
      EXPECT_EQ (*Output, AdditionalStatus);
      return Status;
    }
                              )
                            );
  }

  VOID
  CheckEntryResult (
    EFI_STATUS  ExpectedStatus,
    UINTN       ExpectedAttach,
    UINTN       ExpectedDetach,
    BOOLEAN     Released,
    UINT8       LastRaw
    )
  {
    EXPECT_EQ (KcsRecoveryTestPeiEntry (NULL, NULL), ExpectedStatus);
    EXPECT_EQ (mOwner, Released ? nullptr : &mSession);
    EXPECT_FALSE (mSession.TransportBusy);
    EXPECT_EQ (mAttachCount, ExpectedAttach);
    EXPECT_EQ (mDetachCount, ExpectedDetach);
    EXPECT_EQ (mLastObservedStatus, LastRaw);
    if (ExpectedAttach != 0) {
      EXPECT_EQ (mSession.Signature, UINTN (MANAGEABILITY_TRANSPORT_KCS_SIGNATURE));
      EXPECT_EQ (mSession.Token.Transport, &mTransport);
      EXPECT_EQ (mSession.Token.ManageabilityProtocolSpecification, &gManageabilityProtocolIpmiGuid);
      EXPECT_EQ (mTransport.Function.Version1_0, &mFunctions);
    }
  }
};

// Invalid calls initialize the output but perform no IO or ownership changes.
TEST_F (KcsRecoveryInjectorTest, Injector_NullOutput_RejectsWithoutChangingSession) {
  MANAGEABILITY_TRANSPORT_KCS                Before         = mSession;
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  BeforeHardware = mHardware;

  EXPECT_EQ (KcsRecoveryInjectFault (&mSession.Token, &mHardware, 1, NULL), EFI_INVALID_PARAMETER);
  EXPECT_EQ (CompareMem (&mSession, &Before, sizeof (mSession)), 0);
  EXPECT_EQ (CompareMem (&mHardware, &BeforeHardware, sizeof (mHardware)), 0);
  EXPECT_EQ (mOwner, &mSession);
  EXPECT_EQ (mLastObservedStatus, 0xA5);
  EXPECT_EQ (mAttachCount, 0u);
  EXPECT_EQ (mDetachCount, 0u);
}

// A missing caller configuration must not touch even the status register.
TEST_F (KcsRecoveryInjectorTest, Injector_NullHardware_InitializesRawStatus) {
  CheckDirectResult (1, EFI_INVALID_PARAMETER, 0xFF, &mSession.Token, NULL);
  EXPECT_EQ (mOwner, &mSession);
}

// OFF is supported by entry, not by the fault injection helper.
TEST_F (KcsRecoveryInjectorTest, Injector_OffMode_RejectsWithoutIo) {
  CheckInjection (0, EFI_INVALID_PARAMETER, 0xFF);
}

// Unsupported nonzero modes must not fall through to a transfer.
TEST_F (KcsRecoveryInjectorTest, Injector_InvalidMode_RejectsWithoutIo) {
  CheckInjection (3, EFI_INVALID_PARAMETER, 0xFF);
}

// The helper must safely reject an absent transport token.
TEST_F (KcsRecoveryInjectorTest, Injector_NullToken_InitializesRawStatus) {
  CheckDirectResult (1, EFI_INVALID_PARAMETER, 0xFF, NULL, &mHardware);
  EXPECT_EQ (mOwner, &mSession);
}

// An arbitrary token pointer is compared with the owner without dereference.
TEST_F (KcsRecoveryInjectorTest, Injector_ForeignToken_RejectsWithoutDereference) {
  CheckDirectResult (
    1,
    EFI_INVALID_PARAMETER,
    0xFF,
    reinterpret_cast<MANAGEABILITY_TRANSPORT_TOKEN *> (UINTN (0x1234)),
    &mHardware
    );
  EXPECT_EQ (mOwner, &mSession);
}

// A previously owned token is invalid after ownership is lost.
TEST_F (KcsRecoveryInjectorTest, Injector_UnownedToken_RejectsWithoutIo) {
  mOwner = NULL;
  CheckInjection (1, EFI_INVALID_PARAMETER, 0xFF);
}

// Identical register contents do not authorize a foreign configuration pointer.
TEST_F (KcsRecoveryInjectorTest, Injector_CopiedConfiguration_RejectsForeignPointer) {
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  Copy = mHardware;

  CheckDirectResult (1, EFI_INVALID_PARAMETER, 0xFF, &mSession.Token, &Copy);
  EXPECT_EQ (CompareMem (&Copy, &mHardware, sizeof (Copy)), 0);
  EXPECT_EQ (mOwner, &mSession);
}

// An unavailable current backend must not accept an older hardware pointer.
TEST_F (KcsRecoveryInjectorTest, Injector_MissingBackend_RejectsStaleConfiguration) {
  mHardwareAvailable = FALSE;
  CheckInjection (2, EFI_INVALID_PARAMETER, 0xFF);
}

// Reject concurrent use without clearing the other operation's busy guard.
TEST_F (KcsRecoveryInjectorTest, Injector_BusyOwner_PreservesBusyAndRawFailureState) {
  mSession.TransportBusy = TRUE;
  CheckInjection (1, EFI_NOT_READY, 0xFF);
  EXPECT_TRUE (mSession.TransportBusy);
}

// Partial Write sends only WRITE_START and APP NetFn/LUN, then leaves Write.
TEST_F (KcsRecoveryInjectorTest, Injector_Write_StopsBeforeWriteEndAndCommand) {
  ExpectScript (InjectionScript (1));
  CheckInjection (1, EFI_SUCCESS, 0x80);
}

// Optional Write-state dummy bytes may be drained, but nothing else is read.
TEST_F (KcsRecoveryInjectorTest, Injector_Write_DrainsOnlyWriteDummyBytes) {
  ExpectScript (InjectionScript (1, TRUE));
  CheckInjection (1, EFI_SUCCESS, 0x80);
}

// Read submits exactly Get Device ID and leaves its first response unread.
TEST_F (KcsRecoveryInjectorTest, Injector_Read_LeavesObfResponseUnread) {
  ExpectScript (InjectionScript (2));
  CheckInjection (2, EFI_SUCCESS, 0x41);
}

// Drain each optional Write dummy, including the one after WRITE_END.
TEST_F (KcsRecoveryInjectorTest, Injector_Read_DrainsWriteDummiesNotResponse) {
  ExpectScript (InjectionScript (2, TRUE));
  CheckInjection (2, EFI_SUCCESS, 0x41);
}

// Memory-mapped Write uses the initialized backend addresses, not IO ports.
TEST_F (KcsRecoveryInjectorTest, Injector_MmioWrite_UsesOnlyConfiguredRegisters) {
  UseMmio ();
  ExpectScript (InjectionScript (1, TRUE));
  CheckInjection (1, EFI_SUCCESS, 0x80);
}

// Memory-mapped Read must also stop before response consumption or abort.
TEST_F (KcsRecoveryInjectorTest, Injector_MmioRead_LeavesFirstResponseUnread) {
  UseMmio ();
  ExpectScript (InjectionScript (2, TRUE));
  CheckInjection (2, EFI_SUCCESS, 0x41);
}

// Non-state status bits are preserved in RawStatus, not normalized away.
TEST_F (KcsRecoveryInjectorTest, Injector_Read_PreservesRawStatusExtraBits) {
  InjectorRegisterScript  Script = InjectionScript (2);

  Script.back ().Value = 0x45;
  ExpectScript (Script);
  CheckInjection (2, EFI_SUCCESS, 0x45);
}

// Inaccessible registers fail immediately and do not begin a transfer.
TEST_F (KcsRecoveryInjectorTest, Injector_InaccessibleInitialStatus_DoesNotWriteStart) {
  ExpectPollFailure (1, 0, 0xFF);
  CheckInjection (1, EFI_DEVICE_ERROR, 0xFF);
}

// Initial Error state is rejected without trying an abort.
TEST_F (KcsRecoveryInjectorTest, Injector_InitialError_DoesNotAbortOrRelease) {
  ExpectPollFailure (2, 0, 0xC0);
  CheckInjection (2, EFI_DEVICE_ERROR, 0xC0);
}

// Failure to enter Write after WRITE_START prevents the NetFn byte.
TEST_F (KcsRecoveryInjectorTest, Injector_WriteStartStateError_StopsBeforeNetFn) {
  ExpectPollFailure (2, 1, 0xC0);
  CheckInjection (2, EFI_DEVICE_ERROR, 0xC0);
}

// A drained dummy does not mask a failure of the second Write-ready check.
TEST_F (KcsRecoveryInjectorTest, Injector_WriteStartFlagsError_StopsAfterDummy) {
  ExpectPollFailure (2, 2, 0xFF, TRUE);
  CheckInjection (2, EFI_DEVICE_ERROR, 0xFF);
}

// The partial-Write mode still reports failure after submitting NetFn.
TEST_F (KcsRecoveryInjectorTest, Injector_WriteNetFnStateError_ReturnsFailureNotSuccess) {
  ExpectPollFailure (1, 3, 0xC0);
  CheckInjection (1, EFI_DEVICE_ERROR, 0xC0);
}

// Read must not issue WRITE_END if the NetFn ready check fails.
TEST_F (KcsRecoveryInjectorTest, Injector_ReadNetFnFlagsError_StopsBeforeWriteEnd) {
  ExpectPollFailure (2, 4, 0xFF, TRUE);
  CheckInjection (2, EFI_DEVICE_ERROR, 0xFF);
}

// Error after WRITE_END must prevent sending the command byte.
TEST_F (KcsRecoveryInjectorTest, Injector_WriteEndStateError_DoesNotSendCommand) {
  ExpectPollFailure (2, 5, 0xC0);
  CheckInjection (2, EFI_DEVICE_ERROR, 0xC0);
}

// The second WRITE_END ready check is independently required.
TEST_F (KcsRecoveryInjectorTest, Injector_WriteEndFlagsError_DoesNotSendCommand) {
  ExpectPollFailure (2, 6, 0xFF, TRUE);
  CheckInjection (2, EFI_DEVICE_ERROR, 0xFF);
}

// Failed final Read verification leaves response and session cleanup to caller.
TEST_F (KcsRecoveryInjectorTest, Injector_ReadStateError_DoesNotConsumeOrCleanup) {
  ExpectPollFailure (2, 7, 0xC0);
  CheckInjection (2, EFI_DEVICE_ERROR, 0xC0);
}

// One shared timeout budget spans Idle, Write-state and flag settling.
TEST_F (KcsRecoveryInjectorTest, Injector_SharedBudget_ExpiresBeforeNetFn) {
  ExpectScript (
  {
    { 'r', 0xCA3, 2 }, { 'd', 1000, 0 }, { 'r', 0xCA3, 0 },
    { 'w', 0xCA3, 0x61 },
    { 'r', 0xCA3, 0x82 }, { 'd', 1000, 0 }, { 'r', 0xCA3, 0x81 },
    { 'r', 0xCA2, 0 },
    { 'r', 0xCA3, 0x81 }, { 'd', 500, 0 }, { 'r', 0xCA3, 0x81 }
  }
    );
  CheckInjection (2, EFI_TIMEOUT, 0x81);
}

// OBF alone is not enough: final Read must wait until IBF is clear.
TEST_F (KcsRecoveryInjectorTest, Injector_ReadIbfSettles_LeavesResponseUnread) {
  InjectorRegisterScript  Script = InjectionScript (2);

  Script.back ().Value = 0x43;
  Script.push_back ({ 'd', 1000, 0 });
  Script.push_back ({ 'r', 0xCA3, 0x41 });
  ExpectScript (Script);
  CheckInjection (2, EFI_SUCCESS, 0x41);
}

// Read without OBF exhausts its bounded budget without reading the data port.
TEST_F (KcsRecoveryInjectorTest, Injector_ReadWithoutObf_TimesOutWithoutResponseRead) {
  InjectorRegisterScript  Script = InjectionScript (2);

  Script.back ().Value = 0x40;
  for (UINTN Delay : { 1000u, 1000u, 500u }) {
    Script.push_back ({ 'd', Delay, 0 });
    Script.push_back ({ 'r', 0xCA3, 0x40 });
  }

  ExpectScript (Script);
  CheckInjection (2, EFI_TIMEOUT, 0x40);
}

// OFF entry must neither prepare the platform nor acquire a session.
TEST_F (KcsRecoveryInjectorTest, Entry_Disabled_ReturnsUnsupportedWithoutIo) {
  MANAGEABILITY_TRANSPORT_KCS_HARDWARE_INFO  Before = mHardware;

  BeginEntry (0);
  CheckEntryResult (EFI_UNSUPPORTED, 0, 0, TRUE, 0xA5);
  EXPECT_EQ (CompareMem (&mHardware, &Before, sizeof (mHardware)), 0);
  EXPECT_EQ (mSession.Token.Transport, nullptr);
}

// A nonzero invalid mode is also inert.
TEST_F (KcsRecoveryInjectorTest, Entry_InvalidMode_DoesNotPrepareOrAcquire) {
  BeginEntry (3);
  CheckEntryResult (EFI_UNSUPPORTED, 0, 0, TRUE, 0xA5);
  EXPECT_EQ (mSession.Token.Transport, nullptr);
}

// Platform failure stops before any allocation, preflight or injection.
TEST_F (KcsRecoveryInjectorTest, Entry_PlatformFailure_PropagatesWithoutSession) {
  BeginEntry (1);
  ExpectPlatform (EFI_DEVICE_ERROR);
  CheckEntryResult (EFI_DEVICE_ERROR, 0, 0, TRUE, 0xA5);
  EXPECT_EQ (mSession.Token.Transport, nullptr);
}

// Failed acquisition has no token to release and does not access registers.
TEST_F (KcsRecoveryInjectorTest, Entry_AcquisitionFailure_DoesNotInitializeOrRelease) {
  BeginEntry (2);
  ExpectPlatform ();
  EXPECT_CALL (Memory, AllocateZeroPool (Eq (sizeof (MANAGEABILITY_TRANSPORT_KCS))))
    .InSequence (Calls).WillOnce (Return (nullptr));
  CheckEntryResult (EFI_OUT_OF_RESOURCES, 0, 0, TRUE, 0xA5);
  EXPECT_EQ (mSession.Token.Transport, nullptr);
}

// Missing backend information fails healthy preflight, then releases ownership.
TEST_F (KcsRecoveryInjectorTest, Entry_MissingConfiguration_ReleasesWithoutInjectionCleanup) {
  BeginEntry (1);
  mHardwareAvailable = FALSE;
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectRelease ();
  CheckEntryResult (EFI_OUT_OF_RESOURCES, 1, 1, TRUE, 0xA5);
}

// Failed healthy preflight must not run the separate failed-injection cleanup.
TEST_F (KcsRecoveryInjectorTest, Entry_PreflightFailure_ReleasesWithoutInjection) {
  BeginEntry (2);
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectScript (
  {
    { 'r', 0xCA3, 0xFF }
  }
    );
  ExpectRelease ();
  CheckEntryResult (EFI_DEVICE_ERROR, 1, 1, TRUE, 0xFF);
}

// Entry success releases the local graph without resetting a partial Write.
TEST_F (KcsRecoveryInjectorTest, Entry_WriteSuccess_ReleasesWithoutCleaningFault) {
  BeginEntry (1);
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectPreflight ();
  ExpectScript (InjectionScript (1, TRUE));
  ExpectRelease ();
  CheckEntryResult (EFI_SUCCESS, 1, 1, TRUE, 0x80);
  EXPECT_FALSE (mHardware.MemoryMap);
  EXPECT_EQ (mHardware.IoStatusAddress.IoAddress16, 0xCA3);
  EXPECT_EQ (mHardware.IoDataInAddress.IoAddress16, 0xCA2);
}

// Read entry leaves the first response unread even after ownership release.
TEST_F (KcsRecoveryInjectorTest, Entry_ReadSuccess_ReleasesWithoutConsumingResponse) {
  BeginEntry (2);
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectPreflight ();
  ExpectScript (InjectionScript (2, TRUE));
  ExpectRelease ();
  CheckEntryResult (EFI_SUCCESS, 1, 1, TRUE, 0x41);
  EXPECT_EQ (mHardware.IoCommandAddress.IoAddress16, 0xCA3);
  EXPECT_EQ (mHardware.IoDataOutAddress.IoAddress16, 0xCA2);
}

// Failed partial injection gets exactly one explicit reset before release.
TEST_F (KcsRecoveryInjectorTest, Entry_InjectionFailure_CleansOnceAndPreservesOriginalStatus) {
  BeginEntry (2);
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectPreflight ();
  ExpectPollFailure (2, 4, 0xC0, TRUE);
  ExpectFailedInjectionCleanup (EFI_SUCCESS, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NO_ERRORS);
  ExpectRelease ();
  CheckEntryResult (EFI_DEVICE_ERROR, 1, 1, TRUE, 0xC0);
}

// Cleanup failure must not replace the original injection failure.
TEST_F (KcsRecoveryInjectorTest, Entry_CleanupFailure_PreservesInjectionErrorAndReleases) {
  BeginEntry (1);
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectPreflight ();
  ExpectPollFailure (1, 3, 0xC0);
  ExpectFailedInjectionCleanup (EFI_TIMEOUT, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_ERROR);
  ExpectRelease ();
  CheckEntryResult (EFI_DEVICE_ERROR, 1, 1, TRUE, 0xC0);
}

// Ownership-release error is returned, but a successfully injected fault is
// still not cleaned; the owner graph remains intact for a later retry.
TEST_F (KcsRecoveryInjectorTest, Entry_ReleaseFailure_PreservesFaultAndOwnedGraph) {
  BeginEntry (2);
  mDetachStatus = EFI_ACCESS_DENIED;
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectPreflight ();
  ExpectScript (InjectionScript (2));
  CheckEntryResult (EFI_ACCESS_DENIED, 1, 1, FALSE, 0x41);
  EXPECT_EQ (mFunctions.TransportReset, &InjectorCleanupReset);
}

// A release error takes precedence even after failed-injection cleanup.
TEST_F (KcsRecoveryInjectorTest, Entry_ReleaseFailureAfterInjectionError_ReturnsReleaseStatus) {
  BeginEntry (1);
  mDetachStatus = EFI_ACCESS_DENIED;
  ExpectPlatform ();
  ExpectAcquisition ();
  ExpectPreflight ();
  ExpectPollFailure (1, 1, 0xC0);
  ExpectFailedInjectionCleanup (EFI_DEVICE_ERROR, MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_ERROR);
  CheckEntryResult (EFI_ACCESS_DENIED, 1, 1, FALSE, 0xC0);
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
