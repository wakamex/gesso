// Audio output: one SDL playback stream, fed by adding together any number of sources.
// A source is a function that adds `frames` of interleaved stereo float samples into a buffer.
// The same mix can be rendered offline (gs_mix_render) for tests and exports.
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef void gs_mix_fn(void *user, float *lr, int frames);

bool gs_mix_open(int rate);  // opens the default playback device
void gs_mix_close(void);
int gs_mix_rate(void);

// Sources are called on the audio thread; wrap changes to their state in lock/unlock.
void gs_mix_add(gs_mix_fn *fn, void *user);
void gs_mix_remove(gs_mix_fn *fn, void *user);
void gs_mix_lock(void);
void gs_mix_unlock(void);
void gs_mix_set_volume(float v);

// Takes (true) or gives back (false) the system's audio focus, which on Android pauses other apps'
// sound and is what Android Auto and other car hosts play the phone's sound for: an app that plays
// without it is silent in the car. Elsewhere it does nothing. Taken only while there is sound to hear,
// as other apps stay paused while it is held. False when Android refused it.
// Called for as long as the sound plays: every two seconds it looks whether a car was connected since
// (gs_mix_in_car), and then takes the focus again and opens the stream again, as sound that was already
// open can go on playing from the phone.
bool gs_mix_focus(bool take);
// True when the phone is connected to a car through Android Auto. Android is asked each time, and answers
// when the app's manifest has <queries><provider android:authorities="androidx.car.app.connection" /></queries>.
// gs_mix_open then leaves out Android's low latency, whose shortest path cannot be sent to the car.
bool gs_mix_in_car(void);
// Where Android sends the app's sound now, for a log: its device types, as "2" for the speaker. Empty elsewhere.
void gs_mix_route(char *out, size_t size);

// Sums every source into lr (overwritten) with a soft limiter. Called by the device, or directly.
void gs_mix_render(float *lr, int frames);

// Copies the most recent `frames` (up to 8192) of mixed output, as heard now (audio still queued for
// the device is skipped), before the volume, into lr. Returns how many frames it copied: fewer only
// just after opening. For scopes, meters and visualizers.
int gs_mix_recent(float *lr, int frames);

// Frames mixed but not yet heard: those waiting in SDL's stream for the device, plus the device's own
// buffer. 0 when no device is open (rendering offline).
int gs_mix_latency_frames(void);

// Time spent in gs_mix_render over the duration of the audio it produced, since the last call
// (0.01 = mixing takes 1% of real time). Negative when nothing was rendered.
double gs_mix_load(void);
