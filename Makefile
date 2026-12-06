# Build and flash sketches for the STM32F103C8 "Blue Pill" via ST-Link.
#
# Each sketch is a directory holding a like-named .ino, per Arduino convention:
#
#     blink/blink.ino
#     serial-echo/serial-echo.ino
#
# New directories are picked up automatically -- no edits here.
#
#     make                  build every sketch
#     make blink            build one
#     make flash-blink      build, verify and flash one
#     make ocd-flash-blink  flash one via OpenOCD (recovery; see README)
#     make flash            flash $(SKETCH) (default: $(SKETCH))
#     make ocd-flash        OpenOCD-flash $(SKETCH)
#     make list             show discovered sketches
#     make probe            identify the attached ST-Link and chip
#     make clean            remove all build output

FQBN       := STMicroelectronics:stm32:GenF1:pnum=BLUEPILL_F103C8
BUILD_DIR  := build
FLASH_ADDR := 0x8000000

# Initial stack pointer expected in the vector table: top of the F103C8's
# 20 KB SRAM. Guards against flashing an image built for another MCU.
EXPECTED_SP := 20005000

# A directory is a sketch only if it contains <dir>/<dir>.ino.
# Sketches may live at the repo root or under modules/.
dirname  = $(notdir $(patsubst %/,%,$1))
SKETCH_DIRS := $(sort $(foreach d,$(wildcard */) $(wildcard modules/*/), \
                 $(if $(wildcard $(d)$(call dirname,$(d)).ino),$(d))))
SKETCHES := $(foreach d,$(SKETCH_DIRS),$(call dirname,$(d)))
sketchdir = $(filter $(1)/ %/$(1)/,$(SKETCH_DIRS))

# OpenOCD invocation for the ocd-flash-* recovery targets. CPUTAPID 0 accepts
# any TAP ID; NRST is not wired to the ST-Link, so no hardware reset line.
OPENOCD := openocd -f interface/stlink.cfg -c "set CPUTAPID 0" \
             -f target/stm32f1x.cfg -c "reset_config none separate"

# A sketch may ship a fqbn-options.txt (e.g. "usb=CDCgen") appended to the
# FQBN to enable core options. USB CDC makes `Serial` the USB serial port;
# without it the Blue Pill's USB port is dead and the host fails to enumerate.
fqbn = $(FQBN)$(if $(wildcard $(call sketchdir,$(1))fqbn-options.txt),$(strip ,$(file <$(call sketchdir,$(1))fqbn-options.txt)))

# Sketch used by the bare `flash` and `check` targets.
SKETCH ?= $(firstword $(SKETCHES))

.PHONY: all list probe clean flash check ocd-flash

all: $(SKETCHES)

# A sketch may ship a build-flags.txt with extra compiler.cpp.extra_flags
# (e.g. library configuration macros normally set via a global header), a
# compat.h force-included ahead of every translation unit (e.g. to patch
# missing declarations in a third-party library without editing it), and/or
# a compat_includes/ directory added to the include search path (e.g. to
# shim a missing/case-mismatched header a library expects).
extra_flags = $(strip \
  $(if $(wildcard $(call sketchdir,$(1))build-flags.txt),$(file <$(call sketchdir,$(1))build-flags.txt)) \
  $(if $(wildcard $(call sketchdir,$(1))compat.h),-include $(abspath $(call sketchdir,$(1))compat.h)) \
  $(if $(wildcard $(call sketchdir,$(1))compat_includes/),-I$(abspath $(call sketchdir,$(1))compat_includes)))

# Per-sketch build, check and flash targets.
define SKETCH_RULES
$(BUILD_DIR)/$(1)/$(1).ino.bin: $(wildcard $(call sketchdir,$(1))*.ino $(call sketchdir,$(1))*.h $(call sketchdir,$(1))*.cpp $(call sketchdir,$(1))*.c $(call sketchdir,$(1))build-flags.txt $(wildcard $(call sketchdir,$(1))fqbn-options.txt))
	arduino-cli compile -b "$(call fqbn,$(1))" --output-dir $(BUILD_DIR)/$(1) $(if $(call extra_flags,$(1)),--build-property "compiler.cpp.extra_flags=$(call extra_flags,$(1))") $(call sketchdir,$(1))

.PHONY: $(1) check-$(1) flash-$(1)

$(1): $(BUILD_DIR)/$(1)/$(1).ino.bin

check-$(1): $(BUILD_DIR)/$(1)/$(1).ino.bin
	@./tools/check-sp.sh $$< $(EXPECTED_SP)

flash-$(1): check-$(1)
	st-flash --reset write $(BUILD_DIR)/$(1)/$(1).ino.bin $(FLASH_ADDR)

# Recovery path for when st-flash fails (see README "Recovery"). Hold RESET
# on the board, run this, and release RESET just after it starts.
.PHONY: ocd-flash-$(1)
ocd-flash-$(1): check-$(1)
	$(OPENOCD) -c "program $(BUILD_DIR)/$(1)/$(1).ino.bin $(FLASH_ADDR) verify reset exit"
endef

$(foreach s,$(SKETCHES),$(eval $(call SKETCH_RULES,$(s))))

# Convenience aliases for the default sketch.
check: check-$(SKETCH)
flash: flash-$(SKETCH)
ocd-flash: ocd-flash-$(SKETCH)

list:
	@printf '%s\n' $(SKETCHES) | sed 's/^/  /'
	@echo "default (SKETCH): $(SKETCH)"

probe:
	st-info --probe

clean:
	rm -rf $(BUILD_DIR)
