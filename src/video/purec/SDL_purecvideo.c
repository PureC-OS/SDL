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
#include "SDL_mouse.h"
#include "../SDL_sysvideo.h"
#include "../SDL_pixels_c.h"
#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"
#include "../../events/SDL_mouse_c.h"
#include "../../events/SDL_windowevents_c.h"

#include "SDL_purecvideo.h"

#include "video-backend/include/vb.h"

#define PUREC_DRIVER_NAME  "purec"
#define PUREC_SURFACE      "_SDL_PureCSurface"
#define PUREC_MAX_EVENTS   256

typedef struct
{
    struct vb_window *window;
    SDL_bool mouse_inside;
    Uint32 buttons;
} SDL_WindowData;

static SDL_Window *purec_window;
static SDL_bool purec_connected;

static int PUREC_Available(void)
{
    return 1;
}

static void PUREC_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device);
}

static void PUREC_Present(SDL_Window *window, const SDL_Rect *rect)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    SDL_Surface *surface = (SDL_Surface *)SDL_GetWindowData(window, PUREC_SURFACE);
    uint32_t *dst;
    int ww, wh, sw, sh, pitch, y;

    if (!data || !data->window || !surface) {
        return;
    }
    dst = vb_window_pixels(data->window);
    if (!dst) {
        return;
    }
    ww = vb_window_width(data->window);
    wh = vb_window_height(data->window);
    sw = surface->w;
    sh = surface->h;
    pitch = surface->pitch / 4;

    if (ww == sw && wh == sh) {
        SDL_Rect r;
        r.x = 0;
        r.y = 0;
        r.w = sw;
        r.h = sh;
        if (rect) {
            r = *rect;
            if (r.x < 0) {
                r.w += r.x;
                r.x = 0;
            }
            if (r.y < 0) {
                r.h += r.y;
                r.y = 0;
            }
            if (r.x + r.w > sw) {
                r.w = sw - r.x;
            }
            if (r.y + r.h > sh) {
                r.h = sh - r.y;
            }
            if (r.w <= 0 || r.h <= 0) {
                return;
            }
        }
        for (y = r.y; y < r.y + r.h; ++y) {
            SDL_memcpy(dst + (size_t)y * ww + r.x,
                       (const uint32_t *)surface->pixels + (size_t)y * pitch + r.x,
                       (size_t)r.w * 4);
        }
        vb_window_damage(data->window, r.x, r.y, r.w, r.h);
        return;
    }

    for (y = 0; y < wh; ++y) {
        const uint32_t *src = (const uint32_t *)surface->pixels + (size_t)(y * sh / wh) * pitch;
        uint32_t *row = dst + (size_t)y * ww;
        int x;
        for (x = 0; x < ww; ++x) {
            row[x] = src[x * sw / ww];
        }
    }
    vb_window_damage_all(data->window);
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
    int i;

    if (!data || !surface) {
        return SDL_SetError("Couldn't find PureC surface for window");
    }
    if (numrects <= 0) {
        return 0;
    }
    if (vb_window_width(data->window) != surface->w || vb_window_height(data->window) != surface->h) {
        PUREC_Present(window, NULL);
        return 0;
    }
    for (i = 0; i < numrects; ++i) {
        PUREC_Present(window, &rects[i]);
    }
    return 0;
}

static void PUREC_DestroyWindowFramebuffer(_THIS, SDL_Window *window)
{
    SDL_Surface *surface = (SDL_Surface *)SDL_SetWindowData(window, PUREC_SURFACE, NULL);
    SDL_FreeSurface(surface);
}

static int PUREC_CreateWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data;
    int wx, wy, ww, wh;
    int w = window->w;
    int h = window->h;

    if (purec_window) {
        return SDL_SetError("PureC supports one SDL window per process");
    }
    if (!purec_connected) {
        return SDL_SetError("No display server");
    }
    vb_work_area(&wx, &wy, &ww, &wh);
    if (ww <= 0 || wh <= 0) {
        vb_screen_size(&ww, &wh);
    }
    if ((window->flags & SDL_WINDOW_FULLSCREEN) || (window->flags & SDL_WINDOW_MAXIMIZED)) {
        w = ww;
        h = wh;
    }
    if (ww > 0 && w > ww) {
        w = ww;
    }
    if (wh > 0 && h > wh) {
        h = wh;
    }
    window->w = w;
    window->h = h;

    data = (SDL_WindowData *)SDL_calloc(1, sizeof(*data));
    if (!data) {
        return SDL_OutOfMemory();
    }
    data->window = vb_window_create(w, h, window->title ? window->title : "");
    if (!data->window) {
        SDL_free(data);
        return SDL_SetError("Couldn't create a %dx%d display server window", w, h);
    }

    window->driverdata = data;
    purec_window = window;
    window->flags |= SDL_WINDOW_SHOWN | SDL_WINDOW_INPUT_FOCUS;

    SDL_SetKeyboardFocus(window);
    return 0;
}

static void PUREC_DestroyWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *data = (SDL_WindowData *)window->driverdata;
    if (!data) {
        return;
    }
    if (data->window) {
        vb_window_destroy(data->window);
    }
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
    vb_window_title(data->window, window->title ? window->title : "");
}

static void PUREC_Pointer(SDL_Window *window, SDL_WindowData *data, const struct vb_event *ev)
{
    int ww = vb_window_width(data->window);
    int wh = vb_window_height(data->window);
    int x = ev->x;
    int y = ev->y;
    Uint32 changed = ev->buttons ^ data->buttons;
    SDL_bool inside;

    if (ww > 0 && wh > 0 && (ww != window->w || wh != window->h)) {
        x = x * window->w / ww;
        y = y * window->h / wh;
    }
    inside = (ev->x >= 0 && ev->y >= 0 && ev->x < ww && ev->y < wh) ? SDL_TRUE : SDL_FALSE;

    if (inside && !data->mouse_inside) {
        SDL_SetMouseFocus(window);
    } else if (!inside && data->mouse_inside && !ev->buttons) {
        SDL_SetMouseFocus(NULL);
    }
    data->mouse_inside = inside;
    SDL_SendMouseMotion(window, 0, 0, x, y);

    if (changed & VB_BUTTON_LEFT) {
        SDL_SendMouseButton(window, 0, (ev->buttons & VB_BUTTON_LEFT) ? SDL_PRESSED : SDL_RELEASED, SDL_BUTTON_LEFT);
    }
    if (changed & VB_BUTTON_RIGHT) {
        SDL_SendMouseButton(window, 0, (ev->buttons & VB_BUTTON_RIGHT) ? SDL_PRESSED : SDL_RELEASED, SDL_BUTTON_RIGHT);
    }
    if (changed & VB_BUTTON_MIDDLE) {
        SDL_SendMouseButton(window, 0, (ev->buttons & VB_BUTTON_MIDDLE) ? SDL_PRESSED : SDL_RELEASED, SDL_BUTTON_MIDDLE);
    }
    data->buttons = ev->buttons;

    if (ev->wheel) {
        SDL_SendMouseWheel(window, 0, 0.0f, (float)ev->wheel, SDL_MOUSEWHEEL_NORMAL);
    }
}

static void PUREC_PumpEvents(_THIS)
{
    SDL_Window *window = purec_window;
    SDL_WindowData *data;
    struct vb_event ev;
    int budget;

    if (!window || !window->driverdata) {
        return;
    }
    data = (SDL_WindowData *)window->driverdata;

    for (budget = PUREC_MAX_EVENTS; budget > 0; --budget) {
        int r = vb_next_event(&ev, 0);
        if (r < 0) {
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_CLOSE, 0, 0);
            return;
        }
        if (r == 0) {
            break;
        }
        switch (ev.type) {
        case VB_EVENT_CLOSE:
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_CLOSE, 0, 0);
            return;
        case VB_EVENT_DISCONNECT:
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_CLOSE, 0, 0);
            return;
        case VB_EVENT_KEY:
            if (ev.key > 0 && ev.key < SDL_NUM_SCANCODES) {
                SDL_SendKeyboardKey(ev.pressed ? SDL_PRESSED : SDL_RELEASED, (SDL_Scancode)ev.key);
            }
            if (ev.pressed) {
                char c = vb_key_char(&ev);
                if (c >= 32 && c < 127) {
                    char text[2] = { c, '\0' };
                    SDL_SendKeyboardText(text);
                }
            }
            break;
        case VB_EVENT_FOCUS:
            if (ev.focused) {
                SDL_SetKeyboardFocus(window);
            } else {
                SDL_SetKeyboardFocus(NULL);
            }
            break;
        case VB_EVENT_ENTER:
            SDL_SetMouseFocus(window);
            data->mouse_inside = SDL_TRUE;
            break;
        case VB_EVENT_LEAVE:
            if (!data->buttons) {
                SDL_SetMouseFocus(NULL);
            }
            data->mouse_inside = SDL_FALSE;
            break;
        case VB_EVENT_POINTER:
            PUREC_Pointer(window, data, &ev);
            break;
        default:
            break;
        }
    }
}

static int PUREC_VideoInit(_THIS)
{
    SDL_DisplayMode mode;
    SDL_Keycode keymap[SDL_NUM_SCANCODES];
    int w = 0;
    int h = 0;

    if (vb_connect() != 0) {
        return SDL_SetError("Couldn't connect to the display server");
    }
    purec_connected = SDL_TRUE;
    vb_screen_size(&w, &h);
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
    if (purec_connected) {
        vb_disconnect();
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
