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
#include "../../SDL_internal.h"
#include "../../SDL_internal.h"

#ifdef SDL_VIDEO_DRIVER_PUREC

#include "SDL_video.h"
#include "SDL_timer.h"
#include "SDL_mouse.h"
#include "../SDL_sysvideo.h"
#include "../SDL_pixels_c.h"
#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"
#include "../../events/SDL_mouse_c.h"
#include "../../events/SDL_windowevents_c.h"

#include "SDL_purecvideo.h"

#include "pg/pg.h"
#include <sys/eventfd.h>
#include <unistd.h>

#define PUREC_DRIVER_NAME  "purec"
#define PUREC_SURFACE      "_SDL_PureCSurface"
#define PUREC_MIN_W        160
#define PUREC_MIN_H        120

typedef struct
{
    struct pg_window *window;
    struct pg_widget *view;
    SDL_Window *sdl;
    SDL_Surface *shot;
    uint32_t *columns;
    int columns_from;
    int columns_to;
    SDL_bool app_resizable;
    int dest_x;
    int dest_y;
    int dest_w;
    int dest_h;
    SDL_bool closed;
} SDL_WindowData;

static SDL_Window *purec_window;
static SDL_bool purec_connected;
static int purec_wake_fd = -1;
static uint32_t purec_wake_watch;

static void PUREC_Layout(SDL_WindowData *data, const struct pg_rect *r)
{
    int shot_w = data->shot->w;
    int shot_h = data->shot->h;

    if (shot_w <= 0 || shot_h <= 0 || r->w <= 0 || r->h <= 0) {
        data->dest_x = r->x;
        data->dest_y = r->y;
        data->dest_w = 0;
        data->dest_h = 0;
        return;
    }
    if ((int64_t)r->w * shot_h <= (int64_t)r->h * shot_w) {
        data->dest_w = r->w;
        data->dest_h = (int)((int64_t)shot_h * r->w / shot_w);
    } else {
        data->dest_h = r->h;
        data->dest_w = (int)((int64_t)shot_w * r->h / shot_h);
    }
    if (data->dest_w < 1) {
        data->dest_w = 1;
    }
    if (data->dest_h < 1) {
        data->dest_h = 1;
    }
    data->dest_x = r->x + (r->w - data->dest_w) / 2;
    data->dest_y = r->y + (r->h - data->dest_h) / 2;
}

static SDL_bool PUREC_MapColumns(SDL_WindowData *data)
{
    uint32_t *columns;
    int x;

    if (data->columns && data->columns_from == data->shot->w && data->columns_to == data->dest_w) {
        return SDL_TRUE;
    }
    columns = (uint32_t *)SDL_realloc(data->columns, (size_t)data->dest_w * sizeof(*columns));
    if (!columns) {
        return SDL_FALSE;
    }
    for (x = 0; x < data->dest_w; ++x) {
        columns[x] = (uint32_t)((int64_t)x * data->shot->w / data->dest_w);
    }
    data->columns = columns;
    data->columns_from = data->shot->w;
    data->columns_to = data->dest_w;
    return SDL_TRUE;
}

static void PUREC_ViewDraw(struct pg_widget *w, struct pg_canvas *c)
{
    SDL_WindowData *data = (SDL_WindowData *)pg_widget_user(w);
    const struct pg_rect *r = &w->rect;
    int x0, y0, x1, y1, y, x;
    SDL_bool same;

    if (!data || !data->shot) {
        pgc_fill(c, r->x, r->y, r->w, r->h, 0x000000);
        return;
    }
    PUREC_Layout(data, r);
    same = data->dest_w == data->shot->w && data->dest_h == data->shot->h;
    if (data->dest_w <= 0 || data->dest_h <= 0 || (!same && !PUREC_MapColumns(data))) {
        pgc_fill(c, r->x, r->y, r->w, r->h, 0x000000);
        return;
    }
    pgc_fill(c, r->x, r->y, r->w, data->dest_y - r->y, 0x000000);
    pgc_fill(c, r->x, data->dest_y + data->dest_h, r->w, r->y + r->h - data->dest_y - data->dest_h, 0x000000);
    pgc_fill(c, r->x, data->dest_y, data->dest_x - r->x, data->dest_h, 0x000000);
    pgc_fill(c, data->dest_x + data->dest_w, data->dest_y, r->x + r->w - data->dest_x - data->dest_w, data->dest_h, 0x000000);
    x0 = data->dest_x > c->cx0 ? data->dest_x : c->cx0;
    y0 = data->dest_y > c->cy0 ? data->dest_y : c->cy0;
    x1 = data->dest_x + data->dest_w < c->cx1 ? data->dest_x + data->dest_w : c->cx1;
    y1 = data->dest_y + data->dest_h < c->cy1 ? data->dest_y + data->dest_h : c->cy1;
    if (x0 >= x1) {
        return;
    }
    for (y = y0; y < y1; ++y) {
        int from = same ? y - data->dest_y : (int)((int64_t)(y - data->dest_y) * data->shot->h / data->dest_h);
        const uint32_t *src = (const uint32_t *)((const Uint8 *)data->shot->pixels + (size_t)from * data->shot->pitch);
        uint32_t *row = &c->px[(size_t)y * c->stride];
        if (same) {
            SDL_memcpy(row + x0, src + (x0 - data->dest_x), (size_t)(x1 - x0) * 4);
            continue;
        }
        for (x = x0; x < x1; ++x) {
            row[x] = src[data->columns[x - data->dest_x]] | 0xFF000000u;
        }
    }
}

static void PUREC_SendText(uint32_t ch)
{
    char text[5];
    if (ch < 32 || ch == 127) {
        return;
    }
    if (ch < 0x80) {
        text[0] = (char)ch;
        text[1] = '\0';
    } else if (ch < 0x800) {
        text[0] = (char)(0xC0 | (ch >> 6));
        text[1] = (char)(0x80 | (ch & 0x3F));
        text[2] = '\0';
    } else if (ch < 0x10000) {
        text[0] = (char)(0xE0 | (ch >> 12));
        text[1] = (char)(0x80 | ((ch >> 6) & 0x3F));
        text[2] = (char)(0x80 | (ch & 0x3F));
        text[3] = '\0';
    } else {
        text[0] = (char)(0xF0 | (ch >> 18));
        text[1] = (char)(0x80 | ((ch >> 12) & 0x3F));
        text[2] = (char)(0x80 | ((ch >> 6) & 0x3F));
        text[3] = (char)(0x80 | (ch & 0x3F));
        text[4] = '\0';
    }
    SDL_SendKeyboardText(text);
}

static void PUREC_MapPoint(SDL_WindowData *data, SDL_Window *window, int ex, int ey, int *ox, int *oy)
{
    int x = ex;
    int y = ey;
    if (data->dest_w > 0 && data->dest_h > 0) {
        x = (int)((int64_t)(ex - data->dest_x) * window->w / data->dest_w);
        y = (int)((int64_t)(ey - data->dest_y) * window->h / data->dest_h);
    }
    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    if (x >= window->w) {
        x = window->w - 1;
    }
    if (y >= window->h) {
        y = window->h - 1;
    }
    *ox = x;
    *oy = y;
}

static int PUREC_SDLButton(uint32_t button)
{
    if (button == PG_BUTTON_LEFT) {
        return SDL_BUTTON_LEFT;
    }
    if (button == PG_BUTTON_RIGHT) {
        return SDL_BUTTON_RIGHT;
    }
    if (button == PG_BUTTON_MIDDLE) {
        return SDL_BUTTON_MIDDLE;
    }
    return 0;
}

static bool PUREC_ViewEvent(struct pg_widget *w, const struct pg_event *e)
{
    SDL_WindowData *data = (SDL_WindowData *)pg_widget_user(w);
    SDL_Window *window;
    int x, y, b;

    if (!data || !data->sdl) {
        return false;
    }
    window = data->sdl;
    switch (e->type) {
    case PG_EVENT_KEY_DOWN:
    case PG_EVENT_KEY_UP:
        if (e->key > 0 && e->key < SDL_NUM_SCANCODES) {
            SDL_SendKeyboardKey(e->type == PG_EVENT_KEY_DOWN ? SDL_PRESSED : SDL_RELEASED, (SDL_Scancode)e->key);
        }
        if (e->type == PG_EVENT_KEY_DOWN && e->ch) {
            PUREC_SendText(e->ch);
        }
        return true;
    case PG_EVENT_FOCUS_IN:
        SDL_SetKeyboardFocus(window);
        return true;
    case PG_EVENT_FOCUS_OUT:
        SDL_SetKeyboardFocus(NULL);
        return true;
    case PG_EVENT_ENTER:
        SDL_SetMouseFocus(window);
        return true;
    case PG_EVENT_LEAVE:
        if (!e->buttons) {
            SDL_SetMouseFocus(NULL);
        }
        return true;
    case PG_EVENT_POINTER_MOVE:
        PUREC_MapPoint(data, window, e->x, e->y, &x, &y);
        SDL_SendMouseMotion(window, 0, 0, x, y);
        return true;
    case PG_EVENT_POINTER_DOWN:
    case PG_EVENT_POINTER_UP:
        PUREC_MapPoint(data, window, e->x, e->y, &x, &y);
        SDL_SendMouseMotion(window, 0, 0, x, y);
        b = PUREC_SDLButton(e->button);
        if (b) {
            SDL_SendMouseButton(window, 0, e->type == PG_EVENT_POINTER_DOWN ? SDL_PRESSED : SDL_RELEASED, (Uint8)b);
        }
        return true;
    case PG_EVENT_WHEEL:
        SDL_SendMouseWheel(window, 0, 0.0f, (float)e->wheel, SDL_MOUSEWHEEL_NORMAL);
        return true;
    default:
        return false;
    }
}

static void PUREC_ViewMeasure(struct pg_widget *w, int *width, int *height)
{
    (void)w;
    *width = PUREC_MIN_W;
    *height = PUREC_MIN_H;
}

static const struct pg_widget_class purec_view_class = {
    "sdlview",
    sizeof(struct pg_widget),
    PUREC_ViewMeasure,
    NULL,
    NULL,
    PUREC_ViewDraw,
    NULL,
    PUREC_ViewEvent,
    NULL
};

static bool PUREC_WindowClose(struct pg_window *win, void *userdata)
{
    SDL_WindowData *data = (SDL_WindowData *)userdata;
    (void)win;
    if (data && data->sdl) {
        SDL_SendWindowEvent(data->sdl, SDL_WINDOWEVENT_CLOSE, 0, 0);
    }
    return false;
}

static int PUREC_Available(void)
{
    return 1;
}

static void PUREC_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device);
}

static void PUREC_ForgetSurface(SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (data) {
        data->shot = NULL;
    }
}

static int PUREC_CreateWindowFramebuffer(_THIS, SDL_Window *window, Uint32 *format, void **pixels, int *pitch)
{
    SDL_Surface *surface;
    const Uint32 surface_format = SDL_PIXELFORMAT_RGB888;
    int w, h;

    SDL_GetWindowSizeInPixels(window, &w, &h);
    surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 0, surface_format);
    if (!surface) {
        return -1;
    }

    PUREC_ForgetSurface(window);
    surface = (SDL_Surface *)SDL_SetWindowData(window, PUREC_SURFACE, surface);
    SDL_FreeSurface(surface);
    surface = (SDL_Surface *)SDL_GetWindowData(window, PUREC_SURFACE);

    *format = surface_format;
    *pixels = surface->pixels;
    *pitch = surface->pitch;
    return 0;
}

static int PUREC_UpdateWindowFramebuffer(_THIS, SDL_Window *window, const SDL_Rect *rects, int numrects)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    SDL_Surface *surface = (SDL_Surface *)SDL_GetWindowData(window, PUREC_SURFACE);

    if (!data || !surface) {
        return SDL_SetError("Couldn't find PureC surface for window");
    }
    if (numrects <= 0) {
        return 0;
    }
    data->shot = surface;
    pg_widget_queue_draw(data->view);
    pg_window_flush(data->window);
    return 0;
}

static void PUREC_DestroyWindowFramebuffer(_THIS, SDL_Window *window)
{
    PUREC_ForgetSurface(window);
    SDL_Surface *surface = (SDL_Surface *)SDL_SetWindowData(window, PUREC_SURFACE, NULL);
    SDL_FreeSurface(surface);
}

static int PUREC_CreateWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data;
    int wx, wy, ww, wh;
    int w = window->w;
    int h = window->h;
    int maxw, maxh;

    if (purec_window) {
        return SDL_SetError("PureC supports one SDL window per process");
    }
    if (!purec_connected) {
        return SDL_SetError("No display server");
    }
    pg_work_area(&wx, &wy, &ww, &wh);
    if (ww <= 0 || wh <= 0) {
        pg_screen_size(&ww, &wh);
    }
    maxw = ww - 2 * PG_BORDER;
    maxh = wh - PG_TITLEBAR_HEIGHT - 2 * PG_BORDER;
    if (maxw > 0 && maxh > 0) {
        if (w > maxw || h > maxh) {
            int64_t sw = (int64_t)maxw * h;
            int64_t sh = (int64_t)maxh * w;
            if (sw <= sh) {
                h = (int)((int64_t)h * maxw / w);
                w = maxw;
            } else {
                w = (int)((int64_t)w * maxh / h);
                h = maxh;
            }
        }
    }
    if (w < 1) {
        w = 1;
    }
    if (h < 1) {
        h = 1;
    }

    data = (SDL_WindowData *)SDL_calloc(1, sizeof(*data));
    if (!data) {
        return SDL_OutOfMemory();
    }
    data->sdl = window;
    data->app_resizable = (window->flags & SDL_WINDOW_RESIZABLE) ? SDL_TRUE : SDL_FALSE;
    data->window = pg_window_new(window->title ? window->title : "", w, h, PG_WINDOW_RESIZABLE);
    if (!data->window) {
        SDL_free(data);
        return SDL_SetError("Couldn't create a %dx%d window", w, h);
    }
    data->view = pg_widget_new(&purec_view_class);
    if (!data->view) {
        pg_window_destroy(data->window);
        SDL_free(data);
        return SDL_OutOfMemory();
    }
    pg_widget_set_user(data->view, data);
    pg_widget_set_expand(data->view, SDL_TRUE, SDL_TRUE);
    data->view->focusable = true;
    pg_window_on_close(data->window, PUREC_WindowClose, data);
    pg_window_set_child(data->window, data->view);

    window->driverdata = data;
    purec_window = window;
    window->flags |= SDL_WINDOW_SHOWN | SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_RESIZABLE;

    pg_window_set_focus(data->window, data->view);
    SDL_SetKeyboardFocus(window);

    if ((window->flags & SDL_WINDOW_MAXIMIZED) || (window->flags & SDL_WINDOW_FULLSCREEN)) {
        pg_window_maximize(data->window);
    }
    return 0;
}

static void PUREC_DestroyWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (!data) {
        return;
    }
    data->sdl = NULL;
    if (data->window) {
        pg_window_destroy(data->window);
        pg_pump(0);
    }
    SDL_free(data->columns);
    SDL_free(data);
    window->driverdata = NULL;
    if (purec_window == window) {
        purec_window = NULL;
    }
}

static void PUREC_SetWindowTitle(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (!data || !data->window) {
        return;
    }
    pg_window_set_title(data->window, window->title ? window->title : "");
}

static void PUREC_SetWindowSize(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    int wx, wy, ww, wh, w, h, maxw, maxh;

    if (!data || !data->window) {
        return;
    }
    w = window->w;
    h = window->h;
    pg_work_area(&wx, &wy, &ww, &wh);
    maxw = ww - 2 * PG_BORDER;
    maxh = wh - PG_TITLEBAR_HEIGHT - 2 * PG_BORDER;
    if (maxw > 0 && maxh > 0 && (w > maxw || h > maxh)) {
        if ((int64_t)maxw * h <= (int64_t)maxh * w) {
            h = (int)((int64_t)h * maxw / w);
            w = maxw;
        } else {
            w = (int)((int64_t)w * maxh / h);
            h = maxh;
        }
    }
    if (w < 1 || h < 1) {
        return;
    }
    pg_window_resize(data->window, w, h);
}

static void PUREC_MaximizeWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (data && data->window) {
        pg_window_maximize(data->window);
    }
}

static void PUREC_MinimizeWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (data && data->window) {
        pg_window_minimize(data->window);
    }
}

static void PUREC_RestoreWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (data && data->window) {
        pg_window_restore(data->window);
    }
}

static void PUREC_RaiseWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (data && data->window) {
        pg_window_raise(data->window);
    }
}

static void PUREC_SetWindowFullscreen(_THIS, SDL_Window *window, SDL_VideoDisplay *display, SDL_bool fullscreen)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (!data || !data->window) {
        return;
    }
    if (fullscreen) {
        pg_window_fullscreen(data->window);
    } else {
        pg_window_restore(data->window);
    }
}

static void PUREC_PumpEvents(_THIS)
{
    SDL_Window *window = purec_window;
    SDL_WindowData *data;

    if (!window || !window->driverdata) {
        return;
    }
    data = (SDL_WindowData *)window->driverdata;
    if (!pg_pump(0) && !data->closed) {
        data->closed = SDL_TRUE;
        SDL_SendWindowEvent(window, SDL_WINDOWEVENT_CLOSE, 0, 0);
        return;
    }
    if (data->app_resizable) {
        int w = 0, h = 0;
        pg_window_size(data->window, &w, &h);
        if (w > 0 && h > 0 && (w != window->w || h != window->h)) {
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_RESIZED, w, h);
        }
    }
}

static void PUREC_WakeDrain(int fd, uint32_t events, void *data)
{
    eventfd_t value;
    eventfd_read(fd, &value);
}

static int PUREC_WaitEventTimeout(_THIS, int timeout)
{
    Uint32 start = SDL_GetTicks();

    if (!pg_pump(timeout < 0 ? 1000 : timeout)) {
        return -1;
    }
    return timeout >= 0 && SDL_GetTicks() - start >= (Uint32)timeout ? 0 : 1;
}

static void PUREC_SendWakeupEvent(_THIS, SDL_Window *window)
{
    eventfd_write(purec_wake_fd, 1);
}

static int PUREC_VideoInit(_THIS)
{
    SDL_DisplayMode mode;
    SDL_Keycode keymap[SDL_NUM_SCANCODES];
    int w = 0;
    int h = 0;

    if (!pg_init(0, NULL)) {
        return SDL_SetError("Couldn't connect to the display server");
    }
    purec_connected = SDL_TRUE;
    purec_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (purec_wake_fd >= 0) {
        purec_wake_watch = pg_fd_watch(purec_wake_fd, PG_FD_READ, PUREC_WakeDrain, NULL);
        _this->WaitEventTimeout = PUREC_WaitEventTimeout;
        _this->SendWakeupEvent = PUREC_SendWakeupEvent;
    }
    pg_screen_size(&w, &h);
    if (w <= 0 || h <= 0) {
        return SDL_SetError("No display available");
    }

    SDL_zero(mode);
    mode.format = SDL_PIXELFORMAT_RGB888;
    mode.w = w;
    mode.h = h;
    mode.refresh_rate = 60;
    mode.driverdata = NULL;
    if (SDL_AddBasicVideoDisplay(&mode) < 0) {
        return -1;
    }
    SDL_AddDisplayMode(&_this->displays[0], &mode);

    SDL_GetDefaultKeymap(keymap);
    SDL_SetKeymap(0, keymap, SDL_NUM_SCANCODES, SDL_FALSE);
    return 0;
}

static void PUREC_VideoQuit(_THIS)
{
    purec_window = NULL;
    _this->WaitEventTimeout = NULL;
    _this->SendWakeupEvent = NULL;
    if (purec_wake_fd >= 0) {
        pg_fd_unwatch(purec_wake_watch);
        close(purec_wake_fd);
        purec_wake_fd = -1;
    }
    if (purec_connected) {
        pg_shutdown();
        purec_connected = SDL_FALSE;
    }
}

static SDL_VideoDevice *PUREC_CreateDevice(void)
{
    SDL_VideoDevice *device;

    if (!PUREC_Available()) {
        return NULL;
    }
    device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));
    if (!device) {
        SDL_OutOfMemory();
        return NULL;
    }

    device->VideoInit = PUREC_VideoInit;
    device->VideoQuit = PUREC_VideoQuit;
    device->PumpEvents = PUREC_PumpEvents;
    device->CreateSDLWindow = PUREC_CreateWindow;
    device->DestroyWindow = PUREC_DestroyWindow;
    device->SetWindowTitle = PUREC_SetWindowTitle;
    device->SetWindowSize = PUREC_SetWindowSize;
    device->MaximizeWindow = PUREC_MaximizeWindow;
    device->MinimizeWindow = PUREC_MinimizeWindow;
    device->RestoreWindow = PUREC_RestoreWindow;
    device->RaiseWindow = PUREC_RaiseWindow;
    device->SetWindowFullscreen = PUREC_SetWindowFullscreen;
    device->CreateWindowFramebuffer = PUREC_CreateWindowFramebuffer;
    device->UpdateWindowFramebuffer = PUREC_UpdateWindowFramebuffer;
    device->DestroyWindowFramebuffer = PUREC_DestroyWindowFramebuffer;
    device->free = PUREC_DeleteDevice;
    return device;
}

VideoBootStrap PUREC_bootstrap = {
    PUREC_DRIVER_NAME, "SDL PureC OS video driver",
    PUREC_CreateDevice,
    NULL /* no ShowMessageBox implementation */
};

#endif /* SDL_VIDEO_DRIVER_PUREC */

/* vi: set ts=4 sw=4 expandtab: */
