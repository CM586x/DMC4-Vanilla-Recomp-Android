// Non-destructive PC asset mod overlay for DMC4 Vanilla Android
// Drop unpacked Nexus / Fluffy Mod Manager folders into <game_dir>/mods/<ModName>/nativePC/...
// Enabled mods are stored in <game_dir>/mods/mods_enabled.txt (priority order: first line wins).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <pthread.h>
#include <android/log.h>

#define MLOGI(...) __android_log_print(ANDROID_LOG_INFO,  "DMC4Mods", __VA_ARGS__)

#define MAX_MODS 128

typedef struct {
    char name[192];
    int  enabled;
    int  file_count;
} ModEntry;

static pthread_mutex_t g_mod_mu = PTHREAD_MUTEX_INITIALIZER;
static char     g_mods_root[1024] = {0};
static char     g_game_root[1024] = {0};
static ModEntry g_mods[MAX_MODS];
static int      g_mod_count = 0;
static int      g_enabled_count = 0;
static int      g_overrides_logged = 0;

extern int (*rt_mod_resolve_hook)(const char *host_path, char *out, size_t n);

static int count_files_shallow(const char *dir, int depth) {
    if (depth > 5) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    int cnt = 0;
    struct dirent *de;
    char sub[1280];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        snprintf(sub, sizeof sub, "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(sub, &st) == 0) {
            if (S_ISDIR(st.st_mode)) cnt += count_files_shallow(sub, depth + 1);
            else if (S_ISREG(st.st_mode)) cnt++;
        }
        if (cnt > 999) break;
    }
    closedir(d);
    return cnt;
}

static int cmp_mod_name(const void *a, const void *b) {
    return strcasecmp(((const ModEntry *)a)->name, ((const ModEntry *)b)->name);
}

static void save_enabled_locked(void) {
    if (!g_mods_root[0]) return;
    char path[1152];
    snprintf(path, sizeof path, "%s/mods_enabled.txt", g_mods_root);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    for (int i = 0; i < g_mod_count; i++) {
        if (g_mods[i].enabled) {
            fprintf(f, "%s\n", g_mods[i].name);
        }
    }
    fclose(f);
}

static void recalc_enabled_locked(void) {
    int c = 0;
    for (int i = 0; i < g_mod_count; i++)
        if (g_mods[i].enabled) c++;
    g_enabled_count = c;
}

static int mod_resolve_cb(const char *host_path, char *out, size_t n) {
    if (g_enabled_count <= 0 || !host_path || !host_path[0] || !g_mods_root[0]) return 0;

    // Extract path relative to game root (either already relative, or prefixed with g_game_root/)
    const char *rel = host_path;
    if (host_path[0] == '/') {
        size_t gl = strlen(g_game_root);
        if (gl == 0 || strncmp(host_path, g_game_root, gl) != 0 || host_path[gl] != '/')
            return 0;
        rel = host_path + gl + 1;
    }
    while (rel[0] == '.' && rel[1] == '/') rel += 2;
    while (*rel == '/') rel++;

    // Only intercept game content paths (never logs, saves, config.ini, dxvk cache, or mods/ itself!)
    if (!strncasecmp(rel, "mods/", 5) || !strncasecmp(rel, "dxvk/", 5) || !strncasecmp(rel, "CAPCOM/", 7))
        return 0;
    int is_nativepc = (!strncasecmp(rel, "nativePC/", 9));
    int is_rom      = (!strncasecmp(rel, "rom/", 4) || !strncasecmp(rel, "rom_pc/", 7));
    if (!is_nativepc && !is_rom) return 0;

    const char *rel_no_npc = is_nativepc ? (rel + 9) : NULL;

    pthread_mutex_lock(&g_mod_mu);
    for (int i = 0; i < g_mod_count; i++) {
        if (!g_mods[i].enabled) continue;
        char cand[1280];
        struct stat st;
        // 1. Exact structure: mods/<ModName>/nativePC/...
        snprintf(cand, sizeof cand, "%s/%s/%s", g_mods_root, g_mods[i].name, rel);
        if (stat(cand, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out, n, "%s", cand);
            if (g_overrides_logged < 24) {
                g_overrides_logged++;
                MLOGI("Mod override [%s]: %s", g_mods[i].name, rel);
                fprintf(stderr, "[mods] Override [%s]: %s\n", g_mods[i].name, rel);
            }
            pthread_mutex_unlock(&g_mod_mu);
            return 1;
        }
        // 2. Fallback for mods packaged without top-level nativePC/: mods/<ModName>/rom/...
        if (rel_no_npc && rel_no_npc[0]) {
            snprintf(cand, sizeof cand, "%s/%s/%s", g_mods_root, g_mods[i].name, rel_no_npc);
            if (stat(cand, &st) == 0 && S_ISREG(st.st_mode)) {
                snprintf(out, n, "%s", cand);
                if (g_overrides_logged < 24) {
                    g_overrides_logged++;
                    MLOGI("Mod override [%s]: %s", g_mods[i].name, rel_no_npc);
                    fprintf(stderr, "[mods] Override [%s]: %s\n", g_mods[i].name, rel_no_npc);
                }
                pthread_mutex_unlock(&g_mod_mu);
                return 1;
            }
        }
    }
    pthread_mutex_unlock(&g_mod_mu);
    return 0;
}

void dmc4_mods_init(const char *game_dir) {
    if (!game_dir || !game_dir[0]) return;
    pthread_mutex_lock(&g_mod_mu);

    snprintf(g_game_root, sizeof g_game_root, "%s", game_dir);
    size_t gl = strlen(g_game_root);
    while (gl > 1 && g_game_root[gl - 1] == '/') g_game_root[--gl] = 0;
    snprintf(g_mods_root, sizeof g_mods_root, "%s/mods", g_game_root);
    mkdir(g_mods_root, 0755);

    // Create a helpful README inside mods/ on first run
    char readme[1152];
    snprintf(readme, sizeof readme, "%s/README.txt", g_mods_root);
    struct stat rst;
    if (stat(readme, &rst) != 0) {
        FILE *rf = fopen(readme, "wb");
        if (rf) {
            fputs("DMC4 Vanilla Android Mod Folder (Non-Destructive Overlay)\r\n"
                  "=========================================================\r\n"
                  "Drop unpacked PC mods (Fluffy Mod Manager / Nexus) as subfolders here:\r\n"
                  "  mods/<ModName>/nativePC/rom/...\r\n"
                  "  (or mods/<ModName>/rom/...)\r\n\r\n"
                  "Then open Menu -> Mods in the app to enable/disable mods & restart!\r\n"
                  "Base game files in nativePC/ are never modified.\r\n", rf);
            fclose(rf);
        }
    }

    // Load previously enabled mod names (preserves priority order)
    char enabled_names[MAX_MODS][192];
    int n_en_list = 0;
    char cfg[1152];
    snprintf(cfg, sizeof cfg, "%s/mods_enabled.txt", g_mods_root);
    FILE *f = fopen(cfg, "rb");
    if (f) {
        char line[256];
        while (n_en_list < MAX_MODS && fgets(line, sizeof line, f)) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' '))
                line[--len] = 0;
            if (len > 0 && line[0] != '#') {
                snprintf(enabled_names[n_en_list++], sizeof enabled_names[0], "%s", line);
            }
        }
        fclose(f);
    }

    // Scan subdirectories in mods/
    ModEntry found[MAX_MODS];
    int n_found = 0;
    DIR *d = opendir(g_mods_root);
    if (d) {
        struct dirent *de;
        char sub[1280];
        while (n_found < MAX_MODS && (de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            snprintf(sub, sizeof sub, "%s/%s", g_mods_root, de->d_name);
            struct stat st;
            if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
                snprintf(found[n_found].name, sizeof found[n_found].name, "%s", de->d_name);
                found[n_found].enabled = 0;
                found[n_found].file_count = count_files_shallow(sub, 0);
                n_found++;
            }
        }
        closedir(d);
    }
    qsort(found, (size_t)n_found, sizeof(ModEntry), cmp_mod_name);

    // Order: enabled mods first (in saved priority order), then disabled mods alphabetically
    g_mod_count = 0;
    int used[MAX_MODS] = {0};
    for (int e = 0; e < n_en_list && g_mod_count < MAX_MODS; e++) {
        for (int j = 0; j < n_found; j++) {
            if (!used[j] && strcasecmp(found[j].name, enabled_names[e]) == 0) {
                g_mods[g_mod_count] = found[j];
                g_mods[g_mod_count].enabled = 1;
                g_mod_count++;
                used[j] = 1;
                break;
            }
        }
    }
    for (int j = 0; j < n_found && g_mod_count < MAX_MODS; j++) {
        if (!used[j]) {
            g_mods[g_mod_count++] = found[j];
        }
    }

    recalc_enabled_locked();
    rt_mod_resolve_hook = mod_resolve_cb;
    MLOGI("Mod manager ready: %s (%d installed, %d enabled)", g_mods_root, g_mod_count, g_enabled_count);
    fprintf(stderr, "[mods] Ready: %d installed, %d enabled (%s)\n", g_mod_count, g_enabled_count, g_mods_root);
    fflush(stderr);
    pthread_mutex_unlock(&g_mod_mu);
}

void dmc4_mods_rescan(void) {
    char dir[1024];
    pthread_mutex_lock(&g_mod_mu);
    snprintf(dir, sizeof dir, "%s", g_game_root);
    pthread_mutex_unlock(&g_mod_mu);
    if (dir[0]) dmc4_mods_init(dir);
}

// Returns newline-separated lines: "1|ModName|fileCount" or "0|ModName|fileCount"
void dmc4_mods_list_str(char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    pthread_mutex_lock(&g_mod_mu);
    size_t pos = 0;
    for (int i = 0; i < g_mod_count && pos + 8 < cap; i++) {
        int n = snprintf(out + pos, cap - pos, "%d|%s|%d\n",
                         g_mods[i].enabled ? 1 : 0, g_mods[i].name, g_mods[i].file_count);
        if (n <= 0 || (size_t)n >= cap - pos) break;
        pos += (size_t)n;
    }
    pthread_mutex_unlock(&g_mod_mu);
}

void dmc4_mods_set_enabled(const char *name, int enabled) {
    if (!name || !name[0]) return;
    pthread_mutex_lock(&g_mod_mu);
    for (int i = 0; i < g_mod_count; i++) {
        if (strcmp(g_mods[i].name, name) == 0) {
            g_mods[i].enabled = enabled ? 1 : 0;
            recalc_enabled_locked();
            save_enabled_locked();
            MLOGI("Mod [%s] -> %s", name, enabled ? "ENABLED" : "DISABLED");
            break;
        }
    }
    pthread_mutex_unlock(&g_mod_mu);
}
