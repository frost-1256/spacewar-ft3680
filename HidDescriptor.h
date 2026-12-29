/*++
    HidDescriptor.h -- Pure C HID Touchscreen report descriptor and multi-touch
    input report builder shared between the KMDF driver (Hid.c) and host unit
    tests (tests/hid_mt_test.c).

    Report layout (Report ID 1, 62 bytes total):
      Byte  0      : Report ID (1)
      Byte  1      : Contact Count (0..10)
      Bytes 2..61  : 10 x 6-byte Finger logical collections:
                       [0]   Contact Identifier (0..9)
                       [1]   bit0 = Tip Switch, bit1 = In Range, bits 2..7 = 0
                       [2:3] X (LE16, 0..1080)
                       [4:5] Y (LE16, 0..2400)

    Feature report (Report ID 1, 2 bytes total):
      Byte  0      : Report ID (1)
      Byte  1      : Contact Count Maximum (10)

    NOTE 1: Tip Pressure (0x0D:0x30) is deliberately ABSENT (XAML combase.dll crash).
    NOTE 2: Scan Time (0x0D:0x56) is deliberately ABSENT so win32k uses wall-clock QPC
    timestamps (adding Scan Time with 16-bit wrapping ticks caused tap->right-click and
    swipe->tap gesture misrecognition on hardware 2026-12-29).
--*/
#pragma once

#define FT_HID_PANEL_MAX_X    1080u
#define FT_HID_PANEL_MAX_Y    2400u
#define FT_HID_MAX_POINTS     10u
#define FT_HID_REPORT_ID      1u
#define FT_HID_CONTACT_LEN    6u
#define FT_HID_REPORT_LEN     (1u + 1u + FT_HID_MAX_POINTS * FT_HID_CONTACT_LEN)

typedef struct _FT_HID_POINT {
    unsigned char  Id;
    unsigned char  Flag;       /* 0 = down, 1 = up, 2 = contact */
    unsigned short X;
    unsigned short Y;
} FT_HID_POINT;

/* One Finger logical collection (6 bytes in the input report).
   Every collection explicitly sets Usage Page (Digitizer) and resets
   Physical Minimum/Maximum to 0 so Global Items from the preceding
   contact's Generic Desktop X/Y never bleed into contacts #2..#10. */
#define FT_HID_FINGER_COLLECTION \
    0x05, 0x0D,                                 /*   Usage Page (Digitizer) */ \
    0x09, 0x22,                                 /*   Usage (Finger) */ \
    0xA1, 0x02,                                 /*   Collection (Logical) */ \
        0x09, 0x51,                             /*     Usage (Contact Identifier) */ \
        0x15, 0x00, 0x25, 0x09,                 /*     Logical Min 0, Max 9 */ \
        0x35, 0x00, 0x45, 0x00,                 /*     Physical Min 0, Max 0 (reset) */ \
        0x75, 0x08, 0x95, 0x01, 0x81, 0x02,     /*     Input (Data,Var,Abs) */ \
        0x09, 0x42,                             /*     Usage (Tip Switch) */ \
        0x09, 0x32,                             /*     Usage (In Range) */ \
        0x15, 0x00, 0x25, 0x01,                 /*     Logical Min 0, Max 1 */ \
        0x75, 0x01, 0x95, 0x02, 0x81, 0x02,     /*     Input (Data,Var,Abs) */ \
        0x75, 0x06, 0x95, 0x01, 0x81, 0x03,     /*     Input (Cnst) padding */ \
        0x05, 0x01,                             /*     Usage Page (Generic Desktop) */ \
        0x09, 0x30,                             /*     Usage (X) */ \
        0x16, 0x00, 0x00, 0x26, 0x38, 0x04,     /*     Logical 0..1080 */ \
        0x36, 0x00, 0x00, 0x46, 0x38, 0x04,     /*     Physical 0..1080 */ \
        0x75, 0x10, 0x95, 0x01, 0x81, 0x02,     /*     Input (Data,Var,Abs) */ \
        0x09, 0x31,                             /*     Usage (Y) */ \
        0x16, 0x00, 0x00, 0x26, 0x60, 0x09,     /*     Logical 0..2400 */ \
        0x36, 0x00, 0x00, 0x46, 0x60, 0x09,     /*     Physical 0..2400 */ \
        0x75, 0x10, 0x95, 0x01, 0x81, 0x02,     /*     Input (Data,Var,Abs) */ \
    0xC0                                        /*   End Collection */

#define FT_HID_REPORT_DESCRIPTOR_BYTES \
    0x05, 0x0D,                                 /* Usage Page (Digitizer) */ \
    0x09, 0x04,                                 /* Usage (Touch Screen) */ \
    0xA1, 0x01,                                 /* Collection (Application) */ \
        0x85, FT_HID_REPORT_ID,                 /*   Report ID (1) */ \
        0x09, 0x54,                             /*   Usage (Contact Count) */ \
        0x15, 0x00, 0x25, 0x0A,                 /*   Logical Min 0, Max 10 */ \
        0x35, 0x00, 0x45, 0x00,                 /*   Physical Min 0, Max 0 */ \
        0x75, 0x08, 0x95, 0x01, 0x81, 0x02,     /*   Input (Data,Var,Abs) */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 1 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 2 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 3 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 4 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 5 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 6 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 7 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 8 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 9 */ \
        FT_HID_FINGER_COLLECTION,               /*   Contact 10 */ \
        0x05, 0x0D,                             /*   Usage Page (Digitizer) */ \
        0x09, 0x55,                             /*   Usage (Contact Count Maximum) */ \
        0x15, 0x00, 0x25, 0x0A,                 /*   Logical Min 0, Max 10 */ \
        0x35, 0x00, 0x45, 0x00,                 /*   Physical Min 0, Max 0 */ \
        0x75, 0x08, 0x95, 0x01, 0xB1, 0x02,     /*   Feature (Data,Var,Abs) */ \
    0xC0                                        /* End Collection */

/* Build one parallel-mode HID touchscreen input report.
   Returns 1 if a non-empty report was written to Report[FT_HID_REPORT_LEN],
   0 if there are no contacts to report (e.g. duplicate UP suppression). */
static __inline int
FtHidBuildReportCore(
    unsigned char* Report,
    unsigned short* ActiveMask,
    unsigned short* LastX,
    unsigned short* LastY,
    const FT_HID_POINT* Points,
    unsigned long PointCount)
{
    unsigned long i;
    unsigned long out = 0;
    unsigned short presentDown = 0;
    unsigned short presentAny = 0;

    for (i = 0; i < FT_HID_REPORT_LEN; i++) {
        Report[i] = 0;
    }
    Report[0] = (unsigned char)FT_HID_REPORT_ID;

    for (i = 0; i < PointCount && out < FT_HID_MAX_POINTS; i++) {
        unsigned char id = Points[i].Id;
        unsigned char flag = Points[i].Flag;
        int tip;
        unsigned short x;
        unsigned short y;
        unsigned char* rec;

        if (id >= FT_HID_MAX_POINTS || flag == 3u) {
            continue;
        }
        /* Ignore duplicate IDs within the same hardware frame. */
        if (presentAny & (unsigned short)(1u << id)) {
            continue;
        }
        tip = (flag == 0u || flag == 2u) ? 1 : 0;
        /* Suppress duplicate UP records for contacts already released. */
        if (!tip && !((*ActiveMask) & (unsigned short)(1u << id))) {
            continue;
        }

        x = Points[i].X;
        y = Points[i].Y;
        if (x > FT_HID_PANEL_MAX_X) {
            x = (unsigned short)FT_HID_PANEL_MAX_X;
        }
        if (y > FT_HID_PANEL_MAX_Y) {
            y = (unsigned short)FT_HID_PANEL_MAX_Y;
        }

        rec = &Report[2u + out * FT_HID_CONTACT_LEN];
        rec[0] = id;
        rec[1] = tip ? 0x03u : 0x00u;           /* Tip Switch + In Range */
        rec[2] = (unsigned char)(x & 0xFFu);
        rec[3] = (unsigned char)(x >> 8);
        rec[4] = (unsigned char)(y & 0xFFu);
        rec[5] = (unsigned char)(y >> 8);
        out++;

        presentAny = (unsigned short)(presentAny | (unsigned short)(1u << id));
        if (tip) {
            presentDown = (unsigned short)(presentDown | (unsigned short)(1u << id));
            LastX[id] = x;
            LastY[id] = y;
        }
    }

    /* Contacts that were down last frame but vanished without an explicit UP
       must still emit a clean release record so Windows never holds a stuck finger. */
    {
        unsigned short vanished = (unsigned short)((*ActiveMask) & (unsigned short)(~presentAny));
        unsigned long id;
        for (id = 0; id < FT_HID_MAX_POINTS && out < FT_HID_MAX_POINTS; id++) {
            if (vanished & (unsigned short)(1u << id)) {
                unsigned char* rec = &Report[2u + out * FT_HID_CONTACT_LEN];
                rec[0] = (unsigned char)id;
                rec[1] = 0x00u;                 /* Tip up, out of range */
                rec[2] = (unsigned char)(LastX[id] & 0xFFu);
                rec[3] = (unsigned char)(LastX[id] >> 8);
                rec[4] = (unsigned char)(LastY[id] & 0xFFu);
                rec[5] = (unsigned char)(LastY[id] >> 8);
                out++;
            }
        }
    }

    *ActiveMask = presentDown;
    if (out == 0) {
        return 0;
    }

    Report[1] = (unsigned char)out;
    return 1;
}
