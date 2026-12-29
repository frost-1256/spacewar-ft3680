/* Host unit tests for FT3680 HID multi-touch report descriptor & report builder.
   Parses the raw HID report descriptor according to USB HID 1.11 Global/Local/Main
   item state rules to catch Usage Page / Physical Min-Max bleed regressions across
   all 10 Finger logical collections, verifies Scan Time and Contact Count Maximum,
   guards against Tip Pressure regression, and verifies 1..10 finger report packing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../HidDescriptor.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr) do { \
    if (expr) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
    } \
} while (0)

typedef struct _HID_GLOBAL_STATE {
    unsigned int UsagePage;
    int LogicalMin;
    int LogicalMax;
    int PhysicalMin;
    int PhysicalMax;
    unsigned int UnitExponent;
    unsigned int Unit;
    unsigned int ReportSize;
    unsigned int ReportId;
    unsigned int ReportCount;
} HID_GLOBAL_STATE;

typedef struct _HID_FIELD {
    unsigned int Kind;         /* 0x08=Input, 0x09=Output, 0x0B=Feature */
    unsigned int Flags;
    unsigned int CollectionIdx;
    unsigned int CollectionUsagePage;
    unsigned int CollectionUsage;
    unsigned int UsagePage;
    unsigned int Usage;        /* 0 for constant padding */
    int LogicalMin;
    int LogicalMax;
    int PhysicalMin;
    int PhysicalMax;
    unsigned int UnitExponent;
    unsigned int Unit;
    unsigned int BitSize;
    unsigned int BitCount;
    unsigned int ReportId;
} HID_FIELD;

static int
ReadSigned(const unsigned char* p, unsigned int sz)
{
    if (sz == 0) return 0;
    if (sz == 1) return (int)(signed char)p[0];
    if (sz == 2) return (int)(short)((unsigned short)p[0] | ((unsigned short)p[1] << 8));
    return (int)((unsigned int)p[0] |
                 ((unsigned int)p[1] << 8) |
                 ((unsigned int)p[2] << 16) |
                 ((unsigned int)p[3] << 24));
}

static unsigned int
ReadUnsigned(const unsigned char* p, unsigned int sz)
{
    if (sz == 0) return 0;
    if (sz == 1) return (unsigned int)p[0];
    if (sz == 2) return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
    return (unsigned int)p[0] |
           ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

static void
TestHidReportDescriptor(void)
{
    static const unsigned char desc[] = { FT_HID_REPORT_DESCRIPTOR_BYTES };
    const size_t len = sizeof(desc);
    size_t pos = 0;

    HID_GLOBAL_STATE g;
    unsigned int localUsages[16];
    unsigned int localUsageCount = 0;

    unsigned int collStackIdx[8];
    unsigned int collStackUP[8];
    unsigned int collStackU[8];
    int collDepth = 0;
    unsigned int nextCollIdx = 0;

    unsigned int fingerCollCount = 0;
    unsigned int inputBits = 0;
    unsigned int featureBits = 0;

    HID_FIELD fields[128];
    unsigned int fieldCount = 0;

    unsigned int i;

    memset(&g, 0, sizeof(g));
    memset(fields, 0, sizeof(fields));

    while (pos < len) {
        unsigned char b = desc[pos++];
        unsigned int sizeCode = b & 0x03u;
        unsigned int dataLen = (sizeCode == 3u) ? 4u : sizeCode;
        unsigned int itemType = (b >> 2) & 0x03u;
        unsigned int itemTag  = (b >> 4) & 0x0Fu;
        const unsigned char* data;

        CHECK(b != 0xFEu); /* no long items expected */
        CHECK(pos + dataLen <= len);
        data = &desc[pos];
        pos += dataLen;

        if (itemType == 1u) {
            /* Global item (persists across End Collection!) */
            switch (itemTag) {
            case 0x0u: g.UsagePage    = ReadUnsigned(data, dataLen); break;
            case 0x1u: g.LogicalMin   = ReadSigned(data, dataLen);   break;
            case 0x2u: g.LogicalMax   = ReadSigned(data, dataLen);   break;
            case 0x3u: g.PhysicalMin  = ReadSigned(data, dataLen);   break;
            case 0x4u: g.PhysicalMax  = ReadSigned(data, dataLen);   break;
            case 0x5u: g.UnitExponent = ReadUnsigned(data, dataLen); break;
            case 0x6u: g.Unit         = ReadUnsigned(data, dataLen); break;
            case 0x7u: g.ReportSize   = ReadUnsigned(data, dataLen); break;
            case 0x8u: g.ReportId     = ReadUnsigned(data, dataLen); break;
            case 0x9u: g.ReportCount  = ReadUnsigned(data, dataLen); break;
            default:
                CHECK(0 && "Unexpected global HID item tag");
                break;
            }
        } else if (itemType == 2u) {
            /* Local item (reset after every Main item) */
            if (itemTag == 0x0u) {
                CHECK(localUsageCount < 16u);
                localUsages[localUsageCount++] = ReadUnsigned(data, dataLen);
            } else {
                CHECK(0 && "Unexpected local HID item tag");
            }
        } else if (itemType == 0u) {
            /* Main item */
            unsigned int val = ReadUnsigned(data, dataLen);
            if (itemTag == 0xAu) {
                /* Collection */
                unsigned int u = (localUsageCount > 0) ? localUsages[0] : 0u;
                CHECK(collDepth < 8);
                collStackIdx[collDepth] = nextCollIdx;
                collStackUP[collDepth]  = g.UsagePage;
                collStackU[collDepth]   = u;
                if (collDepth == 0) {
                    /* Top-level Application Collection: Digitizer / Touch Screen */
                    CHECK(val == 0x01u);
                    CHECK(g.UsagePage == 0x0Du);
                    CHECK(u == 0x04u);
                } else {
                    /* Logical Collection: MUST be Digitizer (0x0D) / Finger (0x22)! */
                    CHECK(val == 0x02u);
                    CHECK(g.UsagePage == 0x0Du);
                    CHECK(u == 0x22u);
                    fingerCollCount++;
                }
                collDepth++;
                nextCollIdx++;
            } else if (itemTag == 0xCu) {
                /* End Collection */
                CHECK(collDepth > 0);
                collDepth--;
            } else if (itemTag == 0x8u || itemTag == 0x9u || itemTag == 0xBu) {
                /* Input / Output / Feature */
                unsigned int bits = g.ReportSize * g.ReportCount;
                unsigned int k;
                if (itemTag == 0x8u) inputBits += bits;
                if (itemTag == 0xBu) featureBits += bits;

                if (val & 0x01u) {
                    /* Constant padding */
                    CHECK(fieldCount < 128u);
                    fields[fieldCount].Kind = itemTag;
                    fields[fieldCount].Flags = val;
                    fields[fieldCount].CollectionIdx = collStackIdx[collDepth - 1];
                    fields[fieldCount].CollectionUsagePage = collStackUP[collDepth - 1];
                    fields[fieldCount].CollectionUsage = collStackU[collDepth - 1];
                    fields[fieldCount].UsagePage = g.UsagePage;
                    fields[fieldCount].Usage = 0;
                    fields[fieldCount].BitSize = g.ReportSize;
                    fields[fieldCount].BitCount = g.ReportCount;
                    fields[fieldCount].ReportId = g.ReportId;
                    fieldCount++;
                } else {
                    for (k = 0; k < g.ReportCount; k++) {
                        unsigned int u = (k < localUsageCount)
                            ? localUsages[k]
                            : (localUsageCount > 0 ? localUsages[localUsageCount - 1] : 0u);
                        CHECK(fieldCount < 128u);
                        fields[fieldCount].Kind = itemTag;
                        fields[fieldCount].Flags = val;
                        fields[fieldCount].CollectionIdx = collStackIdx[collDepth - 1];
                        fields[fieldCount].CollectionUsagePage = collStackUP[collDepth - 1];
                        fields[fieldCount].CollectionUsage = collStackU[collDepth - 1];
                        fields[fieldCount].UsagePage = g.UsagePage;
                        fields[fieldCount].Usage = u;
                        fields[fieldCount].LogicalMin = g.LogicalMin;
                        fields[fieldCount].LogicalMax = g.LogicalMax;
                        fields[fieldCount].PhysicalMin = g.PhysicalMin;
                        fields[fieldCount].PhysicalMax = g.PhysicalMax;
                        fields[fieldCount].UnitExponent = g.UnitExponent;
                        fields[fieldCount].Unit = g.Unit;
                        fields[fieldCount].BitSize = g.ReportSize;
                        fields[fieldCount].BitCount = 1;
                        fields[fieldCount].ReportId = g.ReportId;
                        fieldCount++;
                    }
                }
            }
            localUsageCount = 0;
        }
    }

    CHECK(collDepth == 0);
    CHECK(fingerCollCount == FT_HID_MAX_POINTS);
    CHECK((inputBits % 8u) == 0u);
    CHECK((featureBits % 8u) == 0u);
    /* Byte lengths include 1-byte Report ID */
    CHECK((1u + inputBits / 8u) == FT_HID_REPORT_LEN);
    CHECK(FT_HID_REPORT_LEN == 62u);
    CHECK((1u + featureBits / 8u) == 2u);

    /* Verify every Finger collection (1..10) has identical Digitizer + GD usages
       with zero Physical Min/Max bleed and NO Tip Pressure (0x0D:0x30). */
    for (i = 1u; i <= FT_HID_MAX_POINTS; i++) {
        int sawId = 0, sawTip = 0, sawInRange = 0, sawX = 0, sawY = 0;
        unsigned int f;
        for (f = 0; f < fieldCount; f++) {
            const HID_FIELD* fld = &fields[f];
            if (fld->CollectionIdx != i) continue;
            CHECK(fld->CollectionUsagePage == 0x0Du);
            CHECK(fld->CollectionUsage == 0x22u);
            if (fld->Flags & 0x01u) continue; /* padding */
            CHECK(!(fld->UsagePage == 0x0Du && fld->Usage == 0x30u)); /* NO Tip Pressure! */
            if (fld->UsagePage == 0x0Du && fld->Usage == 0x51u) {
                sawId++;
                CHECK(fld->LogicalMin == 0 && fld->LogicalMax == 9);
                CHECK(fld->PhysicalMin == 0 && fld->PhysicalMax == 0);
                CHECK(fld->BitSize == 8u);
            } else if (fld->UsagePage == 0x0Du && fld->Usage == 0x42u) {
                sawTip++;
                CHECK(fld->LogicalMin == 0 && fld->LogicalMax == 1);
                CHECK(fld->BitSize == 1u);
            } else if (fld->UsagePage == 0x0Du && fld->Usage == 0x32u) {
                sawInRange++;
                CHECK(fld->LogicalMin == 0 && fld->LogicalMax == 1);
                CHECK(fld->BitSize == 1u);
            } else if (fld->UsagePage == 0x01u && fld->Usage == 0x30u) {
                sawX++;
                CHECK(fld->LogicalMin == 0 && fld->LogicalMax == 1080);
                CHECK(fld->PhysicalMin == 0 && fld->PhysicalMax == 1080);
                CHECK(fld->BitSize == 16u);
            } else if (fld->UsagePage == 0x01u && fld->Usage == 0x31u) {
                sawY++;
                CHECK(fld->LogicalMin == 0 && fld->LogicalMax == 2400);
                CHECK(fld->PhysicalMin == 0 && fld->PhysicalMax == 2400);
                CHECK(fld->BitSize == 16u);
            }
        }
        CHECK(sawId == 1);
        CHECK(sawTip == 1);
        CHECK(sawInRange == 1);
        CHECK(sawX == 1);
        CHECK(sawY == 1);
    }

    /* Verify top-level Contact Count (0x54) and Contact Count Maximum (0x55),
       and ensure Scan Time (0x56) is absent so win32k uses wall-clock QPC timing. */
    {
        int sawCC = 0, sawScanTime = 0, sawCCMax = 0;
        unsigned int f;
        for (f = 0; f < fieldCount; f++) {
            const HID_FIELD* fld = &fields[f];
            if (fld->CollectionIdx != 0) continue;
            if (fld->Kind == 0x8u && fld->UsagePage == 0x0Du && fld->Usage == 0x54u) {
                sawCC++;
                CHECK(fld->LogicalMin == 0 && fld->LogicalMax == 10);
                CHECK(fld->PhysicalMin == 0 && fld->PhysicalMax == 0);
                CHECK(fld->BitSize == 8u);
            } else if (fld->Kind == 0x8u && fld->UsagePage == 0x0Du && fld->Usage == 0x56u) {
                sawScanTime++;
            } else if (fld->Kind == 0xBu && fld->UsagePage == 0x0Du && fld->Usage == 0x55u) {
                sawCCMax++;
                CHECK(fld->LogicalMin == 0 && fld->LogicalMax == 10);
                CHECK(fld->PhysicalMin == 0 && fld->PhysicalMax == 0);
                CHECK(fld->Unit == 0u);
                CHECK(fld->UnitExponent == 0u);
                CHECK(fld->BitSize == 8u);
            }
        }
        CHECK(sawCC == 1);
        CHECK(sawScanTime == 0);
        CHECK(sawCCMax == 1);
    }
}

static unsigned short
ReadLE16(const unsigned char* p)
{
    return (unsigned short)((unsigned short)p[0] | ((unsigned short)p[1] << 8));
}

static void
TestMultiTouchReportBuilder(void)
{
    unsigned char report[FT_HID_REPORT_LEN];
    unsigned short activeMask = 0;
    unsigned short lastX[FT_HID_MAX_POINTS];
    unsigned short lastY[FT_HID_MAX_POINTS];
    FT_HID_POINT pts[FT_HID_MAX_POINTS];
    unsigned int i;

    memset(lastX, 0, sizeof(lastX));
    memset(lastY, 0, sizeof(lastY));

    /* 1. Two-finger simultaneous touch down */
    pts[0].Id = 0; pts[0].Flag = 0; pts[0].X = 200; pts[0].Y = 600;
    pts[1].Id = 1; pts[1].Flag = 0; pts[1].X = 800; pts[1].Y = 1800;
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, pts, 2) == 1);
    CHECK(report[0] == FT_HID_REPORT_ID);
    CHECK(report[1] == 2u);
    CHECK(activeMask == 0x0003u);
    CHECK(report[2] == 0u && report[3] == 0x03u && ReadLE16(&report[4]) == 200u && ReadLE16(&report[6]) == 600u);
    CHECK(report[8] == 1u && report[9] == 0x03u && ReadLE16(&report[10]) == 800u && ReadLE16(&report[12]) == 1800u);

    /* 2. Pinch move: both contacts moving + out-of-range coordinate clamping */
    pts[0].Id = 0; pts[0].Flag = 2; pts[0].X = 1200; pts[0].Y = 700;  /* clamp X -> 1080 */
    pts[1].Id = 1; pts[1].Flag = 2; pts[1].X = 750;  pts[1].Y = 2600; /* clamp Y -> 2400 */
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, pts, 2) == 1);
    CHECK(report[1] == 2u);
    CHECK(activeMask == 0x0003u);
    CHECK(ReadLE16(&report[4]) == 1080u && ReadLE16(&report[6]) == 700u);
    CHECK(ReadLE16(&report[10]) == 750u && ReadLE16(&report[12]) == 2400u);

    /* 3. Finger 0 lifts explicitly while Finger 1 stays down */
    pts[0].Id = 0; pts[0].Flag = 1; pts[0].X = 1080; pts[0].Y = 700;
    pts[1].Id = 1; pts[1].Flag = 2; pts[1].X = 740;  pts[1].Y = 2350;
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, pts, 2) == 1);
    CHECK(report[1] == 2u);
    CHECK(activeMask == 0x0002u);
    CHECK(report[2] == 0u && report[3] == 0x00u);
    CHECK(report[8] == 1u && report[9] == 0x03u && ReadLE16(&report[10]) == 740u && ReadLE16(&report[12]) == 2350u);

    /* 4. Duplicate UP for Finger 0 is suppressed; Finger 1 stays down */
    pts[0].Id = 0; pts[0].Flag = 1; pts[0].X = 1080; pts[0].Y = 700;
    pts[1].Id = 1; pts[1].Flag = 2; pts[1].X = 730;  pts[1].Y = 2300;
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, pts, 2) == 1);
    CHECK(report[1] == 1u);
    CHECK(activeMask == 0x0002u);
    CHECK(report[2] == 1u && report[3] == 0x03u && ReadLE16(&report[4]) == 730u && ReadLE16(&report[6]) == 2300u);

    /* 5. Finger 1 vanishes without explicit UP -> synthesized release at LastX/LastY */
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, NULL, 0) == 1);
    CHECK(report[1] == 1u);
    CHECK(activeMask == 0x0000u);
    CHECK(report[2] == 1u && report[3] == 0x00u && ReadLE16(&report[4]) == 730u && ReadLE16(&report[6]) == 2300u);

    /* 6. Empty frame when nothing is active -> returns 0 (no bogus report) */
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, NULL, 0) == 0);
    CHECK(activeMask == 0x0000u);

    /* 7. All 10 fingers simultaneous touch down */
    for (i = 0; i < FT_HID_MAX_POINTS; i++) {
        pts[i].Id = (unsigned char)i;
        pts[i].Flag = 0;
        pts[i].X = (unsigned short)(50u + i * 100u);
        pts[i].Y = (unsigned short)(100u + i * 200u);
    }
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, pts, FT_HID_MAX_POINTS) == 1);
    CHECK(report[1] == 10u);
    CHECK(activeMask == 0x03FFu);
    for (i = 0; i < FT_HID_MAX_POINTS; i++) {
        const unsigned char* rec = &report[2u + i * FT_HID_CONTACT_LEN];
        CHECK(rec[0] == (unsigned char)i);
        CHECK(rec[1] == 0x03u);
        CHECK(ReadLE16(&rec[2]) == (unsigned short)(50u + i * 100u));
        CHECK(ReadLE16(&rec[4]) == (unsigned short)(100u + i * 200u));
    }

    /* 8. Release all 10 vanished contacts in one clean report */
    CHECK(FtHidBuildReportCore(report, &activeMask, lastX, lastY, NULL, 0) == 1);
    CHECK(report[1] == 10u);
    CHECK(activeMask == 0x0000u);
    for (i = 0; i < FT_HID_MAX_POINTS; i++) {
        const unsigned char* rec = &report[2u + i * FT_HID_CONTACT_LEN];
        CHECK(rec[0] == (unsigned char)i);
        CHECK(rec[1] == 0x00u);
    }
}

int main(void)
{
    TestHidReportDescriptor();
    TestMultiTouchReportBuilder();
    printf("hid_mt_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
