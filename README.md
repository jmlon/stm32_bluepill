# stm32_bluepill

Projects with the STM32F103C8T6 board
Memory specs: 20 KiB SRAM, 64 KiB flash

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
