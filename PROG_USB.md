# Programming the Blue Pill over USB

The STM32F103's built-in ROM bootloader **cannot** load firmware over USB. It
only supports USART1 (PA9/PA10, with BOOT0 = 1). To program the board through
its own micro-USB port, a USB bootloader must first be written to the start of
flash. That takes the ST-Link **once**; after that, sketches upload over USB.

This guide uses the **STM32 HID Bootloader v2.2** (Serasidis), which the
official STM32duino core supports as `upload_method=hidMethod`. A Maple DFU
alternative is described at the end.

| | HID Bootloader 2.2 | Maple DFU 2.0 |
|---|---|---|
| Flash used | 2 KB (sketch at `0x08000800`) | 8 KB (sketch at `0x08002000`) |
| Host driver | none (USB HID) | DFU (`dfu-util`) |
| Core option | `upload_method=hidMethod` | `upload_method=dfu2Method` |
| Host tool | `hid-flash` (bundled with the core) | `maple_upload` (bundled) |

Both tools ship in
`~/.arduino15/packages/STMicroelectronics/tools/STM32Tools/2.5.1/`.

---

## 0. Hardware check: the D+ pull-up (R10)

USB requires a 1.5 kΩ pull-up from D+ (PA12) to 3.3 V. Many Blue Pills fit
10 kΩ or 4.7 kΩ at R10 instead. Some hosts tolerate it and others fail to
enumerate (`device descriptor read/64, error -71` in `dmesg`).

If enumeration is unreliable, either replace R10 with 1.5 kΩ or solder about
1.8 kΩ between PA12 and 3.3 V, in parallel with the existing resistor.

## 1. Get the bootloader binary

From <https://github.com/Serasidis/STM32_HID_Bootloader/releases>, download
the latest release and take, for the F103 with the LED on PC13:

```
F1/bootloader_only_binaries/hid_generic_pc13.bin
```

Put it somewhere outside the repo, e.g. `~/stm32/hid_generic_pc13.bin`.

## 2. Flash the bootloader with the ST-Link (one time)

With the ST-Link wired as usual (SWDIO, SWCLK, GND, 3.3 V):

```sh
st-flash erase
st-flash --reset write ~/stm32/hid_generic_pc13.bin 0x8000000
```

If `st-flash` cannot connect (e.g. a sleeping sketch is running), follow the
"Recovery" section of `README.md` first.

After the reset there is no valid sketch, so the bootloader stays active and
the PC13 LED blinks. `lsusb` should show:

```
ID 1209:beba Generic STM32_HID_Bootloader
```

**Do not use `make flash-<sketch>` after this.** It writes to `0x8000000` and
overwrites the bootloader. If that happens, repeat this step.

## 3. Allow non-root access (Linux, one time)

```sh
sudo cp ~/.arduino15/packages/STMicroelectronics/tools/STM32Tools/2.5.1/linux/99-stm32_hid_bl.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules && sudo udevadm trigger
```

Your user must also be in the `dialout` group to use `/dev/ttyACM0` (see
"Serial over USB" in `README.md`).

## 4. Build sketches for the bootloader

The sketch must be **linked** for the bootloader: `hidMethod` moves the
vector table to `0x08000800` and enables the auto-reset hook. A binary built
for the ST-Link (linked at `0x08000000`) will not run behind the bootloader.

Add `upload_method=hidMethod` to the FQBN. Also enable USB CDC so that
`Serial` is on USB and auto-reset works (step 5):

```
STMicroelectronics:stm32:GenF1:pnum=BLUEPILL_F103C8,upload_method=hidMethod,usb=CDCgen
```

With this repo's Makefile, that means putting the following in the sketch's
`fqbn-options.txt`:

```
upload_method=hidMethod,usb=CDCgen
```

Then build as usual:

```sh
make <sketch>
```

The `check-<sketch>` stack-pointer test still works: the initial SP at the
start of the image is unchanged.

## 5. Upload

### Automatic (sketch is running with USB CDC)

```sh
arduino-cli upload \
  -b "STMicroelectronics:stm32:GenF1:pnum=BLUEPILL_F103C8,upload_method=hidMethod,usb=CDCgen" \
  -p /dev/ttyACM0 --input-dir build/<sketch> <path/to/sketch>
```

or call the tool directly:

```sh
~/.arduino15/packages/STMicroelectronics/tools/STM32Tools/2.5.1/hid-flash.sh \
  build/<sketch>/<sketch>.ino.bin ttyACM0
```

How it works: `hid-flash` sends the magic string `1EAF` to the CDC port. The
core (built with `-DBL_HID`) catches it, writes `0x424C` to backup register
DR4 (and DR10), and resets. On reset, the bootloader sees the magic value, stays
in HID mode, and receives the new image.

### Manual (no USB CDC, crashed sketch, or sleeping sketch)

Force the bootloader to stay active:

1. Set the **BOOT1** jumper (PB2) to **1**. Leave BOOT0 at 0.
2. Press RESET. The PC13 LED blinks and `lsusb` shows `1209:beba`.
3. Run `hid-flash` as above. The port argument is required by the tool, but
   no `ttyACM` device exists in this state, so the reset step is skipped.
   *(Not yet tested on this setup; if the tool refuses, report the output.)*
4. Set BOOT1 back to **0** and press RESET to run the sketch.

## 6. Notes and caveats

- **Sleep sketches** (`rtc_sleep`, `eInkRTCClock`): the bootloader runs on
  every reset, before the sketch. Even if the sketch sleeps and the USB
  peripheral is dead, BOOT1 = 1 plus RESET always reaches the bootloader. No
  OpenOCD recovery is needed.
- **Backup registers**: the HID magic uses BKP DR4 and DR10. This repo's RTC
  sketches use DR1 (`eInkClock`), so there is no conflict. Do not use DR4/DR10
  in sketches built with `hidMethod`.
- **Flash budget**: the usable flash drops by 2 KB (64 KB → 62 KB).
- **Debugging**: GDB over the ST-Link still works (see the GDB debugging
  notes). Keep the ST-Link for that and for re-installing the bootloader.
- **Going back to ST-Link-only**: rebuild the sketch without `hidMethod` in
  `fqbn-options.txt` and run `make flash-<sketch>`. That overwrites the
  bootloader.

---

## Alternative: Maple DFU bootloader (STM32duino-bootloader)

Use this if HID does not work on your host. It is larger (8 KB) and needs DFU
access.

1. Get `generic_boot20_pc13.bin` from
   <https://github.com/rogerclarkmelbourne/STM32duino-bootloader> (`binaries/`).
2. Flash it as in step 2:
   `st-flash --reset write generic_boot20_pc13.bin 0x8000000`.
3. Install the udev rule: `.../STM32Tools/2.5.1/linux/45-maple.rules`.
4. Use `upload_method=dfu2Method,usb=CDCgen` in `fqbn-options.txt`. The sketch
   is linked at `0x08002000`.
5. Upload with `arduino-cli upload -p /dev/ttyACM0 ...` as above. The core
   resets into the bootloader when it receives `1EAF`. For manual entry, press
   RESET and upload during the bootloader's brief fast-blink window after
   reset.

## Alternative without any bootloader: USART1 + USB-serial adapter

The ROM bootloader can be used with a 3.3 V USB-to-UART adapter:

1. Wire adapter TX → PA10, RX → PA9, GND → GND.
2. Set the **BOOT0** jumper to 1 and press RESET.
3. `stm32flash -w build/<sketch>/<sketch>.ino.bin -v -g 0x0 /dev/ttyUSB0`
4. Set BOOT0 back to 0 and press RESET.

This uses normal ST-Link-linked binaries (address `0x08000000`), so no build
changes are needed.
