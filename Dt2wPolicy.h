/*++
    Dt2wPolicy.h -- Pure, host-testable FT3680 Double-Tap-to-Wake (DT2W)
    and proximity pocket-guard policy. Zero WDK / MMIO dependencies.

    Register constants verified against LineageOS focaltech_touch V3.4:
      - focaltech_common.h:97  FTS_REG_GESTURE_EN = 0xD0
      - focaltech_common.h:98  FTS_REG_GESTURE_OUTPUT_ADDRESS = 0xD3
      - focaltech_core.h:76    FTS_GESTURE_POINTS_MAX = 6
      - focaltech_core.h:77    FTS_GESTURE_DATA_LEN = 28 (read 26 bytes in GESTURE_BM_REG)
      - focaltech_gesture.c:58 GESTURE_DOUBLECLICK = 0x24
      - focaltech_gesture.c:484-490 mask regs 0xD1,0xD2,0xD5,0xD6,0xD7,0xD8 = 0xFF
      - focaltech_gesture.c:583-590 FT3680 (type 0x8A) uses GESTURE_BM_REG
--*/
#pragma once

#define FT_DT2W_REG_GESTURE_EN      0xD0u
#define FT_DT2W_REG_GESTURE_OUT     0xD3u
#define FT_DT2W_GESTURE_DATA_LEN    28u
#define FT_DT2W_GESTURE_READ_LEN    (FT_DT2W_GESTURE_DATA_LEN - 2u) /* 26 bytes */
#define FT_DT2W_GESTURE_DOUBLECLICK 0x24u
#define FT_DT2W_GESTURE_SINGLE_TAP  0x25u
#define FT_DT2W_DOUBLE_TAP_MIN_MS   40ULL
#define FT_DT2W_DOUBLE_TAP_MAX_MS   600ULL
#define FT_DT2W_MASK_REG_COUNT      6u
#define FT_DT2W_ENTRY_RETRIES       5

static __inline unsigned char FtDt2wMaskReg(unsigned int Index)
{
    static const unsigned char regs[FT_DT2W_MASK_REG_COUNT] = {
        0xD1u, 0xD2u, 0xD5u, 0xD6u, 0xD7u, 0xD8u
    };
    return (Index < FT_DT2W_MASK_REG_COUNT) ? regs[Index] : 0u;
}

typedef enum _FT_SUSPEND_DECISION {
    FT_SUSPEND_DEEP_SLEEP = 0,
    FT_SUSPEND_GESTURE    = 1
} FT_SUSPEND_DECISION;

typedef enum _FT_GESTURE_ACTION {
    FT_GESTURE_ACTION_IGNORE         = 0,
    FT_GESTURE_ACTION_WAKE           = 1,
    FT_GESTURE_ACTION_BLOCKED_POCKET = 2
} FT_GESTURE_ACTION;

static __inline unsigned long FtDt2wBool(unsigned long Value)
{
    return Value ? 1u : 0u;
}

static __inline FT_SUSPEND_DECISION FtDt2wDecideSuspend(
    unsigned long DoubleTapToWake,
    int AllowGesture,
    int HasInterrupt)
{
    if (AllowGesture && DoubleTapToWake != 0 && HasInterrupt) {
        return FT_SUSPEND_GESTURE;
    }
    return FT_SUSPEND_DEEP_SLEEP;
}

static __inline unsigned char FtDt2wParseGestureId(
    const unsigned char* Buf,
    unsigned long Len)
{
    if (Buf == 0 || Len < 2u) {
        return 0u;
    }
    return Buf[0];
}

static __inline FT_GESTURE_ACTION FtDt2wEvaluateGestureWithTime(
    unsigned char GestureId,
    unsigned long long NowMs,
    unsigned long long* LastSingleTapMs,
    unsigned long ProximityPocketGuard,
    unsigned long PocketNear)
{
    int isDoubleTap = 0;

    if (GestureId == FT_DT2W_GESTURE_DOUBLECLICK) {
        if (LastSingleTapMs != 0) {
            *LastSingleTapMs = 0ULL;
        }
        isDoubleTap = 1;
    } else if (GestureId == FT_DT2W_GESTURE_SINGLE_TAP && LastSingleTapMs != 0) {
        /* Nothing Phone (1) stock FT3680 firmware emits 0x25 (single tap) on
           every tap; pair two 0x25 interrupts within [40 ms, 600 ms] as DT2W. */
        unsigned long long prev = *LastSingleTapMs;
        unsigned long long safeNow = (NowMs == 0ULL) ? 1ULL : NowMs;
        if (prev != 0ULL && safeNow >= prev) {
            unsigned long long dt = safeNow - prev;
            if (dt >= FT_DT2W_DOUBLE_TAP_MIN_MS && dt <= FT_DT2W_DOUBLE_TAP_MAX_MS) {
                *LastSingleTapMs = 0ULL;
                isDoubleTap = 1;
            } else if (dt > FT_DT2W_DOUBLE_TAP_MAX_MS) {
                *LastSingleTapMs = safeNow;
            }
            /* dt < MIN_MS: debounce bounce of the same tap, keep prev timestamp */
        } else {
            *LastSingleTapMs = safeNow;
        }
    }

    if (!isDoubleTap) {
        return FT_GESTURE_ACTION_IGNORE;
    }
    if (ProximityPocketGuard != 0 && PocketNear != 0) {
        return FT_GESTURE_ACTION_BLOCKED_POCKET;
    }
    return FT_GESTURE_ACTION_WAKE;
}

static __inline FT_GESTURE_ACTION FtDt2wEvaluateGesture(
    unsigned char GestureId,
    unsigned long ProximityPocketGuard,
    unsigned long PocketNear)
{
    return FtDt2wEvaluateGestureWithTime(
        GestureId, 0ULL, 0, ProximityPocketGuard, PocketNear);
}
