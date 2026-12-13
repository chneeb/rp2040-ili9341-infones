#include "console_keys.h"
#include <stdio.h>
#include <string.h>

#include "FrensHelpers.h"
#include <pico.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/flash.h"
#include "flash_offset.h"
#include <hardware/sync.h>

#include "InfoNES_System.h"
// #include <util/exclusive_proc.h>
// #include <gamepad.h>
#include "hardware/watchdog.h"
#include "hardware/i2c.h"
#include "hardware/spi.h"
#include "InfoNES.h"
#include "RomLister.h"
#include "menu.h"
// #include "nespad.h"
// #include "wiipad.h"

#include "font_8x8.h"
#ifdef CONTROLLER_PIZERO
#include "pizero_pads.h"
#endif

#ifdef SHARED_SPI_BUS
/* Display DMA leaves CS LOW after each DrawScreen call. Any SD card access
 * while CS is LOW sends SD traffic to the display as pixel data (moiré).
 * Call before every SD access in the menu. */
static inline void display_deselect_for_sd() {
    while (spi_is_busy(DISPLAY_SPI_PORT)) tight_loop_contents();
    gpio_put(DISPLAY_PIN_CS, 1);
}
#else
static inline void display_deselect_for_sd() {}
#endif
#define FONT_CHAR_WIDTH 8
#define FONT_CHAR_HEIGHT 8
#define FONT_N_CHARS 95
#define FONT_FIRST_ASCII 32
#define SCREEN_COLS 32
#define SCREEN_ROWS 29

#define STARTROW 2
#define ENDROW 25
#define PAGESIZE (ENDROW - STARTROW + 1)

#define VISIBLEPATHSIZE (SCREEN_COLS - 3)

// extern util::ExclusiveProc exclProc_;
void screenMode(int incr);
extern const WORD __not_in_flash_func(NesPalette)[];

#define CBLACK 15
#define CWHITE 48
#define CRED 6
#define CGREEN 10
#define CBLUE 2
#define CLIGHTBLUE 0x2C
#define DEFAULT_FGCOLOR CBLACK // 60
#define DEFAULT_BGCOLOR CWHITE

static int fgcolor = DEFAULT_FGCOLOR;
static int bgcolor = DEFAULT_BGCOLOR;

struct charCell
{
    uint8_t fgcolor;
    uint8_t bgcolor;
    char charvalue;
};

#define SCREENBUFCELLS SCREEN_ROWS *SCREEN_COLS
static charCell *screenBuffer;

#define UP 9
#define DN 5
#define LT 8
#define RT 6
#define SL 28
#define ST 4
#define A 2
#define B 3

#define _LEFT   1 << 6
#define _RIGHT   1 << 7
#define _UP   1 << 4
#define _DOWN   1 << 5
#define _SELECT   1 << 2
#define _START   1 << 3
#define _AA   1 << 0
#define _BB  1 << 1

static WORD *WorkLineRom = nullptr;
void RomSelect_SetLineBuffer(WORD *p, WORD size)
{
    WorkLineRom = p;
}

// static constexpr int LEFT = 1 << 6;
// static constexpr int RIGHT = 1 << 7;
// static constexpr int UP = 1 << 4;
// static constexpr int DOWN = 1 << 5;
// static constexpr int SELECT = 1 << 2;
// static constexpr int START = 1 << 3;
// static constexpr int A = 1 << 0;
// static constexpr int B = 1 << 1;
// static constexpr int X = 1 << 8;
// static constexpr int Y = 1 << 9;

void RomSelect_PadState(DWORD *pdwPad1, bool ignorepushed = false)
{

    static DWORD prevButtons{};
    int v=0;

#ifdef CONTROLLER_PIZERO
    /* NES/SNES pads and the NES Mini pad, polled without waiting */
    pizero_pads_poll();
    v = pizero_pads_read(0);
#elif defined(CONTROLLER_NUNCHUCK)
    /* NES Mini Classic clone — I2C already initialised by key_init() in main.cpp.
     * Buttons are active low. Byte layout per CLAUDE.md. */
    uint8_t nc[8] = {};
    uint8_t reg = 0x00;
    if (i2c_write_timeout_us(NUNCHUCK_I2C_BUS, 0x52, &reg, 1, false, 10000) >= 0) {
        sleep_us(200);
        if (i2c_read_timeout_us(NUNCHUCK_I2C_BUS, 0x52, nc, 8, false, 10000) == 8) {
            uint8_t b6 = nc[6];
            uint8_t b7 = nc[7];
            if (!(b7 & 0x01)) v |= _UP;
            if (!(b6 & 0x40)) v |= _DOWN;
            if (!(b7 & 0x02)) v |= _LEFT;
            if (!(b6 & 0x80)) v |= _RIGHT;
            if (!(b7 & 0x10)) v |= _AA;
            if (!(b7 & 0x40)) v |= _BB;
            if (!(b6 & 0x10)) v |= _SELECT;
            if (!(b6 & 0x04)) v |= _START;
        }
    }
#elif defined(CONTROLLER_GPIO_BUTTONS)
    if (gpio_get(BTN_A)==0)  v |= _AA;
    if (gpio_get(BTN_B)==0)  v |= _BB;
    if (gpio_get(BTN_Y)==0)  v |= _START;
    if (gpio_get(BTN_X)==0)  v |= _SELECT;
    if (gpio_get(JOY_LEFT)==0)  v |= _LEFT;
    if (gpio_get(JOY_RIGHT)==0) v |= _RIGHT;
    if (gpio_get(JOY_UP)==0)    v |= _UP;
    if (gpio_get(JOY_DOWN)==0)  v |= _DOWN;
#else
    if (gpio_get(A)==0)      v |= _AA;
    if (gpio_get(B)==0)      v |= _BB;
    if (gpio_get(ST)==0)     v |= _START;
    if (gpio_get(SL)==0)     v |= _SELECT;
    if (gpio_get(LT)==0)     v |= _LEFT;
    if (gpio_get(RT)==0)     v |= _RIGHT;
    if (gpio_get(UP)==0)     v |= _UP;
    if (gpio_get(DN)==0)     v |= _DOWN;
#endif
#ifndef CONTROLLER_PIZERO   /* pizero_pads_read() includes them */
    console_keys_poll();
    v |= console_keys_bits();
#endif

    *pdwPad1 = 0;
   
    unsigned long pushed;
 
    if (ignorepushed == false)
    {
        pushed = v & ~prevButtons;
    }
    else
    {
        pushed = v;
    }
    // if (p1 & SELECT)
    // {
    //     if (pushed & UP)
    //     {
    //         screenMode(-1);
    //         v = 0;
    //     }
    //     else if (pushed & DOWN)
    //     {
    //         screenMode(+1);
    //         v = 0;
    //     }
    // }
    if (pushed)
    {
        *pdwPad1 = v;
    }
    prevButtons = v;
}
void RomSelect_DrawLine(int line, int selectedRow)
{
    WORD fgcolor, bgcolor;
    /* 32 columns of 8 pixels: 256 WORDs. It used to clear 640 bytes, past
     * the end of a 256-wide line buffer (WAVESHARE_LCD13's, and the HDMI
     * ring's rows on RP2040_PIZERO). */
    memset(WorkLineRom, 0, SCREEN_COLS * FONT_CHAR_WIDTH * sizeof(WORD));
   
    for (auto i = 0; i < SCREEN_COLS; ++i)
    {
        int charIndex = i + line / FONT_CHAR_HEIGHT * SCREEN_COLS;
        int row = charIndex / SCREEN_COLS;
        uint c = screenBuffer[charIndex].charvalue;
        if (row == selectedRow)
        {
            fgcolor = NesPalette[screenBuffer[charIndex].bgcolor];
            bgcolor = NesPalette[screenBuffer[charIndex].fgcolor];
        }
        else
        {
            fgcolor = NesPalette[screenBuffer[charIndex].fgcolor];
            bgcolor = NesPalette[screenBuffer[charIndex].bgcolor];
        }

        int rowInChar = line % FONT_CHAR_HEIGHT;
        char fontSlice = font_8x8[(c - FONT_FIRST_ASCII) + (rowInChar)*FONT_N_CHARS];
        // dahai
        // static char even_row;
          // if(rowInChar%2 == 0) even_row = fontSlice;
        // if(rowInChar > 0 ){
          // if(rowInChar%2 == 1) fontSlice = even_row;
        // }
        //
        for (auto bit = 0; bit < 8; bit++)
        {
            if (fontSlice & 1)
            {
                *WorkLineRom = fgcolor;
            }
            else
            {
                *WorkLineRom = bgcolor;
            }
            fontSlice >>= 1;
            WorkLineRom++;
        }
    }
    return;
}

void drawline(int scanline, int selectedRow)
{
    RomSelect_PreDrawLine(scanline);
    RomSelect_DrawLine(scanline - NES_FIRST_SCANLINE, selectedRow);
    InfoNES_PostDrawLine(scanline);
}

static void putText(int x, int y, const char *text, int fgcolor, int bgcolor)
{

    if (text != nullptr)
    {
        auto index = y * SCREEN_COLS + x;
        auto maxLen = strlen(text);
        if (strlen(text) > SCREEN_COLS - x)
        {
            maxLen = SCREEN_COLS - x;
        }
        while (index < SCREENBUFCELLS && *text && maxLen > 0)
        {
            screenBuffer[index].charvalue = *text++;
            screenBuffer[index].fgcolor = fgcolor;
            screenBuffer[index].bgcolor = bgcolor;
            index++;
            maxLen--;
        }
    }
}

void DrawScreen(int selectedRow)
{
    for (auto line = NES_FIRST_SCANLINE; line <= NES_LAST_SCANLINE; line++)
    {
        drawline(line, selectedRow);
    }
}

void ClearScreen(charCell *screenBuffer, int color)
{
    for (auto i = 0; i < SCREENBUFCELLS; i++)
    {
        screenBuffer[i].bgcolor = color;
        screenBuffer[i].fgcolor = color;
        screenBuffer[i].charvalue = ' ';
    }
}

void displayRoms(Frens::RomLister romlister, int startIndex)
{
    char buffer[ROMLISTER_MAXPATH + 4];
    auto y = STARTROW;
    auto entries = romlister.GetEntries();
    ClearScreen(screenBuffer, bgcolor);
    putText(1, 0, "Choose a rom to play:", fgcolor, bgcolor);
    putText(1, SCREEN_ROWS - 1, "A: Select, B: Back", fgcolor, bgcolor);
    for (auto index = startIndex; index < romlister.Count(); index++)
    {
        if (y <= ENDROW)
        {
            auto info = entries[index];
            if (info.IsDirectory)
            {
                snprintf(buffer, sizeof(buffer), "D %s", info.Path);
            }
            else
            {
                // Region letter in place of the old "R" — see NesRegion.h.
                // '?' is an iNES 1.0 header, i.e. not known rather than NTSC:
                // a PAL game whose header never admitted it is exactly the
                // case worth seeing, since it will run 20% fast.
                snprintf(buffer, sizeof(buffer), "%c %s", info.Region, info.Path);
            }

            putText(1, y, buffer, fgcolor, bgcolor);
            y++;
        }
    }
}

void DisplayFatalError(char *error)
{
    ClearScreen(screenBuffer, bgcolor);
    DWORD PAD1_Latch;
    putText(0, 0, "Fatal error:", fgcolor, bgcolor);
    putText(1, 3, error, fgcolor, bgcolor);
#if SDCARD_PIN_SPI0_CS >= 0
    putText(0, ENDROW, "Insert an SD card, press START.", fgcolor, bgcolor);
#else
    putText(0, ENDROW, "Load one with picotool.", fgcolor, bgcolor);
#endif
    while (true)
    {
        auto frameCount = InfoNES_LoadFrame();
        DrawScreen(-1);
        RomSelect_PadState(&PAD1_Latch);
        if (PAD1_Latch & _START)
        {
            /* A plain reboot, not watchdog_enable(): main() then mounts the
             * card and shows the menu rather than resuming the last ROM. */
            printf("Rebooting to retry the SD card\n");
            watchdog_reboot(0, 0, 0);
            while (true) tight_loop_contents();
        }
    }
}

void DisplayEmulatorErrorMessage(char *error)
{
    DWORD PAD1_Latch;
    ClearScreen(screenBuffer, bgcolor);
    putText(0, 0, "Error occured:", fgcolor, bgcolor);
    putText(0, 3, error, fgcolor, bgcolor);
    putText(0, ENDROW, "Press a button to continue.", fgcolor, bgcolor);
    while (true)
    {
        auto frameCount = InfoNES_LoadFrame();
        DrawScreen(-1);
        RomSelect_PadState(&PAD1_Latch);
        if (PAD1_Latch > 0)
        {
            return;
        }
    }
}

void showSplashScreen()
{
    DWORD PAD1_Latch;
    char s[SCREEN_COLS];
    ClearScreen(screenBuffer, bgcolor);

    strcpy(s, "maGc - infones");
    putText(SCREEN_COLS / 2 - (strlen(s) + 4) / 2, 2, s, fgcolor, bgcolor);

    putText((SCREEN_COLS / 2 - (strlen(s)) / 2) + 9, 2, "N", CRED, bgcolor);
    putText((SCREEN_COLS / 2 - (strlen(s)) / 2) + 10, 2, "E", CGREEN, bgcolor);
    putText((SCREEN_COLS / 2 - (strlen(s)) / 2) + 11, 2, "S", CBLUE, bgcolor);
    // strcpy(s, "Emulator");
    //putText(SCREEN_COLS / 2 - strlen(s) / 2, 5, s, fgcolor, bgcolor);
     strcpy(s, "@pondahai");
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 6, s, CLIGHTBLUE, bgcolor);

    strcpy(s, "Pico Port");
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 9, s, fgcolor, bgcolor);
     strcpy(s, "@shuichi_takano");
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 10, s, CLIGHTBLUE, bgcolor);

    strcpy(s, "Menu System & SD Card Support" );
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 13, s, fgcolor, bgcolor);
    strcpy(s, "@frenskefrens");
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 14, s, CLIGHTBLUE, bgcolor);

    // strcpy(s, "(S)NES controller support");
    //putText(SCREEN_COLS / 2 - strlen(s) / 2, 17, s, fgcolor, bgcolor);

    // strcpy(s, "@PaintYourDragon @adafruit");
    //putText(SCREEN_COLS / 2 - strlen(s) / 2, 18, s, CLIGHTBLUE, bgcolor);

    strcpy(s, "PCB Design");
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 21, s, fgcolor, bgcolor);

    strcpy(s, "@pondahai");
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 22, s, CLIGHTBLUE, bgcolor);

    strcpy(s, "https://github.com/pondahai");
    putText(SCREEN_COLS / 2 - strlen(s) / 2, 25, s, CLIGHTBLUE, bgcolor);
    strcpy(s, "/rp2040-ili9341-infones");
    putText(1, 26, s, CLIGHTBLUE, bgcolor);
    int startFrame = -1;
    while (true)
    {
        auto frameCount = InfoNES_LoadFrame();
        if (startFrame == -1)
        {
            startFrame = frameCount;
        }
        DrawScreen(-1);
        RomSelect_PadState(&PAD1_Latch);
        if (PAD1_Latch > 0 || (frameCount - startFrame) > 1000)
        {
            return;
        }
        if ((frameCount % 30) == 0)
        {
            for (auto i = 0; i < SCREEN_COLS; i++)
            {
                auto col = rand() % 63;
                putText(i, 0, " ", col, col);
                col = rand() % 63;
                putText(i, SCREEN_ROWS - 1, " ", col, col);
            }
            for (auto i = 1; i < SCREEN_ROWS - 1; i++)
            {
                auto col = rand() % 63;
                putText(0, i, " ", col, col);
                col = rand() % 63;
                putText(SCREEN_COLS - 1, i, " ", col, col);
            }
        }
    }
}

void screenSaver()
{
    DWORD PAD1_Latch;
    WORD frameCount;
    while (true)
    {
        frameCount = InfoNES_LoadFrame();
        DrawScreen(-1);
        RomSelect_PadState(&PAD1_Latch);
        if (PAD1_Latch > 0)
        {
            return;
        }
        if ((frameCount % 3) == 0)
        {
            auto color = rand() % 63;
            auto row = rand() % SCREEN_ROWS;
            auto column = rand() % SCREEN_COLS;
            putText(column, row, " ", color, color);
        }
    }
}
// Global instances of local vars in romselect() some used in Lambda expression later on
static char *selectedRomOrFolder;
static uintptr_t FLASH_ADDRESS;
static bool errorInSavingRom = false;
static char *globalErrorMessage;

static bool showSplash = true;

void menu(uintptr_t NES_FILE_ADDR, char *errorMessage, bool isFatal)
{
    FLASH_ADDRESS = NES_FILE_ADDR;
    int firstVisibleRowINDEX = 0;
    int selectedRow = STARTROW;
    char currentDir[FF_MAX_LFN];
    char romDir[FF_MAX_LFN];
    romDir[0] = '/'; romDir[1] = 0; /* default to root */
    int totalFrames = -1;

    globalErrorMessage = errorMessage;
    FRESULT fr;
    DWORD PAD1_Latch;

    int horzontalScrollIndex = 0;
    printf("Starting Menu\n");
    size_t ramsize;
    // Borrow Emulator RAM buffer for screen.
    screenBuffer = (charCell *)InfoNes_GetRAM(&ramsize);
    size_t chr_size;
    // Borrow ChrBuffer to store directory contents
    void *buffer = InfoNes_GetChrBuf(&chr_size);
    Frens::RomLister romlister(buffer, chr_size);

    if (strlen(errorMessage) > 0)
    {
        if (isFatal) // SD card not working, show error
        {
            DisplayFatalError(errorMessage);
        }
        else
        {
            DisplayEmulatorErrorMessage(errorMessage); // Emulator cannot start, show error
        }
        showSplash = false;
    }
    if (showSplash)
    {
        showSplash = false;
        showSplashScreen();
    }
    display_deselect_for_sd();
    romlister.list("/");
    f_getcwd(romDir, sizeof(romDir));
    displayRoms(romlister, firstVisibleRowINDEX);
    while (1)
    {

        auto frameCount = InfoNES_LoadFrame();
        auto index = selectedRow - STARTROW + firstVisibleRowINDEX;
        auto entries = romlister.GetEntries();
        selectedRomOrFolder = (romlister.Count() > 0) ? entries[index].Path : nullptr;
        {
            /* The selection on the console too, for driving the menu from
             * it (console_keys.c) without a screen. */
            static const char *lastPrinted = nullptr;
            if (selectedRomOrFolder != lastPrinted) {
                lastPrinted = selectedRomOrFolder;
                printf("menu: %s/%s (%d of %d)\n", romDir,
                       selectedRomOrFolder ? selectedRomOrFolder : "-", index + 1, romlister.Count());
            }
        }
        errorInSavingRom = false;
        DrawScreen(selectedRow);
        RomSelect_PadState(&PAD1_Latch);
        if (PAD1_Latch > 0)
        {
            totalFrames = frameCount; // Reset screenSaver
            // reset horizontal scroll of highlighted row
            horzontalScrollIndex = 0;
            putText(3, selectedRow, selectedRomOrFolder, fgcolor, bgcolor);

            // if ((PAD1_Latch & Y) == Y)
            // {
            //     fgcolor++;
            //     if (fgcolor > 63)
            //     {
            //         fgcolor = 0;
            //     }
            //     printf("fgColor++ : %02d (%04x)\n", fgcolor, NesPalette[fgcolor]);
            //     displayRoms(romlister, firstVisibleRowINDEX);
            // }
            // else if ((PAD1_Latch & X) == X)
            // {
            //     bgcolor++;
            //     if (bgcolor > 63)
            //     {
            //         bgcolor = 0;
            //     }
            //     printf("bgColor++ : %02d (%04x)\n", bgcolor, NesPalette[bgcolor]);
            //     displayRoms(romlister, firstVisibleRowINDEX);
            // }
            // else 
            if ((PAD1_Latch & _UP) == _UP && selectedRomOrFolder)
            {
                if (selectedRow > STARTROW)
                {
                    selectedRow--;
                }
                else
                {
                    if (firstVisibleRowINDEX > 0)
                    {
                        firstVisibleRowINDEX--;
                        displayRoms(romlister, firstVisibleRowINDEX);
                    }
                }
            }
            else if ((PAD1_Latch & _DOWN) == _DOWN && selectedRomOrFolder)
            {
                if (selectedRow < ENDROW && (index) < romlister.Count() - 1)
                {
                    selectedRow++;
                }
                else
                {
                    if (index < romlister.Count() - 1)
                    {
                        firstVisibleRowINDEX++;
                        displayRoms(romlister, firstVisibleRowINDEX);
                    }
                }
            }
            else if ((PAD1_Latch & _LEFT) == _LEFT && selectedRomOrFolder)
            {
                firstVisibleRowINDEX -= PAGESIZE;
                if (firstVisibleRowINDEX < 0)
                {
                    firstVisibleRowINDEX = 0;
                }
                selectedRow = STARTROW;
                displayRoms(romlister, firstVisibleRowINDEX);
            }
            else if ((PAD1_Latch & _RIGHT) == _RIGHT && selectedRomOrFolder)
            {
                if (firstVisibleRowINDEX + PAGESIZE < romlister.Count())
                {
                    firstVisibleRowINDEX += PAGESIZE;
                }
                selectedRow = STARTROW;
                displayRoms(romlister, firstVisibleRowINDEX);
            }
            else if ((PAD1_Latch & _BB) == _BB)
            {
                fr = f_getcwd(currentDir, 40);
                if (fr != FR_OK)
                {
                    printf("Cannot get current dir: %d\n", fr);
                }
                if (strcmp(currentDir, "/") != 0)
                {
                    display_deselect_for_sd();
                    romlister.list("..");
                    f_getcwd(romDir, sizeof(romDir));
                    firstVisibleRowINDEX = 0;
                    selectedRow = STARTROW;
                    displayRoms(romlister, firstVisibleRowINDEX);
                }
            }
            else if ((PAD1_Latch & _START) == _START && (PAD1_Latch & _SELECT) != _SELECT)
            {
                // start emulator with currently loaded game
                break;
            }
            else if ((PAD1_Latch & _AA) == _AA && selectedRomOrFolder)
            {

                if (entries[index].IsDirectory)
                {
                    display_deselect_for_sd();
                    romlister.list(selectedRomOrFolder);
                    f_getcwd(romDir, sizeof(romDir));
                    firstVisibleRowINDEX = 0;
                    selectedRow = STARTROW;
                    displayRoms(romlister, firstVisibleRowINDEX);
                }
                else
                {
                    // https://kevinboone.me/picoflash.html?i=1
                    // https://www.makermatrix.com/blog/read-and-write-data-with-the-pi-pico-onboard-flash/
#ifndef DISPLAY_DVI
                    multicore_reset_core1(); // Stop Core 1 (Audio) safely before erasing/writing flash
#endif
                    /* RP2040_PIZERO: core 1 is the HDMI driver, entirely in
                     * RAM, so it keeps running through the flash writes. */
                    display_deselect_for_sd();
                    printf("Start saving rom to flash memory\n");
                    // exclProc_.setProcAndWait(
                    //     []
                    //     {
                            FIL fil;
                            FRESULT fr;
                            // borrow buffer from where to flash from emulator
                            size_t bufsize;
                            BYTE *buffer = (BYTE *)InfoNes_GetPPURAM(&bufsize);

                            auto ofs = flash_offset_of(FLASH_ADDRESS);
                            // Restore the directory where the ROM was listed from
                            {
                                char cwd[FF_MAX_LFN];
                                f_getcwd(cwd, sizeof(cwd));
                                printf("cwd='%s' romDir='%s' file='%s'\n", cwd, romDir, selectedRomOrFolder);
                                f_chdir(romDir);
                            }
                            printf("write %s rom to flash %x\n", selectedRomOrFolder, ofs);
                            fr = f_open(&fil, selectedRomOrFolder, FA_READ);

                            UINT bytesRead;
                            if (fr == FR_OK)
                            {
                                for (;;)
                                {
                                    fr = f_read(&fil, buffer, bufsize, &bytesRead);
                                    if (fr == FR_OK)
                                    {
                                        if (bytesRead == 0)
                                        {
                                            break;
                                        }
                                        printf("Flashing %d bytes to flash address %x\n", bytesRead, ofs);

                                        // Park core1 (it runs from flash), disable
                                        // interrupts, erase, flash, and undo both.
                                        printf("  -> lockout...");
                                        Frens::flash_lockout_start();
                                        printf("erase...");
                                        uint32_t ints = save_and_disable_interrupts();
                                        flash_range_erase(ofs, bufsize);
                                        flash_range_program(ofs, buffer, bufsize);
                                        restore_interrupts(ints);
                                        printf("program...");
                                        Frens::flash_lockout_end();
                                        printf("done\n");
                                        //
                                        
                                        printf("\n");
                                        ofs += bufsize;
                                    }
                                    else
                                    {
                                        snprintf(globalErrorMessage, 40, "Error reading rom: %d", fr);
                                        printf("Error reading rom: %d\n", fr);
                                        errorInSavingRom = true;
                                        break;
                                    }
                                }
                                f_close(&fil);
                            }
                            else
                            {
                                snprintf(globalErrorMessage, 40, "Cannot open rom %d", fr);
                                printf("%s\n", globalErrorMessage);
                                errorInSavingRom = true;
                            }
                            if (!errorInSavingRom && !flashFsActive)
                            {
                                // Create file containing name currently loaded rom.
                                // Skipped in flash mode — the FAT image is read-only and
                                // we don't reboot, so romName is set directly below instead.
                                printf("Creating %s\n", ROMINFOFILE);
                                fr = f_open(&fil, ROMINFOFILE, FA_CREATE_ALWAYS | FA_WRITE);
                                if (fr == FR_OK)
                                {
                                    for (auto i = 0; i < strlen(selectedRomOrFolder) - 4; i++)
                                    {

                                        int x = f_putc(selectedRomOrFolder[i], &fil);
                                        printf("%c", selectedRomOrFolder[i]);
                                        if (x < 0)
                                        {
                                            snprintf(globalErrorMessage, 40, "Error writing file %d", fr);
                                            printf("%s\n", globalErrorMessage);
                                            errorInSavingRom = true;
                                            break;
                                        }
                                    }
                                    printf("\n");
                                }
                                else
                                {
                                    printf("Cannot create %s:%d\n", ROMINFOFILE, fr);
                                    snprintf(globalErrorMessage, 40, "Cannot create %s:%d", ROMINFOFILE, fr);
                                    errorInSavingRom = true;
                                }
                                f_close(&fil);
                            }
                        // });
                    printf("done\n");
                    if (!errorInSavingRom)
                    {
                        selectedRomOrFolder[strlen(selectedRomOrFolder) - 4] = 0;
                        break; // starts emulator
                    }
                    else
                    {
                        DisplayEmulatorErrorMessage(globalErrorMessage);
                        globalErrorMessage[0] = 0;
                    }
                }
            }
        }
        // scroll selected row horizontally if textsize exceeds rowlength
        if (selectedRomOrFolder)
        {
            if ((frameCount % 30) == 0)
            {
                if (strlen(selectedRomOrFolder + horzontalScrollIndex) > VISIBLEPATHSIZE)
                {
                    horzontalScrollIndex++;
                }
                else
                {
                    horzontalScrollIndex = 0;
                }
                putText(3, selectedRow, selectedRomOrFolder + horzontalScrollIndex, fgcolor, bgcolor);
            }
        }
        if (totalFrames == -1)
        {
            totalFrames = frameCount;
        }
        if ((frameCount - totalFrames) > 800)
        {
            printf("Starting screensaver\n");
            totalFrames = -1;
            screenSaver();
            displayRoms(romlister, firstVisibleRowINDEX);
        }
    }
    // Wait until user has released all buttons
    while (1)
    {
        InfoNES_LoadFrame();
        DrawScreen(-1);
        RomSelect_PadState(&PAD1_Latch, true);
        if (PAD1_Latch == 0)
        {
            break;
        }
    }
// #if WII_PIN_SDA >= 0 and WII_PIN_SCL >= 0
//     wiipad_end();
// #endif

    // Flash mode: the FAT image is read-only, so ROMINFOFILE wasn't written;
    // hand the chosen ROM name back to main() directly and return so the outer
    // loop runs InfoNES_Main against the freshly-flashed ROM at NES_FILE_ADDR.
    // SD mode: reboot via the watchdog to get a clean start (kept for parity
    // with the original "audio works better after reboot" rationale).
    if (flashFsActive) {
        if (selectedRomOrFolder) {
            strncpy(romName, selectedRomOrFolder, 79);
            romName[79] = '\0';
        }
        printf("Returning to main loop with selected ROM '%s'\n", romName);
        return;
    }
    printf("Rebooting...\n");
    watchdog_enable(100, 1);
    while(1);
    // Never return (SD-mode path)
}
