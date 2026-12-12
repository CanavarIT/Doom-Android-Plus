#include <time.h>
#include <string.h>

#include "AndroidRenderer.h"
#include "android_ui.h"

#include "doomkeys.h"
#include "doomgeneric.h"
#include "doomstat.h"
#include "d_event.h"
#include "d_main.h"
#include "g_game.h"
#include "m_menu.h"

#define KEYQUEUE_SIZE 32

extern int fb_scaling;

static int screen_x, screen_y;

static unsigned short s_KeyQueue[KEYQUEUE_SIZE];
static unsigned int s_KeyQueueWriteIndex = 0;
static unsigned int s_KeyQueueReadIndex = 0;

// finger that started inside the rectangle, or -1
static int finger_in(int x, int y, int x2, int y2)
{
    for (int i = 0; i < 8; ++i)
    {
        if (x < button_x[i] && button_x[i] < x2 && y < button_y[i] && button_y[i] < y2)
            return i;
    }
    return -1;
}

static void addKeyToQueue(int pressed, unsigned char key)
{
    unsigned short keyData = (pressed << 8) | key;

    s_KeyQueue[s_KeyQueueWriteIndex] = keyData;
    s_KeyQueueWriteIndex++;
    s_KeyQueueWriteIndex %= KEYQUEUE_SIZE;
}

// press "key", releasing whatever was held in this slot before (0 = nothing)
static void holdKey(unsigned char *held, unsigned char key)
{
    if (*held == key) return;
    if (*held) addKeyToQueue(0, *held);
    if (key) addKeyToQueue(1, key);
    *held = key;
}

static void VirtualButton(int x, int y, int id, unsigned char keycode)
{
    static unsigned char held[3];
    bool down = finger_in(x, y, x + 200, y + 200) >= 0;

    RenderCircle(x, y, 100, down ? 0x4c4c4cff : 0x808080ff);

    if (!down)
        holdKey(&held[id], 0);
    else if (!held[id])
        holdKey(&held[id], keycode);
}

static void WeaponButton(int x, int y, int r, int direction)
{
    static bool pressed[2];
    int id = direction > 0;
    bool down = finger_in(x, y, x + 2 * r, y + 2 * r) >= 0;
    float cx = x + r, cy = y + r, a = r * 0.45f;

    RenderCircle(x, y, r, down ? 0x4c4c4cff : 0x808080ff);
    RenderTriangle(cx + direction * a, cy,
                   cx - direction * a * 0.7f, cy - a,
                   cx - direction * a * 0.7f, cy + a, 0xffffffff);

    if (down && !pressed[id] && !menuactive)
        G_CycleWeapon(direction);
    pressed[id] = down;
}

// Movement only: forward/back and strafe (turning is done by swiping)
static void VirtualJoystick(void)
{
    static unsigned char vertical, horizontal, run;
    int x0 = screen_x / 18, y0 = screen_y - 300;
    unsigned char v = 0, h = 0, r = 0;

    RenderCircle(x0, y0, 100, 0x4c4c4cff);
    int id = finger_in(x0, y0, x0 + 200, y0 + 200);

    if (id >= 0)
    {
        // pulled all the way to the edge (or past it) = run
        int dx = motion_x[id] - (x0 + 100), dy = motion_y[id] - (y0 + 100);
        if (!menuactive && dx * dx + dy * dy >= 110 * 110)
            r = KEY_RSHIFT;

        RenderCircle(motion_x[id] - 80, motion_y[id] - 80, 80, r ? 0xb0b0b0ff : 0x808080ff);

        if (motion_y[id] < y0 + 50)
            v = KEY_UPARROW;
        else if (motion_y[id] > y0 + 150)
            v = KEY_DOWNARROW;

        if (motion_x[id] > x0 + 150)
            h = menuactive ? KEY_RIGHTARROW : KEY_STRAFE_R;
        else if (motion_x[id] < x0 + 50)
            h = menuactive ? KEY_LEFTARROW : KEY_STRAFE_L;
    }
    else
    {
        RenderCircle(screen_x / 16, screen_y - 280, 80, 0x808080ff);
    }

    holdKey(&run, r);
    holdKey(&vertical, v);
    holdKey(&horizontal, h);
}

// Any finger not used by the stick or the small buttons turns the player,
// including the one holding fire
static void TouchLook(int arrow_x, int arrow_y, int r)
{
    static int remainder;
    int total = 0;

    for (int i = 0; i < 8; ++i)
    {
        int dx = drag_x[i];
        drag_x[i] = 0;

        if (!button_down[i]) continue;

        int x = button_x[i], y = button_y[i];
        bool stick = x > screen_x/18 && x < screen_x/18 + 200 && y > screen_y - 300 && y < screen_y - 100;
        bool arrows = x > arrow_x && x < arrow_x + 4 * r + 20 && y > arrow_y && y < arrow_y + 2 * r;
        bool esc = x > screen_x - 250 && y > screen_y - 850 && y < screen_y - 650;

        if (!stick && !arrows && !esc)
            total += dx;
    }

    if (menuactive || demoplayback || gamestate != GS_LEVEL || screen_x <= 0)
    {
        remainder = 0;
        return;
    }

    // a swipe across the whole screen is one full turn
    total = total * 8192 + remainder;
    remainder = total % screen_x;

    if (total / screen_x)
    {
        event_t event = { 0 };
        event.type = ev_mouse;
        event.data2 = total / screen_x;
        D_PostEvent(&event);
    }
}

static void HandleMenuTouch(void)
{
    static bool typing = false;
    const char *current = M_PendingSaveName();

    if (current != NULL && !typing)
    {
        // empty slots show "empty slot", which the menu already cleared
        Android_AskSaveName(current);
        typing = true;
    }
    else if (typing)
    {
        char name[64];
        int status = Android_PollSaveName(name, sizeof(name));

        if (status != 0)
        {
            M_FinishSaveName(status > 0 ? name : NULL);
            typing = false;
        }
    }

    if (tap_x >= 0)
    {
        int left = (screen_x - 320 * fb_scaling) / 2;
        int top = (screen_y - 200 * fb_scaling) / 2;
        bool on_button = tap_x > screen_x - 400 && tap_y > screen_y - 300;

        if (!on_button && fb_scaling > 0 && tap_x >= left && tap_y >= top)
            M_TouchSelect((tap_x - left) / fb_scaling, (tap_y - top) / fb_scaling);
        tap_x = tap_y = -1;
    }
}

void DG_Init(void)
{
    AndroidMakeFullscreen();
    SetupApplication();
    GetScreenDimensions(&screen_x, &screen_y);
    DOOMGENERIC_RESY = screen_y;
    DOOMGENERIC_RESX = DOOMGENERIC_RESY/10*16;
}

void DG_DrawFrame(void)
{
    ClearFrame();
    RenderImage(DG_ScreenBuffer, screen_x / 2 - DOOMGENERIC_RESX / 2,
                screen_y / 2 - DOOMGENERIC_RESY / 2, DOOMGENERIC_RESX, DOOMGENERIC_RESY);
    VirtualJoystick();

    VirtualButton(screen_x-400, screen_y-300, 0, menuactive ? KEY_ENTER : KEY_FIRE);
    VirtualButton(screen_x-250, screen_y-500, 1, KEY_USE);
    VirtualButton(screen_x-250, screen_y-850, 2, KEY_ESCAPE);

    // weapon arrows above the stick
    int r = screen_y / 14;
    int arrow_x = screen_x / 18 + 100 - 2 * r - 10;
    if (arrow_x < 10) arrow_x = 10;
    int arrow_y = screen_y - 320 - 2 * r - 40;
    WeaponButton(arrow_x, arrow_y, r, -1);
    WeaponButton(arrow_x + 2 * r + 20, arrow_y, r, 1);

    HandleInput();
    TouchLook(arrow_x, arrow_y, r);
    HandleMenuTouch();
    SwapBuffers();
}

void DG_SleepMs(uint32_t ms)
{
    struct timespec req = {
            .tv_sec = 0,
            .tv_nsec = (long) ms*1000000
    };
    nanosleep(&req, NULL);
}

uint32_t DG_GetTicksMs(void)
{
    struct timespec tp;
    clock_gettime(CLOCK_REALTIME, &tp);

    return (tp.tv_sec * 1000) + (tp.tv_nsec / 1000000); /* return milliseconds */
}

int DG_GetKey(int *pressed, unsigned char *doomKey)
{
    if (s_KeyQueueReadIndex == s_KeyQueueWriteIndex)
        return 0; //key queue is empty

    unsigned short keyData = s_KeyQueue[s_KeyQueueReadIndex];
    s_KeyQueueReadIndex++;
    s_KeyQueueReadIndex %= KEYQUEUE_SIZE;

    *pressed = keyData >> 8;
    *doomKey = keyData & 0xFF;

    return 1;
}

void DG_SetWindowTitle(const char *title)
{
    (void) title;
}
