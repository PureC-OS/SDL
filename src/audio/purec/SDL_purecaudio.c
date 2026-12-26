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

#ifdef SDL_AUDIO_DRIVER_PUREC

/* PureC OS audio driver on top of the kernel PCM stream (44100 Hz, stereo,
   signed 16-bit). SDL runs the application's callback in its own audio thread. */

#include "SDL_audio.h"
#include "SDL_timer.h"
#include "../SDL_audio_c.h"
#include "SDL_purecaudio.h"

#include "libaudio/include/pureaudio.h"
#include "libc/include/purec.h"
#include "libc/include/purec/abi/syscall.h"

#define PUREC_AUDIO_RATE    44100
#define PUREC_LEAD_FRAMES   2560
#define PUREC_MAX_SAMPLES   512
#define PUREC_PCM_STEREO44  1

static SDL_bool purec_opened;

/* 44100 Hz frames the card has not played yet, negative when the stream is stopped. */
static int PUREC_Queued(void)
{
    return (int)pc_syscall(SYS_AUDIO_UPDATE, 0, 0, 0);
}

static void PUREC_Restart(struct SDL_PrivateAudioData *hidden)
{
    if (hidden->running && !hidden->silent) {
        pc_audio_pcm_stop();
    }
    hidden->running = SDL_FALSE;
    hidden->staged = 0;
}

static void PUREC_CloseDevice(_THIS)
{
    PUREC_Restart(_this->hidden);
    SDL_free(_this->hidden->buffer);
    SDL_free(_this->hidden);
    purec_opened = SDL_FALSE;
}

static int PUREC_OpenDevice(_THIS, const char *devname)
{
    struct pa_status status;
    struct SDL_PrivateAudioData *hidden;

    if (purec_opened) {
        return SDL_SetError("PureC audio supports one playback device");
    }
    hidden = (struct SDL_PrivateAudioData *)SDL_calloc(1, sizeof(*hidden));
    if (!hidden) {
        return SDL_OutOfMemory();
    }
    _this->spec.freq = PUREC_AUDIO_RATE;
    _this->spec.channels = 2;
    _this->spec.format = AUDIO_S16SYS;
    if (_this->spec.samples > PUREC_MAX_SAMPLES) {
        _this->spec.samples = PUREC_MAX_SAMPLES;
    }
    SDL_CalculateAudioSpec(&_this->spec);
    hidden->buffer = (Uint8 *)SDL_malloc(_this->spec.size);
    if (!hidden->buffer) {
        SDL_free(hidden);
        return SDL_OutOfMemory();
    }
    /* No sound card: drop the samples at clock speed, programs still need callbacks. */
    hidden->silent = (pa_get_status(&status) != 0 || !status.pcm_ready) ? SDL_TRUE : SDL_FALSE;
    if (!hidden->silent) {
        pc_audio_pcm_stop();
    }
    _this->hidden = hidden;
    purec_opened = SDL_TRUE;
    return 0;
}

static Uint8 *PUREC_GetDeviceBuf(_THIS)
{
    return _this->hidden->buffer;
}

static void PUREC_PlayDevice(_THIS)
{
    struct SDL_PrivateAudioData *hidden = _this->hidden;
    const Sint16 *frames = (const Sint16 *)hidden->buffer;
    Uint32 left = _this->spec.samples;

    if (hidden->silent) {
        return;
    }
    while (left && !SDL_AtomicGet(&_this->shutdown)) {
        int pushed = (int)pc_syscall(SYS_AUDIO_PCM_PUSH, (uint64_t)(uintptr_t)frames, left, PUREC_PCM_STEREO44);
        if (pushed == -2) {
            if (PUREC_Queued() < 0) {
                PUREC_Restart(hidden);
                pc_audio_pcm_stop();
            }
            SDL_Delay(2);
            continue;
        }
        if (pushed <= 0) {
            SDL_OpenedAudioDeviceDisconnected(_this);
            return;
        }
        frames += pushed * 2;
        left -= (Uint32)pushed;
    }
    if (!hidden->running) {
        hidden->staged += _this->spec.samples;
        if (hidden->staged >= PUREC_LEAD_FRAMES) {
            if (pc_audio_pcm_start() != 0) {
                SDL_OpenedAudioDeviceDisconnected(_this);
                return;
            }
            hidden->running = SDL_TRUE;
        }
    }
}

static void PUREC_WaitDevice(_THIS)
{
    struct SDL_PrivateAudioData *hidden = _this->hidden;

    if (hidden->silent) {
        SDL_Delay(_this->spec.samples * 1000 / PUREC_AUDIO_RATE);
        return;
    }
    while (hidden->running && !SDL_AtomicGet(&_this->shutdown)) {
        int queued = PUREC_Queued();
        if (queued < 0) {
            hidden->running = SDL_FALSE;
            hidden->staged = 0;
            break;
        }
        if (queued + _this->spec.samples <= PUREC_LEAD_FRAMES) {
            break;
        }
        SDL_Delay(3);
    }
}

static SDL_bool PUREC_Init(SDL_AudioDriverImpl *impl)
{
    impl->OpenDevice = PUREC_OpenDevice;
    impl->CloseDevice = PUREC_CloseDevice;
    impl->WaitDevice = PUREC_WaitDevice;
    impl->PlayDevice = PUREC_PlayDevice;
    impl->GetDeviceBuf = PUREC_GetDeviceBuf;
    impl->OnlyHasDefaultOutputDevice = SDL_TRUE;
    return SDL_TRUE;
}

AudioBootStrap PUREC_AUDIO_bootstrap = {
    "purec", "PureC OS PureAudio", PUREC_Init, SDL_FALSE
};

#endif /* SDL_AUDIO_DRIVER_PUREC */

/* vi: set ts=4 sw=4 expandtab: */
