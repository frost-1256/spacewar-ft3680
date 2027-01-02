# spacewar-ft3680

Windows 11 ARM64 KMDF touchscreen driver (`FT3680Touch.sys`, `v24.0.0.9`) for the FocalTech FT3680 controller in the Nothing Phone (1) (`spacewar`, SM7325) running via [Mu-Silicium](https://github.com/frost-1256/Mu-Silicium) UEFI.

Supports tap, long-press, 10-point multi-touch, display-synced sleep/wake, and Double-Tap-to-Wake with proximity pocket guard. Verified on Windows 11 ARM64 22H2 and 26H2 (`26300.10253`).

## Architecture

- **6 MHz hardware SPI (`SPB-FD`):** Opens `\_SB.SP14` (`EpiSpi.sys` / `qcspi7325.sys`, GPIO52–55) for continuous-CS full-duplex transactions (`IOCTL_SPB_FULL_DUPLEX`, with `IOCTL_SPB_EXECUTE_SEQUENCE` fallback) using the framed SPI V2 protocol with CRC-16/Kermit. Retains `Gpio.c` bit-bang SPI strictly as an automatic fallback if SPB is unavailable.
- **Hardware `GpioInt` IRQ (GPIO81):** Connects the ACPI `GpioInt` at `PASSIVE_LEVEL` (`PassiveHandling = TRUE`) with zero idle polling timers and a 50 ms one-shot release watchdog.
- **Cold-boot PRAM firmware load:** Because FT3680 application firmware is volatile in PRAM, D0 entry downloads `C:\Windows\System32\drivers\Firmware\FT3680\ft3680_fw.bin` (legacy fallback: `C:\ft3680_fw.bin`) in ECC-verified 4 KiB packets. Warm restarts where app firmware is already running (`A3=0x56, D0=0x00`) skip PRAM reload.
- **HID over `mshidkmdf` (`UpperFilters`):** Exposes a 10-finger 62-byte report descriptor ([HidDescriptor.h](HidDescriptor.h)) and implements `IOCTL_HID_GET_STRING` (required by `hidclass`).
  - *Do not add Tip Pressure:* causes a Windows shell `combase.dll` `E_INVALIDARG` fail-fast on this stack.
  - *Do not add Scan Time:* omitting it lets `win32k` use wall-clock QPC timestamps without 16-bit wrap distortion.
- **Ghost-contact filter:** Filters stuck zero-pressure/zero-area records emitted when ADSP is active after 4 consecutive all-zero frames for the same contact ID.
- **Display-off & D3/D0 sleep/wake:** Tracks `GUID_CONSOLE_DISPLAY_STATE` alongside `EvtDeviceD0Exit`/`EvtDeviceD0Entry` to release active contacts, flush work items, and put the panel into sleep (`0xA5 = 0x03`) when the OLED turns off, resuming via GPIO105 reset on wake. Touch rails (`pm8350c` `ldo3` 2.8 V / `ldo8` 1.8 V) are voted on by UEFI prior to boot.

## Requirements

- Windows 11 ARM64 (22H2 or 26H2) on `spacewar` with `ACPI\FTSX3680` present ([Silicium-ACPI](https://github.com/frost-1256/Silicium-ACPI)) and **testsigning enabled**.
- `C:\Windows\System32\drivers\Firmware\FT3680\ft3680_fw.bin` (legacy fallback: `C:\ft3680_fw.bin`) — FT3680 V27 panel firmware. **Not included in this repository**; extract it from a `spacewar` LineageOS `focaltech_touch` kernel build (`fts_fw_recovery`).

## Build & Install

Requires Visual Studio 2022 + WDK / EWDK (`10.0.28000.0`, ARM64):

```powershell
.\build_and_sign.ps1
pnputil /add-driver FT3680Touch.inf /install
```

`build_and_sign.ps1` compiles `FT3680Touch.sys` and signs the package with a local test certificate. Diagnostic logs are written to `C:\ProgramData\FT3680\ft3680.log`.

## Files

| File | Role |
|---|---|
| `Driver.c`, `Device.c` | `DriverEntry`, `PrepareHardware`, D0/D3 power callbacks, IRQ & touch work item |
| `Ft3680.c`, `Ft3680.h` | Reset, boot-ID check, frame parsing, and diagnostic file logger |
| `FtFw.c` | ROM-boot PRAM firmware download and ECC verification |
| `Spb.c` | Native 6 MHz hardware SPB SPI (`IOCTL_SPB_FULL_DUPLEX`) |
| `Gpio.c` | TLMM register access and automatic SPI bit-bang fallback |
| `Hid.c`, `HidDescriptor.h` | 10-finger HID descriptor, `IOCTL_HID_*` handlers, and report builder |
| `FT3680Touch.inf` | Installs on `ACPI\FTSX3680` with `UpperFilters = mshidkmdf` |

## References

- LineageOS `focaltech_touch` V3.4 (FT3680 protocol and firmware recovery flow)
- Microsoft KMDF HID miniport samples
- [Mu-Silicium](https://github.com/frost-1256/Mu-Silicium) — UEFI + ACPI platform port for `spacewar`

## License

MIT — see [LICENSE](LICENSE). Panel firmware is not covered by this license and is not distributed here.
