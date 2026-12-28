/* Host unit tests for FT3680 DT2W + proximity pocket guard policy. */
#include <stdio.h>
#include <stdlib.h>
#include "../Dt2wPolicy.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr) do { \
    if (expr) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
    } \
} while (0)

int main(void)
{
    unsigned char gbuf[FT_DT2W_GESTURE_READ_LEN];
    unsigned int i;

    /* Verified register & buffer constants (focaltech_touch V3.4). */
    CHECK(FT_DT2W_REG_GESTURE_EN == 0xD0u);
    CHECK(FT_DT2W_REG_GESTURE_OUT == 0xD3u);
    CHECK(FT_DT2W_GESTURE_DATA_LEN == 28u);
    CHECK(FT_DT2W_GESTURE_READ_LEN == 26u);
    CHECK(FT_DT2W_GESTURE_DOUBLECLICK == 0x24u);
    CHECK(FT_DT2W_MASK_REG_COUNT == 6u);
    CHECK(FT_DT2W_ENTRY_RETRIES == 5);
    CHECK(FtDt2wMaskReg(0) == 0xD1u);
    CHECK(FtDt2wMaskReg(1) == 0xD2u);
    CHECK(FtDt2wMaskReg(2) == 0xD5u);
    CHECK(FtDt2wMaskReg(3) == 0xD6u);
    CHECK(FtDt2wMaskReg(4) == 0xD7u);
    CHECK(FtDt2wMaskReg(5) == 0xD8u);
    CHECK(FtDt2wMaskReg(6) == 0u);

    /* Bool normalization */
    CHECK(FtDt2wBool(0) == 0u);
    CHECK(FtDt2wBool(1) == 1u);
    CHECK(FtDt2wBool(42) == 1u);

    /* Suspend decision matrix */
    CHECK(FtDt2wDecideSuspend(0, 1, 1) == FT_SUSPEND_DEEP_SLEEP);
    CHECK(FtDt2wDecideSuspend(1, 0, 1) == FT_SUSPEND_DEEP_SLEEP); /* D0Exit */
    CHECK(FtDt2wDecideSuspend(1, 1, 0) == FT_SUSPEND_DEEP_SLEEP); /* poll fallback */
    CHECK(FtDt2wDecideSuspend(1, 1, 1) == FT_SUSPEND_GESTURE);
    CHECK(FtDt2wDecideSuspend(2, 1, 1) == FT_SUSPEND_GESTURE);

    /* Gesture buffer parsing */
    for (i = 0; i < sizeof(gbuf); i++) {
        gbuf[i] = 0;
    }
    CHECK(FtDt2wParseGestureId(NULL, 26) == 0u);
    CHECK(FtDt2wParseGestureId(gbuf, 0) == 0u);
    CHECK(FtDt2wParseGestureId(gbuf, 1) == 0u);
    gbuf[0] = 0x24u;
    gbuf[1] = 2u;
    CHECK(FtDt2wParseGestureId(gbuf, sizeof(gbuf)) == 0x24u);
    gbuf[0] = 0x20u;
    CHECK(FtDt2wParseGestureId(gbuf, sizeof(gbuf)) == 0x20u);

    /* Gesture action matrix */
    CHECK(FtDt2wEvaluateGesture(0x00u, 1, 0) == FT_GESTURE_ACTION_IGNORE);
    CHECK(FtDt2wEvaluateGesture(0x20u, 1, 0) == FT_GESTURE_ACTION_IGNORE);
    CHECK(FtDt2wEvaluateGesture(0x25u, 0, 0) == FT_GESTURE_ACTION_IGNORE); /* single tap */
    CHECK(FtDt2wEvaluateGesture(0x26u, 0, 0) == FT_GESTURE_ACTION_IGNORE); /* FOD */
    CHECK(FtDt2wEvaluateGesture(0x24u, 1, 0) == FT_GESTURE_ACTION_WAKE);
    CHECK(FtDt2wEvaluateGesture(0x24u, 1, 1) == FT_GESTURE_ACTION_BLOCKED_POCKET);
    CHECK(FtDt2wEvaluateGesture(0x24u, 0, 1) == FT_GESTURE_ACTION_WAKE);
    CHECK(FtDt2wEvaluateGesture(0x24u, 0, 0) == FT_GESTURE_ACTION_WAKE);

    /* 0x25 single-tap pairing into double-tap (Nothing Phone 1 FT3680 firmware) */
    {
        unsigned long long lastTap = 0ULL;
        /* First single tap: ignore and record */
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 1000ULL, &lastTap, 1, 0) == FT_GESTURE_ACTION_IGNORE);
        CHECK(lastTap == 1000ULL);
        /* Bounce < 40 ms: ignore and preserve original timestamp */
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 1015ULL, &lastTap, 1, 0) == FT_GESTURE_ACTION_IGNORE);
        CHECK(lastTap == 1000ULL);
        /* Second tap within [40, 600] ms: wake and reset */
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 1250ULL, &lastTap, 1, 0) == FT_GESTURE_ACTION_WAKE);
        CHECK(lastTap == 0ULL);
        /* Third tap right after wake starts fresh as tap 1 (no double trigger) */
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 1400ULL, &lastTap, 1, 0) == FT_GESTURE_ACTION_IGNORE);
        CHECK(lastTap == 1400ULL);
        /* Tap after > 600 ms expires first tap and starts new window */
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 2200ULL, &lastTap, 1, 0) == FT_GESTURE_ACTION_IGNORE);
        CHECK(lastTap == 2200ULL);
        /* Second tap in pocket with pocket guard ON -> BLOCKED_POCKET */
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 2450ULL, &lastTap, 1, 1) == FT_GESTURE_ACTION_BLOCKED_POCKET);
        CHECK(lastTap == 0ULL);
        /* Second tap in pocket with pocket guard OFF -> WAKE */
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 3000ULL, &lastTap, 0, 1) == FT_GESTURE_ACTION_IGNORE);
        CHECK(FtDt2wEvaluateGestureWithTime(0x25u, 3200ULL, &lastTap, 0, 1) == FT_GESTURE_ACTION_WAKE);
    }

    printf("dt2w_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
