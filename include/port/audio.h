// Sound.  libgame plays sound two ways: its built-in OpenAL Soft writes a stream to a Java
// AudioTrack, and music and effects go through PlaygroundGame.Media* (Android MediaPlayer on
// the APK's assets/audio Ogg files).  src/audio.c mixes both into one 48 kHz stream.
#ifndef PORT_AUDIO_H
#define PORT_AUDIO_H

#include <stdint.h>

#define AUDIO_BLOCK_FRAMES 1024 // must match RT_AUDOUT_FRAMES

int audio_start(void); // the mixer thread

// android.media.AudioTrack
void audio_track_config(int rate, int channels, int bits);
int audio_track_write(const void *pcm, int bytes); // blocks while the queue is full
void audio_track_play(int on);

// PlaygroundGame.Media*.  Ids are 1-based; -1 means "no such file".
int media_create(const char *asset);
void media_release(int id);
void media_play(int id);
void media_set_pause(int id, int paused);
void media_set_loop(int id, int loop);
void media_set_volume(int id, float volume);
float media_get_volume(int id);
void media_set_position(int id, float seconds);
float media_get_position(int id);
float media_get_length(int id);
int media_is_finished(int id);
int media_take_completed(void); // an id whose playback ended, or 0
void audio_pause_all(int paused);

int audio_out_open(void);
void audio_out_write(const int16_t *stereo_48khz_block); // blocks while the device is full

#endif
