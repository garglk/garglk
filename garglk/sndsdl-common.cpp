// Copyright (C) 2006-2009 by Tor Andersson, Lorenzo Marcantonio.
// Copyright (C) 2010 by Ben Cressey, Chris Spiegel.
//
// This file is part of Gargoyle.
//
// Gargoyle is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// Gargoyle is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Gargoyle; if not, write to the Free Software
// Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA

#include <mutex>
#include <set>

#ifdef GARGLK_CONFIG_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#include "glk.h"
#include "garglk.h"

#include "sndsdl-common.h"

// volume_timer_callback runs on SDL's timer thread, and SDL_RemoveTimer does
// not synchronize against it: a callback that has already passed SDL's internal
// "canceled" check still runs to completion even after its timer is removed. To
// keep such an in-flight callback from touching a channel that is being freed,
// the callback and the teardown path coordinate through this mutex, and the
// callback refuses to touch any channel that is no longer present in
// fade_timer_channels. A channel is added when its fade timer is armed and
// removed (under the lock) by cancel_fade.
//
// These are deliberately never destroyed: nothing stops the timer thread at
// exit, so a fade tick could otherwise use them after static destruction.
static std::mutex &fade_timer_mutex = *new std::mutex;
static std::set<SdlSoundChannel *> &fade_timer_channels = *new std::set<SdlSoundChannel *>;

namespace {

// RAII wrapper for the backend's audio-device lock. The fade callback takes it
// before fade_timer_mutex (see gli_sound_backend_lock in sndsdl-common.h) so
// the timer thread and the teardown paths agree on lock order.
struct BackendLock {
    BackendLock() { gli_sound_backend_lock(); }
    ~BackendLock() { gli_sound_backend_unlock(); }
    BackendLock(const BackendLock &) = delete;
    BackendLock &operator=(const BackendLock &) = delete;
};

}

// Make an incremental volume change when the fade timer fires.
#ifdef GARGLK_CONFIG_SDL3
static Uint32 volume_timer_callback(void *param, SDL_TimerID id, Uint32 interval)
#else
static Uint32 volume_timer_callback(Uint32 interval, void *param)
#endif
{
    auto *chan = static_cast<SdlSoundChannel *>(param);

    if (chan == nullptr) {
        gli_strict_warning("volume_timer_callback: invalid channel.");
        return 0;
    }

    // Lock order: backend device lock first, then fade_timer_mutex. The
    // teardown paths take the device lock before this mutex, and apply_volume()
    // (SDL2) re-enters the device lock, so the timer thread must match that
    // order to avoid a deadlock. Neither lock is dropped until the body is done,
    // so the teardown path can also wait out an in-flight callback before
    // freeing the channel.
    BackendLock backend_lock;
    std::lock_guard<std::mutex> guard(fade_timer_mutex);

    // If the channel is gone from the registry it has been (or is being)
    // destroyed; bail without touching it. Only the pointer value is compared
    // here, never dereferenced, so this is safe even if chan was already freed.
    if (fade_timer_channels.find(chan) == fade_timer_channels.end()) {
        return 0;
    }

    // Avoid a potential race: if the fade is canceled, it stops the
    // timer associated with this callback; but if this is preempted
    // after being called but before taking the lock, init_fade() could
    // get to the point it takes a lock (blocking _this_ lock if this
    // function is scheduled) and replaces the old fade. In short, the
    // callback can be called when the correct fade is registered, but
    // by the time it gets here, the fade has been replaced. SDL3
    // includes the timer in the callback, so it's a simple matter of
    // ensuring the correct timer is still registered.
    //
    // Since SDL2 doesn't supply the timer ID in this way, just accept
    // the possibility that an old callback will fire on a new fade.
#ifdef GARGLK_CONFIG_SDL3
    if (chan->timer != id) {
        return 0;
    }
#endif

    chan->float_volume += chan->volume_delta;

    if (chan->float_volume < 0) {
        chan->float_volume = 0;
    }

    if (static_cast<int>(chan->float_volume) != chan->volume) {
        chan->volume = static_cast<int>(chan->float_volume);
        chan->apply_volume();
    }

    chan->volume_timeout--;

    // If the timer has fired FADE_GRANULARITY times, kill it.
    if (chan->volume_timeout <= 0) {
        if (chan->volume_notify != 0) {
            gli_event_store(evtype_VolumeNotify, nullptr,
                0, chan->volume_notify);
            gli_notification_waiting();
        }

        if (chan->timer == 0) {
            gli_strict_warning("volume_timer_callback: invalid timer.");
            return 0;
        }
        SDL_RemoveTimer(chan->timer);
        chan->timer = 0;

        if (chan->volume != chan->target_volume) {
            chan->volume = chan->target_volume;
            chan->apply_volume();
        }
        return 0;
    }

    return interval;
}

void cancel_fade(SdlSoundChannel *chan)
{
    // Held across the timer teardown too: the timer-thread callback reads and
    // writes chan->timer under this same lock, so touching it here without the
    // lock would be a data race.
    std::lock_guard<std::mutex> guard(fade_timer_mutex);

    if (chan->timer != 0) {
        SDL_RemoveTimer(chan->timer);
        chan->timer = 0;
    }

    fade_timer_channels.erase(chan);
}

void init_fade(SdlSoundChannel *chan, int vol, int duration, int notify)
{
    if (chan == nullptr) {
        gli_strict_warning("init_fade: invalid channel.");
        return;
    }

    // Cancel any in-progress fade (and wait out its in-flight callback) before
    // overwriting the fade state, so the old timer can't race these writes.
    cancel_fade(chan);

    chan->volume_notify = notify;
    chan->target_volume = GLK_VOLUME_TO_SDL_VOLUME(vol);
    chan->float_volume = static_cast<double>(chan->volume);
    chan->volume_delta = static_cast<double>(chan->target_volume - chan->volume) / FADE_GRANULARITY;
    chan->volume_timeout = FADE_GRANULARITY;

    // A fade shorter than FADE_GRANULARITY ms would otherwise give a zero
    // interval, and the callback returns its interval to reschedule, so a zero
    // interval cancels the timer after a single tick, stalling the fade partway
    // (and never firing the completion VolumeNotify). Clamp to 1 ms so the fade
    // still runs to completion (it just takes a little longer than requested).
    Uint32 interval = static_cast<Uint32>(duration / FADE_GRANULARITY);
    if (interval == 0) {
        interval = 1;
    }

    // Hold the mutex across both the registry insert and the timer arm. The
    // callback can fire (and check fade_timer_channels) before SDL_AddTimer even
    // returns, and it reads chan->timer under this same mutex, so the assignment
    // must happen under the lock too. An in-flight callback that fires here
    // simply blocks until chan->timer is set and the channel is registered.
    bool failed = false;
    {
        std::lock_guard<std::mutex> guard(fade_timer_mutex);
        fade_timer_channels.insert(chan);
        chan->timer = SDL_AddTimer(interval, volume_timer_callback, chan);
        if (chan->timer == 0) {
            fade_timer_channels.erase(chan);
            failed = true;
        }
    }

    if (failed) {
        gli_strict_warning("init_fade: failed to create volume change timer.");
    }
}
