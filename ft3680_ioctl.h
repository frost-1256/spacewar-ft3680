/* SPDX-License-Identifier: MIT
 *
 * Interface of \\.\FT3680Ctrl. All requests are METHOD_BUFFERED.
 * Allows SYSTEM, Administrators, and the Interactive User (GRGW).
 * Include <windows.h> and <winioctl.h>, or <ntddk.h>, first.
 */
#pragma once

#define FT3680_DEVICE_NAME      L"\\Device\\FT3680Ctrl"
#define FT3680_LINK_NAME        L"\\DosDevices\\FT3680Ctrl"
#define FT3680_USER_PATH        L"\\\\.\\FT3680Ctrl"

#define FT3680_IOCTL_VERSION    1u

#define FT3680_CODE(function, access) CTL_CODE(0x8E66u, 0x800u + (function), METHOD_BUFFERED, access)

/* out: FT3680_STATUS. No hardware access. */
#define IOCTL_FT3680_STATUS         FT3680_CODE(0, FILE_READ_ACCESS)
/* in: FT3680_CONFIG. Updates DT2W and pocket guard settings (and best-effort persists). */
#define IOCTL_FT3680_SET_CONFIG     FT3680_CODE(1, FILE_WRITE_ACCESS)
/* in: FT3680_PROXIMITY. Updates cached proximity state (0 = far, 1 = near/covered). */
#define IOCTL_FT3680_SET_PROXIMITY  FT3680_CODE(2, FILE_WRITE_ACCESS)

#define FT3680_FLAG_READY           0x00000001u
#define FT3680_FLAG_SLEEPING        0x00000002u
#define FT3680_FLAG_GESTURE_MODE    0x00000004u
#define FT3680_FLAG_POCKET_NEAR     0x00000008u
#define FT3680_FLAG_SPB_HARDWARE    0x00000010u

typedef struct _FT3680_STATUS {
    ULONG Version;              /* FT3680_IOCTL_VERSION */
    ULONG Flags;                /* FT3680_FLAG_* */
    ULONG DoubleTapToWake;      /* 0 or 1 */
    ULONG ProximityPocketGuard; /* 0 or 1 */
    ULONG WakeCount;
    ULONG PocketBlockedCount;
    ULONG LastGestureId;
} FT3680_STATUS;

typedef struct _FT3680_CONFIG {
    ULONG DoubleTapToWake;      /* 0 or 1 */
    ULONG ProximityPocketGuard; /* 0 or 1 */
} FT3680_CONFIG;

typedef struct _FT3680_PROXIMITY {
    ULONG PocketNear;           /* 0 or 1 */
} FT3680_PROXIMITY;
