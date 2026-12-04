/*
 * pad_dc.c - maple controller -> the PSX pad buffer the game reads.
 *
 * The game calls PadInitDirect(&rawController, ...) once and reads that raw
 * PSX buffer every frame; VSync (psx_libgpu_xbox.c) calls Pad_Poll to refresh
 * it. Same contract and same buffer format as xbox_port/src/pad_xbox.c: a
 * digital pad (0x41), buttons active-low, the analog stick folded onto the
 * D-pad.
 *
 * The DC pad has fewer buttons than the PSX one. Mapping against the game's
 * default config (settings_reset.c):
 *   A Cross (action)   B Circle (light)   X Square (run)   Y Select (items)
 *   Start Start        R trigger R2 (aim) L trigger L2 (view)
 *   L trigger + Start  Triangle (map) - Start alone stays pause
 * Cancel still works in menus: the default config accepts Circle and Square.
 *   C / Z (pads that have them)  L1 / R1 (side step)
 *
 * SH_DC_AUTOPAD=<s> (debug builds): from s seconds after boot, press Cross
 * for 6 frames every 120 frames, so menus can be walked in the emulator
 * without a person at the controller.
 */
#include <kos.h>
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <stdint.h>

#include "sh_log.h"
#include "vmu_lcd_img.h"
#include <dc/maple/vmu.h>

extern unsigned long long ShDc_TimeNs(void);

#define PSX_SELECT   0
#define PSX_L3       1
#define PSX_R3       2
#define PSX_START    3
#define PSX_UP       4
#define PSX_RIGHT    5
#define PSX_DOWN     6
#define PSX_LEFT     7
#define PSX_L2       8
#define PSX_R2       9
#define PSX_L1       10
#define PSX_R1       11
#define PSX_TRIANGLE 12
#define PSX_CIRCLE   13
#define PSX_CROSS    14
#define PSX_SQUARE   15

#define TRIG_ON  0x40
#define STICK_DZ 48

static unsigned char* s_padBuf;
static unsigned char* s_pad2Buf;
static int            s_connected = -1;

static void Pad_FillIdle(unsigned char* b)
{
    b[0] = 0x00;
    b[1] = 0x41;
    b[2] = 0xFF; b[3] = 0xFF;
    b[4] = 0x80; b[5] = 0x80;
    b[6] = 0x80; b[7] = 0x80;
}

static uint16_t Pad_FromMaple(const cont_state_t* st)
{
    uint16_t psx = 0xFFFF;
    uint32_t b   = st->buttons;
    int      mapCombo = (b & CONT_START) && st->ltrig > TRIG_ON;
#define PRESS(bit) (psx &= (uint16_t)~(1u << (bit)))

    if (b & CONT_A) PRESS(PSX_CROSS);
    if (b & CONT_B) PRESS(PSX_CIRCLE);
    if (b & CONT_X) PRESS(PSX_SQUARE);
    if (b & CONT_Y) PRESS(PSX_SELECT);
    if (mapCombo)
        PRESS(PSX_TRIANGLE);
    else
    {
        if (b & CONT_START)
            PRESS(PSX_START);
        if (st->ltrig > TRIG_ON)
            PRESS(PSX_L2);
    }
    if (st->rtrig > TRIG_ON) PRESS(PSX_R2);
    if (b & CONT_C) PRESS(PSX_L1);
    if (b & CONT_Z) PRESS(PSX_R1);

    if ((b & CONT_DPAD_UP)    || st->joyy < -STICK_DZ) PRESS(PSX_UP);
    if ((b & CONT_DPAD_DOWN)  || st->joyy >  STICK_DZ) PRESS(PSX_DOWN);
    if ((b & CONT_DPAD_LEFT)  || st->joyx < -STICK_DZ) PRESS(PSX_LEFT);
    if ((b & CONT_DPAD_RIGHT) || st->joyx >  STICK_DZ) PRESS(PSX_RIGHT);
#undef PRESS
    return psx;
}

#if defined(SH_DC_DEBUG) && defined(SH_DC_AUTOPAD)
static uint16_t Pad_Auto(uint16_t psx)
{
    static unsigned s_frame;
    if (ShDc_TimeNs() < (unsigned long long)SH_DC_AUTOPAD * 1000000000ULL)
        return psx;
    if ((s_frame++ % 120) < 6)
    {
        if ((s_frame % 120) == 1)
            SH_DBG("[PAD] autopad: Cross");
        psx &= (uint16_t)~(1u << PSX_CROSS);
    }
    return psx;
}
#endif

void PadInitDirect(void* pad1, void* pad2)
{
    s_padBuf  = (unsigned char*)pad1;
    s_pad2Buf = (unsigned char*)pad2;
    if (s_padBuf)
        Pad_FillIdle(s_padBuf);
    if (s_pad2Buf)
        Pad_FillIdle(s_pad2Buf);
}

/* Shows VMU_LCD_IMAGE (tools/mkvmulcd.py) on every VMU screen, checking every
 * two seconds so a VMU plugged in later gets it too. */
static void Vmu_LcdPoll(void)
{
    static unsigned s_frames;
    static uint32_t s_drawn;            /* bit = port * 6 + unit */
    uint32_t        seen = 0;
    maple_device_t* dev;
    int             i;

    if ((s_frames++ % 120) != 0)
        return;
    for (i = 0; (dev = maple_enum_type(i, MAPLE_FUNC_LCD)) != NULL; i++)
    {
        uint32_t bit = 1u << (dev->port * 6 + dev->unit);
        seen |= bit;
        if (!(s_drawn & bit) && vmu_draw_lcd_rotated(dev, VMU_LCD_IMAGE) == MAPLE_EOK)
            s_drawn |= bit;
    }
    s_drawn &= seen;
}

void Pad_Poll(void)
{
    maple_device_t* dev;
    cont_state_t*   st;
    uint16_t        psx = 0xFFFF;

    if (!s_padBuf)
        return;
    Vmu_LcdPoll();

    dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    st  = dev ? (cont_state_t*)maple_dev_status(dev) : NULL;
    if ((st != NULL) != (s_connected == 1))
    {
        s_connected = st != NULL;
        SH_DBG("[PAD] controller %s", s_connected ? "connected" : "absent");
    }
    if (st)
        psx = Pad_FromMaple(st);
#if defined(SH_DC_DEBUG) && defined(SH_DC_AUTOPAD)
    psx = Pad_Auto(psx);
#endif

    Pad_FillIdle(s_padBuf);
    s_padBuf[2] = (unsigned char)(psx & 0xFF);
    s_padBuf[3] = (unsigned char)(psx >> 8);
}

/* Current PSX button word (active-low) for code that runs outside the game's
 * own pad reads: the movie player's skip check. */
unsigned short Pad_DcButtons(void)
{
    return s_padBuf ? (unsigned short)(s_padBuf[2] | (s_padBuf[3] << 8)) : 0xFFFF;
}

void PadStartCom(void) { }
int  PadGetState(int port)                         { (void)port; return 6; }
int  PadChkVsync(void)                             { return 1; }
int  PadInfoMode(int socket, int term, int offs)   { (void)socket; (void)term; (void)offs; return 7; }
int  PadSetActAlign(int socket, unsigned char* t)  { (void)socket; (void)t; return 1; }
int  PadSetMainMode(int socket, int offs, int lck) { (void)socket; (void)offs; (void)lck; return 0; }
void PadSetAct(int socket, unsigned char* t, int n) { (void)socket; (void)t; (void)n; }

/* Xbox split-screen / extra-button surface: one player on the DC for now. */
unsigned Pad_XboxPhysButtons(void)                 { return 0; }
int  Pad_XboxBlackWhite(int* black, int* white)    { if (black) *black = 0; if (white) *white = 0; return 0; }
int  Pad_XboxSparePorts(int* ports, int max)       { (void)ports; (void)max; return 0; }
int  Pad_XboxPlayerPort(int p)                     { return p == 0 ? 0 : -1; }
int  Pad_XboxBindP2(int port)                      { (void)port; return 0; }
void Pad_XboxUnbindP2(void)                        { }
void Pad_XboxLatchP2(void)                         { }
int  Pad_XboxP2Connected(void)                     { return 0; }
void Pad_XboxP2Pulse(unsigned level, unsigned ms)  { (void)level; (void)ms; }
