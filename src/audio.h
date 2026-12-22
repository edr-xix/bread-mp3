#ifndef BREAD_MP3_AUDIO_H
#define BREAD_MP3_AUDIO_H

#include <stddef.h>

typedef struct {
    int detected;
    int drifted;
    unsigned int nominal;
    unsigned int num;
    unsigned int den;
    double ratio;
    double drift_pct;
} AudioClockInfo;

void app_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int audio_init(void);
void audio_shutdown(void);
int audio_load_file_at(const char *path, double start_sec, int start_paused);
void audio_toggle_pause(void);
int audio_is_playing(void);
int audio_is_paused(void);
int audio_is_loading(void);
int audio_track_finished(void);
void audio_seek_percent(double pct);
int audio_get_volume(void);
void audio_set_volume(int vol_pct);
int audio_change_volume(int delta);
double audio_get_position_sec(void);
double audio_get_duration_sec(void);
void audio_copy_title(char *out, size_t cap);
void audio_copy_error(char *out, size_t cap);
int audio_get_clock_info(AudioClockInfo *out);
void audio_set_clock_fix_enabled(int enabled);
int audio_get_clock_fix_enabled(void);

#endif
