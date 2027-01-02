# spacewar-ft3680

A Windows KMDF touchscreen driver for the **FocalTech FT3680** controller in the
**Nothing Phone (1)** (codename `spacewar`, SM7325), for Windows 11 ARM64 running
via the [Mu-Silicium](https://github.com/frost-1256/Mu-Silicium) UEFI port.

Tap, release, long-press (press-and-hold), 10-point multi-touch (`v24.0.0.8`), and Double-Tap-to-Wake with proximity pocket guard (`v24.0.0.6`) work.
Live-verified on real Nothing Phone (1) hardware running Windows 11 ARM64 **22H2 and 26H2 (`26300.10253`)** (`v24.0.0.9`).

## Why this driver looks the way it does

The FT3680 hangs off Qualcomm's **QUP1 SE5 hardware SPI controller** (`\_SB.SP14`,
`qcspi7325.sys`, 6 MHz). Earlier bring-up builds bit-banged SPI over TLMM GPIO52–55
and polled GPIO81 every 10 ms; as of **2026-12-27 (`v24.0.0.4`)** the driver uses
**native hardware SPI (`IOCTL_SPB_FULL_DUPLEX`)**, **native hardware `GpioInt`
interrupts (GPIO81 at `PASSIVE_LEVEL`)**, a 50 ms one-shot release watchdog, and
**display-state & D3/D0 sleep/wake (`GUID_CONSOLE_DISPLAY_STATE`, ~225 ms instant
resume)**, keeping bit-banging and 10 ms polling strictly as automatic fallbacks
if SPB or `GpioInt` is unavailable.
Highlights:

- **Native 6 MHz hardware SPI (`SPB-FD`)**: opens `\_SB.SP14` (`GENERIC_READ | GENERIC_WRITE`)
  and performs continuous-CS full-duplex transactions (`IOCTL_SPB_FULL_DUPLEX`, with
  `IOCTL_SPB_EXECUTE_SEQUENCE` fallback) matching Linux `focaltech_touch` `spi_sync()`.
  Writes pack the 7-byte SPI V2 header + payload into a single contiguous write
  (`WdfIoTargetSendWriteSynchronously`). Because `qcspi7325.sys` natively owns
  GPIO52–55 (`mux=1` / `qup15`), PnP rescans no longer fight over pin muxing.
- **Native hardware `GpioInt` IRQ (GPIO81)**: connects the ACPI `GpioInt` at
  `PASSIVE_LEVEL` (`InterruptRaw` + `InterruptTranslated` + `PassiveHandling = TRUE` +
  `WDF_NO_OBJECT_ATTRIBUTES`, fixing the earlier `0xC020020F`
  `STATUS_WDF_PARENT_ASSIGNMENT_NOT_ALLOWED` error). Zero idle polling timers.
- **Framed SPI V2 protocol** with CRC-16/Kermit, as documented from the
  LineageOS `focaltech_touch` driver (see References).
- **Fast host firmware download on cold boot**: the FT3680 boots into ROM and its
  application firmware is volatile, so the driver loads
  `C:\Windows\System32\drivers\Firmware\FT3680\ft3680_fw.bin` (falling back to
  legacy `C:\ft3680_fw.bin`)
  into PRAM at D0 entry in 4 KiB packets (ECC-verified), then starts the app firmware.
  On warm restarts where app firmware is already running (`A3=0x56, D0=0x00`), the
  PRAM download is skipped cleanly.
- **HID over `mshidkmdf`** (UpperFilters). Implements the IOCTL_HID_* surface
  including `IOCTL_HID_GET_STRING` — without it, hidclass silently refuses to
  adopt the device. The report descriptor is the Microsoft minimal 10-finger
  form (contact ID / tip / in-range / X / Y, 62-byte reports, with every Finger
  logical collection explicitly resetting `Usage Page (Digitizer)` and
  `Physical Min/Max = 0` via [HidDescriptor.h](HidDescriptor.h) as of `v24.0.0.8`).
  *Do not add Tip Pressure*: a descriptor carrying it crashed the Windows
  shell (combase.dll fail-fast, E_INVALIDARG) on this stack. *Do not add Scan
  Time*: omitting it lets `win32k` use wall-clock QPC timestamps cleanly without
  16-bit wrap / duplicate-IRQ gesture distortion.
- **Ghost-contact filter**: with the ADSP subsystem running, the panel emits
  stuck records with raw pressure = 0 and raw area = 0; a record is dropped
  only after 4 consecutive all-zero frames for the same contact ID.
- **Automatic bit-bang fallback (`Gpio.c` / `PinPolicy.h`)**: retained solely as a
  safety net if hardware SPB bring-up fails on older DSDT/driver configurations.
- **Display-off & D3/D0 sleep/wake (`v24.0.0.4`)**: registers
  `PoRegisterPowerSettingCallback(GUID_CONSOLE_DISPLAY_STATE)` alongside
  `EvtDeviceD0Exit`/`EvtDeviceD0Entry`. On screen-off or D3, active contacts are
  cleanly released (`HidReleaseAllActive`), work items flush, and the controller
  enters sleep (`0xA5 = 0x03`) so pocket touches cannot fire while the OLED is off.
  On screen-on, a GPIO105 reset pulse + fast `A3=0x56 / D0=0x00` pre-check resumes
  touch in **~225 ms** (skipping 64 KB PRAM reload when PRAM survives, or reloading
  in ~810 ms over 6 MHz SPB if needed).
- **Power is not the driver's job**: the touch rails (pm8350c ldo3 2.8 V /
  ldo8 1.8 V) are voted on by the UEFI before Windows starts.

## Requirements

- Windows 11 ARM64 (**22H2 & 26H2 `26300.10253` live-verified**) on spacewar with the `ACPI\FTSX3680` device present
  (the spacewar DSDT in [Silicium-ACPI](https://github.com/frost-1256/Silicium-ACPI)
  provides it), **testsigning enabled**.
- `C:\Windows\System32\drivers\Firmware\FT3680\ft3680_fw.bin` (legacy fallback:
  `C:\ft3680_fw.bin`) — the FT3680 panel firmware (V27). **Not included in this
  repo** (it is FocalTech firmware, distributed with the device); extract it
  from a LineageOS build for spacewar, where it is embedded in the
  `focaltech_touch` kernel driver (`fts_fw_recovery`).

## Build

Visual Studio 2022 + WDK (developed against the EWDK/WDK 28000 headers),
ARM64 configuration:

```powershell
.\build_and_sign.ps1
```

This builds `FT3680Touch.sys` and signs it with a self-signed test
certificate (created on first run). Install with `pnputil /add-driver
FT3680Touch.inf /install` or stage it offline with DISM.

## Files

| File | Role |
|---|---|
| `Driver.c` | DriverEntry, EvtDeviceAdd, queues |
| `Device.c` | PrepareHardware, D0 entry/exit, poll timer, touch work item |
| `Ft3680.c` | Chip layer: reset, boot-ID, bring-up retries, frame parse, file logger |
| `FtFw.c` | PRAM firmware download (ROM boot flow, ECC check) |
| `Gpio.c` | TLMM register access and the SPI bit-bang engine |
| `Spb.c` | Native 6 MHz hardware SPB SPI (`IOCTL_SPB_FULL_DUPLEX`, primary path on `EpiSpi`/`qcspi7325`) |
| `Hid.c` | HID descriptor, IOCTL_HID_* handlers, report building |
| `Ft3680.h` | Shared types and prototypes |
| `FT3680Touch.inf` | Installs for `ACPI\FTSX3680`, UpperFilters = mshidkmdf |

The driver writes a diagnostic log to `C:\ProgramData\FT3680\ft3680.log`.

## References

- LineageOS `focaltech_touch` V3.4 (FT3680 protocol and firmware recovery flow)
- Microsoft KMDF HID miniport samples (minimal descriptor form)
- [Mu-Silicium fork](https://github.com/frost-1256/Mu-Silicium) — UEFI + ACPI
  side of the spacewar Windows port

## License

MIT — see [LICENSE](LICENSE). The panel firmware is not covered by this
license and is not distributed here.
