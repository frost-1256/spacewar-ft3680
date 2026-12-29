/*++
    Hid.c -- HID minidriver surface for the mshidkmdf shim: descriptors,
    attribute/feature IOCTLs, and the pended READ_REPORT path.

    Report descriptor: flat layout (one Application collection, Contact
    Count + 10 fixed contact records + a Contact Count Maximum feature).
    See README.md for why this layout was chosen and its acceptance risk.
--*/
#include "Ft3680.h"

const UCHAR g_FtHidReportDescriptor[] = {
    FT_HID_REPORT_DESCRIPTOR_BYTES
};

const ULONG g_FtHidReportDescriptorSize = sizeof(g_FtHidReportDescriptor);

static const HID_DESCRIPTOR g_FtHidDescriptor = {
    sizeof(HID_DESCRIPTOR),
    0x21,                       /* bDescriptorType: HID */
    0x0101,                     /* bcdHID 1.01 */
    0x00,                       /* bCountryCode */
    1,                          /* bNumDescriptors */
    { { 0x22, sizeof(g_FtHidReportDescriptor) } }
};

/* Build the current input report (incl. Report ID byte) into the context. */
BOOLEAN
HidBuildReport(_In_ PDEVICE_CONTEXT Ctx, _In_ const FT_TOUCH_POINT* Points,
               _In_ ULONG PointCount)
{
    FT_HID_POINT hidPts[FT_MAX_POINTS];
    ULONG count = (Points != NULL) ? min(PointCount, (ULONG)FT_MAX_POINTS) : 0;
    ULONG i;

    for (i = 0; i < count; i++) {
        hidPts[i].Id   = Points[i].Id;
        hidPts[i].Flag = Points[i].Flag;
        hidPts[i].X    = Points[i].X;
        hidPts[i].Y    = Points[i].Y;
    }

    if (!FtHidBuildReportCore(Ctx->LastReport, &Ctx->ActiveMask,
                              Ctx->LastX, Ctx->LastY,
                              count ? hidPts : NULL, count)) {
        return FALSE;
    }

    Ctx->LastReportValid = TRUE;
    return TRUE;
}

/* Synthesize clean UP records for every contact still in ActiveMask. */
VOID
HidReleaseAllActive(_In_ PDEVICE_CONTEXT Ctx)
{
    if (Ctx->ActiveMask == 0) {
        return;
    }
    if (HidBuildReport(Ctx, NULL, 0)) {
        HidCompleteReadWithReport(Ctx);
    }
}

VOID
HidCompleteReadWithReport(_In_ PDEVICE_CONTEXT Ctx)
{
    WDFREQUEST request;
    NTSTATUS status;

    if (!Ctx->LastReportValid) {
        return;
    }
    status = WdfIoQueueRetrieveNextRequest(Ctx->HidReadQueue, &request);
    if (!NT_SUCCESS(status)) {
        return;   /* nobody is waiting; hidport will ask again */
    }
    {
        PVOID buffer;
        size_t length = 0;
        status = WdfRequestRetrieveOutputBuffer(request, FT_HID_REPORT_LEN,
                                                &buffer, &length);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(buffer, Ctx->LastReport, FT_HID_REPORT_LEN);
            WdfRequestCompleteWithInformation(request, STATUS_SUCCESS,
                                              FT_HID_REPORT_LEN);
        } else {
            WdfRequestComplete(request, status);
        }
    }
}

VOID
HidHandleIoctl(_In_ PDEVICE_CONTEXT Ctx, _In_ WDFREQUEST Request,
               _In_ ULONG IoControlCode, _In_ size_t InLen, _In_ size_t OutLen)
{
    NTSTATUS status = STATUS_SUCCESS;
    size_t bytesReturned = 0;
    PVOID buffer;
    size_t length = 0;

    UNREFERENCED_PARAMETER(InLen);

    switch (IoControlCode) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(HID_DESCRIPTOR),
                                                &buffer, &length);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(buffer, &g_FtHidDescriptor, sizeof(HID_DESCRIPTOR));
            bytesReturned = sizeof(HID_DESCRIPTOR);
        }
        break;

    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        status = WdfRequestRetrieveOutputBuffer(Request, 1, &buffer, &length);
        if (NT_SUCCESS(status)) {
            size_t copy = min(length, (size_t)g_FtHidReportDescriptorSize);
            RtlCopyMemory(buffer, g_FtHidReportDescriptor, copy);
            bytesReturned = copy;
        }
        break;

    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(HID_DEVICE_ATTRIBUTES),
                                                &buffer, &length);
        if (NT_SUCCESS(status)) {
            PHID_DEVICE_ATTRIBUTES attr = (PHID_DEVICE_ATTRIBUTES)buffer;
            RtlZeroMemory(attr, sizeof(*attr));
            attr->Size = sizeof(HID_DEVICE_ATTRIBUTES);
            attr->VendorID = 0x2808;            /* FocalTech */
            attr->ProductID = 0x3680;           /* FT3680 */
            attr->VersionNumber = 0x0100;
            bytesReturned = sizeof(HID_DEVICE_ATTRIBUTES);
        }
        break;

    case IOCTL_HID_GET_STRING:
        /* Input: ULONG whose low word is the string index
           (1 = manufacturer, 2 = product, 3 = serial).
           Output: NUL-terminated wide string. */
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG),
                                               &buffer, &length);
        if (NT_SUCCESS(status)) {
            ULONG index = (*(PULONG)buffer) & 0xFFFF;
            const WCHAR* text;
            size_t textBytes;

            switch (index) {
            case 1:  text = L"FocalTech"; textBytes = sizeof(L"FocalTech"); break;
            case 3:  text = L"0001"; textBytes = sizeof(L"0001"); break;
            default: text = L"FT3680 Touch Controller";
                     textBytes = sizeof(L"FT3680 Touch Controller"); break;
            }
            status = WdfRequestRetrieveOutputBuffer(Request, textBytes,
                                                    &buffer, &length);
            if (NT_SUCCESS(status)) {
                size_t copy = min(length, textBytes);
                RtlCopyMemory(buffer, text, copy);
                bytesReturned = copy;
            }
        }
        break;

    case IOCTL_HID_READ_REPORT:
        /* Pend it; FtEvtTouchWorkItem completes it with the next frame. */
        status = WdfRequestForwardToIoQueue(Request, Ctx->HidReadQueue);
        if (NT_SUCCESS(status)) {
            return;   /* completed later */
        }
        break;

    case IOCTL_HID_GET_FEATURE:
        status = WdfRequestRetrieveOutputBuffer(Request, 2, &buffer, &length);
        if (NT_SUCCESS(status)) {
            PUCHAR feat = (PUCHAR)buffer;
            feat[0] = FT_HID_REPORT_ID;
            feat[1] = FT_MAX_POINTS;            /* Contact Count Maximum */
            bytesReturned = 2;
        }
        break;

    case IOCTL_HID_SET_FEATURE:
        bytesReturned = 0;
        break;

    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        break;

    default:
        FtLog(Ctx, "unhandled HID ioctl 0x%08X", IoControlCode);
        status = STATUS_NOT_SUPPORTED;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, bytesReturned);
    UNREFERENCED_PARAMETER(OutLen);
}
