# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# Initialise pico_sdk from installed location
# (note this can come from environment, CMake cache etc)
#set(PICO_SDK_PATH "../../../pico-sdk")

# Make our in-tree custom board files (e.g. waveshare_rp2350_pizero.h) discoverable
# by PICO_BOARD=<name>. Must be set BEFORE pico_sdk_import.cmake — the board file
# is located during SDK import, not pico_sdk_init().
list(APPEND PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)

# RP2040_PIZERO above 252 MHz: the flash at clk_sys / 4 (the board's / 2 is
# 126 MHz at 252, the W25Q128 allows 133). Before pico_sdk_init, so that
# boot stage 2 gets it too.
if(HARDWARE_TARGET STREQUAL "RP2040_PIZERO" AND DEFINED DVI_MODE AND NOT DVI_MODE STREQUAL "252")
    add_compile_definitions(PICO_FLASH_SPI_CLKDIV=4)
endif()

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(infoNES C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# Add executable. Default name is the project name, version 0.1

add_subdirectory(drivers/fatfs)
# flashfs (read-only FAT32 image in XIP flash) is opt-in per target.
# When the target's elseif block below sets HARDWARE_TARGET_FLASHFS, we add
# the subdirectory here so the sdcard driver can see flashfs as a TARGET
# and pull in its header for the drive-1 dispatch.
if (HARDWARE_TARGET STREQUAL "GAMEPI20")
    add_subdirectory(drivers/flashfs)
endif()
add_subdirectory(drivers/sdcard)

add_executable(infoNES InfoNES.cpp K6502.cpp InfoNES_Mapper.cpp InfoNES_pAPU.cpp tar.cpp audio.c i2s_output.c menu.cpp RomLister.cpp FrensHelpers.cpp main.cpp console_keys.c )

pico_set_program_name(infoNES "infoNES")
pico_set_program_version(infoNES "0.1")

pico_enable_stdio_uart(infoNES 1)
pico_enable_stdio_usb(infoNES 1)

# Add the standard library to the build
target_link_libraries(infoNES pico_stdlib)

# ── Hardware target selection ────────────────────────────────────────────────
# Set HARDWARE_TARGET to one of:
#   ORIGINAL_RP2040   — RP2040 + ILI9341 320×240, spi0 LCD / spi1 SD (separate buses)
#   PICO_RESTOUCH     — RP2350 + ST7789  320×240, spi1 shared by LCD, SD, touch (current default)
#   WAVESHARE_LCD13   — RP2350 + ST7789  240×240, spi1 LCD only, GPIO buttons+joystick
#   GAMEPI20          — RP2350-PiZero in a Waveshare GamePi20 (ILI9341)
#   RP2040_PIZERO     — Waveshare RP2040-PiZero: HDMI from PIO, no LCD
set(HARDWARE_TARGET "PICO_RESTOUCH" CACHE STRING
    "Hardware target: ORIGINAL_RP2040 | PICO_RESTOUCH | WAVESHARE_LCD13 | GAMEPI20 | RP2040_PIZERO")

if(HARDWARE_TARGET STREQUAL "ORIGINAL_RP2040")
    # RP2040 + ILI9341 — LCD on spi0, SD on spi1 (separate buses, no touch, no I2C controller)
    set(LCD_CONTROLLER "ILI9341")
    set(LCD_SPI  "spi0")
    set(LCD_DC   "20")
    set(LCD_CS   "17")
    set(LCD_CLK  "18")
    set(LCD_MOSI "19")
    set(LCD_RST  "21")
    set(LCD_BL   "22")
    set(LCD_MISO "-1")
    set(TOUCH_CS "-1")
    set(SD_SPI   "spi1")
    set(SD_CS    "13")
    set(SD_SCK   "10")
    set(SD_MOSI  "11")
    set(SD_MISO  "12")
    set(DISPLAY_WIDTH "320")
    set(DISPLAY_HEIGHT "240")
    set(NES_FIRST_SCANLINE "4")
    set(NES_LAST_SCANLINE "235")
    set(CONTROLLER_TYPE "NONE")

elseif(HARDWARE_TARGET STREQUAL "PICO_RESTOUCH")
    # RP2350 + ST7789 — spi1 shared by LCD, SD card, and XPT2046 touch controller
    set(LCD_CONTROLLER "ST7789")
    set(LCD_SPI  "spi1")
    set(LCD_DC   "8")
    set(LCD_CS   "9")
    set(LCD_CLK  "10")
    set(LCD_MOSI "11")
    set(LCD_RST  "15")
    set(LCD_BL   "13")
    set(LCD_MISO "-1")
    set(TOUCH_CS "16")
    set(SD_SPI   "spi1")
    set(SD_CS    "22")
    set(SD_SCK   "10")
    set(SD_MOSI  "11")
    set(SD_MISO  "12")
    set(DISPLAY_WIDTH "320")
    set(DISPLAY_HEIGHT "240")
    set(NES_FIRST_SCANLINE "4")
    set(NES_LAST_SCANLINE "235")
    set(CONTROLLER_TYPE "NUNCHUCK")
    # Nunchuck moved off i2c1/GP26-27 to i2c0/GP4-5: the Pico Audio I2S shield
    # takes GP26/27/28 (DIN/BCK/LRCK). Set AUDIO_OUTPUT to PWM below and the
    # old i2c1 pins are free again.
    set(NUNCHUCK_I2C_BUS "i2c0")
    set(NUNCHUCK_SDA "4")
    set(NUNCHUCK_SCL "5")
    # Waveshare Pico Audio shield (external I2S DAC) instead of PWM audio.
    set(AUDIO_OUTPUT "I2S")
    set(I2S_DATA_PIN "26")        # DIN
    set(I2S_CLOCK_PIN_BASE "27")  # BCK=27, LRCK=28 (must be consecutive)
    # Output gain after DC removal; saturates rather than wrapping. Only a
    # default: a plain set() here would shadow -DI2S_GAIN_PERCENT=<n> from the
    # command line (a cache variable), silently ignoring it.
    # 50: full scale sounded harsh through the Pico Audio's line output (the
    # mixer itself cannot clip); half sounded better by ear (2026-12-15).
    if(NOT DEFINED I2S_GAIN_PERCENT)
        set(I2S_GAIN_PERCENT "50")
    endif()

elseif(HARDWARE_TARGET STREQUAL "WAVESHARE_LCD13")
    # RP2350 + ST7789 240x240 — spi1 LCD only (no SD slot, no touch), GPIO buttons + joystick
    set(LCD_CONTROLLER "ST7789")
    set(LCD_SPI  "spi1")
    set(LCD_DC   "8")
    set(LCD_CS   "9")
    set(LCD_CLK  "10")
    set(LCD_MOSI "11")
    set(LCD_RST  "12")
    set(LCD_BL   "13")
    set(LCD_MISO "-1")
    set(TOUCH_CS "-1")
    # No SD card slot; dummy SD pins so the driver compiles (initSDCard is never called)
    set(SD_SPI   "spi1")
    set(SD_CS    "-1")
    set(SD_SCK   "10")
    set(SD_MOSI  "11")
    set(SD_MISO  "12")
    set(DISPLAY_WIDTH "240")
    set(DISPLAY_HEIGHT "240")
    set(NES_FIRST_SCANLINE "0")
    set(NES_LAST_SCANLINE "239")
    set(CONTROLLER_TYPE "GPIO_BUTTONS")
    set(BTN_A "15")
    set(BTN_B "17")
    set(BTN_X "19")
    set(BTN_Y "21")
    set(JOY_UP    "2")
    set(JOY_DOWN  "18")
    set(JOY_LEFT  "16")
    set(JOY_RIGHT "20")
    set(JOY_CTR   "3")

elseif(HARDWARE_TARGET STREQUAL "GAMEPI20")
    # Waveshare RP2350-PiZero + GamePi20 HAT (ILI9341 320x240).
    # Critical board detail: the Waveshare RP2350-PiZero cross-wires GP10 ↔ GP11
    # internally so that the RP2350's hardware SPI1 (TX=GP11, SCK=GP10) appears at
    # the Pi header positions BCM10 (MOSI) and BCM11 (SCK). See RP2350-PiZero
    # schematic — the labels `SPI_MOSI`/`SPI_SCLK` route to GPIO11/GPIO10
    # respectively. Every other GPIO on the header matches BCM number directly.
    # Net effect: plug the board into the GamePi20 header and hardware SPI1
    # talks to the LCD correctly with no jumpers and no PIO.
    # SD card lives on hardware SPI1's extended GPIOs (30/31/40/43) on the same
    # peripheral as the LCD — SHARED_SPI_BUS workarounds still apply.
    set(LCD_CONTROLLER "ILI9341")
    set(LCD_SPI  "spi1")
    set(LCD_DC   "25")   # BCM25, header pin 22
    set(LCD_CS   "8")    # BCM8,  header pin 24
    set(LCD_CLK  "10")   # SPI1_SCK → board internal swap → header pin 23 (BCM11/LCD_SCK)
    set(LCD_MOSI "11")   # SPI1_TX  → board internal swap → header pin 19 (BCM10/LCD_MOSI)
    set(LCD_RST  "27")   # BCM27, header pin 13
    set(LCD_BL   "24")   # BCM24, header pin 18
    set(LCD_MISO "-1")
    set(TOUCH_CS "-1")
    # RP2350-PiZero onboard SD card slot (extended GPIOs, SPI1)
    set(SD_SPI   "spi1")
    set(SD_CS    "43")   # GP43 = SPI1_CSn (extended)
    set(SD_SCK   "30")   # GP30 = SPI1_SCK (extended)
    set(SD_MOSI  "31")   # GP31 = SPI1_TX  (extended)
    set(SD_MISO  "40")   # GP40 = SPI1_RX  (extended)
    set(DISPLAY_WIDTH "320")
    set(DISPLAY_HEIGHT "240")
    set(NES_FIRST_SCANLINE "4")
    set(NES_LAST_SCANLINE "235")
    # NOTE: the Waveshare RP2350-PiZero swaps several GPIOs on the 40-pin header
    # so its hardware SPI1 and UART1 land at the Pi-standard SPI0/UART0 positions.
    # The displaced GPIOs (GP4/5/9/14/15) take the other ends of those swaps.
    # See "Waveshare RP2350-PiZero header GPIO mapping" in CLAUDE.md.
    # GPIOs below are RP2350 GPIO numbers (NOT BCM), matched against the
    # GamePi20 button-to-BCM spec via the header mapping.
    set(CONTROLLER_TYPE "GPIO_BUTTONS")
    # A/B physically reversed vs. NES controller layout on the GamePi20 — swap so
    # pressing the rightmost face button registers as NES A.
    set(BTN_A  "14")   # GamePi20 B button (BCM4,  pin 7)  → GP14 (swap) → NES A
    set(BTN_B  "23")   # GamePi20 A button (BCM23, pin 16) → GP23        → NES B
    set(BTN_X  "16")   # SELECT    (BCM16, pin 36) → GP16 → NES Select
    set(BTN_Y  "26")   # START     (BCM26, pin 37) → GP26 → NES Start
    set(JOY_UP    "9")   # Up    (BCM12, pin 32) → GP9 (swap)
    set(JOY_DOWN  "20")  # Down  (BCM20, pin 38) → GP20
    set(JOY_LEFT  "21")  # Left  (BCM21, pin 40) → GP21
    set(JOY_RIGHT "13")  # Right (BCM13, pin 33) → GP13
    set(JOY_CTR   "15")  # TL shoulder (BCM5, pin 29) → GP15 (swap) — quit button
    set(AUDIO_PIN "18")  # Earphone jack (BCM18, pin 12) → GP18 — PWM audio output

elseif(HARDWARE_TARGET STREQUAL "RP2040_PIZERO")
    # Waveshare RP2040-PiZero: no panel at all. The picture and the sound go
    # out of the HDMI port, DVI generated by PIO on core 1 (drivers/pio_dvi,
    # from galagino); the emulator races the beam (pizero/pizero_dvi.cpp).
    # Build with -DPICO_BOARD=waveshare_rp2040_pizero.
    set(LCD_CONTROLLER "NONE")
    # No LCD: placeholders so the (never called) LCD code still compiles.
    # spi1 is otherwise unused on this board.
    set(LCD_SPI  "spi1")
    set(LCD_DC   "-1")
    set(LCD_CS   "-1")
    set(LCD_CLK  "-1")
    set(LCD_MOSI "-1")
    set(LCD_RST  "-1")
    set(LCD_BL   "-1")
    set(LCD_MISO "-1")
    set(TOUCH_CS "-1")
    # onboard microSD, a bus of its own (uf2loader's boards/pizero.h)
    set(SD_SPI   "spi0")
    set(SD_CS    "21")
    set(SD_SCK   "18")
    set(SD_MOSI  "19")
    set(SD_MISO  "20")
    set(DISPLAY_WIDTH "256")
    set(DISPLAY_HEIGHT "240")
    set(NES_FIRST_SCANLINE "0")
    set(NES_LAST_SCANLINE "239")
    # NES/SNES pads on PIO1 (GP5/9/6, GP10/11/12) and a NES Mini pad on
    # I2C1 (GP2/3), all at once: pizero/pizero_pads.c
    set(CONTROLLER_TYPE "PIZERO")
    set(AUDIO_OUTPUT "HDMI")
    # clk_sys: 252 MHz is the standard 640x480p60 (VIC 1) every display
    # takes; 315 / 360 / 384 keep the line rate with a wider blanking, for
    # more emulation headroom, but some TVs refuse them.
    if(NOT DEFINED DVI_MODE)
        set(DVI_MODE "252")
    endif()

else()
    message(FATAL_ERROR "Unknown HARDWARE_TARGET '${HARDWARE_TARGET}'. "
            "Choose: ORIGINAL_RP2040, PICO_RESTOUCH, WAVESHARE_LCD13, GAMEPI20, RP2040_PIZERO")
endif()

# ── CPU frequency — derived from chip, not wiring ───────────────────────────
if(DEFINED DVI_MODE)
    # the DVI mode sets the clock (pio_dvi_set_clock), 10x the pixel clock
    set(CPU_FREQ_KHZ "${DVI_MODE}000")
elseif(PICO_RP2350)
    set(CPU_FREQ_KHZ "300000")
else()
    set(CPU_FREQ_KHZ "252000")
endif()

message("Hardware target     : ${HARDWARE_TARGET}")
message("LCD controller      : ${LCD_CONTROLLER}  SPI=${LCD_SPI}")
message("LCD pins DC/CS/CLK/MOSI/RST/BL : ${LCD_DC}/${LCD_CS}/${LCD_CLK}/${LCD_MOSI}/${LCD_RST}/${LCD_BL}")
message("Display             : ${DISPLAY_WIDTH}x${DISPLAY_HEIGHT}  NES lines ${NES_FIRST_SCANLINE}-${NES_LAST_SCANLINE}")
message("SD card SPI/CS      : ${SD_SPI} / ${SD_CS}")
message("Touch CS            : ${TOUCH_CS}")
message("CPU freq (kHz)      : ${CPU_FREQ_KHZ}")
message("Controller          : ${CONTROLLER_TYPE}")

# Default audio PWM output pin for targets that don't override AUDIO_PIN.
# GP7 was the historical hardcoded value; preserve it for existing targets.
if(NOT DEFINED AUDIO_PIN)
    set(AUDIO_PIN "7")
endif()

# Audio sink: PWM on AUDIO_PIN (default) or an external I2S DAC on
# I2S_DATA_PIN + I2S_CLOCK_PIN_BASE/+1. Both are fed by the same audio ring;
# only the consumer running on core1 differs.
if(NOT DEFINED AUDIO_OUTPUT)
    set(AUDIO_OUTPUT "PWM")
endif()
if(AUDIO_OUTPUT STREQUAL "I2S")
    math(EXPR I2S_LRCK_PIN "${I2S_CLOCK_PIN_BASE} + 1")
    message("Audio               : I2S DAC  DIN=GP${I2S_DATA_PIN} BCK=GP${I2S_CLOCK_PIN_BASE} LRCK=GP${I2S_LRCK_PIN}, gain ${I2S_GAIN_PERCENT}%")
    if(NOT DEFINED I2S_GAIN_PERCENT)
        set(I2S_GAIN_PERCENT "100")
    endif()
    target_compile_definitions(infoNES PRIVATE
        I2S_AUDIO
        I2S_DATA_PIN=${I2S_DATA_PIN}
        I2S_CLOCK_PIN_BASE=${I2S_CLOCK_PIN_BASE}
        I2S_GAIN_PERCENT=${I2S_GAIN_PERCENT}
    )
    # APU mix trim (main.cpp APU_MIX_*). Defaults live in the C code; these
    # only forward a -DAPU_MIX_NOISE_PERCENT=<n> override to the compiler. Without
    # this, cmake accepts the -D, passes it to nobody, and warns that it went
    # unused -- while the build silently keeps the default.
    foreach(mixvar APU_MIX_NOISE_PERCENT)
        if(DEFINED ${mixvar})
            target_compile_definitions(infoNES PRIVATE ${mixvar}=${${mixvar}})
            message("                      + ${mixvar}=${${mixvar}}")
        endif()
    endforeach()

    if(I2S_DEBUG)
        target_compile_definitions(infoNES PRIVATE I2S_DEBUG)
        message("                      + once-a-second rate report on stdio")
    endif()
elseif(AUDIO_OUTPUT STREQUAL "HDMI")
    # mixed as for I2S (the 2A03's DACs, signed 16 bit), resampled to 44.1 kHz
    message("Audio               : HDMI (44.1 kHz)")
    if(NOT DEFINED I2S_GAIN_PERCENT)
        set(I2S_GAIN_PERCENT "100")
    endif()
    target_compile_definitions(infoNES PRIVATE
        HDMI_AUDIO
        I2S_GAIN_PERCENT=${I2S_GAIN_PERCENT}
    )
else()
    message("Audio               : PWM on GP${AUDIO_PIN}")
endif()

# A full frame buffer (DISPLAY_WIDTH x drawn lines x 2 = 145 KB at 320x232) is
# what lets the panel be fed by one uninterrupted DMA per frame. The RP2350's
# 520 KB affords it; the RP2040's 264 KB does not — it links 65 KB over — so
# that chip keeps the original per-scanline DMA path in main.cpp.
if(PICO_RP2350 AND NOT HARDWARE_TARGET STREQUAL "RP2040_PIZERO")
    set(DISPLAY_FRAME_BUFFER 1)
else()
    set(DISPLAY_FRAME_BUFFER 0)
endif()
message("Display path        : ${DISPLAY_FRAME_BUFFER} (1 = one DMA per frame, 0 = per scanline)")

target_compile_definitions(infoNES PRIVATE
    HARDWARE_TARGET_${HARDWARE_TARGET}
    DISPLAY_FRAME_BUFFER=${DISPLAY_FRAME_BUFFER}
    SDCARD_SPI_BUS=${SD_SPI}
    SDCARD_PIN_SPI0_CS=${SD_CS}
    SDCARD_PIN_SPI0_SCK=${SD_SCK}
    SDCARD_PIN_SPI0_MOSI=${SD_MOSI}
    SDCARD_PIN_SPI0_MISO=${SD_MISO}
    DISPLAY_SPI_PORT=${LCD_SPI}
    DISPLAY_PIN_DC=${LCD_DC}
    DISPLAY_PIN_CS=${LCD_CS}
    DISPLAY_PIN_CLK=${LCD_CLK}
    DISPLAY_PIN_MOSI=${LCD_MOSI}
    DISPLAY_PIN_RST=${LCD_RST}
    DISPLAY_PIN_BL=${LCD_BL}
    DISPLAY_PIN_MISO=${LCD_MISO}
    TOUCH_PIN_CS=${TOUCH_CS}
    CPU_FREQ_KHZ=${CPU_FREQ_KHZ}
    DISPLAY_WIDTH=${DISPLAY_WIDTH}
    DISPLAY_HEIGHT=${DISPLAY_HEIGHT}
    NES_FIRST_SCANLINE=${NES_FIRST_SCANLINE}
    NES_LAST_SCANLINE=${NES_LAST_SCANLINE}
    AUDIO_PIN=${AUDIO_PIN}
)

if(LCD_CONTROLLER STREQUAL "ILI9341")
    add_compile_definitions(ILI9341)
    add_compile_definitions(DISPLAY_SPI_CLOCK_SPEED_HZ=63000000)
    if(HARDWARE_TARGET STREQUAL "GAMEPI20")
        # GamePi20 ILI9341 panel boots with inverted pixel polarity — enable
        # DCS_ENTER_INVERT_MODE so black/white render correctly.
        add_compile_definitions(DISPLAY_INVERT)
    endif()
elseif(LCD_CONTROLLER STREQUAL "ST7789")
    add_compile_definitions(ST7789)
    add_compile_definitions(DISPLAY_INVERT)
    add_compile_definitions(DISPLAY_SPI_CLOCK_SPEED_HZ=80000000)
else()
    add_compile_definitions(DISPLAY_SPI_CLOCK_SPEED_HZ=0)
endif()

if(HARDWARE_TARGET STREQUAL "PICO_RESTOUCH")
    # SD card, LCD, and touch controller share spi1 — requires shared-bus workarounds
    add_compile_definitions(SHARED_SPI_BUS)
    # Display SPI in mode 3: mode 0 idles the bus between bytes (see display_init)
    add_compile_definitions(DISPLAY_SPI_MODE3)
    add_compile_definitions(OVERCLOCK_VREG)
elseif(HARDWARE_TARGET STREQUAL "WAVESHARE_LCD13")
    add_compile_definitions(OVERCLOCK_VREG)
elseif(HARDWARE_TARGET STREQUAL "GAMEPI20")
    # LCD on hardware SPI1 (GP10/11) — the RP2350-PiZero board internally swaps
    # those two so SPI1's pin roles land at the Pi header's expected BCM10/BCM11
    # positions. SD card also on SPI1 via extended GPIOs 30/31/40/43 — same
    # situation as PICO_RESTOUCH (LCD and SD parallel on SPI1), so the shared-bus
    # workarounds (LCD CS HIGH during SD ops, SD CS HIGH at boot) apply.
    add_compile_definitions(SHARED_SPI_BUS)
    add_compile_definitions(OVERCLOCK_VREG)
    # Audio output on the GamePi20's earphone jack (GP18) sounds wrong; disable
    # until we revisit. DISABLE_AUDIO short-circuits InfoNES_SoundOutput and
    # prevents core1 from being launched for PWM audio output.
    add_compile_definitions(DISABLE_AUDIO)
    # Read-only FAT32 image in XIP flash, used when no SD card is inserted.
    # 14 MB at 0x10200000 — past the 1 MB single-ROM region at NES_FILE_ADDR
    # plus a 512 KB safety gap. Tooling: tools/mkromfs.sh builds the image.
    add_compile_definitions(FLASHFS_ENABLED)
    add_compile_definitions(FLASHFS_BASE_ADDR=0x10200000)
    add_compile_definitions(FLASHFS_SIZE_BYTES=14*1024*1024)
endif()

if(HARDWARE_TARGET STREQUAL "RP2040_PIZERO")
    add_library(pio_dvi INTERFACE)
    target_sources(pio_dvi INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/drivers/pio_dvi/pio_dvi.c
        ${CMAKE_CURRENT_LIST_DIR}/drivers/pio_dvi/hdmi.c
        ${CMAKE_CURRENT_LIST_DIR}/drivers/pio_dvi/pio_dvi_enc.S
    )
    target_include_directories(pio_dvi INTERFACE ${CMAKE_CURRENT_LIST_DIR}/drivers/pio_dvi)
    # NES: 256 wide, 64 colours and black (index 0), InfoNES' 16-bit pixels
    # read in place
    # The HDMI audio ring at 1024 samples (23 ms) rather than 2048: RAM.
    target_compile_definitions(pio_dvi INTERFACE
        PIO_DVI_MAX_W=256 PIO_DVI_COLOURS=65 PIO_DVI_SRC16=1 HDMI_AUDIO_RING=1024
        PIO_DVI_CORE1_STACK_LOW=1)
    target_link_libraries(pio_dvi INTERFACE
        pico_stdlib pico_multicore hardware_dma hardware_pio hardware_pwm
        hardware_irq hardware_vreg hardware_clocks)
    # core 1's interrupts must not call into flash: keep GCC from turning
    # their fill and copy loops into memset/memcpy calls
    set_source_files_properties(
        ${CMAKE_CURRENT_LIST_DIR}/drivers/pio_dvi/pio_dvi.c
        ${CMAKE_CURRENT_LIST_DIR}/drivers/pio_dvi/hdmi.c
        PROPERTIES COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")

    target_sources(infoNES PRIVATE
        pizero/pizero_dvi.cpp
        pizero/pizero_pads.c)
    target_include_directories(infoNES PRIVATE ${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/pizero)
    pico_generate_pio_header(infoNES ${CMAKE_CURRENT_LIST_DIR}/pizero/nes_pad.pio)
    pico_generate_pio_header(infoNES ${CMAKE_CURRENT_LIST_DIR}/drivers/pio_dvi/tmds.pio)
    target_compile_definitions(infoNES PRIVATE
        DISPLAY_DVI
        NES_DVI_MODE=PIO_DVI_${DVI_MODE})
    target_link_libraries(infoNES pio_dvi hardware_i2c)
    # The native USB port is either a host for gamepads and keyboards (the
    # default) or the console (USB CDC), never both: there is RAM for one.
    # The gamepad build has no console at all - not on UART0 either, which
    # would also cost a dropped frame per stats line (a line at 115200 baud
    # blocks core 0 for ~20 ms while the emulator races the beam). Flashing it
    # takes BOOTSEL. -DPIZERO_USB_GAMEPAD=OFF gives the console build, with
    # the console keys (pizero_pads.c) and the 1200 baud reset to BOOTSEL.
    option(PIZERO_USB_GAMEPAD "RP2040_PIZERO: USB port is a gamepad host (OFF: USB console)" ON)
    pico_enable_stdio_uart(infoNES 0)
    if(PIZERO_USB_GAMEPAD)
        pico_enable_stdio_usb(infoNES 0)
        target_sources(infoNES PRIVATE
            ${CMAKE_CURRENT_LIST_DIR}/pizero/usb_host/usb_pad.c
            ${CMAKE_CURRENT_LIST_DIR}/pizero/usb_host/hidparser/hidparser.c)
        target_include_directories(infoNES PRIVATE ${CMAKE_CURRENT_LIST_DIR}/pizero/usb_host)
        target_compile_definitions(infoNES PRIVATE
            PIZERO_USB_GAMEPAD CFG_TUSB_CONFIG_FILE="tusb_config.h")
        target_link_libraries(infoNES tinyusb_host)
        message("USB port            : gamepad host (no console)")
    else()
        pico_enable_stdio_usb(infoNES 1)
        # no reset interface on the CDC device: ~0.6 KB of RAM. picotool can't
        # reboot it into BOOTSEL then, but a 1200 baud open still does.
        target_compile_definitions(infoNES PRIVATE PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE=0)
        message("USB port            : console (USB CDC)")
    endif()
    message("DVI mode            : ${DVI_MODE} MHz")
endif()

if(CONTROLLER_TYPE STREQUAL "NUNCHUCK")
    target_compile_definitions(infoNES PRIVATE
        CONTROLLER_NUNCHUCK
        NUNCHUCK_I2C_BUS=${NUNCHUCK_I2C_BUS}
        NUNCHUCK_SDA=${NUNCHUCK_SDA}
        NUNCHUCK_SCL=${NUNCHUCK_SCL}
    )
elseif(CONTROLLER_TYPE STREQUAL "GPIO_BUTTONS")
    target_compile_definitions(infoNES PRIVATE
        CONTROLLER_GPIO_BUTTONS
        BTN_A=${BTN_A}
        BTN_B=${BTN_B}
        BTN_X=${BTN_X}
        BTN_Y=${BTN_Y}
        JOY_UP=${JOY_UP}
        JOY_DOWN=${JOY_DOWN}
        JOY_LEFT=${JOY_LEFT}
        JOY_RIGHT=${JOY_RIGHT}
        JOY_CTR=${JOY_CTR}
    )
elseif(CONTROLLER_TYPE STREQUAL "PIZERO")
    target_compile_definitions(infoNES PRIVATE CONTROLLER_PIZERO)
endif()

# Add any user requested libraries
target_link_libraries(infoNES
        pico_stdlib
	pico_multicore
        hardware_spi
        hardware_dma
        hardware_pio
	hardware_i2c
	hardware_interp
    	hardware_timer
    	hardware_clocks
    	hardware_pwm
    	hardware_flash
    sdcard
    fatfs        
        )

# I2S output's PIO program (audio_i2s.pio -> audio_i2s.pio.h). Generated for
# every target; only compiled into the binary when AUDIO_OUTPUT is I2S.
pico_generate_pio_header(infoNES ${CMAKE_CURRENT_LIST_DIR}/audio_i2s.pio)

pico_add_extra_outputs(infoNES)

