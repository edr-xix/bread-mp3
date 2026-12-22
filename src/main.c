#include "app.h"
#include "audio.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef enum {
    VIEW_STORAGE = 0,
    VIEW_PICKER,
    VIEW_TITLE,
    VIEW_TIME,
    VIEW_PROGRESS,
    VIEW_CLOCK_PROMPT
} AppView;

typedef enum {
    REPEAT_OFF = 0,
    REPEAT_ALL = 1,
    REPEAT_ONE = 2
} RepeatMode;

typedef struct {
    char path[512];
    char label[128];
    int order;
} Drive;

typedef struct {
    char name[256];
    int is_dir;
} Entry;

#define MAX_DRIVES 32
#define MAX_ENTRIES 512
#define PAUSED_CELL 0xFF /* Solid 8-dot cell; change to 0x3F for 6-dot square. */

#define BLANK_CELL 0x2800UL
#define MENU_CELL  0x283FUL /* Dots 1-2-3-4-5-6 full 6-dot cell. */
#define DOT7_CELL  0x2840UL
#define DOT8_CELL  0x2880UL

#define SCREEN_MENU 1
#define SCREEN_HELP 2

enum {
    MENU_NOW_PLAYING = 1,
    MENU_BROWSE,
    MENU_REPEAT,
    MENU_SHUFFLE,
    MENU_COMP_BRAILLE,
    MENU_CLOCK_FIX,
    MENU_REFRESH,
    MENU_HELP,
    MENU_EXIT
};

static volatile sig_atomic_t g_stopping = 0;

static Drive g_drives[MAX_DRIVES];
static int g_drive_count = 0;
static int g_drive_sel = 0;

static Entry g_entries[MAX_ENTRIES];
static int g_entry_count = 0;
static int g_selected = 0;

static char g_root_dir[1024] = "";
static char g_dir[1024] = "";

/* Dedicated playback queue snapshot independent of current browser folder. */
static char g_playlist_dir[1024] = "";
static char g_playlist[MAX_ENTRIES][256];
static int g_playlist_count = 0;
static int g_order[MAX_ENTRIES];
static int g_order_pos = 0;
static char g_current_path[1024] = "";

static RepeatMode g_repeat = REPEAT_OFF;
static int g_shuffle = 0;
static int g_computer_braille = 0; /* 0 = system braille table, 1 = computer braille */

static AppView g_view = VIEW_STORAGE;
static int g_speak_once = 1;
static unsigned long g_speech_ctx = 1;
static int g_spinner_step = 0;
static size_t g_pan = 0;
static size_t g_pan_step = 20;
static size_t g_last_extent = 0;

static char g_banner_text[64] = "";
static char g_banner_speech[96] = "";
static time_t g_banner_until = 0;
static int g_banner_active = 0;

static int g_prev_loading = 0;
static int g_prev_paused = 0;
static char g_prev_err[128] = "";

static char g_state_path[256] = "";
static int g_resume_pending = 0;
static char g_resume_path[1024] = "";
static double g_resume_pos = 0.0;
static int g_first_focus_done = 0;

static int g_clock_fix_pref = -1; /* -1 = ask, 0 = keep default, 1 = enable */
static char g_clock_key[64] = "";
static int g_clock_prompted_session = 0;
static AudioClockInfo g_clock_prompt_info;
static AppView g_clock_prompt_return_view = VIEW_TITLE;
static int g_clock_prompt_sel = 0;

static BreadBraille *g_cache_br = NULL;
static char g_cache_text[512] = "";
static int g_cache_computer = 0;
static uint32_t g_cache_rev = 0;
static int g_has_cache_rev = 0;
static const uint8_t *g_cache_cells = NULL;
static size_t g_cache_count = 0;

static const uint8_t SPINNER_CELLS[4] = { 0x01, 0x08, 0x10, 0x02 }; /* dots 1,4,5,2 */

#define APP_VERSION "0.0.2"

static const char HELP_TEXT[] =
    "bread-mp3 " APP_VERSION " Help\n"
    "AI-generated (Gemini Helium High); not independently audited.\n\n"
    "Anywhere in app:\n"
    "  Dots 123456 (full cell) or Tab: Open menu\n"
    "  Space: Play or pause\n\n"
    "Storage and File Picker:\n"
    "  Space+Dot1 / Space+Dot4 or outer thumb keys: Prev / next item\n"
    "  Inner thumb keys: Pan long text\n"
    "  Space+Dots 123 / 456: First / last item\n"
    "  A-Z or 0-9: Jump to item starting with that character\n"
    "  Enter or any routing key: Open drive, folder, or MP3\n"
    "  Exit: Parent folder, Storage list, or Home\n\n"
    "Playback Views (Title, Time, Progress bar):\n"
    "  Space+Dot1 / Space+Dot4 or outer thumb keys: Cycle views\n"
    "  Space+Dots 123: Title view (first view)\n"
    "  Space+Dots 456: Progress bar view (last view)\n"
    "  Inner thumb keys: Pan long title, time, or error text\n"
    "  Cell 0 routing key (Title/Time): Play or pause\n"
    "  Any routing key (Progress bar): Seek to position\n"
    "  Playback letter keys:\n"
    "    v: Cycle view   t: Time view   b: Progress bar\n"
    "    n: Next track   p: Prev track  o: Browse files\n"
    "    r: Repeat mode  s: Shuffle     u/+ or d/-: Volume\n"
    "    m: Menu         h: Help\n"
    "  Exit: Return to file picker\n\n"
    "Settings:\n"
    "  Menu (Dots 123456 or Tab; m in playback) opens Help.\n"
    "  Clock workaround (in Menu when detected) corrects clock drift.\n"
    "  Note: Space+Dots 125 / Space+Dots 134 / Mantis Ctrl+M are not\n"
    "  wired on custom surfaces yet; Settings and position save.\n";

static void on_signal(int sig) {
    (void)sig;
    g_stopping = 1;
}

static const char *view_name(AppView v) {
    switch (v) {
        case VIEW_STORAGE:  return "storage";
        case VIEW_PICKER:   return "picker";
        case VIEW_TITLE:    return "title";
        case VIEW_TIME:     return "time";
        case VIEW_PROGRESS:     return "progress";
        case VIEW_CLOCK_PROMPT: return "clock_prompt";
    }
    return "unknown";
}

static const char *repeat_name(RepeatMode m) {
    switch (m) {
        case REPEAT_OFF: return "Off";
        case REPEAT_ALL: return "All";
        case REPEAT_ONE: return "One";
    }
    return "Off";
}

static int is_playback_view(AppView v) {
    return v == VIEW_TITLE || v == VIEW_TIME || v == VIEW_PROGRESS;
}

static void trigger_speech(void) {
    g_speak_once = 1;
    g_speech_ctx++;
}

static void reset_view_cursor(void) {
    g_pan = 0;
    trigger_speech();
}

static void clear_banner(void) {
    g_banner_active = 0;
    g_banner_until = 0;
    g_banner_text[0] = '\0';
    g_banner_speech[0] = '\0';
}

static void show_banner(BreadApp *app, const char *display, const char *speech) {
    snprintf(g_banner_text, sizeof(g_banner_text), "%.63s", display);
    snprintf(g_banner_speech, sizeof(g_banner_speech), "%.95s", speech ? speech : display);
    g_banner_until = time(NULL) + 2;
    g_banner_active = 1;
    if (is_playback_view(g_view)) {
        reset_view_cursor();
    } else {
        bread_app_speak(app, g_banner_speech);
    }
}

static void resolve_state_path(void) {
    struct stat st;
    if (stat("/mnt/profile/userprofile", &st) == 0 && S_ISDIR(st.st_mode)) {
        snprintf(g_state_path, sizeof(g_state_path), "/mnt/profile/userprofile/bread-mp3.state");
    } else {
        snprintf(g_state_path, sizeof(g_state_path), "/mnt/user/bread-mp3.state");
    }
}

static void save_state(void) {
    if (!g_state_path[0]) resolve_state_path();
    char tmp[264];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_state_path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) {
        app_log("state: save failed (%s): %s", tmp, strerror(errno));
        return;
    }

    int pos_sec = (int)audio_get_position_sec();
    if (pos_sec < 0) pos_sec = 0;

    fprintf(fp, "path=%s\n", g_current_path);
    fprintf(fp, "pos=%d\n", pos_sec);
    fprintf(fp, "vol=%d\n", audio_get_volume());
    fprintf(fp, "repeat=%d\n", (int)g_repeat);
    fprintf(fp, "shuffle=%d\n", g_shuffle ? 1 : 0);
    fprintf(fp, "comp_braille=%d\n", g_computer_braille ? 1 : 0);
    fprintf(fp, "clock_fix=%d\n", g_clock_fix_pref);
    fprintf(fp, "clock_key=%s\n", g_clock_key);

    if (fclose(fp) == 0) {
        if (rename(tmp, g_state_path) != 0) {
            app_log("state: rename failed: %s", strerror(errno));
            unlink(tmp);
        }
    } else {
        unlink(tmp);
    }
}

static void load_state(void) {
    resolve_state_path();
    FILE *fp = fopen(g_state_path, "r");
    if (!fp) return;

    char line[1280];
    while (fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;

        if (strcmp(k, "path") == 0) {
            snprintf(g_resume_path, sizeof(g_resume_path), "%.1023s", v);
        } else if (strcmp(k, "pos") == 0) {
            double p = strtod(v, NULL);
            g_resume_pos = p > 0.0 ? p : 0.0;
        } else if (strcmp(k, "vol") == 0) {
            audio_set_volume(atoi(v));
        } else if (strcmp(k, "repeat") == 0) {
            int r = atoi(v);
            if (r >= 0 && r <= 2) g_repeat = (RepeatMode)r;
        } else if (strcmp(k, "shuffle") == 0) {
            g_shuffle = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "comp_braille") == 0) {
            g_computer_braille = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "clock_fix") == 0) {
            int cf = atoi(v);
            if (cf >= -1 && cf <= 1) g_clock_fix_pref = cf;
        } else if (strcmp(k, "clock_key") == 0) {
            snprintf(g_clock_key, sizeof(g_clock_key), "%.63s", v);
        }
    }
    fclose(fp);

    if (g_resume_path[0]) {
        struct stat st;
        if (stat(g_resume_path, &st) == 0 && S_ISREG(st.st_mode)) {
            g_resume_pending = 1;
            app_log("state: loaded resume path=%s pos=%.0f repeat=%d shuffle=%d comp=%d vol=%d",
                    g_resume_path, g_resume_pos, (int)g_repeat, g_shuffle,
                    g_computer_braille, audio_get_volume());
        } else {
            g_resume_path[0] = '\0';
            g_resume_pos = 0.0;
        }
    }
}

static void fmt_time(int total_sec, char *out, size_t cap) {
    if (total_sec < 0) total_sec = 0;
    int h = total_sec / 3600;
    int m = (total_sec % 3600) / 60;
    int s = total_sec % 60;
    if (h > 0) {
        snprintf(out, cap, "%d:%02d:%02d", h, m, s);
    } else {
        snprintf(out, cap, "%d:%02d", m, s);
    }
}

static void clear_braille_cache(void) {
    if (g_cache_br) {
        bread_app_braille_free(g_cache_br);
        g_cache_br = NULL;
    }
    g_cache_cells = NULL;
    g_cache_count = 0;
    g_cache_text[0] = '\0';
    g_cache_computer = 0;
}

static int ensure_cached_braille(BreadApp *app, const char *text, int computer) {
    uint32_t rev = 0;
    int got_rev = (bread_app_translation_revision(app, &rev) == 0);
    if (!g_cache_br || g_cache_computer != computer || strcmp(g_cache_text, text) != 0 ||
        (got_rev && (!g_has_cache_rev || g_cache_rev != rev))) {
        clear_braille_cache();
        snprintf(g_cache_text, sizeof(g_cache_text), "%s", text);
        g_cache_computer = computer;
        if (got_rev) {
            g_cache_rev = rev;
            g_has_cache_rev = 1;
        }
        if (text[0]) {
            unsigned flags = computer ? BREAD_BRAILLE_COMPUTER : 0U;
            g_cache_br = bread_app_braille(app, text, strlen(text), flags, 0);
            if (g_cache_br) {
                g_cache_cells = bread_app_braille_cells(g_cache_br, &g_cache_count);
            } else {
                app_log("braille: bread_app_braille failed: %s", bread_app_error());
            }
        }
    }
    return g_cache_br != NULL && g_cache_cells != NULL;
}

static int render_prefixed_braille(BreadApp *app, int cells, uint8_t icon,
                                   const char *body, int computer,
                                   uint8_t *dots, BreadAppFrame *frame) {
    if (cells <= 2) return 0;
    if (!body[0]) {
        dots[0] = icon;
        dots[1] = 0x00;
        g_pan = 0;
        g_pan_step = (size_t)(cells - 2);
        g_last_extent = 0;
        frame->text = "";
        frame->pan = 0;
        frame->dots = dots;
        return 1;
    }
    if (!ensure_cached_braille(app, body, computer)) return 0;

    size_t win = (size_t)(cells - 2);
    g_pan_step = win;
    if (g_pan > 0 && g_pan >= g_cache_count) {
        g_pan = 0;
    }
    dots[0] = icon;
    dots[1] = 0x00;
    if (g_cache_count > g_pan) {
        size_t avail = g_cache_count - g_pan;
        size_t copy_n = (avail < win) ? avail : win;
        memcpy(dots + 2, g_cache_cells + g_pan, copy_n);
    }
    g_last_extent = g_cache_count;
    frame->text = "";
    frame->pan = 0;
    frame->dots = dots;
    return 1;
}

static void pan_move(int dir) {
    size_t step = (g_pan_step > 0) ? g_pan_step : 20U;
    if (dir > 0) {
        if (g_pan + step < g_last_extent) {
            g_pan += step;
        }
    } else {
        if (g_pan >= step) {
            g_pan -= step;
        } else {
            g_pan = 0;
        }
    }
}

static void set_playback_view(AppView next) {
    g_view = next;
    clear_banner();
    app_log("view: %s pos=%.1f dur=%.1f",
            view_name(g_view), audio_get_position_sec(), audio_get_duration_sec());
    reset_view_cursor();
}

static void cycle_playback_view(int dir) {
    if (!is_playback_view(g_view)) return;
    int idx = (int)g_view - (int)VIEW_TITLE;
    idx = (idx + dir + 3) % 3;
    set_playback_view((AppView)((int)VIEW_TITLE + idx));
}

static int has_mp3_ext(const char *name) {
    size_t len = strlen(name);
    return len > 4 && strcasecmp(name + len - 4, ".mp3") == 0;
}

static int path_is_or_under(const char *path, const char *prefix) {
    size_t len = strlen(prefix);
    return strncmp(path, prefix, len) == 0 && (path[len] == '/' || path[len] == '\0');
}

static int drive_exists_or_under(const char *path, const char *prefix) {
    for (int i = 0; i < g_drive_count; i++) {
        if (strcmp(g_drives[i].path, path) == 0) return 1;
        if (prefix && path_is_or_under(g_drives[i].path, prefix)) return 1;
    }
    return 0;
}

static int drive_order_for_path(const char *path) {
    if (path_is_or_under(path, "/mnt/user")) return 0;
    if (path_is_or_under(path, "/mnt/sd")) return 1;
    if (path_is_or_under(path, "/mnt/usb")) return 2;
    return 3;
}

static void label_for_path(const char *path, const char *translated, char *out, size_t cap) {
    if (path_is_or_under(path, "/mnt/user")) {
        snprintf(out, cap, "Internal");
    } else if (path_is_or_under(path, "/mnt/sd")) {
        snprintf(out, cap, "SD card");
    } else if (path_is_or_under(path, "/mnt/usb")) {
        snprintf(out, cap, "USB drive");
    } else if (translated && translated[0] && strncmp(translated, "Mess_", 5) != 0) {
        snprintf(out, cap, "%s", translated);
    } else {
        const char *base = strrchr(path, '/');
        snprintf(out, cap, "%s", (base && base[1]) ? base + 1 : path);
    }
}

static void add_drive(const char *path, const char *translated, const char *prefix_dedup) {
    if (!path || !path[0] || g_drive_count >= MAX_DRIVES) return;
    if (drive_exists_or_under(path, prefix_dedup)) return;

    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return;

    Drive *d = &g_drives[g_drive_count++];
    snprintf(d->path, sizeof(d->path), "%.511s", path);
    label_for_path(path, translated, d->label, sizeof(d->label));
    d->order = drive_order_for_path(path);
}

static int drive_cmp(const void *a, const void *b) {
    const Drive *da = (const Drive *)a;
    const Drive *db = (const Drive *)b;
    if (da->order != db->order) return da->order - db->order;
    return strcasecmp(da->label, db->label);
}

static void scan_storage(BreadApp *app) {
    char old_path[512] = "";
    if (g_drive_sel >= 0 && g_drive_sel < g_drive_count) {
        snprintf(old_path, sizeof(old_path), "%s", g_drives[g_drive_sel].path);
    }

    g_drive_count = 0;
    g_drive_sel = 0;

    for (size_t i = 0; i < MAX_DRIVES; i++) {
        char path[512] = "";
        char raw_label[128] = "";
        unsigned flags = 0;
        int rc = bread_app_storage(app, i, path, sizeof(path), raw_label, sizeof(raw_label), &flags);
        if (rc < 0) {
            app_log("storage: sdk[%zu] err=%s", i, bread_app_error());
            break;
        }
        if (rc == 0) break;

        char shown[128] = "";
        if (raw_label[0]) {
            bread_app_translate(app, raw_label, 0, shown, sizeof(shown));
        }
        app_log("storage: sdk[%zu] path=%s raw=%s shown=%s flags=0x%x",
                i, path, raw_label, shown, flags);
        add_drive(path, shown, NULL);
    }

    FILE *fp = fopen("/proc/mounts", "r");
    if (fp) {
        char line[1024];
        while (fgets(line, sizeof(line), fp) && g_drive_count < MAX_DRIVES) {
            char dev[256], mnt[512], fstype[64];
            if (sscanf(line, "%255s %511s %63s", dev, mnt, fstype) != 3) continue;
            if (strcmp(mnt, "/mnt/profile") == 0) continue;
            if (strncmp(mnt, "/mnt/", 5) != 0 && strncmp(mnt, "/media/", 7) != 0) continue;

            if (strcmp(mnt, "/mnt/user") == 0) {
                struct stat st;
                const char *pick = (stat("/mnt/user/userdata", &st) == 0 && S_ISDIR(st.st_mode))
                                   ? "/mnt/user/userdata"
                                   : "/mnt/user";
                add_drive(pick, NULL, "/mnt/user");
            } else {
                add_drive(mnt, NULL, NULL);
            }
        }
        fclose(fp);
    }

    if (g_drive_count > 1) {
        qsort(g_drives, (size_t)g_drive_count, sizeof(Drive), drive_cmp);
    }

    for (int i = 0; i < g_drive_count; i++) {
        app_log("storage: final[%d] label='%s' path=%s", i, g_drives[i].label, g_drives[i].path);
        if (old_path[0] && strcmp(g_drives[i].path, old_path) == 0) {
            g_drive_sel = i;
        }
    }
}

static int entry_cmp(const void *a, const void *b) {
    const Entry *ea = (const Entry *)a;
    const Entry *eb = (const Entry *)b;
    if (ea->is_dir != eb->is_dir) return eb->is_dir - ea->is_dir;
    return strcasecmp(ea->name, eb->name);
}

static int str_ptr_cmp(const void *a, const void *b) {
    return strcasecmp((const char *)a, (const char *)b);
}

static void scan_dir(const char *path) {
    DIR *d = opendir(path);
    g_entry_count = 0;
    g_selected = 0;
    g_pan = 0;
    if (!d) {
        app_log("picker: opendir failed for %s", path);
        return;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_entry_count < MAX_ENTRIES) {
        if (de->d_name[0] == '.') continue;
        char full[1400];
        int n = snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            snprintf(g_entries[g_entry_count].name, sizeof(g_entries[0].name), "%.255s", de->d_name);
            g_entries[g_entry_count].is_dir = 1;
            g_entry_count++;
        } else if (S_ISREG(st.st_mode) && has_mp3_ext(de->d_name)) {
            snprintf(g_entries[g_entry_count].name, sizeof(g_entries[0].name), "%.255s", de->d_name);
            g_entries[g_entry_count].is_dir = 0;
            g_entry_count++;
        }
    }
    closedir(d);

    if (g_entry_count > 1) {
        qsort(g_entries, (size_t)g_entry_count, sizeof(Entry), entry_cmp);
    }
    app_log("picker: scanned %s (%d items)", path, g_entry_count);
}

static void rebuild_order(int current_idx, int avoid_first) {
    if (g_playlist_count <= 0) {
        g_order_pos = 0;
        return;
    }
    for (int i = 0; i < g_playlist_count; i++) g_order[i] = i;

    if (!g_shuffle) {
        g_order_pos = (current_idx >= 0 && current_idx < g_playlist_count) ? current_idx : 0;
        return;
    }

    for (int i = g_playlist_count - 1; i > 0; i--) {
        int j = rand() % (i + 1);
        int tmp = g_order[i];
        g_order[i] = g_order[j];
        g_order[j] = tmp;
    }

    if (current_idx >= 0 && current_idx < g_playlist_count) {
        for (int i = 0; i < g_playlist_count; i++) {
            if (g_order[i] == current_idx) {
                int tmp = g_order[0];
                g_order[0] = g_order[i];
                g_order[i] = tmp;
                break;
            }
        }
    } else if (avoid_first >= 0 && g_playlist_count > 1 && g_order[0] == avoid_first) {
        int swap_i = 1 + (rand() % (g_playlist_count - 1));
        int tmp = g_order[0];
        g_order[0] = g_order[swap_i];
        g_order[swap_i] = tmp;
    }
    g_order_pos = 0;
}

static void build_playlist_from_dir(const char *dir, const char *active_name) {
    snprintf(g_playlist_dir, sizeof(g_playlist_dir), "%.1023s", dir);
    g_playlist_count = 0;

    DIR *d = opendir(dir);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_playlist_count < MAX_ENTRIES) {
        if (de->d_name[0] == '.') continue;
        if (!has_mp3_ext(de->d_name)) continue;
        char full[1400];
        int n = snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(g_playlist[g_playlist_count++], sizeof(g_playlist[0]), "%.255s", de->d_name);
        }
    }
    closedir(d);

    if (g_playlist_count > 1) {
        qsort(g_playlist, (size_t)g_playlist_count, sizeof(g_playlist[0]), str_ptr_cmp);
    }

    int cur_idx = 0;
    if (active_name) {
        for (int i = 0; i < g_playlist_count; i++) {
            if (strcmp(g_playlist[i], active_name) == 0) {
                cur_idx = i;
                break;
            }
        }
    }
    rebuild_order(cur_idx, -1);
}

static void start_queue_pos(int pos, int keep_view) {
    if (g_playlist_count <= 0 || !g_playlist_dir[0]) return;
    if (pos < 0 || pos >= g_playlist_count) return;
    g_order_pos = pos;
    int idx = g_order[g_order_pos];
    char full[1400];
    int n = snprintf(full, sizeof(full), "%s/%s", g_playlist_dir, g_playlist[idx]);
    if (n < 0 || (size_t)n >= sizeof(full)) return;

    snprintf(g_current_path, sizeof(g_current_path), "%.1023s", full);
    audio_load_file_at(g_current_path, 0.0, 0);

    if (strcmp(g_dir, g_playlist_dir) == 0) {
        for (int i = 0; i < g_entry_count; i++) {
            if (!g_entries[i].is_dir && strcmp(g_entries[i].name, g_playlist[idx]) == 0) {
                g_selected = i;
                break;
            }
        }
    }

    if (!keep_view || !is_playback_view(g_view)) {
        g_view = VIEW_TITLE;
    }
    clear_banner();
    reset_view_cursor();
    save_state();
}

static void skip_track(BreadApp *app, int dir) {
    if (g_playlist_count <= 0) {
        bread_app_speak(app, "No track loaded");
        return;
    }
    int next_pos = (g_order_pos + dir + g_playlist_count) % g_playlist_count;
    start_queue_pos(next_pos, 1);
    if (!is_playback_view(g_view)) {
        char title[256];
        audio_copy_title(title, sizeof(title));
        bread_app_speak(app, title);
    }
}

static void handle_track_finished(void) {
    if (!g_current_path[0]) return;
    if (g_repeat == REPEAT_ONE) {
        app_log("queue: repeat one %s", g_current_path);
        audio_load_file_at(g_current_path, 0.0, 0);
        reset_view_cursor();
        return;
    }
    if (g_playlist_count <= 0) return;

    if (g_order_pos + 1 < g_playlist_count) {
        start_queue_pos(g_order_pos + 1, 1);
    } else if (g_repeat == REPEAT_ALL) {
        if (g_shuffle && g_playlist_count > 1) {
            int last_idx = g_order[g_order_pos];
            rebuild_order(-1, last_idx);
            start_queue_pos(0, 1);
        } else {
            start_queue_pos(0, 1);
        }
    } else {
        app_log("queue: finished playlist (repeat off)");
        g_prev_paused = 1;
        reset_view_cursor();
    }
}

static void open_content_path(BreadApp *app, const char *path,
                              double start_sec, int start_paused) {
    scan_storage(app);
    g_root_dir[0] = '\0';
    size_t best_len = 0;
    for (int i = 0; i < g_drive_count; i++) {
        size_t len = strlen(g_drives[i].path);
        if (len > best_len && path_is_or_under(path, g_drives[i].path)) {
            snprintf(g_root_dir, sizeof(g_root_dir), "%.1023s", g_drives[i].path);
            best_len = len;
        }
    }

    const char *slash = strrchr(path, '/');
    if (slash && slash != path) {
        size_t dlen = (size_t)(slash - path);
        if (dlen >= sizeof(g_dir)) dlen = sizeof(g_dir) - 1;
        memcpy(g_dir, path, dlen);
        g_dir[dlen] = '\0';
        if (!g_root_dir[0]) snprintf(g_root_dir, sizeof(g_root_dir), "%.1023s", g_dir);
        scan_dir(g_dir);
        const char *base = slash + 1;
        for (int i = 0; i < g_entry_count; i++) {
            if (!g_entries[i].is_dir && strcmp(g_entries[i].name, base) == 0) {
                g_selected = i;
                break;
            }
        }
        build_playlist_from_dir(g_dir, base);
    }

    snprintf(g_current_path, sizeof(g_current_path), "%.1023s", path);
    audio_load_file_at(g_current_path, start_sec, start_paused);
    set_playback_view(VIEW_TITLE);
    if (!start_paused) save_state();
}

static void activate_current_item(BreadApp *app) {
    if (g_view == VIEW_STORAGE) {
        if (g_drive_count > 0) {
            snprintf(g_root_dir, sizeof(g_root_dir), "%.1023s", g_drives[g_drive_sel].path);
            snprintf(g_dir, sizeof(g_dir), "%.1023s", g_root_dir);
            scan_dir(g_dir);
            g_view = VIEW_PICKER;
            reset_view_cursor();
        }
        return;
    }

    if (g_view == VIEW_PICKER) {
        if (g_entry_count == 0) return;
        char full[1400];
        int n = snprintf(full, sizeof(full), "%s/%s", g_dir, g_entries[g_selected].name);
        if (n < 0 || (size_t)n >= sizeof(full)) return;
        if (g_entries[g_selected].is_dir) {
            snprintf(g_dir, sizeof(g_dir), "%.1023s", full);
            scan_dir(g_dir);
            reset_view_cursor();
        } else {
            build_playlist_from_dir(g_dir, g_entries[g_selected].name);
            snprintf(g_current_path, sizeof(g_current_path), "%.1023s", full);
            audio_load_file_at(g_current_path, 0.0, 0);
            set_playback_view(VIEW_TITLE);
            save_state();
        }
        return;
    }

    (void)app;
}

static void toggle_playback_global(BreadApp *app) {
    if (!audio_is_playing()) {
        if (g_current_path[0]) {
            app_log("audio: replaying %s from 0", g_current_path);
            audio_load_file_at(g_current_path, 0.0, 0);
            g_prev_paused = 0;
            if (is_playback_view(g_view)) {
                clear_banner();
                reset_view_cursor();
            } else {
                bread_app_speak(app, "Playing");
            }
            return;
        }
        app_log("audio: pause toggle ignored (nothing loaded) view=%s", view_name(g_view));
        return;
    }
    audio_toggle_pause();
    int now_paused = audio_is_paused();
    g_prev_paused = now_paused;
    app_log("audio: pause toggle paused=%d view=%s", now_paused, view_name(g_view));
    if (is_playback_view(g_view)) {
        clear_banner();
        reset_view_cursor();
    } else {
        bread_app_speak(app, now_paused ? "Paused" : "Playing");
    }
}

static void cycle_repeat_mode(BreadApp *app) {
    g_repeat = (RepeatMode)(((int)g_repeat + 1) % 3);
    char disp[64];
    char sp[96];
    snprintf(disp, sizeof(disp), "Repeat: %s", repeat_name(g_repeat));
    snprintf(sp, sizeof(sp), "Repeat %s", repeat_name(g_repeat));
    app_log("queue: %s", disp);
    show_banner(app, disp, sp);
    save_state();
}

static void toggle_shuffle_mode(BreadApp *app) {
    g_shuffle = !g_shuffle;
    if (g_playlist_count > 0) {
        int cur_idx = g_order[g_order_pos];
        rebuild_order(cur_idx, -1);
    }
    char disp[64];
    snprintf(disp, sizeof(disp), "Shuffle: %s", g_shuffle ? "On" : "Off");
    app_log("queue: %s", disp);
    show_banner(app, disp, disp);
    save_state();
}

static void toggle_computer_braille(BreadApp *app) {
    g_computer_braille = !g_computer_braille;
    clear_braille_cache();
    char disp[64];
    snprintf(disp, sizeof(disp), "Computer braille: %s", g_computer_braille ? "On" : "Off");
    app_log("display: %s", disp);
    show_banner(app, disp, disp);
    save_state();
}

static void adjust_volume(BreadApp *app, int delta) {
    int v = audio_change_volume(delta);
    char disp[64];
    char sp[96];
    snprintf(disp, sizeof(disp), "Vol %d%%", v);
    snprintf(sp, sizeof(sp), "Volume %d percent", v);
    app_log("audio: software volume=%d%%", v);
    show_banner(app, disp, sp);
    save_state();
}

static void jump_first_char(BreadApp *app, char ch) {
    int target = tolower((unsigned char)ch);
    if (g_view == VIEW_STORAGE) {
        if (g_drive_count <= 0) return;
        for (int i = 1; i <= g_drive_count; i++) {
            int idx = (g_drive_sel + i) % g_drive_count;
            if (tolower((unsigned char)g_drives[idx].label[0]) == target) {
                g_drive_sel = idx;
                reset_view_cursor();
                return;
            }
        }
        bread_app_speak(app, "No match");
    } else if (g_view == VIEW_PICKER) {
        if (g_entry_count <= 0) return;
        for (int i = 1; i <= g_entry_count; i++) {
            int idx = (g_selected + i) % g_entry_count;
            if (tolower((unsigned char)g_entries[idx].name[0]) == target) {
                g_selected = idx;
                reset_view_cursor();
                return;
            }
        }
        bread_app_speak(app, "No match");
    }
}

static void open_help(BreadApp *app) {
    if (bread_app_top(app) != 0) return;
    if (bread_app_document(app, SCREEN_HELP, HELP_TEXT) < 0) {
        app_log("help: bread_app_document failed: %s", bread_app_error());
    }
}

static void format_clock_key(const AudioClockInfo *ci, char *out, size_t cap) {
    snprintf(out, cap, "%u:%u/%u", ci->nominal, ci->num, ci->den);
}

static void finish_clock_prompt(BreadApp *app, int enable_fix) {
    char key[64];
    format_clock_key(&g_clock_prompt_info, key, sizeof(key));
    snprintf(g_clock_key, sizeof(g_clock_key), "%s", key);
    g_clock_fix_pref = enable_fix ? 1 : 0;
    audio_set_clock_fix_enabled(enable_fix ? 1 : 0);
    save_state();

    AppView ret = g_clock_prompt_return_view;
    if (ret == VIEW_CLOCK_PROMPT) ret = VIEW_TITLE;
    g_view = ret;
    g_pan = 0;
    clear_banner();
    show_banner(app,
                enable_fix ? "Clock fix On" : "Clock fix Off",
                enable_fix ? "Clock workaround enabled" : "Keeping default clock");
}

static void activate_clock_prompt(BreadApp *app) {
    if (g_clock_prompt_sel == 1) {
        finish_clock_prompt(app, 1);
    } else if (g_clock_prompt_sel == 2) {
        finish_clock_prompt(app, 0);
    } else {
        g_clock_prompt_sel = 1;
        reset_view_cursor();
    }
}

static void sync_clock_policy(BreadApp *app) {
    AudioClockInfo ci;
    if (!audio_get_clock_info(&ci)) return;

    if (!ci.drifted) {
        if (audio_get_clock_fix_enabled()) {
            audio_set_clock_fix_enabled(0);
            app_log("clock: hw rate nominal; workaround auto-disabled");
        }
        return;
    }

    char key[64];
    format_clock_key(&ci, key, sizeof(key));

    if (g_clock_fix_pref != -1) {
        int want = (g_clock_fix_pref == 1);
        if (audio_get_clock_fix_enabled() != want) {
            audio_set_clock_fix_enabled(want);
            app_log("clock: applied saved pref=%d for %s ratio=%.6f",
                    want, key, ci.ratio);
        }
        return;
    }

    if (g_view == VIEW_CLOCK_PROMPT) return;
    if (g_clock_prompted_session) return;
    if (bread_app_top(app) != 0) return;

    BrtState st;
    if (bread_app_state(app, &st) != 0 || !st.focused || !st.surface_current) return;

    g_clock_prompted_session = 1;
    g_clock_prompt_info = ci;
    g_clock_prompt_return_view = (g_view == VIEW_CLOCK_PROMPT) ? VIEW_TITLE : g_view;
    g_clock_prompt_sel = 0;
    g_view = VIEW_CLOCK_PROMPT;
    clear_banner();
    reset_view_cursor();
    app_log("clock: prompting user for %s drift=%.2f%%", key, ci.drift_pct);
}

static void open_menu(BreadApp *app) {
    if (bread_app_top(app) != 0) return;
    AudioClockInfo ci;
    int has_ci = audio_get_clock_info(&ci);
    int show_clock_fix = (has_ci && ci.drifted) || g_clock_fix_pref != -1 || g_clock_key[0] != '\0';
    char repeat_lbl[32];
    char shuffle_lbl[32];
    char comp_lbl[32];
    char clock_lbl[40] = "";
    snprintf(repeat_lbl, sizeof(repeat_lbl), "Repeat: %s", repeat_name(g_repeat));
    snprintf(shuffle_lbl, sizeof(shuffle_lbl), "Shuffle: %s", g_shuffle ? "On" : "Off");
    snprintf(comp_lbl, sizeof(comp_lbl), "Computer braille: %s",
             g_computer_braille ? "On" : "Off");
    if (show_clock_fix) {
        int cur_on = (has_ci && ci.drifted)
                     ? audio_get_clock_fix_enabled()
                     : (g_clock_fix_pref == 1);
        snprintf(clock_lbl, sizeof(clock_lbl), "Clock workaround: %s",
                 cur_on ? "On" : "Off");
    }

    BrtRow rows[9];
    size_t n = 0;

    if (is_playback_view(g_view)) {
        rows[n++] = (BrtRow){ MENU_BROWSE, "Browse files" };
    } else if (g_current_path[0]) {
        rows[n++] = (BrtRow){ MENU_NOW_PLAYING, "Now playing" };
    }
    rows[n++] = (BrtRow){ MENU_REPEAT, repeat_lbl };
    rows[n++] = (BrtRow){ MENU_SHUFFLE, shuffle_lbl };
    rows[n++] = (BrtRow){ MENU_COMP_BRAILLE, comp_lbl };
    if (show_clock_fix) {
        rows[n++] = (BrtRow){ MENU_CLOCK_FIX, clock_lbl };
    }
    rows[n++] = (BrtRow){ MENU_REFRESH, "Refresh list" };
    rows[n++] = (BrtRow){ MENU_HELP, "Help" };
    rows[n++] = (BrtRow){ MENU_EXIT, "Exit player" };

    if (bread_app_ask_choice(app, SCREEN_MENU, rows, n, 0) < 0) {
        app_log("menu: bread_app_ask_choice failed: %s", bread_app_error());
    }
}

static void handle_menu_choice(BreadApp *app, uint32_t row_id) {
    switch (row_id) {
        case MENU_NOW_PLAYING:
            if (g_current_path[0]) set_playback_view(VIEW_TITLE);
            break;
        case MENU_BROWSE:
            if (g_dir[0]) {
                g_view = VIEW_PICKER;
            } else {
                scan_storage(app);
                g_view = VIEW_STORAGE;
            }
            clear_banner();
            reset_view_cursor();
            break;
        case MENU_REPEAT:
            cycle_repeat_mode(app);
            break;
        case MENU_SHUFFLE:
            toggle_shuffle_mode(app);
            break;
        case MENU_COMP_BRAILLE:
            toggle_computer_braille(app);
            break;
        case MENU_CLOCK_FIX: {
            AudioClockInfo ci;
            int has_ci = audio_get_clock_info(&ci);
            int cur_on = (has_ci && ci.drifted)
                         ? audio_get_clock_fix_enabled()
                         : (g_clock_fix_pref == 1);
            int next_on = !cur_on;
            if (has_ci && ci.drifted) {
                format_clock_key(&ci, g_clock_key, sizeof(g_clock_key));
            }
            g_clock_fix_pref = next_on ? 1 : 0;
            audio_set_clock_fix_enabled((has_ci && !ci.drifted) ? 0 : next_on);
            save_state();
            if (g_view == VIEW_CLOCK_PROMPT) {
                AppView ret = g_clock_prompt_return_view;
                if (ret == VIEW_CLOCK_PROMPT) ret = VIEW_TITLE;
                g_view = ret;
                g_pan = 0;
            }
            show_banner(app,
                        next_on ? "Clock fix On" : "Clock fix Off",
                        next_on ? "Clock workaround on" : "Clock workaround off");
            break;
        }
        case MENU_REFRESH:
            if (g_view == VIEW_PICKER && g_dir[0]) {
                scan_dir(g_dir);
            } else {
                scan_storage(app);
            }
            reset_view_cursor();
            break;
        case MENU_HELP:
            open_help(app);
            break;
        case MENU_EXIT:
            save_state();
            bread_app_home(app);
            break;
        default:
            break;
    }
}

static void render_frame(BreadApp *app, int cells) {
    BreadAppFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.computer = g_computer_braille;

    uint8_t dots[128];
    memset(dots, 0, sizeof(dots));
    char text[512];
    char speech[512];
    text[0] = '\0';
    speech[0] = '\0';

    int loading = audio_is_loading();
    int playing = audio_is_playing();
    int paused = audio_is_paused() || !playing;
    char err[128];
    audio_copy_error(err, sizeof(err));

    time_t now = time(NULL);
    int banner_now = (g_banner_active && g_banner_until > 0 && now <= g_banner_until);
    if (g_banner_active && !banner_now) {
        clear_banner();
        reset_view_cursor();
    }

    if (is_playback_view(g_view)) {
        if (loading != g_prev_loading || paused != g_prev_paused || strcmp(err, g_prev_err) != 0) {
            g_prev_loading = loading;
            g_prev_paused = paused;
            snprintf(g_prev_err, sizeof(g_prev_err), "%s", err);
            reset_view_cursor();
        }
    }

    int used_raw_braille = 0;
    g_pan_step = (cells > 0) ? (size_t)cells : 20U;
    uint8_t icon = (paused && !loading) ? PAUSED_CELL : SPINNER_CELLS[g_spinner_step % 4];

    if (g_view == VIEW_STORAGE) {
        if (g_drive_count == 0) {
            snprintf(text, sizeof(text), "No storage found");
            snprintf(speech, sizeof(speech), "No storage found");
        } else {
            snprintf(text, sizeof(text), "%.400s", g_drives[g_drive_sel].label);
            snprintf(speech, sizeof(speech), "%.400s", g_drives[g_drive_sel].label);
        }
        frame.text = text;
        frame.pan = g_pan;
        frame.speech_text = g_speak_once ? speech : "";
        frame.context = g_speech_ctx;
    } else if (g_view == VIEW_PICKER) {
        if (g_entry_count == 0) {
            snprintf(text, sizeof(text), "Empty: %.480s", g_dir);
        } else if (g_entries[g_selected].is_dir) {
            snprintf(text, sizeof(text), "[%.255s]", g_entries[g_selected].name);
        } else {
            snprintf(text, sizeof(text), "%.255s", g_entries[g_selected].name);
        }
        frame.text = text;
        frame.pan = g_pan;
        frame.speech_text = g_speak_once ? text : "";
        frame.context = g_speech_ctx;
    } else if (g_view == VIEW_TITLE) {
        char title[256];
        audio_copy_title(title, sizeof(title));
        if (banner_now) {
            snprintf(text, sizeof(text), "%.63s %.255s", g_banner_text, title);
            snprintf(speech, sizeof(speech), "%.95s", g_banner_speech);
            frame.text = text;
            frame.pan = g_pan;
        } else if (err[0]) {
            snprintf(text, sizeof(text), "Err: %.127s", err);
            snprintf(speech, sizeof(speech), "Error %.127s", err);
            frame.text = text;
            frame.pan = g_pan;
        } else {
            if (loading) {
                snprintf(speech, sizeof(speech), "Loading %.255s", title);
            } else if (paused) {
                snprintf(speech, sizeof(speech), "Paused %.255s", title);
            } else {
                snprintf(speech, sizeof(speech), "%.255s", title);
            }

            if (render_prefixed_braille(app, cells, icon, title, g_computer_braille, dots, &frame)) {
                used_raw_braille = 1;
            } else {
                if (paused && !loading) {
                    snprintf(text, sizeof(text), "Paused %.255s", title);
                } else if (loading) {
                    snprintf(text, sizeof(text), "Loading %.255s", title);
                } else {
                    snprintf(text, sizeof(text), "%.255s", title);
                }
                frame.text = text;
                frame.pan = g_pan;
            }
        }
        frame.speech_text = g_speak_once ? speech : "";
        frame.context = g_speech_ctx;
    } else if (g_view == VIEW_TIME) {
        if (banner_now) {
            snprintf(text, sizeof(text), "%.63s", g_banner_text);
            snprintf(speech, sizeof(speech), "%.95s", g_banner_speech);
            frame.text = text;
            frame.pan = 0;
        } else if (err[0]) {
            snprintf(text, sizeof(text), "Err: %.127s", err);
            snprintf(speech, sizeof(speech), "Error %.127s", err);
            frame.text = text;
            frame.pan = g_pan;
        } else {
            double pos = audio_get_position_sec();
            double dur = audio_get_duration_sec();
            char body[128];
            if (loading || dur <= 0.0) {
                snprintf(body, sizeof(body), "Loading");
                snprintf(speech, sizeof(speech), "Loading");
            } else {
                int dur_sec = (int)dur;
                int pos_sec = (pos > 0.0) ? (int)pos : 0;
                if (pos_sec > dur_sec) pos_sec = dur_sec;
                int rem_sec = dur_sec - pos_sec;
                int pct = (dur_sec > 0) ? (int)(((double)pos_sec / (double)dur_sec) * 100.0) : 0;
                if (pct < 0) pct = 0;
                if (pct > 100) pct = 100;

                char rem_str[32];
                char dur_str[32];
                fmt_time(rem_sec, rem_str, sizeof(rem_str));
                fmt_time(dur_sec, dur_str, sizeof(dur_str));

                /* Always show full remaining, total, and percentage; inner thumbs pan if wider than display. */
                snprintf(body, sizeof(body), "-%.31s %.31s %d%%", rem_str, dur_str, pct);

                if (paused) {
                    snprintf(speech, sizeof(speech),
                             "Paused %.31s remaining of %.31s, %d percent",
                             rem_str, dur_str, pct);
                } else {
                    snprintf(speech, sizeof(speech),
                             "%.31s remaining of %.31s, %d percent",
                             rem_str, dur_str, pct);
                }
            }

            if (render_prefixed_braille(app, cells, icon, body, g_computer_braille, dots, &frame)) {
                used_raw_braille = 1;
            } else {
                snprintf(text, sizeof(text), "%.127s", body);
                frame.text = text;
                frame.pan = g_pan;
            }
        }
        frame.speech_text = g_speak_once ? speech : "";
        frame.context = g_speech_ctx;
    } else if (g_view == VIEW_CLOCK_PROMPT) {
        if (g_clock_prompt_sel == 0) {
            double pct = g_clock_prompt_info.drift_pct;
            const char *dir_word = (pct >= 0.0) ? "fast" : "slow";
            double mag = (pct >= 0.0) ? pct : -pct;
            snprintf(text, sizeof(text),
                     "Audio clock runs %.1f%% %s. Enable workaround?",
                     mag, dir_word);
            snprintf(speech, sizeof(speech), "%s", text);
        } else if (g_clock_prompt_sel == 1) {
            snprintf(text, sizeof(text), "Enable workaround");
            snprintf(speech, sizeof(speech), "Enable workaround");
        } else {
            snprintf(text, sizeof(text), "Keep default");
            snprintf(speech, sizeof(speech), "Keep default");
        }
        frame.text = text;
        frame.pan = g_pan;
        frame.speech_text = g_speak_once ? speech : "";
        frame.context = g_speech_ctx;
    } else { /* VIEW_PROGRESS */
        if (banner_now) {
            snprintf(text, sizeof(text), "%.63s", g_banner_text);
            snprintf(speech, sizeof(speech), "%.95s", g_banner_speech);
            frame.text = text;
            frame.speech_text = g_speak_once ? speech : "";
            frame.context = g_speech_ctx;
        } else {
            double pos = audio_get_position_sec();
            double dur = audio_get_duration_sec();
            int pct = (dur > 0.0) ? (int)((pos / dur) * 100.0) : 0;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            int filled = (dur > 0.0) ? (int)((pos / dur) * (double)cells) : 0;
            if (filled < 0) filled = 0;
            if (filled > cells) filled = cells;
            for (int i = 0; i < cells; i++) {
                if (i < filled) {
                    dots[i] = 0xFF;
                } else if (i == filled && dur > 0.0) {
                    dots[i] = 0xC0;
                } else {
                    dots[i] = 0x40;
                }
            }
            if (paused && !loading) {
                snprintf(speech, sizeof(speech), "Paused progress %d percent", pct);
            } else {
                snprintf(speech, sizeof(speech), "Progress %d percent", pct);
            }
            frame.text = "";
            frame.dots = dots;
            frame.speech_text = g_speak_once ? speech : "";
            frame.context = g_speech_ctx;
            used_raw_braille = 1;
            g_last_extent = 0;
        }
    }

    size_t extent = 0, occupied = 0;
    int rc = bread_app_present(app, &frame, &extent, &occupied);
    if (rc < 0) {
        app_log("present failed: %s", bread_app_error());
    } else if (rc == 1 && !used_raw_braille) {
        g_last_extent = extent;
    }
    g_speak_once = 0;
}

int main(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    srand((unsigned int)(time(NULL) ^ getpid()));

    if (bread_app_abi_version() != BREAD_APP_ABI_VERSION) return 3;
    int cells = bread_app_cells();
    if (cells <= 0) cells = 20;
    if (cells > 128) cells = 128;

    BreadAppOptions options = {
        .name = NULL,
        .service_name = NULL,
        .activity = 0,
        .width = (size_t)cells,
        .flags = 0
    };

    BreadApp *app = bread_app_open(&options);
    if (!app) {
        app_log("bread_app_open failed: %s", bread_app_error());
        return 3;
    }
    app_log("start: cells=%d", cells);

    if (audio_init() != 0) {
        app_log("audio_init failed");
    }
    load_state();
    scan_storage(app);

    static const unsigned FLAG_SETS[3] = {
        BRT_CAN_BACK | BRT_EDITING | BRT_RAW_CELLS | BRT_RECOVER_OVERFLOW,
        BRT_CAN_BACK | BRT_EDITING | BRT_RECOVER_OVERFLOW,
        BRT_CAN_BACK | BRT_EDITING
    };
    unsigned surf_flags = 0;
    int surf_ok = 0;
    for (size_t i = 0; i < sizeof(FLAG_SETS) / sizeof(FLAG_SETS[0]); i++) {
        if (bread_app_surface(app, 100, FLAG_SETS[i]) == 0) {
            surf_flags = FLAG_SETS[i];
            surf_ok = 1;
            break;
        }
        app_log("surface: flags=0x%x rejected (%s)", FLAG_SETS[i], bread_app_error());
    }
    if (!surf_ok) {
        audio_shutdown();
        bread_app_close(app);
        return 3;
    }
    app_log("surface: active flags=0x%x", surf_flags);

    while (!g_stopping) {
        BrtInput ev;
        int ready = bread_app_poll(app, 250, &ev);
        if (ready < 0) {
            if (g_stopping || errno == EINTR) break;
            app_log("poll failed: %s", bread_app_error());
            break;
        }

        BreadEvent wev;
        while (bread_app_event(app, &wev) == 1) {
            if (wev.screen == SCREEN_MENU && wev.kind == BREAD_EVENT_ANSWERED) {
                if (wev.row != 0) handle_menu_choice(app, wev.row);
                else trigger_speech();
            } else if ((wev.screen == SCREEN_MENU || wev.screen == SCREEN_HELP) &&
                       wev.kind == BREAD_EVENT_CLOSED) {
                trigger_speech();
            }
        }

        if (audio_track_finished()) {
            handle_track_finished();
        }

        g_spinner_step++;

        if (ready && bread_app_top(app) == 0) {
            if (ev.kind == BRT_INPUT_STATE) {
                BrtState sst;
                if (bread_app_state(app, &sst) == 0) {
                    app_log("state: focused=%d surface_current=%d native_depth=%u trans=%u view=%s",
                            sst.focused, sst.surface_current, sst.native_depth,
                            sst.focus_transition, view_name(g_view));
                    if (!sst.focused) {
                        save_state();
                    } else {
                        char arg[1024];
                        if (bread_app_argument(app, "content", arg, sizeof(arg)) == 1 && arg[0]) {
                            app_log("launch content=%s", arg);
                            g_resume_pending = 0;
                            open_content_path(app, arg, 0.0, 0);
                        } else if (!g_first_focus_done && g_resume_pending) {
                            g_resume_pending = 0;
                            open_content_path(app, g_resume_path, g_resume_pos, 1);
                        }
                        g_first_focus_done = 1;
                        trigger_speech();
                    }
                }
            } else if (ev.kind == BRT_INPUT_TEXT) {
                unsigned long ch = (unsigned long)ev.value;

                if (ch == MENU_CELL) {
                    open_menu(app);
                } else if (ch == ' ' || ch == BLANK_CELL) {
                    toggle_playback_global(app);
                } else if (ch == DOT8_CELL) {
                    if (g_view == VIEW_CLOCK_PROMPT) {
                        activate_clock_prompt(app);
                    } else if (g_view == VIEW_STORAGE || g_view == VIEW_PICKER) {
                        activate_current_item(app);
                    } else {
                        toggle_playback_global(app);
                    }
                } else if (ch == DOT7_CELL) {
                    app_log("input: raw dot7 view=%s", view_name(g_view));
                } else {
                    if (ch >= 0x2801UL && ch <= 0x28FFUL) {
                        uint32_t cp[8];
                        int n = bread_app_backtranslate(app, (unsigned)(ch - 0x2800UL), cp, 8);
                        if (n >= 1) {
                            ch = cp[0];
                        } else {
                            app_log("input: backtranslate failed dots=0x%lx",
                                    (unsigned long)(ch - 0x2800UL));
                            ch = 0;
                        }
                    }

                    if (ch == 0) {
                        /* Untranslatable raw cell logged above. */
                    } else if (g_view == VIEW_STORAGE || g_view == VIEW_PICKER) {
                        if (ch < 128 && isalnum((unsigned char)ch)) {
                            jump_first_char(app, (char)ch);
                        } else {
                            app_log("input: unhandled list text 0x%lx view=%s", ch, view_name(g_view));
                        }
                    } else if (is_playback_view(g_view)) {
                        if (ch == 'm' || ch == 'M') {
                            open_menu(app);
                        } else if (ch == 'h' || ch == 'H') {
                            open_help(app);
                        } else if (ch == 'o' || ch == 'O') {
                            if (g_dir[0]) g_view = VIEW_PICKER;
                            else { scan_storage(app); g_view = VIEW_STORAGE; }
                            clear_banner();
                            reset_view_cursor();
                        } else if (ch == 'v' || ch == 'V') {
                            cycle_playback_view(1);
                        } else if (ch == 't' || ch == 'T') {
                            set_playback_view(g_view == VIEW_TIME ? VIEW_TITLE : VIEW_TIME);
                        } else if (ch == 'b' || ch == 'B') {
                            set_playback_view(g_view == VIEW_PROGRESS ? VIEW_TITLE : VIEW_PROGRESS);
                        } else if (ch == 'n' || ch == 'N') {
                            skip_track(app, 1);
                        } else if (ch == 'p' || ch == 'P') {
                            skip_track(app, -1);
                        } else if (ch == 'r' || ch == 'R') {
                            cycle_repeat_mode(app);
                        } else if (ch == 's' || ch == 'S') {
                            toggle_shuffle_mode(app);
                        } else if (ch == '+' || ch == '=' || ch == 'u' || ch == 'U') {
                            adjust_volume(app, 5);
                        } else if (ch == '-' || ch == 'd' || ch == 'D') {
                            adjust_volume(app, -5);
                        } else {
                            app_log("input: unhandled text 0x%lx view=%s", ch, view_name(g_view));
                        }
                    }
                }
            } else if (ev.kind == BRT_INPUT_ROUTE) {
                if (g_view == VIEW_CLOCK_PROMPT) {
                    activate_clock_prompt(app);
                } else if (g_view == VIEW_STORAGE || g_view == VIEW_PICKER) {
                    activate_current_item(app);
                } else if (g_view == VIEW_PROGRESS && cells > 1) {
                    double pct = (double)ev.value / (double)(cells - 1);
                    app_log("seek: route=%ld pct=%.2f", (long)ev.value, pct);
                    audio_seek_percent(pct);
                } else if ((g_view == VIEW_TITLE || g_view == VIEW_TIME) && ev.value == 0) {
                    toggle_playback_global(app);
                }
            } else if (ev.kind == BRT_INPUT_COMMAND) {
                unsigned long code = (unsigned long)ev.value;
                app_log("input: cmd=%d val=0x%lx view=%s pan=%zu ext=%zu",
                        (int)ev.command, code, view_name(g_view), g_pan, g_last_extent);

                if (ev.command == BRT_COMMAND_TAB) {
                    open_menu(app);
                } else if (ev.command == BRT_COMMAND_BACK) {
                    clear_banner();
                    if (g_view == VIEW_CLOCK_PROMPT) {
                        finish_clock_prompt(app, 0);
                    } else if (is_playback_view(g_view)) {
                        if (g_dir[0]) g_view = VIEW_PICKER;
                        else { scan_storage(app); g_view = VIEW_STORAGE; }
                        reset_view_cursor();
                    } else if (g_view == VIEW_PICKER) {
                        if (g_root_dir[0] && strcmp(g_dir, g_root_dir) != 0) {
                            char *slash = strrchr(g_dir, '/');
                            if (slash && slash != g_dir) *slash = '\0';
                            else snprintf(g_dir, sizeof(g_dir), "%.1023s", g_root_dir);
                            scan_dir(g_dir);
                            reset_view_cursor();
                        } else {
                            scan_storage(app);
                            g_view = VIEW_STORAGE;
                            reset_view_cursor();
                        }
                    } else {
                        save_state();
                        bread_app_home(app);
                    }
                } else if (ev.command == BRT_COMMAND_SELECT) {
                    if (g_view == VIEW_CLOCK_PROMPT) {
                        activate_clock_prompt(app);
                    } else if (g_view == VIEW_STORAGE || g_view == VIEW_PICKER) {
                        activate_current_item(app);
                    } else {
                        toggle_playback_global(app);
                    }
                } else if (ev.command == BRT_COMMAND_PREVIOUS || ev.command == BRT_COMMAND_NEXT) {
                    int dir = (ev.command == BRT_COMMAND_NEXT) ? 1 : -1;
                    if (g_view == VIEW_CLOCK_PROMPT) {
                        g_clock_prompt_sel = (g_clock_prompt_sel + dir + 3) % 3;
                        reset_view_cursor();
                    } else if (g_view == VIEW_STORAGE) {
                        if (g_drive_count > 0) {
                            g_drive_sel = (g_drive_sel + dir + g_drive_count) % g_drive_count;
                            reset_view_cursor();
                        }
                    } else if (g_view == VIEW_PICKER) {
                        if (g_entry_count > 0) {
                            g_selected = (g_selected + dir + g_entry_count) % g_entry_count;
                            reset_view_cursor();
                        }
                    } else {
                        cycle_playback_view(dir);
                    }
                } else if (ev.command == BRT_COMMAND_PAN_RIGHT) {
                    pan_move(1);
                } else if (ev.command == BRT_COMMAND_PAN_LEFT) {
                    pan_move(-1);
                } else if (ev.command == BRT_COMMAND_FIRST) {
                    if (g_view == VIEW_CLOCK_PROMPT) {
                        g_clock_prompt_sel = 0;
                        reset_view_cursor();
                    } else if (g_view == VIEW_STORAGE) {
                        if (g_drive_count > 0) { g_drive_sel = 0; reset_view_cursor(); }
                    } else if (g_view == VIEW_PICKER) {
                        if (g_entry_count > 0) { g_selected = 0; reset_view_cursor(); }
                    } else if (is_playback_view(g_view)) {
                        set_playback_view(VIEW_TITLE);
                    }
                } else if (ev.command == BRT_COMMAND_LAST) {
                    if (g_view == VIEW_CLOCK_PROMPT) {
                        g_clock_prompt_sel = 2;
                        reset_view_cursor();
                    } else if (g_view == VIEW_STORAGE) {
                        if (g_drive_count > 0) { g_drive_sel = g_drive_count - 1; reset_view_cursor(); }
                    } else if (g_view == VIEW_PICKER) {
                        if (g_entry_count > 0) { g_selected = g_entry_count - 1; reset_view_cursor(); }
                    } else if (is_playback_view(g_view)) {
                        set_playback_view(VIEW_PROGRESS);
                    }
                }
            }
        }

        sync_clock_policy(app);

        if (bread_app_top(app) == 0) {
            BrtState st;
            if (bread_app_state(app, &st) == 0 && st.focused && st.surface_current) {
                render_frame(app, cells);
            }
        }
    }

    save_state();
    audio_shutdown();
    clear_braille_cache();
    while (bread_app_close(app) == 1) {
        BrtInput ignored;
        bread_app_poll(app, 10, &ignored);
    }
    return 0;
}
