/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef HWS_DIAGNOSTICS_H
#define HWS_DIAGNOSTICS_H
#include <linux/types.h>
#define HWS_PRO_HCFG  1u
#define HWS_PRO_H10P  2u
#define HWS_PRO_TAL1 16u
/* Internal capture counters and event history. Times in 100 ns. */
struct HWS_CAPTURE_BANK_DIAGNOSTICS {
    __u32 ExpectedBytes, Owner, SoftwareSequence;
    __u32 Ready, Result, ActualBytes, HardwareSequence;
};

struct HWS_CAPTURE_DIAGNOSTICS {
    __aligned_u64 SampleTime, StartId, LastClaim, LastSubmit, FaultTime, RejectTime;
    __u32 Size, Version, Bus, Device, Function, VendorId, DeviceId;
    __u32 FpgaRelease, DriverRevision, Width, Height, FrameBytes, NoVideo, Accept;
    __u32 VideoInterrupts, Claimed, Submitted, LastFourCC, WorkerQueued, SoftwareErrors;
    __u32 FaultHardwareError, FaultLink, FaultSoftwareErrors;
    __u32 RejectChannel, RejectBank, RejectResult, RejectExpected, RejectActual, RejectSequence, RejectCookieMismatch;
    __u32 MmioValid, EngineControl, InterruptPending, HardwareError, Link, VideoChannelCount;
    __u32 HardwareDone, HardwareDrops, HardwareWritten;
    __u32 AbortValid, AbortSequence, AbortReason, AbortWritten, AbortRemaining, AbortFifoWords, AbortLive;
    struct HWS_CAPTURE_BANK_DIAGNOSTICS Banks[4][2];
};

struct HWS_CAPTURE_DIAGNOSTICS_V2 {
    struct HWS_CAPTURE_DIAGNOSTICS Base;
    __aligned_u64 LastRecoveryAttempt, FirstRecoveredClaim;
    __u32 Quarantined, RunningVideoPins, RecoveryAttempts, RecoveryLastStatus;
    __u32 RecoveryLastAutomatic, RecoveryConsecutiveFailures;
};

struct HWS_CAPTURE_DIAGNOSTICS_V3 {
    struct HWS_CAPTURE_DIAGNOSTICS_V2 Recovery;
    __u32 RequestedAudioMask, AudioPeriods[2], DroppedAudioPeriods;
};

enum HWS_CAPTURE_EVENT_KIND {
    HwsEventRejectedCompletion = 1, HwsEventRequeueFailed, HwsEventHealthStop,
    HwsEventQuarantine, HwsEventVideoStall, HwsEventAudioStall, HwsEventAudioBacklog,
    HwsEventRecovery, HwsEventFirstRecoveredFrame, HwsEventDeviceLost,
    HwsEventInputChanged, HwsEventVideoOutputStall, HwsEventDmaGate
};
struct HWS_CAPTURE_EVENT {
    __aligned_u64 Time100ns;
    __u32 Kind, Subject, A, B, C, D;
};
#define HWS_CAPTURE_EVENT_COUNT 15u
struct HWS_CAPTURE_EVENT_REPORT {
    __u32 Size, Version, Count, Total;
    struct HWS_CAPTURE_EVENT Events[HWS_CAPTURE_EVENT_COUNT];
};

#endif
