// Sound for Diner Dash: one mixer thread makes the 48 kHz stereo stream audout plays.
//  - OpenAL Soft (inside libgame) mixes effects and writes them to an AudioTrack: those writes
//    land in a ring here, and block while it is full, which paces OpenAL as AudioTrack would.
//  - PlaygroundGame.Media* is Android's MediaPlayer on the APK's assets/audio files (music,
//    ambience, some effects): each id is a voice decoded with stb_vorbis as it plays.
#include "port/audio.h"
#include "port/bionic_thread.h"
#include "port/vfs.h"

#include <miniz/miniz.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include <alloca.h>
#include "../third_party/stb/stb_vorbis.c"

#define OUT_RATE 48000
#define RING_FRAMES 8192 // AudioTrack queue, stereo s16 at the track's rate
#define MAX_VOICES 64
#define DECODE_FRAMES 1024
#define COMPLETE_QUEUE 32

void b_sleep_ns(int64_t ns);

static uint32_t g_lock;
static void lock(void)
{
    while (__atomic_exchange_n(&g_lock, 1, __ATOMIC_ACQUIRE))
        ;
}
static void unlock(void) { __atomic_store_n(&g_lock, 0, __ATOMIC_RELEASE); }

// ---- AudioTrack ---------------------------------------------------------------

static struct {
    int rate, channels, bits, playing;
    int16_t ring[RING_FRAMES * 2];
    volatile uint32_t head, tail; // frames written / read
    uint32_t phase;               // 16.16 position between ring frames
} g_track = {.rate = 44100, .channels = 2, .bits = 16};

void audio_track_config(int rate, int channels, int bits)
{
    g_track.rate = rate > 0 ? rate : 44100;
    g_track.channels = channels;
    g_track.bits = bits;
}

void audio_track_play(int on) { g_track.playing = on; }

int audio_track_write(const void *pcm, int bytes)
{
    int frame_bytes = g_track.channels * (g_track.bits / 8);
    int frames = bytes / frame_bytes;
    const uint8_t *in = pcm;
    for (int done = 0; done < frames;) {
        uint32_t free_frames = RING_FRAMES - (g_track.head - g_track.tail);
        if (free_frames == 0) {
            b_sleep_ns(2000000);
            continue;
        }
        while (free_frames-- && done < frames) {
            int16_t l, r;
            if (g_track.bits == 8) {
                l = (int16_t)((in[0] - 128) << 8);
                r = g_track.channels == 2 ? (int16_t)((in[1] - 128) << 8) : l;
            } else {
                memcpy(&l, in, 2);
                if (g_track.channels == 2)
                    memcpy(&r, in + 2, 2);
                else
                    r = l;
            }
            uint32_t at = (g_track.head % RING_FRAMES) * 2;
            g_track.ring[at] = l;
            g_track.ring[at + 1] = r;
            __atomic_store_n(&g_track.head, g_track.head + 1, __ATOMIC_RELEASE);
            in += frame_bytes;
            done++;
        }
    }
    return bytes;
}

static void mix_track(int32_t *out, int frames)
{
    if (!g_track.playing)
        return;
    uint32_t step = (uint32_t)(((uint64_t)g_track.rate << 16) / OUT_RATE);
    for (int i = 0; i < frames; i++) {
        uint32_t avail = __atomic_load_n(&g_track.head, __ATOMIC_ACQUIRE) - g_track.tail;
        if (avail < 2)
            break; // underrun: silence, nothing is lost
        uint32_t a = (g_track.tail % RING_FRAMES) * 2, b = ((g_track.tail + 1) % RING_FRAMES) * 2;
        int f = (int)(g_track.phase & 0xFFFF);
        out[i * 2] += g_track.ring[a] + (((g_track.ring[b] - g_track.ring[a]) * f) >> 16);
        out[i * 2 + 1] += g_track.ring[a + 1] + (((g_track.ring[b + 1] - g_track.ring[a + 1]) * f) >> 16);
        g_track.phase += step;
        g_track.tail += g_track.phase >> 16;
        g_track.phase &= 0xFFFF;
    }
}

// ---- assets ----------------------------------------------------------------------

static mz_zip_archive g_zip;
static int g_zip_state; // 0 not tried, 1 open, -1 failed

static void *read_asset(const char *name, size_t *size)
{
    if (g_zip_state == 0) {
        char host[VFS_PATH_MAX];
        g_zip_state = -1;
        if (vfs_resolve(VFS_GUEST_APK, host, sizeof host, 1) == 0 && mz_zip_reader_init_file(&g_zip, host, 0))
            g_zip_state = 1;
        else
            fprintf(stderr, "audio: cannot open the APK for assets/audio\n");
    }
    if (g_zip_state != 1)
        return NULL;
    char path[256];
    snprintf(path, sizeof path, "assets/%s", name);
    return mz_zip_reader_extract_file_to_heap(&g_zip, path, size, 0);
}

// ---- media voices ----------------------------------------------------------------

struct voice {
    int used, playing, paused, loop, finished;
    float volume;
    uint8_t *file;
    size_t file_size;
    stb_vorbis *ogg;                  // Ogg Vorbis, or
    const int16_t *wav;               // 16-bit PCM WAV data inside `file`
    uint32_t wav_frames, wav_at;
    int rate, channels;
    uint32_t total_frames, played;    // source frames
    int16_t buf[DECODE_FRAMES * 2];   // stereo
    int buf_len, buf_at;
    int16_t last[2];
    uint32_t phase;
};

static struct voice g_voices[MAX_VOICES];
static volatile int g_completed[COMPLETE_QUEUE];
static volatile uint32_t g_completed_head, g_completed_tail;
static volatile int g_all_paused;

static struct voice *voice(int id)
{
    if (id < 1 || id > MAX_VOICES || !g_voices[id - 1].used)
        return NULL;
    return &g_voices[id - 1];
}

static int parse_wav(struct voice *v)
{
    const uint8_t *p = v->file, *end = v->file + v->file_size;
    if (v->file_size < 12 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4))
        return -1;
    p += 12;
    int format = 0, bits = 0;
    while (p + 8 <= end) {
        uint32_t len;
        memcpy(&len, p + 4, 4);
        if (!memcmp(p, "fmt ", 4) && len >= 16) {
            format = p[8] | p[9] << 8;
            v->channels = p[10] | p[11] << 8;
            memcpy(&v->rate, p + 12, 4);
            bits = p[22] | p[23] << 8;
        } else if (!memcmp(p, "data", 4)) {
            if (format != 1 || bits != 16 || v->channels < 1 || v->channels > 2)
                return -1;
            uint32_t avail = (uint32_t)(end - (p + 8));
            v->wav = (const int16_t *)(const void *)(p + 8);
            v->wav_frames = (len < avail ? len : avail) / (2u * (uint32_t)v->channels);
            v->total_frames = v->wav_frames;
            return 0;
        }
        p += 8 + len + (len & 1);
    }
    return -1;
}

static void rewind_voice(struct voice *v)
{
    if (v->ogg)
        stb_vorbis_seek_start(v->ogg);
    v->wav_at = 0;
    v->played = 0;
    v->buf_len = v->buf_at = 0;
    v->phase = 0x10000; // the first step loads the first frame
}

int media_create(const char *asset)
{
    static int no_media = -1;
    if (no_media < 0) {
        char host[VFS_PATH_MAX];
        no_media = vfs_resolve(VFS_GUEST_DATA "/no_media", host, sizeof host, 1) == 0;
    }
    if (no_media)
        return -1;
    size_t size = 0;
    uint8_t *file = read_asset(asset, &size);
    // PlaygroundView.CreateMediaWrapper: without the named file, try .ogg, .wav, .mp3.
    static const char *const exts[] = {".ogg", ".wav"};
    for (int i = 0; !file && i < 2; i++) {
        char name[256];
        const char *dot = strrchr(asset, '.'), *slash = strrchr(asset, '/');
        int stem = dot && (!slash || dot > slash) ? (int)(dot - asset) : (int)strlen(asset);
        snprintf(name, sizeof name, "%.*s%s", stem, asset, exts[i]);
        file = read_asset(name, &size);
    }
    if (!file) {
        fprintf(stderr, "audio: no asset %s\n", asset);
        return -1;
    }
    lock();
    int id = -1;
    for (int i = 0; i < MAX_VOICES; i++)
        if (!g_voices[i].used) {
            id = i + 1;
            break;
        }
    if (id < 0) {
        unlock();
        free(file);
        fprintf(stderr, "audio: out of voices for %s\n", asset);
        return -1;
    }
    struct voice *v = &g_voices[id - 1];
    memset(v, 0, sizeof *v);
    v->file = file;
    v->file_size = size;
    v->volume = 1.0f;
    v->phase = 0x10000;
    int ok = 0;
    if (size > 4 && memcmp(file, "OggS", 4) == 0) {
        int error = 0;
        v->ogg = stb_vorbis_open_memory(file, (int)size, &error, NULL);
        if (v->ogg) {
            stb_vorbis_info info = stb_vorbis_get_info(v->ogg);
            v->rate = (int)info.sample_rate;
            v->channels = info.channels;
            v->total_frames = stb_vorbis_stream_length_in_samples(v->ogg);
            ok = 1;
        }
    } else {
        ok = parse_wav(v) == 0;
    }
    if (!ok) {
        free(file);
        memset(v, 0, sizeof *v);
        unlock();
        fprintf(stderr, "audio: cannot decode %s\n", asset);
        return -1;
    }
    v->used = 1;
    unlock();
    return id;
}

void media_release(int id)
{
    lock();
    struct voice *v = voice(id);
    if (v) {
        if (v->ogg)
            stb_vorbis_close(v->ogg);
        free(v->file);
        memset(v, 0, sizeof *v);
    }
    unlock();
}

void media_play(int id)
{
    lock();
    struct voice *v = voice(id);
    if (v) {
        if (v->finished)
            rewind_voice(v);
        v->finished = 0;
        v->paused = 0;
        v->playing = 1;
    }
    unlock();
}

void media_set_pause(int id, int paused)
{
    lock();
    struct voice *v = voice(id);
    if (v) {
        v->paused = paused;
        if (!paused) {
            if (v->finished)
                rewind_voice(v);
            v->finished = 0;
            v->playing = 1;
        }
    }
    unlock();
}

void media_set_loop(int id, int loop)
{
    lock();
    struct voice *v = voice(id);
    if (v)
        v->loop = loop;
    unlock();
}

void media_set_volume(int id, float volume)
{
    lock();
    struct voice *v = voice(id);
    if (v)
        v->volume = volume < 0 ? 0 : volume > 1 ? 1 : volume;
    unlock();
}

float media_get_volume(int id)
{
    struct voice *v = voice(id);
    return v ? v->volume : 1.0f;
}

void media_set_position(int id, float seconds)
{
    lock();
    struct voice *v = voice(id);
    if (v && v->rate > 0) {
        uint32_t frame = seconds > 0 ? (uint32_t)(seconds * (float)v->rate) : 0;
        if (v->ogg)
            stb_vorbis_seek(v->ogg, frame);
        v->wav_at = frame < v->wav_frames ? frame : v->wav_frames;
        v->played = frame;
        v->buf_len = v->buf_at = 0;
        v->finished = 0;
    }
    unlock();
}

float media_get_position(int id)
{
    struct voice *v = voice(id);
    return v && v->rate > 0 ? (float)v->played / (float)v->rate : 0.0f;
}

float media_get_length(int id)
{
    struct voice *v = voice(id);
    return v && v->rate > 0 ? (float)v->total_frames / (float)v->rate : 0.0f;
}

int media_is_finished(int id)
{
    struct voice *v = voice(id);
    return v ? (v->finished || !v->playing) : 1;
}

int media_take_completed(void)
{
    if (g_completed_tail == g_completed_head)
        return 0;
    int id = g_completed[g_completed_tail % COMPLETE_QUEUE];
    g_completed_tail++;
    return id;
}

void audio_pause_all(int paused) { g_all_paused = paused; }

// Next block of source frames into v->buf (stereo).  0 at the end of the stream.
static int refill(struct voice *v)
{
    int n = 0;
    if (v->ogg) {
        n = stb_vorbis_get_samples_short_interleaved(v->ogg, 2, v->buf, DECODE_FRAMES * 2);
    } else if (v->wav) {
        uint32_t left = v->wav_frames - v->wav_at;
        n = (int)(left < DECODE_FRAMES ? left : DECODE_FRAMES);
        const int16_t *src = v->wav + (size_t)v->wav_at * (size_t)v->channels;
        for (int i = 0; i < n; i++) {
            v->buf[i * 2] = src[i * v->channels];
            v->buf[i * 2 + 1] = src[i * v->channels + (v->channels - 1)];
        }
        v->wav_at += (uint32_t)n;
    }
    v->buf_len = n;
    v->buf_at = 0;
    return n;
}

static void mix_voice(struct voice *v, int32_t *out, int frames)
{
    uint32_t step = (uint32_t)(((uint64_t)v->rate << 16) / OUT_RATE);
    int vol = (int)(v->volume * 256.0f);
    for (int i = 0; i < frames; i++) {
        while (v->phase >= 0x10000) {
            if (v->buf_at >= v->buf_len && refill(v) == 0) {
                if (v->loop) {
                    rewind_voice(v);
                    if (refill(v) == 0)
                        goto ended;
                } else {
                    goto ended;
                }
            }
            v->last[0] = v->buf[v->buf_at * 2];
            v->last[1] = v->buf[v->buf_at * 2 + 1];
            v->buf_at++;
            v->played++;
            v->phase -= 0x10000;
        }
        // Between `last` and the next frame in the buffer.
        int f = (int)(v->phase & 0xFFFF);
        int16_t nl = v->buf_at < v->buf_len ? v->buf[v->buf_at * 2] : v->last[0];
        int16_t nr = v->buf_at < v->buf_len ? v->buf[v->buf_at * 2 + 1] : v->last[1];
        int l = v->last[0] + (((nl - v->last[0]) * f) >> 16);
        int r = v->last[1] + (((nr - v->last[1]) * f) >> 16);
        out[i * 2] += (l * vol) >> 8;
        out[i * 2 + 1] += (r * vol) >> 8;
        v->phase += step;
    }
    return;
ended:
    v->playing = 0;
    v->finished = 1;
    if (g_completed_head - g_completed_tail < COMPLETE_QUEUE) {
        g_completed[g_completed_head % COMPLETE_QUEUE] = (int)(v - g_voices) + 1;
        g_completed_head++;
    }
}

// ---- mixer ------------------------------------------------------------------------

static void *mixer(void *unused)
{
    (void)unused;
    static int32_t acc[AUDIO_BLOCK_FRAMES * 2];
    static int16_t block[AUDIO_BLOCK_FRAMES * 2];
    if (audio_out_open() != 0) {
        fprintf(stderr, "audio: no sound device\n");
        return NULL;
    }
    fprintf(stderr, "audio: mixer running\n");
    for (;;) {
        memset(acc, 0, sizeof acc);
        if (!g_all_paused) {
            mix_track(acc, AUDIO_BLOCK_FRAMES);
            lock();
            for (int i = 0; i < MAX_VOICES; i++) {
                struct voice *v = &g_voices[i];
                if (v->used && v->playing && !v->paused)
                    mix_voice(v, acc, AUDIO_BLOCK_FRAMES);
            }
            unlock();
        }
        for (int i = 0; i < AUDIO_BLOCK_FRAMES * 2; i++)
            block[i] = (int16_t)(acc[i] > 32767 ? 32767 : acc[i] < -32768 ? -32768 : acc[i]);
        audio_out_write(block);
    }
    return NULL;
}

int audio_start(void)
{
    char host[VFS_PATH_MAX];
    if (vfs_resolve(VFS_GUEST_DATA "/no_audio", host, sizeof host, 1) == 0) {
        fprintf(stderr, "audio: off (no_audio)\n");
        return 1;
    }
    b_pthread_t thread;
    return b_pthread_create(&thread, NULL, mixer, NULL);
}
