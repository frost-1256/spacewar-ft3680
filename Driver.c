/*++
    Driver.c — entry point and device-add for the FT3680 touch driver.
    The default queue routes the HID IOCTLs injected by mshidkmdf to Hid.c.
--*/
#include "Ft3680.h"

/* Control device state (\Device\FT3680Ctrl / \DosDevices\FT3680Ctrl).
   Allows SYSTEM, Administrators, and Interactive User (GRGW). */
static FAST_MUTEX g_CtrlMutex;
static WDFDEVICE g_CtrlDevice = NULL;
static PDEVICE_CONTEXT g_FtPrimaryCtx = NULL;
static LONG g_FtDeviceCount = 0;

static VOID
FtLoadConfigFromRegistry(_In_ WDFDRIVER Driver, _Inout_ PDEVICE_CONTEXT Ctx)
{
    WDFKEY key = NULL;
    NTSTATUS status;
    ULONG val = 0;
    DECLARE_CONST_UNICODE_STRING(dt2wName, L"DoubleTapToWake");
    DECLARE_CONST_UNICODE_STRING(guardName, L"ProximityPocketGuard");

    status = WdfDriverOpenParametersRegistryKey(Driver, KEY_READ,
                                              WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) {
        return;
    }
    if (NT_SUCCESS(WdfRegistryQueryULong(key, &dt2wName, &val))) {
        InterlockedExchange(&Ctx->DoubleTapToWake, (LONG)FtDt2wBool(val));
    }
    if (NT_SUCCESS(WdfRegistryQueryULong(key, &guardName, &val))) {
        InterlockedExchange(&Ctx->ProximityPocketGuard, (LONG)FtDt2wBool(val));
    }
    WdfRegistryClose(key);
}

static VOID
FtSaveConfigToRegistry(_In_ ULONG DoubleTapToWake, _In_ ULONG ProximityPocketGuard)
{
    WDFKEY key = NULL;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(dt2wName, L"DoubleTapToWake");
    DECLARE_CONST_UNICODE_STRING(guardName, L"ProximityPocketGuard");

    status = WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE,
                                              WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) {
        KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "FT3680: OpenParametersRegistryKey(WRITE) failed 0x%08X\n", status));
        return;
    }
    (VOID)WdfRegistryAssignULong(key, &dt2wName, FtDt2wBool(DoubleTapToWake));
    (VOID)WdfRegistryAssignULong(key, &guardName, FtDt2wBool(ProximityPocketGuard));
    WdfRegistryClose(key);
}

static VOID
FtCtrlEvtIoDeviceControl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request,
                         _In_ size_t OutputBufferLength,
                         _In_ size_t InputBufferLength,
                         _In_ ULONG IoControlCode)
{
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t info = 0;

    UNREFERENCED_PARAMETER(Queue);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_FT3680_STATUS: {
        FT3680_STATUS* out = NULL;
        size_t len = 0;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out),
                                                (PVOID*)&out, &len);
        if (!NT_SUCCESS(status)) {
            break;
        }
        RtlZeroMemory(out, sizeof(*out));
        ExAcquireFastMutex(&g_CtrlMutex);
        if (g_FtPrimaryCtx == NULL) {
            ExReleaseFastMutex(&g_CtrlMutex);
            status = STATUS_DEVICE_NOT_READY;
            break;
        }
        {
            PDEVICE_CONTEXT ctx = g_FtPrimaryCtx;
            ULONG flags = 0;
            if (ctx->State == FtStateReady) flags |= FT3680_FLAG_READY;
            if (ctx->ChipSleeping) flags |= FT3680_FLAG_SLEEPING;
            if (InterlockedCompareExchange(&ctx->GestureMode, 0, 0) != 0) flags |= FT3680_FLAG_GESTURE_MODE;
            if (InterlockedCompareExchange(&ctx->PocketNear, 0, 0) != 0) flags |= FT3680_FLAG_POCKET_NEAR;
            if (ctx->SpbTarget != NULL && !ctx->UseBb) flags |= FT3680_FLAG_SPB_HARDWARE;

            out->Version = FT3680_IOCTL_VERSION;
            out->Flags = flags;
            out->DoubleTapToWake = (ULONG)InterlockedCompareExchange(&ctx->DoubleTapToWake, 0, 0);
            out->ProximityPocketGuard = (ULONG)InterlockedCompareExchange(&ctx->ProximityPocketGuard, 0, 0);
            out->WakeCount = (ULONG)InterlockedCompareExchange(&ctx->WakeCount, 0, 0);
            out->PocketBlockedCount = (ULONG)InterlockedCompareExchange(&ctx->PocketBlockedCount, 0, 0);
            out->LastGestureId = (ULONG)InterlockedCompareExchange(&ctx->LastGestureId, 0, 0);
        }
        ExReleaseFastMutex(&g_CtrlMutex);
        info = sizeof(*out);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_FT3680_SET_CONFIG: {
        FT3680_CONFIG* in = NULL;
        size_t len = 0;
        ULONG dt2w, guard;

        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in),
                                               (PVOID*)&in, &len);
        if (!NT_SUCCESS(status)) {
            break;
        }
        dt2w = FtDt2wBool(in->DoubleTapToWake);
        guard = FtDt2wBool(in->ProximityPocketGuard);

        ExAcquireFastMutex(&g_CtrlMutex);
        if (g_FtPrimaryCtx == NULL) {
            ExReleaseFastMutex(&g_CtrlMutex);
            status = STATUS_DEVICE_NOT_READY;
            break;
        }
        InterlockedExchange(&g_FtPrimaryCtx->DoubleTapToWake, (LONG)dt2w);
        InterlockedExchange(&g_FtPrimaryCtx->ProximityPocketGuard, (LONG)guard);
        if (g_FtPrimaryCtx->DisplayOff &&
            InterlockedCompareExchange(&g_FtPrimaryCtx->GestureMode, 0, 0) != 0 &&
            !dt2w && g_FtPrimaryCtx->PowerWorkItem != NULL) {
            WdfWorkItemEnqueue(g_FtPrimaryCtx->PowerWorkItem);
        }
        ExReleaseFastMutex(&g_CtrlMutex);

        FtSaveConfigToRegistry(dt2w, guard);
        KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "FT3680: config dt2w=%lu pocketGuard=%lu\n", dt2w, guard));
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_FT3680_SET_PROXIMITY: {
        FT3680_PROXIMITY* in = NULL;
        size_t len = 0;
        ULONG near;

        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in),
                                               (PVOID*)&in, &len);
        if (!NT_SUCCESS(status)) {
            break;
        }
        near = FtDt2wBool(in->PocketNear);

        ExAcquireFastMutex(&g_CtrlMutex);
        if (g_FtPrimaryCtx == NULL) {
            ExReleaseFastMutex(&g_CtrlMutex);
            status = STATUS_DEVICE_NOT_READY;
            break;
        }
        InterlockedExchange(&g_FtPrimaryCtx->PocketNear, (LONG)near);
        ExReleaseFastMutex(&g_CtrlMutex);

        KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "FT3680: proximity near=%lu\n", near));
        status = STATUS_SUCCESS;
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}

static NTSTATUS
FtCreateControlDevice(_In_ WDFDRIVER Driver, _In_ PDEVICE_CONTEXT Ctx)
{
    PWDFDEVICE_INIT ctrlInit = NULL;
    WDFDEVICE ctrlDevice = NULL;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDFQUEUE queue;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)");
    DECLARE_CONST_UNICODE_STRING(devName, FT3680_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(symLink, FT3680_LINK_NAME);

    ExAcquireFastMutex(&g_CtrlMutex);
    g_FtDeviceCount++;
    if (g_FtPrimaryCtx == NULL) {
        g_FtPrimaryCtx = Ctx;
    }
    if (g_CtrlDevice != NULL) {
        ExReleaseFastMutex(&g_CtrlMutex);
        return STATUS_SUCCESS;
    }

    ctrlInit = WdfControlDeviceInitAllocate(Driver, &sddl);
    if (ctrlInit == NULL) {
        ExReleaseFastMutex(&g_CtrlMutex);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    WdfDeviceInitSetDeviceType(ctrlInit, FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetExclusive(ctrlInit, FALSE);
    WdfDeviceInitSetIoType(ctrlInit, WdfDeviceIoBuffered);
    WdfDeviceInitSetCharacteristics(ctrlInit, FILE_DEVICE_SECURE_OPEN, TRUE);

    status = WdfDeviceInitAssignName(ctrlInit, &devName);
    if (!NT_SUCCESS(status)) {
        WdfDeviceInitFree(ctrlInit);
        ExReleaseFastMutex(&g_CtrlMutex);
        return status;
    }

    status = WdfDeviceCreate(&ctrlInit, WDF_NO_OBJECT_ATTRIBUTES, &ctrlDevice);
    if (!NT_SUCCESS(status)) {
        if (ctrlInit != NULL) {
            WdfDeviceInitFree(ctrlInit);
        }
        ExReleaseFastMutex(&g_CtrlMutex);
        return status;
    }

    status = WdfDeviceCreateSymbolicLink(ctrlDevice, &symLink);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(ctrlDevice);
        ExReleaseFastMutex(&g_CtrlMutex);
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoDeviceControl = FtCtrlEvtIoDeviceControl;
    status = WdfIoQueueCreate(ctrlDevice, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &queue);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(ctrlDevice);
        ExReleaseFastMutex(&g_CtrlMutex);
        return status;
    }

    WdfControlFinishInitializing(ctrlDevice);
    g_CtrlDevice = ctrlDevice;
    ExReleaseFastMutex(&g_CtrlMutex);
    FtLog(Ctx, "ctrl: created \\Device\\FT3680Ctrl");
    return STATUS_SUCCESS;
}

static VOID
FtEvtDeviceCleanup(_In_ WDFOBJECT Object)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext((WDFDEVICE)Object);
    WDFDEVICE toDelete = NULL;

    ExAcquireFastMutex(&g_CtrlMutex);
    if (g_FtPrimaryCtx == ctx) {
        g_FtPrimaryCtx = NULL;
    }
    if (g_FtDeviceCount > 0) {
        g_FtDeviceCount--;
    }
    if (g_FtDeviceCount == 0 && g_CtrlDevice != NULL) {
        toDelete = g_CtrlDevice;
        g_CtrlDevice = NULL;
    }
    ExReleaseFastMutex(&g_CtrlMutex);

    if (toDelete != NULL) {
        WdfObjectDelete(toDelete);
    }
}

/* Load marker: proves the .sys image was loaded and DriverEntry ran,
   independent of any device-context machinery. Tries two paths. */
static VOID
FtWriteLoadMarker(VOID)
{
    static const PCWSTR paths[2] = { L"\\DosDevices\\C:\\ft3680.log",
                                     L"\\SystemRoot\\ft3680-driver-loaded.txt" };
    ULONG i;

    for (i = 0; i < 2; i++) {
        UNICODE_STRING path;
        OBJECT_ATTRIBUTES oa;
        HANDLE handle = NULL;
        IO_STATUS_BLOCK iosb;
        LARGE_INTEGER offset;
        static const CHAR text[] = "FT3680: DriverEntry\r\n";

        RtlInitUnicodeString(&path, paths[i]);
        InitializeObjectAttributes(&oa, &path,
                                   OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                                   NULL, NULL);
        if (NT_SUCCESS(ZwCreateFile(&handle,
                                    FILE_APPEND_DATA | SYNCHRONIZE, &oa, &iosb,
                                    NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                    FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT,
                                    NULL, 0))) {
            offset.QuadPart = FILE_WRITE_TO_END_OF_FILE;
            ZwWriteFile(handle, NULL, NULL, NULL, &iosb, (PVOID)text,
                        sizeof(text) - 1, &offset, NULL);
            ZwFlushBuffersFile(handle, &iosb);
            ZwClose(handle);
        }
    }
}

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;

    FtWriteLoadMarker();
    ExInitializeFastMutex(&g_CtrlMutex);
    WDF_DRIVER_CONFIG_INIT(&config, FtEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath,
                           WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}

NTSTATUS
FtEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDFDEVICE device;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDFQUEUE queue;
    PDEVICE_CONTEXT ctx;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDevicePrepareHardware = FtEvtPrepareHardware;
    pnpPowerCallbacks.EvtDeviceReleaseHardware = FtEvtReleaseHardware;
    pnpPowerCallbacks.EvtDeviceD0Entry = FtEvtD0Entry;
    pnpPowerCallbacks.EvtDeviceD0Exit = FtEvtD0Exit;
    pnpPowerCallbacks.EvtDeviceSurpriseRemoval = FtEvtSurpriseRemoval;
    pnpPowerCallbacks.EvtDeviceQueryRemove = FtEvtQueryRemove;
    pnpPowerCallbacks.EvtDeviceQueryStop = FtEvtQueryStop;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPowerCallbacks);

    /* mshidkmdf fetches the static HID descriptors from its start
       path, before our power-managed default queue can dispatch.
       Answer those synchronously in the caller's context. */
    WdfDeviceInitSetIoInCallerContextCallback(DeviceInit,
                                              FtEvtIoInCallerContext);

    /* HIDCLASS/mshidkmdf is the power-policy owner of the HID stack.
       Relinquish ownership: claiming it duplicates the PPO and KMDF
       bugchecks 0x10D/0xD on the first D0->Dx SetPower (Restart). */
    WdfDeviceInitSetPowerPolicyOwnership(DeviceInit, FALSE);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes, DEVICE_CONTEXT);
    deviceAttributes.EvtCleanupCallback = FtEvtDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = DeviceGetContext(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->GpioResetPin = 105;   /* from _CRS GpioIo in the ACPI node */
    ctx->State = FtStateUninitialized;
    ctx->DoubleTapToWake = 0;
    ctx->ProximityPocketGuard = 1;
    ctx->PocketNear = 0;
    KeInitializeMutex(&ctx->LogMutex, 0);
    KeInitializeMutex(&ctx->BusMutex, 0);
    KeInitializeMutex(&ctx->PowerMutex, 0);
    FtLoadConfigFromRegistry(Driver, ctx);
    FtLog(ctx, "DeviceAdd ok (dt2w=%ld pocketGuard=%ld)",
          ctx->DoubleTapToWake, ctx->ProximityPocketGuard);

    /* Default queue: HID IOCTLs from the mshidkmdf shim land here. */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoDeviceControl = FtEvtIoDeviceControl;
    queueConfig.EvtIoInternalDeviceControl = FtEvtIoInternalDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig,
                              WDF_NO_OBJECT_ATTRIBUTES, &queue);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Manual queue where IOCTL_HID_READ_REPORT requests wait for a frame. */
    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    status = WdfIoQueueCreate(device, &queueConfig,
                              WDF_NO_OBJECT_ATTRIBUTES, &ctx->HidReadQueue);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Work items (PASSIVE_LEVEL: SPB synchronous IOCTLs + file logging). */
    {
        WDF_WORKITEM_CONFIG workConfig;
        WDF_OBJECT_ATTRIBUTES workAttrs;

        WDF_OBJECT_ATTRIBUTES_INIT(&workAttrs);
        workAttrs.ParentObject = device;

        WDF_WORKITEM_CONFIG_INIT(&workConfig, FtEvtBringUpWorkItem);
        status = WdfWorkItemCreate(&workConfig, &workAttrs, &ctx->BringUpWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        WDF_WORKITEM_CONFIG_INIT(&workConfig, FtEvtTouchWorkItem);
        status = WdfWorkItemCreate(&workConfig, &workAttrs, &ctx->TouchWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        WDF_WORKITEM_CONFIG_INIT(&workConfig, FtEvtPowerWorkItem);
        status = WdfWorkItemCreate(&workConfig, &workAttrs, &ctx->PowerWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    {
        NTSTATUS ctrlStatus = FtCreateControlDevice(Driver, ctx);
        if (!NT_SUCCESS(ctrlStatus)) {
            FtLog(ctx, "ctrl: create failed 0x%08X (continuing)", ctrlStatus);
        }
    }

    return STATUS_SUCCESS;
}

VOID
FtEvtIoInCallerContext(_In_ WDFDEVICE Device, _In_ WDFREQUEST Request)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
    NTSTATUS status;
    WDF_REQUEST_PARAMETERS params;

    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);

    if (WdfRequestGetRequestorMode(Request) == KernelMode &&
        (params.Type == WdfRequestTypeDeviceControl ||
         params.Type == WdfRequestTypeDeviceControlInternal)) {
        ULONG code = params.Parameters.DeviceIoControl.IoControlCode;

        /* Static-data queries mshidkmdf issues while the stack is
           still starting: complete them here, the queues are not
           dispatching yet. HidHandleIoctl completes the request. */
        if (code == IOCTL_HID_GET_DEVICE_DESCRIPTOR ||
            code == IOCTL_HID_GET_REPORT_DESCRIPTOR ||
            code == IOCTL_HID_GET_DEVICE_ATTRIBUTES ||
            code == IOCTL_HID_GET_FEATURE) {
            FtLog(ctx, "hid early ioctl 0x%08X (caller context)", code);
            HidHandleIoctl(ctx, Request, code, 0, 0);
            return;
        }
    }

    status = WdfDeviceEnqueueRequest(Device, Request);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
    }
}

VOID
FtEvtIoDeviceControl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request,
                     _In_ size_t OutputBufferLength, _In_ size_t InputBufferLength,
                     _In_ ULONG IoControlCode)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfIoQueueGetDevice(Queue));
    /* Diagnostic: log every HID ioctl reaching the queue (descriptor
       queries are one-shot; READ_REPORT would repeat per frame). */
    if (IoControlCode != IOCTL_HID_READ_REPORT) {
        FtLog(ctx, "queue ioctl 0x%08X in %Iu out %Iu",
              IoControlCode, InputBufferLength, OutputBufferLength);
    }
    /* HidHandleIoctl completes (or forwards) the request itself. */
    HidHandleIoctl(ctx, Request, IoControlCode, InputBufferLength, OutputBufferLength);
}

VOID
FtEvtIoInternalDeviceControl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request,
                             _In_ size_t OutputBufferLength,
                             _In_ size_t InputBufferLength,
                             _In_ ULONG IoControlCode)
{
    PDEVICE_CONTEXT ctx = DeviceGetContext(WdfIoQueueGetDevice(Queue));
    /* hidclass/mshidkmdf speak IRP_MJ_INTERNAL_DEVICE_CONTROL with the
       IOCTL_HID_* codes: this is the channel that matters. */
    if (IoControlCode != IOCTL_HID_READ_REPORT) {
        FtLog(ctx, "queue internal-ioctl 0x%08X in %Iu out %Iu",
              IoControlCode, InputBufferLength, OutputBufferLength);
    }
    HidHandleIoctl(ctx, Request, IoControlCode, InputBufferLength, OutputBufferLength);
}
