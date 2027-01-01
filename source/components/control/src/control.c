// *******************************************************************************************
// *******************************************************************************************
//
//      Name :      control.c
//      Purpose :   Control of the PV-1000 from the PC, over the serial link.
//      Date :      20th December 2026
//      Author :    Paul Robson (paul@robsons.org.uk) and claude.ai
//
// *******************************************************************************************
// *******************************************************************************************
//
//      A program on the PC (source/scripts/control.py) sends commands over the serial
//      link : on the board the USB-C port the log uses, in the runtime a TCP port (-control).
//      They are done by CTLUpdate(), between the PV-1000's frames. (From the C65 emulator's.)
//
//      A command is a line of text : a word, then its arguments, separated by spaces. Every
//      number, and every name or data, is in hex (names and data as two digits a byte), so
//      nothing needs quoting. The reply is a line : "OK", perhaps followed by a space and
//      the answer, or "ERR" and a message.
//
//      HELLO                       Start : the log is turned off. OK PV1000CONTROL <version>
//      BYE                         End : the log is turned on again (also after 10s silence).
//      STATUS                      OK <paused> <frames to run> <frame count>
//      DIR <dir>                   OK <entries> : each <D or F>:<size>:<name>, comma separated
//      READ <file> <offset> <n>    OK <data> : up to n bytes (n up to 4096) from offset
//      WRITE <file> <offset> <data>   Write into an existing file (extending it at its end)
//      CREATE <file>               A new empty file (replacing any)
//      DELETE <file>               Delete a file, or an empty directory
//      RENAME <old> <new>
//      MKDIR <dir>
//      CART [<file>]               Put a cartridge in (none : take it out), and reset
//      GETCART                     OK <file>, or OK alone if there is none
//      REGS                        OK <af> <bc> <de> <hl> <ix> <iy> <sp> <pc> <af'> <bc'>
//                                     <de'> <hl'> <i> <r> <im> <iff1>
//      SETREG <reg> <value>        AF BC DE HL IX IY SP PC A F B C D E H L I R
//      PEEK <address> <n>          OK <data> : up to 4096 bytes, as the Z80 sees them
//      POKE <address> <data>       (Only the RAM, $8000-$BFFF, can be changed)
//      PORTS                       OK <$F8-$FF as last written> <irq> <line> <frame>
//      JOY <player> <buttons> <frames>   Hold joystick 0 or 1's buttons (0 frames : until
//                                  changed) : up 1, down 2, left 4, right 8, button 1 10,
//                                  button 2 20, select 40, start 80
//      RUN <frames>                Run that many frames, then pause
//      RESET                       Reset the PV-1000 (the cartridge stays in)
//      PAUSE, RESUME               Stop and start it
//      KEYS <modifiers> [codes]    Hold these USB keys (hex pairs, 6 at most), until the next KEYS
//      MENU                        OK, and if the menu is open the row chosen and its text, 40 x 20
//      SOUND                       OK <data> : the last 10ms played, 16 bit samples, left, right
//      LINE <y>                    OK <count><colour>... : a line of the display (720), count 3
//                                  digits, colour 6 (red, green, blue) ; or = as the one above
//      SPEED [n]                   Speed : 1-16 times, 0 flat out. OK <speed>
//      STATS                       OK <us> <T-states> <us busy> <frames> <drawn> <free memory>
//      PROFILE                     OK <cycles a second> <z80> <video> <sound> <frame> <control> <menu>
//                                     <update> <wait> : the main loop's time, in cycles, totals
//      TASKS                       OK <name>:<core>:<us>, ... since the last TASKS (the board)
//

#include <string.h>
#include <ctype.h>
#include "control_module.h"
#include "pv1000_module.h"
#include "asic_module.h"
#include "z80_module.h"
#include "keyboard_module.h"
#include "sound_module.h"
#include "storage_module.h"
#include "display_module.h"

#define VERSION         (1)
#define MAX_DATA        (4096)                                                      // Bytes a command or reply carries
#define LINE_SIZE       (DSP_WIDTH * 9 + 64)                                        // (A LINE, with every pixel different)
#define TIMEOUT_MS      (10000)                                                     // Silence : the log comes back.
#define TIME_SLICE_MS   (20)                                                        // Longest CTLUpdate() runs for

static char command[LINE_SIZE];                                                     // The line coming in
static int commandLength = 0;
static char reply[LINE_SIZE];                                                       // The line going out
static uint8_t data[MAX_DATA];
static bool connected = false;
static uint32_t lastCommand;

// *******************************************************************************************
//
//                                      Arguments
//
// *******************************************************************************************

static char *arguments[4];
static int argumentCount;

#define CTL_OWN_Zero
#define CTL_OWN_Report
#define CTL_OWN_Profile
#define CTL_OWN_Network
#define CTL_NO_Zero
#define CTL_NO_Report
#define CTL_NO_Network
static bool waiting = false;                                                        // For the ROMs : there is no machine
static const CTLMENU *menu = NULL;
#include "control_shared.h"

// *******************************************************************************************
//
//                                      PV-1000 commands
//
// *******************************************************************************************

static void _Cartridge(void) {
    char name[FS_MAXFILENAMESIZE+1];
    if (argumentCount < 2) { PVInsertCartridge(NULL);_Reply("OK");return; }
    if (!_Name(1,name)) { _Error("name",0);return; }
    if (!PVInsertCartridge(name)) { _Error("not a cartridge",0);return; }
    _Reply("OK");
}

static void _GetCartridge(void) {
    const char *name = PVGetCartridge();
    _Reply("OK");
    if (name != NULL) { strcat(reply," ");_AddHex((const uint8_t *)name,strlen(name)); }
}

static void _Registers(void) {
    _Reply("OK");
    const uint16_t pairs[] = { z80.af.w,z80.bc.w,z80.de.w,z80.hl.w,z80.ix.w,z80.iy.w,z80.sp.w,z80.pc,
                               z80.af_.w,z80.bc_.w,z80.de_.w,z80.hl_.w };
    for (int i = 0;i < 12;i++) _AddText(" %04X",pairs[i]);
    _AddText(" %02X",z80.i);_AddText(" %02X",(z80.r & 0x7F) | (z80.r7 & 0x80));
    _AddText(" %X",z80.im);_AddText(" %X",z80.iff1);
}

static void _SetRegister(void) {
    uint32_t value;
    if (argumentCount < 3 || !_Number(2,&value)) { _Error("arguments",0);return; }
    char *r = arguments[1];
    for (char *p = r;*p != '\0';p++) *p = toupper(*p);
    static const char *names16[] = { "AF","BC","DE","HL","IX","IY","SP" };
    Z80PAIR *pairs16[] = { &z80.af,&z80.bc,&z80.de,&z80.hl,&z80.ix,&z80.iy,&z80.sp };
    static const char *names8[] = { "A","F","B","C","D","E","H","L" };
    uint8_t *regs8[] = { &z80.af.b.h,&z80.af.b.l,&z80.bc.b.h,&z80.bc.b.l,&z80.de.b.h,&z80.de.b.l,&z80.hl.b.h,&z80.hl.b.l };
    for (int i = 0;i < 7;i++) if (strcmp(r,names16[i]) == 0) { pairs16[i]->w = value & 0xFFFF;_Reply("OK");return; }
    for (int i = 0;i < 8;i++) if (strcmp(r,names8[i]) == 0) { *regs8[i] = value & 0xFF;_Reply("OK");return; }
    if (strcmp(r,"PC") == 0) { z80.pc = value & 0xFFFF;_Reply("OK");return; }
    if (strcmp(r,"I") == 0) { z80.i = value & 0xFF;_Reply("OK");return; }
    if (strcmp(r,"R") == 0) { z80.r = value & 0x7F;z80.r7 = value & 0x80;_Reply("OK");return; }
    _Error("register",0);
}

static void _Peek(void) {
    uint32_t address,count;
    if (!_Number(1,&address) || !_Number(2,&count) || count > MAX_DATA) { _Error("arguments",0);return; }
    for (uint32_t i = 0;i < count;i++) data[i] = PVReadMemory((address + i) & 0xFFFF);
    _Reply("OK ");
    _AddHex(data,count);
}

static void _Poke(void) {
    uint32_t address;
    int count = _Bytes(2,data,MAX_DATA);
    if (!_Number(1,&address) || count < 0) { _Error("arguments",0);return; }
    for (int i = 0;i < count;i++) PVWriteMemory((address + i) & 0xFFFF,data[i]);
    _Reply("OK");
}

static void _Ports(void) {
    uint8_t regs[8];
    for (int i = 0;i < 8;i++) regs[i] = ASICGetRegister(i);
    _Reply("OK ");
    _AddHex(regs,8);
    _AddText(" %X",ASICIRQ());_AddText(" %X",PVGetLine());_AddText(" %X",PVGetFrameCount());
}

static void _Joystick(void) {
    uint32_t player,buttons,frames;
    if (!_Number(1,&player) || !_Number(2,&buttons) || !_Number(3,&frames) || player > 1) { _Error("arguments",0);return; }
    PVJoystickHold(player,buttons & 0xFF,frames);
    _Reply("OK");
}

static void _Speed(void) {
    uint32_t n;
    if (argumentCount > 1) {
        if (!_Number(1,&n) || n > PV_MAX_SPEED) { _Error("arguments",0);return; }
        PVSetSpeed(n);
    }
    _Reply("OK");_AddText(" %X",PVGetSpeed());
}

static void _AddHex64(int64_t v) {                                                  // " <hex>", or " -1"
    int n = strlen(reply);
    if (v < 0) snprintf(reply + n,LINE_SIZE - n," -1");
    else snprintf(reply + n,LINE_SIZE - n," %llX",(unsigned long long)v);
}

static void _Statistics(void) {
    _Reply("OK");
    _AddHex64(COMClockMicroseconds());_AddHex64(pvTStates);_AddHex64(pvBusyMicroseconds);
    _AddText(" %X",PVGetFrameCount());_AddText(" %X",PVGetFramesDrawn());_AddText(" %X",COMGetFreeSystemMemory());
}

static void _Profile(void) {
    _Reply("OK");
    _AddText(" %X",PVCycleRate());
    for (int i = 0;i < PROF_COUNT;i++) _AddHex64(pvProfile[i]);
}

void CTLSetMenu(const CTLMENU *m) { menu = m; }

static void _Menu(void) {
    _Reply("OK");
    if (menu == NULL || !menu->isOpen()) return;
    _AddText(" %X ",menu->selected());
    for (int row = 0;row < menu->rows;row++) _AddHex((const uint8_t *)menu->text(row),menu->columns);
}

static void _Run(void) {
    uint32_t frames;
    if (!_Number(1,&frames)) { _Error("arguments",0);return; }
    PVRunFrames(frames);
    PVDrawNextFrame();                                                              // (So a picture is of now.)
    _Reply("OK");
}

// *******************************************************************************************
//
//                                      Commands
//
// *******************************************************************************************

static void _Execute(void) {
    argumentCount = 0;                                                              // Split into words.
    char *p = command;
    while (*p != '\0' && argumentCount < 4) {
        while (*p == ' ') p++;
        if (*p == '\0') break;
        arguments[argumentCount++] = p;
        while (*p != ' ' && *p != '\0') p++;
        if (*p == ' ') *p++ = '\0';
    }
    if (argumentCount == 0) return;                                                 // (Blank : no reply.)
    char *word = arguments[0];
    for (char *q = word;*q != '\0';q++) *q = toupper(*q);
    if (strcmp(word,"HELLO") == 0) {
        connected = true;COMSetLogging(false);
        snprintf(reply,LINE_SIZE,"OK PV1000CONTROL %d",VERSION);
    } else if (!connected) {                                                        // Anything else first : ignored.
        return;
    } else if (waiting && strcmp(word,"STATUS") == 0) { _Reply("OK 1 0 0");         // Paused
    } else if (waiting && !_IsForFiles(word)) { _Error("it isn't ready",0);
    } else if (strcmp(word,"BYE") == 0) { _Reply("OK"); }
    else if (strcmp(word,"STATUS") == 0) { _Reply("OK");_AddText(" %d",PVIsPaused());_AddText(" %X",PVFramesLeft());_AddText(" %X",PVGetFrameCount()); }
    else if (strcmp(word,"CART") == 0) _Cartridge();
    else if (strcmp(word,"GETCART") == 0) _GetCartridge();
    else if (strcmp(word,"MENU") == 0) _Menu();
    else if (strcmp(word,"REGS") == 0) _Registers();
    else if (strcmp(word,"SETREG") == 0) _SetRegister();
    else if (strcmp(word,"PEEK") == 0) _Peek();
    else if (strcmp(word,"POKE") == 0) _Poke();
    else if (strcmp(word,"PORTS") == 0) _Ports();
    else if (strcmp(word,"JOY") == 0) _Joystick();
    else if (strcmp(word,"RUN") == 0) _Run();
    else if (strcmp(word,"SPEED") == 0) _Speed();
    else if (strcmp(word,"STATS") == 0) _Statistics();
    else if (strcmp(word,"PROFILE") == 0) _Profile();
    else if (strcmp(word,"RESET") == 0) { PVReset();_Reply("OK"); }
    else if (strcmp(word,"PAUSE") == 0) { PVPause(true);PVDrawNextFrame();_Reply("OK"); }
    else if (strcmp(word,"RESUME") == 0) { PVPause(false);_Reply("OK"); }
    else if (_SharedCommand(word)) { }
    else _Error("unknown command",0);
    strcat(reply,"\n");
    COMSerialWriteBlock((const uint8_t *)reply,strlen(reply));
    if (strcmp(word,"BYE") == 0) { connected = false;COMSetLogging(true); }
}

/**
 * @brief      Do any commands that have come in, for up to 20ms.
 */
void CTLUpdate(void) {
    uint32_t start = COMClock();
    int c;
    while (COMClock() - start < TIME_SLICE_MS && (c = COMSerialRead()) >= 0) {
        if (c == '\n' || c == '\r') {
            command[commandLength] = '\0';
            if (commandLength > 0) {
                _Execute();
                lastCommand = COMClock();                                           // (Afterwards, as some take a while.)
            }
            commandLength = 0;
        } else if (commandLength < LINE_SIZE - 1) {
            command[commandLength++] = c;
        }
    }
    if (connected && COMClock() - lastCommand > TIMEOUT_MS) {                       // Gone quiet : the log back.
        connected = false;COMSetLogging(true);
    }
}
