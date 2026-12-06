# stm32_bluepill

Projects with the STM32F103C8T6 board
Memory specs: 20 KiB SRAM, 64 KiB flash

## Toolchain: STM32 core and STM32Tools

Builds use `arduino-cli` with the STM32duino core
(`STMicroelectronics:stm32`, currently 3.1.0). The core pulls in its tool
packages as dependencies, including **STM32Tools** (currently 2.5.1): the
upload wrappers (`stm32CubeProg.sh`, `hid-flash`, `maple_upload`, `dfu-util`)
and the Linux udev rules. They land in
`~/.arduino15/packages/STMicroelectronics/tools/STM32Tools/<version>/`.

STM32Tools is not installed on its own; installing or upgrading the core
installs the STM32Tools version that core release requires.

First install:
```sh
# Register the STM32duino board index (once)
arduino-cli config add board_manager.additional_urls \
  https://github.com/stm32duino/BoardManagerFiles/raw/main/package_stmicroelectronics_index.json

arduino-cli core update-index
arduino-cli core install STMicroelectronics:stm32   # also installs STM32Tools

# udev rules for the Maple DFU and HID bootloaders (see PROG_USB.md),
# and adds you to the dialout group
cd ~/.arduino15/packages/STMicroelectronics/tools/STM32Tools/*/linux   # the single installed version
./install.sh
sudo cp 99-stm32_hid_bl.rules /etc/udev/rules.d/   # install.sh skips this one
sudo udevadm control --reload-rules
```

If `arduino-cli` prints `missing package index for STMicroelectronics:stm32`,
the board index URL above is not registered: it then cannot see newer
releases and wrongly reports the core as up to date. Run the
`config add` line, then `update-index`.

Update:
```sh
arduino-cli core update-index
arduino-cli core list                              # Installed vs Latest
arduino-cli core upgrade STMicroelectronics:stm32  # brings the matching STM32Tools
ls ~/.arduino15/packages/STMicroelectronics/tools/STM32Tools/
```

The upgrade replaces the core and uninstalls tool versions the new core no
longer needs (e.g. 3.0.0 → 3.1.0 swapped STM32Tools 2.5.0 for 2.5.1), so
paths containing a tool version change. Rerun the udev steps from the new
version's `linux/` directory if the rules changed. To go back to a specific
release, install it explicitly, e.g.
`arduino-cli core install STMicroelectronics:stm32@3.0.0`.

STM32CubeProgrammer (used by `upload_method=swdMethod`/`serialMethod`) is a
separate download from ST and is not part of STM32Tools; this repo flashes
with `st-flash`/OpenOCD instead (see below).

## Check ST-Link connection
```sh
# Probe the ST-Link connection
st-info --probe

# Erase flash memory
st-flash --flash=128k erase
```

## Recovery: `make flash` fails

Symptoms (typically after flashing a sketch that enters sleep mode, which
cuts off SWD):

- `Failed to enter SWD mode` / `Failed to connect to target`
- `st-info --probe` shows `chipid: 0x000`, flash/sram `0`
- After a reset: `Unknown memory region`, or `Flash loader run error`
  (st-flash cannot read the chip info and picks the wrong flash loader)

The ST-Link's NRST line is not wired to the Blue Pill, so
`--connect-under-reset` does not work; the reset must be done by hand.
Wiring ST-Link RST to the board's `R` pin would remove the need for this.

Procedure:

1. Install OpenOCD once: `sudo apt install openocd`
2. Hold the **RESET** button on the Blue Pill.
3. Run `make ocd-flash-<sketch>` (or `make ocd-flash` for the default sketch).
4. Release RESET right after the command starts.

Equivalent manual command:
```sh
openocd -f interface/stlink.cfg -c "set CPUTAPID 0" -f target/stm32f1x.cfg \
  -c "reset_config none separate" \
  -c "program build/<sketch>/<sketch>.ino.bin 0x08000000 verify reset exit"
```

Success shows `Verified OK` and `Resetting Target`. If the chip is in a bad
state, `st-flash --flash=128k erase` (RESET held) mass-erases it first.
Once a non-sleeping sketch is running, plain `make flash-<sketch>` works
again (confirmed: no RESET button or OpenOCD needed). The `libusb ... errno=13`
warnings `st-flash` prints are harmless.

## Serial over USB

By default the core builds with `usb=none`: `Serial` is hardware UART1
(PA9/PA10) and the Blue Pill's USB port is dead. The board's D+ pull-up still
announces a device, so the host logs `device descriptor read/64, error -71`
and fails to enumerate it.

To get `Serial` on the USB port, put a `fqbn-options.txt` in the sketch
directory containing the core option (no newline needed):
```
usb=CDCgen
```
The Makefile appends it to the FQBN (`...:pnum=BLUEPILL_F103C8,usb=CDCgen`).
Only sketches with this file are affected; the others keep UART `Serial`.
`CDCgen` makes the generic `Serial` the USB CDC port; it also frees PA9, which
UART1 would otherwise claim. Example: `modules/eInkRTCClock`.

Using it:

1. Flash the sketch, then reset or replug the board.
2. `dmesg | tail` should show a CDC ACM device, and `/dev/ttyACM0` appears.
3. Open it at any baud rate (the value is ignored over USB CDC), e.g.
   `screen /dev/ttyACM0 115200` (exit: `Ctrl-A` then `K`), or
   `picocom -b 115200 /dev/ttyACM0`.
4. Your user must be in the `dialout` group:
   `sudo usermod -aG dialout $USER`, then log out and back in.

Notes:

- The port disappears while the board resets or reflashes; reopen it after.
- Sketches should not block forever on `while (!Serial)`; use a timeout, e.g.
  `while (!Serial && millis() < 3000);`.
- If it still does not enumerate, the Blue Pill's D+ pull-up (R10) may be
  10 k instead of 1.5 k. Replace it with 1.5 k, or add 1.8 k in parallel
  between PA12 (D+) and 3.3 V.

[Detailed Specs](https://stm32-base.org/boards/STM32F103C8T6-Blue-Pill)
