/*++
    Device.c — PnP/power callbacks, resource parsing, interrupt + work items.

    Resource layout delivered by ACPI for \_SB.SP14.TSC1 (see DESIGN.md):
      _CRS order = SpiSerialBusV2, GpioInt, GpioIo.
    After translation that becomes: two CmResourceTypeConnection entries
    (SPB first, GPIO second — same order) and one CmResourceTypeInterrupt
    (the GpioInt line, routed through the TLMM GPIO controller).
--*/
#include "Ft3680.h"

/* GUID_CONSOLE_DISPLAY_STATE {6fe69556-704a-47a0-8f24-c28d936fda47}:
   0 = display off, 1 = display on, 2 = display dimmed. */
static const GUID FT_GUID_CONSOLE_DISPLAY_STATE = {
    0x6fe69556, 0x704a, 0x47a0,
    { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 }
};

static NTSTATUS
FtDisplayPowerCallback(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context)
{
    PDEVICE_CONTEXT ctx = (PDEVICE_CONTEXT)Context;
    ULONG state;

    if (ctx == NULL || SettingGuid == NULL || Value == NULL ||
        ValueLength < sizeof(ULONG) ||
        !IsEqualGUID(SettingGuid, &FT_GUID_CONSOLE_DISPLAY_STATE)) {
        return STATUS_SUCCESS;
    }

    state = *(PULONG)Value;
    if (ctx->HardwareStopping) {
        return STATUS_SUCCESS;
    }

    /* state == 0 -> display off (sleep touch); 1/2 -> display on/dimmed (wake touch). */
    InterlockedExchange(&ctx->DisplayOff, (state == 0) ? 1 : 0);
    if (ctx->PowerWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->PowerWorkItem);
    }
    return STATUS_SUCCESS;
}

/* Quiesce touch work + release any held contacts + either enter DT2W gesture
   mode (DisplayOff with DT2W enabled and GpioInt connected) or put FT3680 into
   deep sleep mode (0xA5=0x03). Caller MUST NOT hold PowerMutex; PASSIVE_LEVEL. */
static VOID
FtSuspendTouch(_In_ PDEVICE_CONTEXT Ctx, _In_ PCSTR Reason, _In_ BOOLEAN AllowGesture)
{
    FT_SUSPEND_DECISION decision;

    /* Stop new ISR / watchdog work item enqueues first. */
    Ctx->State = FtStateUninitialized;
    if (Ctx->ReleaseWatchdogTimer != NULL) {
        WdfTimerStop(Ctx->ReleaseWatchdogTimer, TRUE);
    }
    if (Ctx->TouchPollTimer != NULL) {
        WdfTimerStop(Ctx->TouchPollTimer, TRUE);
    }
    if (Ctx->TouchWorkItem != NULL) {
        WdfWorkItemFlush(Ctx->TouchWorkItem);
    }

    KeWaitForSingleObject(&Ctx->PowerMutex, Executive, KernelMode, FALSE, NULL);

    /* Ensure no contact remains stuck down across screen-off / sleep. */
    if (Ctx->ActiveMask != 0) {
        FtLog(Ctx, "suspend(%s): releasing active contacts mask=0x%04X", Reason, Ctx->ActiveMask);
        HidReleaseAllActive(Ctx);
    }
    Ctx->ActiveMask = 0;
    Ctx->UpPendingMask = 0;
    Ctx->UpPendingAged = 0;
    Ctx->LastFrameValid = FALSE;

    decision = FtDt2wDecideSuspend(
        (ULONG)InterlockedCompareExchange(&Ctx->DoubleTapToWake, 0, 0),
        AllowGesture ? 1 : 0,
        (Ctx->Interrupt != NULL) ? 1 : 0);

    if (decision == FT_SUSPEND_GESTURE && (Ctx->SpbTarget != NULL || Ctx->UseBb)) {
        if (InterlockedCompareExchange(&Ctx->GestureMode, 0, 0) != 0) {
            FtLog(Ctx, "suspend(%s): already in gesture mode", Reason);
        } else {
            NTSTATUS st = FtChipEnterGesture(Ctx);
            if (NT_SUCCESS(st)) {
                Ctx->LastSingleTapMs = 0ULL;
                InterlockedExchange(&Ctx->GestureMode, 1);
                Ctx->ChipSleeping = FALSE;
                FtLog(Ctx, "dt2w: entered gesture mode (%s, pocketGuard=%ld pocketNear=%ld)",
                      Reason,
                      InterlockedCompareExchange(&Ctx->ProximityPocketGuard, 0, 0),
                      InterlockedCompareExchange(&Ctx->PocketNear, 0, 0));
            } else {
                InterlockedExchange(&Ctx->GestureMode, 0);
                FtLog(Ctx, "dt2w: gesture entry failed 0x%08X -> falling back to deep sleep", st);
                st = FtChipSleep(Ctx);
                Ctx->ChipSleeping = TRUE;
                FtLog(Ctx, "suspend(%s): FtChipSleep fallback -> 0x%08X", Reason, st);
            }
        }
    } else {
        if (AllowGesture && InterlockedCompareExchange(&Ctx->DoubleTapToWake, 0, 0) != 0 &&
            Ctx->Interrupt == NULL) {
            FtLog(Ctx, "dt2w: no GpioInt resource -> falling back to deep sleep");
        }
        if (InterlockedCompareExchange(&Ctx->GestureMode, 0, 0) != 0 &&
            (Ctx->SpbTarget != NULL || Ctx->UseBb)) {
            NTSTATUS gst = FtChipExitGesture(Ctx);
            InterlockedExchange(&Ctx->GestureMode, 0);
            FtLog(Ctx, "dt2w: exit gesture before sleep (%s) -> 0x%08X", Reason, gst);
        } else {
            InterlockedExchange(&Ctx->GestureMode, 0);
        }
        if (!Ctx->ChipSleeping && (Ctx->SpbTarget != NULL || Ctx->UseBb)) {
            NTSTATUS st = FtChipSleep(Ctx);
            Ctx->ChipSleeping = TRUE;
            FtLog(Ctx, "suspend(%s): FtChipSleep -> 0x%08X", Reason, st);
        } else {
            FtLog(Ctx, "suspend(%s): already sleeping=%d", Reason, Ctx->ChipSleeping);
        }
    }

    KeReleaseMutex(&Ctx->PowerMutex, FALSE);
}

NTSTATUS
FtEvtPrepareHardware(_In_ WDFDEVICE Device,
                     _In_ WDFCMRESLIST ResourcesRaw,
                     _In_ WDFCMRESLIST ResourcesTranslated)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    FtLog(ctx, "PrepareHardware: %u resources", count);
    ULONG connSeen = 0;
    ULONG i;
    NTSTATUS status = STATUS_SUCCESS;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR intRaw = NULL;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR intTrans = NULL;

    /* Scratch for SPB_TRANSFER_LIST with two entries. */
    ctx->SpbListBufferSize = sizeof(SPB_TRANSFER_LIST) + sizeof(SPB_TRANSFER_LIST_ENTRY);
    ctx->SpbListBuffer = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                 ctx->SpbListBufferSize, FT_POOL_TAG);
    if (ctx->SpbListBuffer == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc =
            WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        switch (desc->Type) {
        case CmResourceTypeConnection:
            FtLog(ctx, "conn %lu class %u type %u id %08X%08X", connSeen,
                  desc->u.Connection.Class, desc->u.Connection.Type,
                  desc->u.Connection.IdHighPart, desc->u.Connection.IdLowPart);
            if (connSeen == 0) {
                ctx->SpbDescriptor = *desc;
                ctx->HasSpbDescriptor = TRUE;
                status = SpbOpenTarget(Device, ctx, desc);
                if (!NT_SUCCESS(status)) {
                    FtLog(ctx, "SpbOpenTarget failed 0x%08X (diagnostic build: continuing)", status);
                    status = STATUS_SUCCESS;
                }
            } else if (connSeen == 1) {
                status = GpioOpenTarget(Device, ctx, desc);
                if (!NT_SUCCESS(status)) {
                    /* Reset control is best-effort: the chip may already
                       be powered and running from the Linux-side rails. */
                    FtLog(ctx, "GpioOpenTarget failed 0x%08X (continuing)", status);
                    status = STATUS_SUCCESS;
                }
            } else if (connSeen >= 2 && connSeen <= 5) {
                /* Bit-bang SPI pins (ACPI v9): only open if SPB failed so
                   GpioClx does not steal GPIO52-55 away from qcspi7325 (SP14). */
                if (ctx->SpbTarget == NULL) {
                    status = BbOpenTarget(Device, ctx, desc, connSeen - 2);
                    if (!NT_SUCCESS(status)) {
                        FtLog(ctx, "BbOpenTarget %lu failed 0x%08X (continuing)",
                              connSeen - 2, status);
                        status = STATUS_SUCCESS;
                    }
                }
            }
            connSeen++;
            break;

        case CmResourceTypeInterrupt:
            intTrans = desc;
            intRaw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
            break;

        default:
            break;
        }
    }

    /* Always map TLMM for reset pin (GPIO105) and diagnostic pin CTL readback,
       but prefer hardware SPB (qcspi7325 SP14) whenever SpbTarget opened! */
    {
        NTSTATUS tstatus = TlmmInit(ctx);
        ctx->UseBb = (ctx->SpbTarget == NULL) && NT_SUCCESS(tstatus);
        FtLog(ctx, "transport: SpbTarget=%p tlmm=0x%08X -> initial UseBb=%d",
              ctx->SpbTarget, tstatus, ctx->UseBb);
    }

    /* Interrupt for the GpioInt line (GPIO81, edge / active-low per _CRS).
       GpioClx interrupts require InterruptRaw, PassiveHandling=TRUE, and
       WDF_NO_OBJECT_ATTRIBUTES (setting ParentObject returns 0xC020020F). */
    if (intTrans != NULL && intRaw != NULL) {
        WDF_INTERRUPT_CONFIG intConfig;

        WDF_INTERRUPT_CONFIG_INIT(&intConfig, FtEvtInterruptIsr, NULL);
        intConfig.InterruptRaw = intRaw;
        intConfig.InterruptTranslated = intTrans;
        intConfig.PassiveHandling = TRUE;

        status = WdfInterruptCreate(Device, &intConfig, WDF_NO_OBJECT_ATTRIBUTES,
                                    &ctx->Interrupt);
        if (NT_SUCCESS(status)) {
            FtLog(ctx, "irq: GpioInt (GPIO81) connected at PASSIVE_LEVEL!");
        } else {
            FtLog(ctx, "WdfInterruptCreate failed 0x%08X (falling back to poll timer)", status);
            ctx->Interrupt = NULL;
            status = STATUS_SUCCESS;
        }
    } else {
        FtLog(ctx, "WARNING: no interrupt resource; falling back to poll timer");
    }

    /* Poll fallback ONLY if hardware GpioInt failed to connect. */
    if (ctx->Interrupt == NULL) {
        WDF_TIMER_CONFIG timerConfig;
        WDF_OBJECT_ATTRIBUTES timerAttrs;

        WDF_TIMER_CONFIG_INIT_PERIODIC(&timerConfig, FtEvtTouchPollTimer, 10);
        WDF_OBJECT_ATTRIBUTES_INIT(&timerAttrs);
        timerAttrs.ParentObject = Device;
        status = WdfTimerCreate(&timerConfig, &timerAttrs, &ctx->TouchPollTimer);
        if (!NT_SUCCESS(status)) {
            FtLog(ctx, "WdfTimerCreate failed 0x%08X (continuing)", status);
            ctx->TouchPollTimer = NULL;
            status = STATUS_SUCCESS;
        }
    }

    /* One-shot 50ms release watchdog (only armed while ActiveMask != 0):
       prevents stuck contacts / accidental press-and-hold right-click if a
       final lift-up IRQ edge is ever missed, with zero idle CPU wakeups. */
    {
        WDF_TIMER_CONFIG wdConfig;
        WDF_OBJECT_ATTRIBUTES wdAttrs;

        WDF_TIMER_CONFIG_INIT(&wdConfig, FtEvtReleaseWatchdogTimer);
        WDF_OBJECT_ATTRIBUTES_INIT(&wdAttrs);
        wdAttrs.ParentObject = Device;
        status = WdfTimerCreate(&wdConfig, &wdAttrs, &ctx->ReleaseWatchdogTimer);
        if (!NT_SUCCESS(status)) {
            FtLog(ctx, "ReleaseWatchdogTimer create failed 0x%08X", status);
            ctx->ReleaseWatchdogTimer = NULL;
            status = STATUS_SUCCESS;
        }
    }

    InterlockedExchange(&ctx->HardwareStopping, 0);
    InterlockedExchange(&ctx->DeviceInD3, 1);   /* not in D0 until FtEvtD0Entry runs */
    InterlockedExchange(&ctx->DisplayOff, 0);
    InterlockedExchange(&ctx->GestureMode, 0);
    ctx->ChipSleeping = FALSE;

    status = PoRegisterPowerSettingCallback(
        WdfDeviceWdmGetDeviceObject(Device),
        &FT_GUID_CONSOLE_DISPLAY_STATE,
        FtDisplayPowerCallback,
        ctx,
        &ctx->DisplayPowerHandle);
    if (NT_SUCCESS(status)) {
        FtLog(ctx, "power: registered GUID_CONSOLE_DISPLAY_STATE callback");
    } else {
        FtLog(ctx, "power: PoRegisterPowerSettingCallback failed 0x%08X (continuing)", status);
        ctx->DisplayPowerHandle = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
FtEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    FtLog(ctx, "ReleaseHardware: entry (stopping + flushing work items)");
    InterlockedExchange(&ctx->HardwareStopping, 1);
    if (ctx->DisplayPowerHandle != NULL) {
        PoUnregisterPowerSettingCallback(ctx->DisplayPowerHandle);
        ctx->DisplayPowerHandle = NULL;
    }
    if (ctx->ReleaseWatchdogTimer != NULL) {
        WdfTimerStop(ctx->ReleaseWatchdogTimer, TRUE);
    }
    if (ctx->TouchPollTimer != NULL) {
        WdfTimerStop(ctx->TouchPollTimer, TRUE);
    }
    if (ctx->PowerWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PowerWorkItem);
    }
    if (ctx->BringUpWorkItem != NULL) {
        WdfWorkItemFlush(ctx->BringUpWorkItem);
    }
    if (ctx->TouchWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TouchWorkItem);
    }
    FtLog(ctx, "ReleaseHardware: teardown proceeds");
    InterlockedExchange(&ctx->GestureMode, 0);

    if (ctx->SpbTarget != NULL) {
        WdfIoTargetClose(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
    }
    if (ctx->GpioTarget != NULL) {
        WdfIoTargetClose(ctx->GpioTarget);
        ctx->GpioTarget = NULL;
        ctx->GpioTargetOpened = FALSE;
    }
    {
        ULONG b;
        for (b = 0; b < 4; b++) {
            if (ctx->BbHandles[b] != NULL) {
                ZwClose(ctx->BbHandles[b]);
                ctx->BbHandles[b] = NULL;
            }
            if (ctx->BbTargets[b] != NULL) {
                WdfIoTargetClose(ctx->BbTargets[b]);
                ctx->BbTargets[b] = NULL;
                ctx->BbOpened[b] = FALSE;
            }
        }
    }
    if (ctx->GpioHandle != NULL) {
        ZwClose(ctx->GpioHandle);
        ctx->GpioHandle = NULL;
    }
    if (ctx->TlmmBase != NULL) {
        MmUnmapIoSpace(ctx->TlmmBase, 0x00300000);
        ctx->TlmmBase = NULL;
    }
    if (ctx->SpbListBuffer != NULL) {
        ExFreePoolWithTag(ctx->SpbListBuffer, FT_POOL_TAG);
        ctx->SpbListBuffer = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
FtEvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    /* Bring-up does blocking SPI + file I/O: run it in the work item. */
    InterlockedExchange(&ctx->DeviceInD3, 0);
    FtLog(ctx, "D0Entry (prev=%d displayOff=%ld)", (ULONG)PreviousState, ctx->DisplayOff);
    if (!ctx->HardwareStopping && !ctx->DisplayOff) {
        WdfWorkItemEnqueue(ctx->BringUpWorkItem);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
FtEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    FtLog(ctx, "D0Exit: entry (target state %d)", (ULONG)TargetState);
    InterlockedExchange(&ctx->DeviceInD3, 1);

    /* Flush any in-flight power/bring-up work before touching the chip. */
    if (ctx->PowerWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PowerWorkItem);
    }
    if (ctx->BringUpWorkItem != NULL) {
        WdfWorkItemFlush(ctx->BringUpWorkItem);
    }
    FtSuspendTouch(ctx, "D0Exit", FALSE);
    return STATUS_SUCCESS;
}

VOID
FtEvtPowerWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfWorkItemGetParentObject(WorkItem));

    if (ctx->HardwareStopping || ctx->DeviceInD3) {
        return;
    }
    if (ctx->DisplayOff) {
        /* Wait for any in-progress bring-up to finish/abort, then enter gesture or sleep. */
        if (ctx->BringUpWorkItem != NULL) {
            WdfWorkItemFlush(ctx->BringUpWorkItem);
        }
        if (ctx->HardwareStopping || ctx->DeviceInD3 || !ctx->DisplayOff) {
            return;
        }
        FtSuspendTouch(ctx, "DisplayOff", TRUE);
    } else {
        if (InterlockedCompareExchange(&ctx->GestureMode, 0, 0) != 0) {
            NTSTATUS st;
            UCHAR a3 = 0;
            BOOLEAN resumeOk = FALSE;

            if (ctx->TouchWorkItem != NULL) {
                WdfWorkItemFlush(ctx->TouchWorkItem);
            }
            KeWaitForSingleObject(&ctx->PowerMutex, Executive, KernelMode, FALSE, NULL);
            if (!ctx->HardwareStopping && !ctx->DeviceInD3 && !ctx->DisplayOff &&
                InterlockedCompareExchange(&ctx->GestureMode, 0, 0) != 0) {
                st = FtChipExitGesture(ctx);
                ctx->LastSingleTapMs = 0ULL;
                InterlockedExchange(&ctx->GestureMode, 0);
                if (NT_SUCCESS(st)) {
                    st = FtBusRead(ctx, FT_REG_CHIP_ID, &a3, 1);
                    if (NT_SUCCESS(st) && a3 == FT_ID_ROM_H) {
                        UCHAR workMode[2] = { 0x00, 0x00 };
                        (VOID)FtBusWrite(ctx, workMode, sizeof(workMode));
                        ctx->ChipSleeping = FALSE;
                        ctx->ActiveMask = 0;
                        ctx->UpPendingMask = 0;
                        ctx->UpPendingAged = 0;
                        ctx->LastFrameValid = FALSE;
                        ctx->State = FtStateReady;
                        resumeOk = TRUE;
                        FtLog(ctx, "dt2w: exited gesture mode cleanly (A3=%02X)", a3);
                    } else {
                        FtLog(ctx, "dt2w: gesture exit A3=%02X st=0x%08X -> full re-bringup", a3, st);
                    }
                } else {
                    FtLog(ctx, "dt2w: gesture exit failed 0x%08X -> full re-bringup", st);
                }
            }
            KeReleaseMutex(&ctx->PowerMutex, FALSE);

            if (!resumeOk && !ctx->HardwareStopping && !ctx->DeviceInD3 && !ctx->DisplayOff &&
                ctx->State != FtStateReady && ctx->BringUpWorkItem != NULL) {
                WdfWorkItemEnqueue(ctx->BringUpWorkItem);
            }
        } else if (ctx->State != FtStateReady && ctx->BringUpWorkItem != NULL) {
            FtLog(ctx, "power: DisplayOn -> waking FT3680");
            WdfWorkItemEnqueue(ctx->BringUpWorkItem);
        }
    }
}

VOID
FtEvtSurpriseRemoval(_In_ WDFDEVICE Device)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    FtLog(ctx, "PnP: SURPRISE REMOVAL");
}

NTSTATUS
FtEvtQueryRemove(_In_ WDFDEVICE Device)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    FtLog(ctx, "PnP: QUERY REMOVE (allowing)");
    return STATUS_SUCCESS;
}

NTSTATUS
FtEvtQueryStop(_In_ WDFDEVICE Device)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    FtLog(ctx, "PnP: QUERY STOP (allowing)");
    return STATUS_SUCCESS;
}

BOOLEAN
FtEvtInterruptIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);

    ctx->IrqCount++;
    if (ctx->IrqCount == 1) {
        FtLog(ctx, "irq: FIRST hardware GpioInt (GPIO81) received!");
    }
    if (ctx->HardwareStopping ||
        (ctx->State != FtStateReady &&
         InterlockedCompareExchange(&ctx->GestureMode, 0, 0) == 0)) {
        return TRUE;   /* claim it; nothing to read yet */
    }
    if (InterlockedCompareExchange(&ctx->TouchReadInFlight, 1, 0) == 0) {
        WdfWorkItemEnqueue(ctx->TouchWorkItem);
    } else {
        InterlockedExchange(&ctx->TouchReadAgain, 1);
    }
    return TRUE;
}

VOID
FtEvtReleaseWatchdogTimer(_In_ WDFTIMER Timer)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfTimerGetParentObject(Timer));

    if (ctx->HardwareStopping || ctx->State != FtStateReady) {
        return;
    }
    InterlockedExchange(&ctx->WatchdogTriggered, 1);
    if (InterlockedCompareExchange(&ctx->TouchReadInFlight, 1, 0) == 0) {
        WdfWorkItemEnqueue(ctx->TouchWorkItem);
    } else {
        InterlockedExchange(&ctx->TouchReadAgain, 1);
    }
}

VOID
FtEvtTouchPollTimer(_In_ WDFTIMER Timer)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfTimerGetParentObject(Timer));
    BOOLEAN wantRead = FALSE;

    if (ctx->HardwareStopping || ctx->State != FtStateReady ||
        ctx->TlmmBase == NULL) {
        return;
    }
    if (!TlmmRead(ctx, 81)) {   /* INT is active-low: low = frame pending */
        wantRead = TRUE;
        if (InterlockedExchange(&ctx->IntLowLogged, 1) == 0) {
            FtLog(ctx, "poll: INT LOW observed (app asserts frames)");
        }
    }
    /* Fallback cadence: also read unconditionally every ~100 ms
       (touch-down latency bound while INT is unproven). The work
       item drains back-to-back frames once one lands, so a drag
       does not depend on this cadence. */
    if ((++ctx->PollTicks % 10) == 0) {
        wantRead = TRUE;
    }
    if (wantRead) {
        if (InterlockedCompareExchange(&ctx->TouchReadInFlight, 1, 0) == 0) {
            WdfWorkItemEnqueue(ctx->TouchWorkItem);
        } else {
            InterlockedExchange(&ctx->TouchReadAgain, 1);
        }
    }
}

VOID
FtEvtBringUpWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfWorkItemGetParentObject(WorkItem));
    NTSTATUS status;
    ULONGLONG t0;

    if (ctx->HardwareStopping || ctx->DeviceInD3 || ctx->DisplayOff) {
        return;
    }

    KeWaitForSingleObject(&ctx->PowerMutex, Executive, KernelMode, FALSE, NULL);
    if (ctx->HardwareStopping || ctx->DeviceInD3 || ctx->DisplayOff) {
        KeReleaseMutex(&ctx->PowerMutex, FALSE);
        return;
    }
    if (ctx->State == FtStateReady && !ctx->ChipSleeping) {
        KeReleaseMutex(&ctx->PowerMutex, FALSE);
        return;
    }

    /* The controller may refuse connection opens during PrepareHardware;
       retry here (D0, work-item context) before giving up. */
    if (ctx->SpbTarget == NULL && ctx->HasSpbDescriptor && !ctx->UseBb) {
        WDFDEVICE device = WdfWorkItemGetParentObject(WorkItem);
        ULONG attempt;
        for (attempt = 0; attempt < 10; attempt++) {
            if (ctx->HardwareStopping || ctx->DeviceInD3 || ctx->DisplayOff) {
                KeReleaseMutex(&ctx->PowerMutex, FALSE);
                return;
            }
            status = SpbOpenTarget(device, ctx, &ctx->SpbDescriptor);
            if (NT_SUCCESS(status)) {
                FtLog(ctx, "SpbOpenTarget ok on D0 attempt %lu", attempt);
                break;
            }
            FtLog(ctx, "SpbOpenTarget D0 attempt %lu -> 0x%08X", attempt, status);
            {
                LARGE_INTEGER interval;
                interval.QuadPart = -2000000;   /* 200 ms */
                KeDelayExecutionThread(KernelMode, FALSE, &interval);
            }
        }
    }

    if (ctx->SpbTarget == NULL && !ctx->UseBb) {
        FtLog(ctx, "bring-up aborted: no bus (SPB closed, bit-bang unavailable)");
        ctx->State = FtStateError;
        KeReleaseMutex(&ctx->PowerMutex, FALSE);
        return;
    }

    t0 = KeQueryInterruptTime();
    if (!ctx->BroughtUpOnce) {
        if (!ctx->UseBb) {
            FtLog(ctx, "bring-up: attempting HARDWARE SPB (SP14 qcspi7325)...");
            status = FtChipBringUp(ctx);
            if (NT_SUCCESS(status)) {
                ULONGLONG ms = (KeQueryInterruptTime() - t0) / 10000ULL;
                FtLog(ctx, "bring-up: HARDWARE SPB SUCCEEDED in %llu ms!", ms);
                ctx->BroughtUpOnce = TRUE;
            } else if (!ctx->HardwareStopping && !ctx->DeviceInD3 && !ctx->DisplayOff &&
                       ctx->TlmmBase != NULL) {
                FtLog(ctx, "bring-up: HARDWARE SPB failed 0x%08X -> automatic bit-bang fallback",
                      status);
                ctx->UseBb = TRUE;
                (VOID)FtBbPinScan(ctx);
                status = FtChipBringUp(ctx);
                if (NT_SUCCESS(status)) {
                    ctx->BroughtUpOnce = TRUE;
                }
            }
        } else {
            (VOID)FtBbPinScan(ctx);
            status = FtChipBringUp(ctx);
            if (NT_SUCCESS(status)) {
                ctx->BroughtUpOnce = TRUE;
            }
        }
    } else {
        /* Resume path after FtChipSleep (0xA5=0x03) or D3: FT3680 ignores SPI
           while sleeping until GPIO105 reset is pulsed. FtChipBringUp pulses
           reset, checks A3=0x56/D0=0x00 (fast ~210ms wake if PRAM survived),
           and reloads 64 KB PRAM over 6 MHz SPB (~810ms) if reset cleared it. */
        status = FtChipBringUp(ctx);
        if (NT_SUCCESS(status)) {
            ULONGLONG ms = (KeQueryInterruptTime() - t0) / 10000ULL;
            FtLog(ctx, "resume: FT3680 awake in %llu ms (mode=%s)",
                  ms, ctx->UseBb ? "BITBANG" : (ctx->SpbUseSequenceFallback ? "SPB-SEQ" : "SPB-FD"));
        }
    }

    if (ctx->HardwareStopping || ctx->DeviceInD3 || ctx->DisplayOff) {
        ctx->State = FtStateUninitialized;
        KeReleaseMutex(&ctx->PowerMutex, FALSE);
        return;
    }

    if (NT_SUCCESS(status)) {
        ctx->ChipSleeping = FALSE;
    }
    ctx->State = NT_SUCCESS(status) ? FtStateReady : FtStateError;
    ctx->ActiveMask = 0;   /* fresh contact tracking per power cycle */
    ctx->UpPendingMask = 0;
    ctx->UpPendingAged = 0;
    ctx->LastFrameValid = FALSE;   /* always report the first frame */
    if (ctx->State == FtStateReady && ctx->TouchPollTimer != NULL) {
        WdfTimerStart(ctx->TouchPollTimer, WDF_REL_TIMEOUT_IN_MS(50));
    }
    FtLog(ctx, "bring-up done: status 0x%08X state %d mode=%s irq=%s bootid %02X %02X",
          status, ctx->State,
          ctx->UseBb ? "BITBANG" : (ctx->SpbUseSequenceFallback ? "SPB-SEQ" : "SPB-FD"),
          ctx->Interrupt ? "GpioInt" : "POLL10MS",
          ctx->BootId[0], ctx->BootId[1]);

    /* Log TLMM pin CTLs read-only for verification (GPIO52-55 & GPIO81). */
    if (ctx->TlmmBase != NULL) {
        volatile ULONG* base = (volatile ULONG*)ctx->TlmmBase;
        FtLog(ctx, "tlmm verify: 52=%08X 53=%08X 54=%08X 55=%08X 81=%08X",
              READ_REGISTER_ULONG((volatile ULONG*)((PUCHAR)base + 52 * 0x1000)),
              READ_REGISTER_ULONG((volatile ULONG*)((PUCHAR)base + 53 * 0x1000)),
              READ_REGISTER_ULONG((volatile ULONG*)((PUCHAR)base + 54 * 0x1000)),
              READ_REGISTER_ULONG((volatile ULONG*)((PUCHAR)base + 55 * 0x1000)),
              READ_REGISTER_ULONG((volatile ULONG*)((PUCHAR)base + 81 * 0x1000)));
    }
    KeReleaseMutex(&ctx->PowerMutex, FALSE);
}

VOID
FtEvtTouchWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfWorkItemGetParentObject(WorkItem));
    ULONG drain = 0;

    /* DT2W gesture mode: pure interrupt-driven read of 0xD0 / 0xD3 at PASSIVE_LEVEL.
       Avoid synchronous disk I/O (FtLog -> ZwFlushBuffersFile) on intermediate
       single taps or before re-arming: during Modern Standby / DeepStandby,
       waking UFS for a log flush stalls TouchWorkItem long enough to drop the
       second tap of a double-tap. Drain TouchReadAgain so back-to-back tap IRQs
       are never discarded. */
    if (InterlockedCompareExchange(&ctx->GestureMode, 0, 0) != 0) {
        ULONG gestureDrain = 0;

        for (;;) {
            UCHAR gestureId = 0;
            UCHAR pointNum = 0;
            NTSTATUS gst;
            FT_GESTURE_ACTION action;
            ULONGLONG nowMs;
            ULONGLONG prevMs;
            ULONGLONG dtMs;
            UCHAR rearm[2] = { FT_DT2W_REG_GESTURE_EN, 0x01 };

            InterlockedExchange(&ctx->TouchReadAgain, 0);
            if (ctx->HardwareStopping ||
                InterlockedCompareExchange(&ctx->GestureMode, 0, 0) == 0) {
                break;
            }

            nowMs = (KeQueryInterruptTime() / 10000ULL) + 1ULL;
            gst = FtReadGestureId(ctx, &gestureId, &pointNum);
            if (NT_SUCCESS(gst)) {
                LONG pocketNear = InterlockedCompareExchange(&ctx->PocketNear, 0, 0);
                prevMs = ctx->LastSingleTapMs;
                dtMs = (prevMs != 0ULL && nowMs >= prevMs) ? (nowMs - prevMs) : 0ULL;
                InterlockedExchange(&ctx->LastGestureId, (LONG)gestureId);
                action = FtDt2wEvaluateGestureWithTime(
                    gestureId,
                    nowMs,
                    &ctx->LastSingleTapMs,
                    (ULONG)InterlockedCompareExchange(&ctx->ProximityPocketGuard, 0, 0),
                    (ULONG)pocketNear);

                KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                           "FT3680: dt2w: gesture irq id=0x%02X pts=%u dt=%llu action=%d pocketNear=%ld\n",
                           gestureId, pointNum, dtMs, (int)action, pocketNear));

                if (action == FT_GESTURE_ACTION_WAKE) {
                    LONG wakes = InterlockedIncrement(&ctx->WakeCount);
                    PoSetSystemState(ES_DISPLAY_REQUIRED | ES_USER_PRESENT);
                    (VOID)FtBusWrite(ctx, rearm, sizeof(rearm));
                    FtLog(ctx, "dt2w: waking display (count=%ld id=0x%02X dt=%llu)",
                          wakes, gestureId, dtMs);
                    break;
                } else if (action == FT_GESTURE_ACTION_BLOCKED_POCKET) {
                    LONG blocked = InterlockedIncrement(&ctx->PocketBlockedCount);
                    UNREFERENCED_PARAMETER(blocked);
                    (VOID)FtBusWrite(ctx, rearm, sizeof(rearm));
                    KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                               "FT3680: dt2w: blocked by proximity (count=%ld)\n",
                               blocked));
                } else {
                    (VOID)FtBusWrite(ctx, rearm, sizeof(rearm));
                }
            } else {
                KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                           "FT3680: dt2w: gesture read skipped st=0x%08X\n", gst));
            }

            if (InterlockedCompareExchange(&ctx->TouchReadAgain, 0, 0) != 0 &&
                ++gestureDrain < 8 && !ctx->HardwareStopping &&
                InterlockedCompareExchange(&ctx->GestureMode, 0, 0) != 0) {
                continue;
            }

            InterlockedExchange(&ctx->TouchReadInFlight, 0);
            if (InterlockedCompareExchange(&ctx->TouchReadAgain, 0, 0) != 0 &&
                ++gestureDrain < 8 && !ctx->HardwareStopping &&
                InterlockedCompareExchange(&ctx->GestureMode, 0, 0) != 0 &&
                InterlockedCompareExchange(&ctx->TouchReadInFlight, 1, 0) == 0) {
                continue;
            }
            return;
        }

        InterlockedExchange(&ctx->TouchReadInFlight, 0);
        return;
    }

    for (;;) {
        FT_TOUCH_POINT points[FT_MAX_POINTS];
        ULONG pointCount = 0;
        UCHAR fingerNum = 0;
        NTSTATUS status;
        BOOLEAN fromWatchdog = (InterlockedExchange(&ctx->WatchdogTriggered, 0) != 0);

        InterlockedExchange(&ctx->TouchReadAgain, 0);
        RtlZeroMemory(points, sizeof(points));
        status = FtReadTouchFrame(ctx, points, &pointCount, &fingerNum);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(ctx->LastPoints, points,
                          pointCount * sizeof(FT_TOUCH_POINT));
            ctx->LastPointCount = pointCount;
            ctx->LastFrameValid = TRUE;
            if (HidBuildReport(ctx, points, pointCount)) {
                HidCompleteReadWithReport(ctx);
            }
            if (ctx->FrameLogCount < 5) {
                ULONG i;
                FtLog(ctx, "frame %lu fingers %u parsed %lu (irq=%lu)",
                      ctx->FrameLogCount, fingerNum, pointCount, ctx->IrqCount);
                for (i = 0; i < pointCount; i++) {
                    FtLog(ctx, "  pt id %u flag %u x %u y %u p %u a %u",
                          points[i].Id, points[i].Flag, points[i].X,
                          points[i].Y, points[i].Pressure, points[i].Area);
                }
            }
            ctx->FrameLogCount++;
        } else {
            static LONG failLogCount = 0;
            LONG n = InterlockedIncrement(&failLogCount);
            if (n <= 5) {
                FtLog(ctx, "frame read failed 0x%08X raw %02X %02X %02X %02X %02X %02X int %lu",
                      status, ctx->RxData[0], ctx->RxData[1], ctx->RxData[2],
                      ctx->RxData[3], ctx->RxData[4], ctx->RxData[5],
                      (ULONG)(ctx->TlmmBase ? (TlmmRead(ctx, 81) ? 1 : 0) : 9));
            }
            /* If the chip reports no active fingers (STATUS_DEVICE_NOT_READY,
               not a transient CRC error) or the release watchdog fired and
               could not read an active contact, synthesize clean UP records
               so a finger can never stay stuck down. */
            if (ctx->ActiveMask != 0 &&
                (status == STATUS_DEVICE_NOT_READY || fromWatchdog)) {
                ctx->WatchdogReleases++;
                if (ctx->WatchdogReleases <= 5) {
                    FtLog(ctx, "release guard: cleared stuck ActiveMask=0x%04X (st=0x%08X wd=%d count=%lu)",
                          ctx->ActiveMask, status, fromWatchdog, ctx->WatchdogReleases);
                }
                HidReleaseAllActive(ctx);
            }
        }

        /* Manage one-shot 50 ms release watchdog: armed ONLY while a finger
           is down (ActiveMask != 0); stopped immediately when all fingers lift. */
        if (ctx->ReleaseWatchdogTimer != NULL && !ctx->HardwareStopping) {
            if (ctx->ActiveMask != 0) {
                WdfTimerStart(ctx->ReleaseWatchdogTimer, WDF_REL_TIMEOUT_IN_MS(50));
            } else {
                WdfTimerStop(ctx->ReleaseWatchdogTimer, FALSE);
            }
        }

        if (InterlockedCompareExchange(&ctx->TouchReadAgain, 0, 0) == 0) {
            /* In hardware GpioInt mode, the chip pulses GPIO81 on every
               new scan frame (~120 Hz): exit cleanly unless INT is still low.
               In poll fallback mode, drain back-to-back frames as before. */
            if (ctx->Interrupt != NULL) {
                if (ctx->TlmmBase != NULL && !TlmmRead(ctx, 81) &&
                    ++drain < 16 && !ctx->HardwareStopping) {
                    continue;
                }
                break;
            }
            if (NT_SUCCESS(status) && ++drain < 512 &&
                !ctx->HardwareStopping) {
                FtDelayMs(4);
                continue;
            }
            break;
        }
        drain = 0;
    }
    InterlockedExchange(&ctx->TouchReadInFlight, 0);
}
