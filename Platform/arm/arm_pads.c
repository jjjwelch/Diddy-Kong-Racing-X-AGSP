/* arm_pads.c -- the console's pads (SDL) as the N64's four controllers.
 *
 * Players: the pads that are plugged in or paired, in SDL's order, then the console's own (always listed first by the system).
 *
 * Which pad button is which N64 button comes from buttons.txt (arm_padmap.h; the AGSP Game Tool's Controls tab writes it), or from the built-in layout,
 * which is the same text. The port's own menu can move an N64 button too (its Controls page): one that has been moved there goes by the menu.
 *
 * Rumble: the game drives a rumble pak's motor on and off, pulsed at the picture rate for the gentler effects. A pad's motors run at the share of the last
 * pictures the motor was on, times the strength the menu gives. */
#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arm.h"
#include "dkr_host.h"
#include "dkr_settings.h"

#define MAXSRC 8
#define STICK_MAX 80            /* the N64 stick's full deflection */
#define DEAD 7000               /* of the pad's stick's 32767, round the centre */
#define IDLE 8                  /* an N64 stick axis this near the centre lets the D-pad in */
#define PRESSED 16000           /* a stick direction counts as a button past this */

typedef struct {
    SDL_JoystickID id;
    SDL_GameController *gc;
    SDL_Joystick *js;
    int stock;
    int kind;                   /* K_CONSOLE, K_PS4 or K_PAD: the buttons.txt section */
    int idx;                    /* SDL's device index (for the log) */
    uint32_t prev;
    int on, level, sent;        /* the rumble: the game's motor, the level that follows it, the level the pad was sent */
    uint64_t sentAt;
} Src;

static Src sSrc[MAXSRC];
static int sSrcN, sSeen = -1;

#include "arm_padmap.h"

static int is_stock(int idx)
{
    const char *n = SDL_JoystickNameForIndex(idx);

    return (n && (strstr(n, "ShanWan") || strstr(n, "Shanwan") || strstr(n, "SHANWAN"))) || SDL_JoystickGetDeviceVendor(idx) == 0x20bc;
}

static void rescan(void)
{
    int i, pass, n = SDL_NumJoysticks();

    if (!sMapsLoaded) load_maps();
    for (i = 0; i < sSrcN; i++)
    {
        if (sSrc[i].gc) SDL_GameControllerClose(sSrc[i].gc);
        else if (sSrc[i].js) SDL_JoystickClose(sSrc[i].js);
    }
    sSrcN = 0;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < n && sSrcN < MAXSRC; i++)
        {
            Src *s = &sSrc[sSrcN];

            if (is_stock(i) != pass) continue;
            memset(s, 0, sizeof(*s));
            s->stock = pass;
            s->idx = i;
            s->kind = pass ? K_CONSOLE : SDL_JoystickGetDeviceVendor(i) == 0x054c ? K_PS4 : K_PAD;
            if (SDL_IsGameController(i)) s->gc = SDL_GameControllerOpen(i);
            /* The built-in layout reads a PlayStation pad by SDL's names, as every other; only a buttons.txt speaks its raw button numbers. */
            if (s->kind == K_PS4 && s->gc && !sHaveButtonsFile) s->kind = K_PAD;
            s->js = s->gc ? SDL_GameControllerGetJoystick(s->gc) : SDL_JoystickOpen(i);
            if (!s->js) continue;
            s->id = SDL_JoystickInstanceID(s->js);
            sSrcN++;
        }
    if (sSeen != n)
    {
        for (i = 0; i < n; i++)
            arm_log("pad: #%d \"%s\" %04x:%04x is a gamecontroller: %d (%s)\n", i, SDL_JoystickNameForIndex(i) ? SDL_JoystickNameForIndex(i) : "?",
                    SDL_JoystickGetDeviceVendor(i), SDL_JoystickGetDeviceProduct(i), SDL_IsGameController(i) ? 1 : 0,
                    is_stock(i) ? "[console]" : SDL_JoystickGetDeviceVendor(i) == 0x054c ? "[ps4]" : "[pad]");
        for (i = 0; i < sSrcN; i++) arm_log("pad: player %d is #%d\n", i + 1, sSrc[i].idx);
        sSeen = n;
    }
}

/* a joystick's state is only current after its event pump: once a millisecond at most, the game asks several times a picture */
static void poll(void)
{
    static uint64_t lastCheck, lastPump;
    const uint64_t now = arm_now_ms();

    if (now != lastPump)
    {
        lastPump = now;
        SDL_PumpEvents();
        SDL_JoystickUpdate();
        SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);         /* the state is read directly; nothing else takes them */
    }
    if (sSeen < 0 || (now - lastCheck > 1000 && SDL_NumJoysticks() != sSeen)) { lastCheck = now; rescan(); }
}

void arm_pads_init(void) { poll(); }

/* -32768..32767 with a dead zone, to the N64's -80..80 */
static int axis(int v)
{
    int m = v < 0 ? -v : v;

    if (m <= DEAD) return 0;
    m = (m - DEAD) * STICK_MAX / (32767 - DEAD);
    if (m > STICK_MAX) m = STICK_MAX;
    return v < 0 ? -m : m;
}

/* the pad's own buttons, by the names the port's menu has for them */
static unsigned inputs_of(const Src *s)
{
    static const struct { const char *tok; int in; } pad[] = {
        { "a", DKR_IN_A }, { "b", DKR_IN_B }, { "x", DKR_IN_X }, { "y", DKR_IN_Y }, { "lb", DKR_IN_WHITE }, { "rb", DKR_IN_BLACK }, { "lt", DKR_IN_LT },
        { "rt", DKR_IN_RT }, { "start", DKR_IN_START }, { "ls", DKR_IN_LCLICK }, { "rs", DKR_IN_RCLICK }, { "du", DKR_IN_UP }, { "dd", DKR_IN_DOWN },
        { "dl", DKR_IN_LEFT }, { "dr", DKR_IN_RIGHT }, { "rsu", DKR_IN_RUP }, { "rsd", DKR_IN_RDOWN }, { "rsl", DKR_IN_RLEFT }, { "rsr", DKR_IN_RRIGHT },
    }, stock[] = {
        { "j1", DKR_IN_A }, { "j3", DKR_IN_B }, { "j17", DKR_IN_WHITE }, { "j0", DKR_IN_BLACK }, { "j6", DKR_IN_START }, { "hu", DKR_IN_UP }, { "hd", DKR_IN_DOWN },
        { "hl", DKR_IN_LEFT }, { "hr", DKR_IN_RIGHT },
    };
    unsigned in = 0;
    size_t i;

    if (s->stock) { for (i = 0; i < sizeof(stock) / sizeof(stock[0]); i++) if (tok_down(s, stock[i].tok)) in |= DKR_IN_BIT(stock[i].in); }
    else for (i = 0; i < sizeof(pad) / sizeof(pad[0]); i++) if (tok_down(s, pad[i].tok)) in |= DKR_IN_BIT(pad[i].in);
    return in;
}

static void read_pad(Src *s, HostPad *p)
{
    static const struct { unsigned act, bit; int pad; } to[] = {
        { PM_A, HOST_BTN_A, DKR_PAD_A }, { PM_B, HOST_BTN_B, DKR_PAD_B }, { PM_Z, HOST_BTN_Z, DKR_PAD_Z }, { PM_L, HOST_BTN_L, DKR_PAD_L }, { PM_R, HOST_BTN_R, DKR_PAD_R },
        { PM_START, HOST_BTN_START, DKR_PAD_START }, { PM_CU, HOST_BTN_CUP, DKR_PAD_CUP }, { PM_CD, HOST_BTN_CDOWN, DKR_PAD_CDOWN }, { PM_CL, HOST_BTN_CLEFT, DKR_PAD_CLEFT },
        { PM_CR, HOST_BTN_CRIGHT, DKR_PAD_CRIGHT }, { PM_DU, HOST_BTN_UP, DKR_PAD_UP }, { PM_DD, HOST_BTN_DOWN, DKR_PAD_DOWN }, { PM_DL, HOST_BTN_LEFT, DKR_PAD_LEFT },
        { PM_DR, HOST_BTN_RIGHT, DKR_PAD_RIGHT },
    };
    const Map *m = &sMap[s->kind];
    unsigned act = 0, b = 0;
    size_t i;
    int a, x, y;

    log_presses(s);
    for (a = 0; a < NACT; a++) if (list_down(s, &m->act[a])) act |= sActs[a].mask;
    if (s->gc && SDL_GameControllerGetButton(s->gc, SDL_CONTROLLER_BUTTON_GUIDE)) { extern volatile uint64_t arm_pad_guide_ms; arm_pad_guide_ms = arm_now_ms(); }
    p->connected = 1;
    p->inputs = inputs_of(s) | (act & PM_SEL ? DKR_IN_BIT(DKR_IN_BACK) : 0);
    for (i = 0; i < sizeof(to) / sizeof(to[0]); i++)
        if (dkr_control_moved(to[i].pad) ? (dkr_control(to[i].pad) & p->inputs) != 0 : (act & to[i].act) != 0) b |= to[i].bit;
    src_stick(s, m->stick, &x, &y);
    x = axis(x);
    y = -axis(y);
    /* the menus and the steering read the stick: the D-pad drives it too, on an axis the stick leaves idle */
    if (abs(x) < IDLE) x = b & HOST_BTN_LEFT ? -STICK_MAX : b & HOST_BTN_RIGHT ? STICK_MAX : x;
    if (abs(y) < IDLE) y = b & HOST_BTN_UP ? STICK_MAX : b & HOST_BTN_DOWN ? -STICK_MAX : y;
    p->buttons = (uint16_t)b;
    p->stickX = (int8_t)x;
    p->stickY = (int8_t)y;
}

void host_pads_read(HostPad pads[HOST_PADS])
{
    int i;

    memset(pads, 0, sizeof(HostPad) * HOST_PADS);
    poll();
    for (i = 0; i < HOST_PADS && i < sSrcN; i++) read_pad(&sSrc[i], &pads[i]);
}

/* ---- rumble */
#define FULL 256
#define STEP 32                 /* levels are sent in steps of this, to keep them few */

void host_rumble(int port, int on)
{
    Src *s = port >= 0 && port < sSrcN ? &sSrc[port] : NULL;

    if (s == NULL) return;
    s->on = on != 0;
    if (s->on && s->level < FULL / 2) s->level = FULL / 2;      /* one started from rest kicks in at once */
}

void arm_pads_frame(void)
{
    static const int strength[] = { 100, 60, 30, 0 };           /* high, medium, low, off */
    const uint64_t now = arm_now_ms();
    int i;

    for (i = 0; i < sSrcN; i++)
    {
        Src *s = &sSrc[i];
        int l;

        s->level += ((s->on ? FULL : 0) - s->level) / 3;
        l = s->level * strength[dkr_setting(DKR_SET_RUMBLE)] / 100;
        l = l < STEP / 2 ? 0 : (l + STEP / 2) / STEP * STEP;
        if (s->stock || (l == s->sent && (l == 0 || now - s->sentAt < 700))) continue;
        SDL_JoystickRumble(s->js, (Uint16)(0xC000 * l / FULL), (Uint16)(0x8000 * l / FULL), 1000);
        s->sent = l;
        s->sentAt = now;
    }
}
