#define MINIMP3_IMPLEMENTATION
#include "minimp3_ex.h"
#include "audio.h"

#include <alsa/asoundlib.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_log_fp = NULL;

void app_log(const char *fmt, ...) {
    pthread_mutex_lock(&g_log_lock);
    static int dbg_checked = 0;
    static int dbg_enabled = 0;
    if (!dbg_checked) {
        const char *env = getenv("BREAD_MP3_DEBUG");
        dbg_enabled = (env && env[0] == '1');
        dbg_checked = 1;
    }
    if (!dbg_enabled) {
        pthread_mutex_unlock(&g_log_lock);
        return;
    }
    if (!g_log_fp) {
        g_log_fp = fopen("/tmp/bread-mp3.log", "a");
    }
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);

    va_list ap;
    va_start(ap, fmt);
    if (g_log_fp) {
        fprintf(g_log_fp, "[%02d:%02d:%02d] ", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
        vfprintf(g_log_fp, fmt, ap);
        fputc('\n', g_log_fp);
        fflush(g_log_fp);
    }
    va_end(ap);

    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
    va_end(ap);
    pthread_mutex_unlock(&g_log_lock);
}

/* PulseAudio simple client ABI loaded dynamically from libpulse-simple.so.0. */
enum {
    PA_SAMPLE_S16LE = 3,
    PA_STREAM_PLAYBACK = 1
};

typedef struct {
    int format;
    uint32_t rate;
    uint8_t channels;
} pa_sample_spec_abi;

typedef struct {
    uint32_t maxlength;
    uint32_t tlength;
    uint32_t prebuf;
    uint32_t minreq;
    uint32_t fragsize;
} pa_buffer_attr_abi;

typedef void pa_simple_t;

typedef pa_simple_t *(*pa_simple_new_fn)(const char *server,
                                         const char *name,
                                         int dir,
                                         const char *dev,
                                         const char *stream_name,
                                         const pa_sample_spec_abi *ss,
                                         const void *map,
                                         const pa_buffer_attr_abi *attr,
                                         int *error);
typedef int (*pa_simple_write_fn)(pa_simple_t *s, const void *data, size_t bytes, int *error);
typedef int (*pa_simple_drain_fn)(pa_simple_t *s, int *error);
typedef int (*pa_simple_flush_fn)(pa_simple_t *s, int *error);
typedef void (*pa_simple_free_fn)(pa_simple_t *s);
typedef const char *(*pa_strerror_fn)(int error);

typedef struct {
    int loaded;
    int ok;
    pa_simple_new_fn s_new;
    pa_simple_write_fn s_write;
    pa_simple_drain_fn s_drain;
    pa_simple_flush_fn s_flush;
    pa_simple_free_fn s_free;
    pa_strerror_fn s_err;
} PulseApi;

static PulseApi g_pa_api;

static int load_pulse_api(void) {
    if (g_pa_api.loaded) return g_pa_api.ok;
    g_pa_api.loaded = 1;

    void *hs = dlopen("libpulse-simple.so.0", RTLD_LAZY);
    if (!hs) {
        app_log("audio: dlopen libpulse-simple.so.0 failed: %s", dlerror());
        return 0;
    }
    void *hp = dlopen("libpulse.so.0", RTLD_LAZY);

    g_pa_api.s_new = (pa_simple_new_fn)dlsym(hs, "pa_simple_new");
    g_pa_api.s_write = (pa_simple_write_fn)dlsym(hs, "pa_simple_write");
    g_pa_api.s_drain = (pa_simple_drain_fn)dlsym(hs, "pa_simple_drain");
    g_pa_api.s_flush = (pa_simple_flush_fn)dlsym(hs, "pa_simple_flush");
    g_pa_api.s_free = (pa_simple_free_fn)dlsym(hs, "pa_simple_free");
    g_pa_api.s_err = hp ? (pa_strerror_fn)dlsym(hp, "pa_strerror") : NULL;

    if (!g_pa_api.s_new || !g_pa_api.s_write || !g_pa_api.s_drain ||
        !g_pa_api.s_flush || !g_pa_api.s_free) {
        app_log("audio: missing libpulse-simple symbols");
        return 0;
    }
    g_pa_api.ok = 1;
    return 1;
}

static const char *pa_err_str(int err) {
    if (g_pa_api.s_err) {
        const char *s = g_pa_api.s_err(err);
        if (s && s[0]) return s;
    }
    return "pulse error";
}

typedef struct {
    pa_simple_t *pa;
    snd_pcm_t *alsa;
} AudioOut;

static int out_is_open(const AudioOut *out) {
    return out->pa != NULL || out->alsa != NULL;
}

static void out_close(AudioOut *out) {
    if (out->pa) {
        g_pa_api.s_free(out->pa);
        out->pa = NULL;
    }
    if (out->alsa) {
        snd_pcm_close(out->alsa);
        out->alsa = NULL;
    }
}

static void out_flush(AudioOut *out) {
    if (out->pa) {
        int err = 0;
        g_pa_api.s_flush(out->pa, &err);
    } else if (out->alsa) {
        snd_pcm_drop(out->alsa);
        snd_pcm_prepare(out->alsa);
    }
}

static void out_drain(AudioOut *out) {
    if (out->pa) {
        int err = 0;
        g_pa_api.s_drain(out->pa, &err);
    } else if (out->alsa) {
        snd_pcm_drain(out->alsa);
    }
}

static int out_open_pulse(AudioOut *out, int rate, int channels, const char *title,
                          char *err_out, size_t err_cap) {
    if (!load_pulse_api()) {
        snprintf(err_out, err_cap, "libpulse-simple missing");
        return -1;
    }

    pa_sample_spec_abi ss;
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = (uint32_t)rate;
    ss.channels = (uint8_t)channels;

    uint32_t bytes_per_sec = (uint32_t)rate * (uint32_t)channels * 2U;
    pa_buffer_attr_abi attr;
    attr.maxlength = (uint32_t)-1;
    attr.tlength = bytes_per_sec / 5U; /* ~200 ms latency */
    attr.prebuf = (uint32_t)-1;
    attr.minreq = (uint32_t)-1;
    attr.fragsize = (uint32_t)-1;

    const char *env_srv = getenv("PULSE_SERVER");
    const char *servers[3];
    size_t scount = 0;
    if (env_srv && env_srv[0]) servers[scount++] = env_srv;
    servers[scount++] = "unix:/tmp/pulse-socket";
    servers[scount++] = NULL;

    int last_err = 0;
    for (size_t i = 0; i < scount; i++) {
        int err = 0;
        pa_simple_t *pa = g_pa_api.s_new(
            servers[i],
            "bread-mp3",
            PA_STREAM_PLAYBACK,
            NULL,
            (title && title[0]) ? title : "mp3 playback",
            &ss,
            NULL,
            &attr,
            &err);
        if (pa) {
            out->pa = pa;
            app_log("audio: opened pulse server=%s (%d Hz, %d ch)",
                    servers[i] ? servers[i] : "default", rate, channels);
            return 0;
        }
        last_err = err;
        app_log("audio: pulse server=%s failed: %s (%d)",
                servers[i] ? servers[i] : "default", pa_err_str(err), err);
    }

    snprintf(err_out, err_cap, "pulse: %s", pa_err_str(last_err));
    return -1;
}

static int out_open_alsa(AudioOut *out, int rate, int channels,
                         char *err_out, size_t err_cap) {
    static const char *const devs[] = { "default", "plughw:0,0" };
    int last_err = 0;
    const char *last_dev = "";

    for (size_t i = 0; i < sizeof(devs) / sizeof(devs[0]); i++) {
        snd_pcm_t *pcm = NULL;
        int rc = snd_pcm_open(&pcm, devs[i], SND_PCM_STREAM_PLAYBACK, 0);
        if (rc < 0) {
            app_log("audio: alsa %s open failed: %s", devs[i], snd_strerror(rc));
            last_err = rc;
            last_dev = devs[i];
            continue;
        }
        rc = snd_pcm_set_params(pcm,
                                SND_PCM_FORMAT_S16_LE,
                                SND_PCM_ACCESS_RW_INTERLEAVED,
                                (unsigned int)channels,
                                (unsigned int)rate,
                                1,
                                200000);
        if (rc < 0) {
            app_log("audio: alsa %s set_params failed: %s", devs[i], snd_strerror(rc));
            snd_pcm_close(pcm);
            last_err = rc;
            last_dev = devs[i];
            continue;
        }
        out->alsa = pcm;
        app_log("audio: opened alsa %s (%d Hz, %d ch)", devs[i], rate, channels);
        return 0;
    }

    snprintf(err_out, err_cap, "%s: %s", last_dev, snd_strerror(last_err));
    return -1;
}

static pthread_t g_thread;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_running = 0;

static mp3dec_ex_t g_dec;
static int g_dec_open = 0;
static int g_loading = 0;
static int g_playing = 0;
static int g_paused = 0;
static int g_finished = 0;
static int g_volume_pct = 100;

static char g_path[1024];
static char g_title[256];
static char g_error[128];
static int g_sample_rate = 44100;
static int g_channels = 2;
static uint64_t g_total_samples = 0;
static uint64_t g_cur_sample = 0;

static int g_need_load = 0;
static double g_start_sec = 0.0;
static int g_start_paused = 0;
static int g_need_seek = 0;
static uint64_t g_seek_sample = 0;

static void extract_title(const char *path, char *out, size_t cap) {
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    snprintf(out, cap, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
}

static void apply_volume(mp3d_sample_t *buf, size_t samples, int vol_pct) {
    if (vol_pct >= 100) return;
    if (vol_pct <= 0) {
        memset(buf, 0, samples * sizeof(mp3d_sample_t));
        return;
    }
    int32_t scale = vol_pct * vol_pct;
    for (size_t i = 0; i < samples; i++) {
        int32_t v = ((int32_t)buf[i] * scale) / 10000;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        buf[i] = (mp3d_sample_t)v;
    }
}

static void *audio_thread(void *arg) {
    (void)arg;
    AudioOut out = { NULL, NULL };
    mp3d_sample_t buf[MINIMP3_MAX_SAMPLES_PER_FRAME * 2];
    int was_paused = 0;

    while (1) {
        pthread_mutex_lock(&g_lock);
        if (!g_running) {
            pthread_mutex_unlock(&g_lock);
            break;
        }

        if (g_need_load) {
            char path_copy[1024];
            char title_copy[256];
            memcpy(path_copy, g_path, sizeof(path_copy));
            path_copy[sizeof(path_copy) - 1] = '\0';
            memcpy(title_copy, g_title, sizeof(title_copy));
            title_copy[sizeof(title_copy) - 1] = '\0';
            double start_sec = g_start_sec;
            int start_paused = g_start_paused;

            g_need_load = 0;
            g_start_sec = 0.0;
            g_start_paused = 0;
            g_need_seek = 0;
            g_loading = 1;
            g_finished = 0;
            g_playing = 0;
            g_paused = start_paused;
            g_error[0] = '\0';
            was_paused = start_paused;
            pthread_mutex_unlock(&g_lock);

            out_close(&out);
            if (g_dec_open) { mp3dec_ex_close(&g_dec); g_dec_open = 0; }

            app_log("audio: loading %s start=%.1f paused=%d", path_copy, start_sec, start_paused);
            if (mp3dec_ex_open(&g_dec, path_copy, MP3D_SEEK_TO_SAMPLE) == 0) {
                g_dec_open = 1;
                int rate = g_dec.info.hz > 0 ? g_dec.info.hz : 44100;
                int ch = g_dec.info.channels > 0 ? g_dec.info.channels : 2;
                uint64_t initial_sample = 0;
                if (start_sec > 0.0 && g_dec.samples > 0) {
                    initial_sample = (uint64_t)(start_sec * (double)rate * (double)ch);
                    if (initial_sample >= g_dec.samples) {
                        initial_sample = 0;
                    }
                    initial_sample -= initial_sample % (uint64_t)ch;
                    if (initial_sample > 0) {
                        mp3dec_ex_seek(&g_dec, initial_sample);
                    }
                }

                char err_buf[128] = "";
                int open_rc = out_open_pulse(&out, rate, ch, title_copy, err_buf, sizeof(err_buf));
                if (open_rc < 0) {
                    char alsa_err[128] = "";
                    open_rc = out_open_alsa(&out, rate, ch, alsa_err, sizeof(alsa_err));
                    if (open_rc < 0 && !err_buf[0]) {
                        snprintf(err_buf, sizeof(err_buf), "%s", alsa_err);
                    }
                }

                pthread_mutex_lock(&g_lock);
                g_sample_rate = rate;
                g_channels = ch;
                g_total_samples = g_dec.samples;
                g_cur_sample = initial_sample;
                g_playing = (open_rc == 0);
                g_paused = (open_rc == 0) ? start_paused : 0;
                was_paused = g_paused;
                g_loading = 0;
                if (open_rc != 0) snprintf(g_error, sizeof(g_error), "%s", err_buf);
                pthread_mutex_unlock(&g_lock);
            } else {
                app_log("audio: mp3dec_ex_open failed for %s", path_copy);
                pthread_mutex_lock(&g_lock);
                g_playing = 0;
                g_paused = 0;
                g_loading = 0;
                g_finished = 0;
                snprintf(g_error, sizeof(g_error), "Cannot open MP3");
                pthread_mutex_unlock(&g_lock);
            }
            continue;
        }

        if (g_need_seek && g_dec_open) {
            uint64_t target = g_seek_sample;
            g_need_seek = 0;
            pthread_mutex_unlock(&g_lock);
            mp3dec_ex_seek(&g_dec, target);
            out_flush(&out);
            pthread_mutex_lock(&g_lock);
            g_cur_sample = target;
            pthread_mutex_unlock(&g_lock);
            continue;
        }

        int playing = g_playing;
        int paused = g_paused;
        int ch = g_channels > 0 ? g_channels : 2;
        int vol = g_volume_pct;
        pthread_mutex_unlock(&g_lock);

        if (paused && !was_paused) {
            out_flush(&out);
            was_paused = 1;
        } else if (!paused && was_paused) {
            was_paused = 0;
        }

        if (!playing || paused || !g_dec_open || !out_is_open(&out)) {
            usleep(20000);
            continue;
        }

        size_t read_n = mp3dec_ex_read(&g_dec, buf, (size_t)MINIMP3_MAX_SAMPLES_PER_FRAME);
        read_n -= read_n % (size_t)ch;
        if (read_n == 0) {
            out_drain(&out);
            pthread_mutex_lock(&g_lock);
            g_playing = 0;
            g_finished = 1;
            pthread_mutex_unlock(&g_lock);
            continue;
        }

        apply_volume(buf, read_n, vol);

        if (out.pa) {
            int err = 0;
            if (g_pa_api.s_write(out.pa, buf, read_n * sizeof(mp3d_sample_t), &err) < 0) {
                app_log("audio: pulse write failed: %s (%d)", pa_err_str(err), err);
                pthread_mutex_lock(&g_lock);
                g_playing = 0;
                snprintf(g_error, sizeof(g_error), "pulse write: %s", pa_err_str(err));
                pthread_mutex_unlock(&g_lock);
                continue;
            }
            pthread_mutex_lock(&g_lock);
            g_cur_sample += read_n;
            pthread_mutex_unlock(&g_lock);
        } else if (out.alsa) {
            snd_pcm_sframes_t total_frames = (snd_pcm_sframes_t)(read_n / (size_t)ch);
            snd_pcm_sframes_t offset = 0;
            while (offset < total_frames) {
                pthread_mutex_lock(&g_lock);
                int keep_going = g_running && !g_need_load && !g_need_seek && !g_paused;
                pthread_mutex_unlock(&g_lock);
                if (!keep_going) break;

                snd_pcm_sframes_t w = snd_pcm_writei(
                    out.alsa,
                    buf + (size_t)offset * (size_t)ch,
                    (snd_pcm_uframes_t)(total_frames - offset));
                if (w < 0) {
                    if (snd_pcm_recover(out.alsa, (int)w, 1) < 0) {
                        usleep(10000);
                        break;
                    }
                    continue;
                }
                offset += w;
            }
            pthread_mutex_lock(&g_lock);
            g_cur_sample += (uint64_t)offset * (uint64_t)ch;
            pthread_mutex_unlock(&g_lock);
        }
    }

    out_close(&out);
    if (g_dec_open) { mp3dec_ex_close(&g_dec); g_dec_open = 0; }
    return NULL;
}

int audio_init(void) {
    pthread_mutex_lock(&g_lock);
    if (g_running) { pthread_mutex_unlock(&g_lock); return 0; }
    g_running = 1;
    pthread_mutex_unlock(&g_lock);
    return pthread_create(&g_thread, NULL, audio_thread, NULL);
}

void audio_shutdown(void) {
    pthread_mutex_lock(&g_lock);
    if (!g_running) { pthread_mutex_unlock(&g_lock); return; }
    g_running = 0;
    pthread_mutex_unlock(&g_lock);
    pthread_join(g_thread, NULL);
}

int audio_load_file_at(const char *path, double start_sec, int start_paused) {
    if (!path || !path[0]) return -1;
    pthread_mutex_lock(&g_lock);
    snprintf(g_path, sizeof(g_path), "%.1023s", path);
    extract_title(path, g_title, sizeof(g_title));
    g_error[0] = '\0';
    g_start_sec = start_sec > 0.0 ? start_sec : 0.0;
    g_start_paused = start_paused ? 1 : 0;
    g_need_load = 1;
    g_need_seek = 0;
    g_loading = 1;
    g_finished = 0;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

void audio_toggle_pause(void) {
    pthread_mutex_lock(&g_lock);
    if (g_playing) g_paused = !g_paused;
    pthread_mutex_unlock(&g_lock);
}

int audio_is_playing(void) {
    pthread_mutex_lock(&g_lock);
    int v = g_playing;
    pthread_mutex_unlock(&g_lock);
    return v;
}

int audio_is_paused(void) {
    pthread_mutex_lock(&g_lock);
    int v = g_paused;
    pthread_mutex_unlock(&g_lock);
    return v;
}

int audio_is_loading(void) {
    pthread_mutex_lock(&g_lock);
    int v = g_loading;
    pthread_mutex_unlock(&g_lock);
    return v;
}

int audio_track_finished(void) {
    pthread_mutex_lock(&g_lock);
    int v = g_finished;
    if (v) g_finished = 0;
    pthread_mutex_unlock(&g_lock);
    return v;
}

void audio_seek_percent(double pct) {
    if (pct < 0.0) pct = 0.0;
    if (pct > 1.0) pct = 1.0;
    pthread_mutex_lock(&g_lock);
    if (g_total_samples > 0) {
        uint64_t ch = (uint64_t)(g_channels > 0 ? g_channels : 1);
        uint64_t target = (uint64_t)(pct * (double)g_total_samples);
        target -= target % ch;
        g_seek_sample = target;
        g_need_seek = 1;
    }
    pthread_mutex_unlock(&g_lock);
}

int audio_get_volume(void) {
    pthread_mutex_lock(&g_lock);
    int v = g_volume_pct;
    pthread_mutex_unlock(&g_lock);
    return v;
}

void audio_set_volume(int vol_pct) {
    if (vol_pct < 0) vol_pct = 0;
    if (vol_pct > 100) vol_pct = 100;
    pthread_mutex_lock(&g_lock);
    g_volume_pct = vol_pct;
    pthread_mutex_unlock(&g_lock);
}

int audio_change_volume(int delta) {
    pthread_mutex_lock(&g_lock);
    g_volume_pct += delta;
    if (g_volume_pct < 0) g_volume_pct = 0;
    if (g_volume_pct > 100) g_volume_pct = 100;
    int v = g_volume_pct;
    pthread_mutex_unlock(&g_lock);
    return v;
}

double audio_get_position_sec(void) {
    pthread_mutex_lock(&g_lock);
    double pos = (g_sample_rate > 0 && g_channels > 0)
                 ? (double)g_cur_sample / (double)(g_sample_rate * g_channels)
                 : 0.0;
    pthread_mutex_unlock(&g_lock);
    return pos;
}

double audio_get_duration_sec(void) {
    pthread_mutex_lock(&g_lock);
    double dur = (g_sample_rate > 0 && g_channels > 0)
                 ? (double)g_total_samples / (double)(g_sample_rate * g_channels)
                 : 0.0;
    pthread_mutex_unlock(&g_lock);
    return dur;
}

void audio_copy_title(char *out, size_t cap) {
    if (!out || cap == 0) return;
    pthread_mutex_lock(&g_lock);
    snprintf(out, cap, "%s", g_title);
    pthread_mutex_unlock(&g_lock);
}

void audio_copy_error(char *out, size_t cap) {
    if (!out || cap == 0) return;
    pthread_mutex_lock(&g_lock);
    snprintf(out, cap, "%s", g_error);
    pthread_mutex_unlock(&g_lock);
}
