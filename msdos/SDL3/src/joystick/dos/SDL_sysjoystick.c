/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "SDL_internal.h"

#ifdef SDL_JOYSTICK_DOS

#include <limits.h>
#include <pc.h> /* for inportb */
#include <time.h>

#include "../SDL_joystick_c.h"
#include "../SDL_sysjoystick.h"

#define GAMEPORT 0x201

/* Gameport status byte axis bits */
#define GAMEPORT_AXIS_X 0x01 /* bit 0 */
#define GAMEPORT_AXIS_Y 0x02 /* bit 1 */

/* Gameport status byte button bits (active low) */
#define GAMEPORT_BUTTON1 0x10 /* bit 4 */
#define GAMEPORT_BUTTON2 0x20 /* bit 5 */
#define GAMEPORT_BUTTON3 0x40 /* bit 6 */
#define GAMEPORT_BUTTON4 0x80 /* bit 7 */

static Uint64 dos_joystick_next_poll_ns = 0;
#define DOS_JOYSTICK_POLL_INTERVAL_NS SDL_MS_TO_NS(16) /* ~60 Hz is plenty for a 2-axis gameport stick */

/* WarpNES-DOS: steadier axis readings, especially under a hypervisor.

   The axes were timed with uclock(), which steps when the BIOS tick and
   the PIT counter are read across a tick (it does under vmdos), and every
   reading went straight into the calibration: one bad reading set the
   centre or stretched the range for good, and the stick went haywire.
   Now: timed with SDL's performance counter (the CPU's TSC where there is
   one; see timer/dos), in microseconds; each axis reports the median of its
   last three readings; the centre is the median of the first five; the
   range starts at a standard stick's (about 24 us to 1124 us, a 100 kOhm
   pot) and only widens when a new extreme is seen twice running. */

#define AXIS_TIMEOUT_US 2000
#define AXIS_STD_MIN_US 24
#define AXIS_STD_MAX_US 1124
#define CENTER_SAMPLES 5

struct joystick_hwdata
{
    int hist[2][3];       /* last three raw readings per axis */
    int nhist[2];
    int center_samples[2][CENTER_SAMPLES];
    int ncenter[2];
    int axis_center[2];   /* -1 until known */
    int axis_min[2];
    int axis_max[2];
    int pending_min[2];   /* candidate new extremes, seen once */
    int pending_max[2];
};

/*
 * Read joystick axes directly from the gameport, timing how long each axis
 * bit stays high, in microseconds. An axis that hasn't fired by the timeout
 * is reported as -1.
 */
static void ReadGameportAxes(int *axis_x, int *axis_y)
{
    Uint8 pending = GAMEPORT_AXIS_X | GAMEPORT_AXIS_Y;
    const Uint64 freq = SDL_GetPerformanceFrequency();
    const Uint64 timeout = freq * AXIS_TIMEOUT_US / 1000000;
    Uint64 start, elapsed;
    Uint8 val;

    *axis_x = -1;
    *axis_y = -1;

    outportb(GAMEPORT, 0xFF);
    start = SDL_GetPerformanceCounter();
    do {
        val = inportb(GAMEPORT);
        elapsed = SDL_GetPerformanceCounter() - start;
        if ((pending & GAMEPORT_AXIS_X) && !(val & GAMEPORT_AXIS_X)) {
            *axis_x = (int)(elapsed * 1000000 / freq);
            pending &= ~GAMEPORT_AXIS_X;
        }
        if ((pending & GAMEPORT_AXIS_Y) && !(val & GAMEPORT_AXIS_Y)) {
            *axis_y = (int)(elapsed * 1000000 / freq);
            pending &= ~GAMEPORT_AXIS_Y;
        }
    } while (pending && elapsed < timeout);
}

/*
 * Probe for joystick presence by reading the axes. With no stick the inputs are
 * open, and with no gameport the bus floats high, so both time out.
 * Returns true if the read doesn't timeout.
 */
static bool ProbeGameport(void)
{
    int axis_x, axis_y;
    ReadGameportAxes(&axis_x, &axis_y);
    return (axis_x >= 0) || (axis_y >= 0);
}

static int Median3(int a, int b, int c)
{
    if (a > b) { int t = a; a = b; b = t; }
    if (b > c) { b = c; }
    return a > b ? a : b;
}

/* Feeds one raw reading; returns false while there's nothing to report yet. */
static bool CalibrateAxis(int raw, struct joystick_hwdata *hw, int axis, Sint16 *out)
{
    if (raw < 0 || raw > AXIS_TIMEOUT_US) {
        return false; /* no reading this time */
    }

    /* median of the last three readings */
    int *h = hw->hist[axis];
    h[0] = h[1];
    h[1] = h[2];
    h[2] = raw;
    if (hw->nhist[axis] < 3) {
        hw->nhist[axis]++;
    }
    int v = hw->nhist[axis] < 3 ? raw : Median3(h[0], h[1], h[2]);

    /* centre: the median of the first few readings, taken as the stick rests */
    if (hw->axis_center[axis] < 0) {
        hw->center_samples[axis][hw->ncenter[axis]++] = raw;
        if (hw->ncenter[axis] < CENTER_SAMPLES) {
            return false;
        }
        int sorted[CENTER_SAMPLES];
        SDL_memcpy(sorted, hw->center_samples[axis], sizeof(sorted));
        for (int i = 1; i < CENTER_SAMPLES; i++)
            for (int j = i; j > 0 && sorted[j - 1] > sorted[j]; j--) {
                int t = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = t;
            }
        hw->axis_center[axis] = sorted[CENTER_SAMPLES / 2];
    }
    int c = hw->axis_center[axis];

    /* widen the range only for an extreme seen twice running */
    if (v < hw->axis_min[axis]) {
        if (hw->pending_min[axis] >= 0 && SDL_abs(v - hw->pending_min[axis]) <= 30) {
            hw->axis_min[axis] = SDL_max(v, 0);
        }
        hw->pending_min[axis] = v;
    } else {
        hw->pending_min[axis] = -1;
    }
    if (v > hw->axis_max[axis]) {
        if (hw->pending_max[axis] >= 0 && SDL_abs(v - hw->pending_max[axis]) <= 30) {
            hw->axis_max[axis] = v;
        }
        hw->pending_max[axis] = v;
    } else {
        hw->pending_max[axis] = -1;
    }

    /* each side of the centre scaled on its own, so an off-centre stick
       still reaches both ends */
    Sint64 value;
    if (v < c) {
        int span = SDL_max(c - hw->axis_min[axis], 10);
        value = -((Sint64)(c - v) * 32768) / span;
    } else {
        int span = SDL_max(hw->axis_max[axis] - c, 10);
        value = ((Sint64)(v - c) * 32767) / span;
    }
    *out = (Sint16)SDL_clamp(value, -32768, 32767);
    return true;
}

static bool DOS_JoystickInit(void)
{
    const char *name = "DOS Gameport Joystick";

    if (!ProbeGameport()) {
        return true;
    }

    SDL_JoystickDevice *device = SDL_CreateJoystickDevice(&SDL_DOS_JoystickDriver, 0);
    if (!device) {
        return false;
    }
    device->name = SDL_strdup(name);
    device->path = SDL_strdup("gameport:0x201");
    device->guid = SDL_CreateJoystickGUID(
        SDL_HARDWARE_BUS_UNKNOWN, /* bus */
        0x0000,                   /* vendor */
        0x0201,                   /* product (port number) */
        0x0001,                   /* version */
        NULL,                     /* vendor_name */
        name,                     /* product_name */
        0,                        /* driver_signature */
        0                         /* driver_data */
    );

    SDL_AddJoystickDevice(device);
    return true;
}

static bool DOS_JoystickOpen(SDL_Joystick *joystick, SDL_JoystickDevice *device)
{
    struct joystick_hwdata *hwdata;

    hwdata = (struct joystick_hwdata *)SDL_calloc(1, sizeof(*hwdata));
    if (!hwdata) {
        return false;
    }

    for (int axis = 0; axis < 2; axis++) {
        hwdata->axis_center[axis] = -1;
        hwdata->axis_min[axis] = AXIS_STD_MIN_US;
        hwdata->axis_max[axis] = AXIS_STD_MAX_US;
        hwdata->pending_min[axis] = -1;
        hwdata->pending_max[axis] = -1;
    }

    joystick->hwdata = hwdata;
    joystick->naxes = 2;
    joystick->nbuttons = 4;
    joystick->nhats = 0;
    joystick->nballs = 0;

    return true;
}

static void DOS_JoystickUpdate(SDL_Joystick *joystick)
{
    struct joystick_hwdata *hwdata = joystick->hwdata;
    int axis_x, axis_y;
    Uint8 val;
    Uint64 now;

    if (!hwdata) {
        return;
    }

    /* Buttons are a passive port read (no timing loop), always safe to poll */
    val = inportb(GAMEPORT);
    SDL_SendJoystickButton(0, joystick, 0, !(val & GAMEPORT_BUTTON1));
    SDL_SendJoystickButton(0, joystick, 1, !(val & GAMEPORT_BUTTON2));
    SDL_SendJoystickButton(0, joystick, 2, !(val & GAMEPORT_BUTTON3));
    SDL_SendJoystickButton(0, joystick, 3, !(val & GAMEPORT_BUTTON4));

    /* Polling the joystick axis will hang for up to 2ms if disconnected. */
    now = SDL_GetTicksNS();
    if (now < dos_joystick_next_poll_ns) {
        return;
    }
    dos_joystick_next_poll_ns = now + DOS_JOYSTICK_POLL_INTERVAL_NS;

    ReadGameportAxes(&axis_x, &axis_y);

    Sint16 value;
    if (CalibrateAxis(axis_x, hwdata, 0, &value)) {
        SDL_SendJoystickAxis(0, joystick, 0, value);
    }
    if (CalibrateAxis(axis_y, hwdata, 1, &value)) {
        SDL_SendJoystickAxis(0, joystick, 1, value);
    }
}

static void DOS_JoystickClose(SDL_Joystick *joystick)
{
    if (joystick->hwdata) {
        SDL_free(joystick->hwdata);
        joystick->hwdata = NULL;
    }
}

SDL_JoystickDriver SDL_DOS_JoystickDriver = {
    .Init = DOS_JoystickInit,
    .Open = DOS_JoystickOpen,
    .Update = DOS_JoystickUpdate,
    .Close = DOS_JoystickClose
};

#endif /* SDL_JOYSTICK_DOS */
