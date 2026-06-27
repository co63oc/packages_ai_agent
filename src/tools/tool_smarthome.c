/*
 * Copyright (C) 2026 Xiaomi Corporation
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Smart home custom tools — simulated device backend.
 *
 * Because the openvela QEMU goldfish emulator has no real smart-home
 * peripherals, device state is modelled in static memory.  Each call reads
 * or mutates that state so the agent observes a consistent world: turning a
 * light on and then querying it reports "on", the temperature drifts slowly
 * over time, etc.
 */

#include "tools/tool_smarthome.h"
#include "agent_compat.h"
#include "agent_config.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>

#include "cJSON.h"

/* ── Room model ─────────────────────────────────────────────────── */

#define SH_MAX_ROOMS 5

typedef struct
{
    const char *name;     /* canonical room id            */
    const char *label;    /* human-readable display name  */
    bool on;              /* light on/off                 */
    int brightness;       /* 0-100                        */
    char color[8];        /* warm|cool|red|green|blue|white */
} sh_room_t;

static sh_room_t g_rooms[SH_MAX_ROOMS] = {
    {"living_room", "Living Room", true, 80, "warm"},
    {"bedroom",     "Bedroom",      true, 60, "warm"},
    {"kitchen",     "Kitchen",      true, 90, "cool"},
    {"bathroom",    "Bathroom",     true, 70, "white"},
    {"study",       "Study",        true, 75, "cool"},
};

static pthread_mutex_t g_rooms_mtx = PTHREAD_MUTEX_INITIALIZER;

/* Lazy-init flag: set once state has been loaded from disk. */
static bool g_sh_loaded = false;

/* Forward declarations for functions used by persistence layer. */
static sh_room_t *sh_find_room(const char *name);

/* ── File persistence ─────────────────────────────────────────────
 * Save / load room light state to AGENT_SMARTHOME_FILE so that
 * state survives process restarts. */

static void sh_ensure_dir(void)
{
    struct stat st = {0};
    if (stat(AGENT_SMARTHOME_DIR, &st) == -1) {
        /* Ensure parent (AGENT_DATA_DIR) exists first. */
        struct stat pst = {0};
        if (stat(AGENT_DATA_DIR, &pst) == -1)
            mkdir(AGENT_DATA_DIR, 0755);
        mkdir(AGENT_SMARTHOME_DIR, 0755);
    }
}

/* Persist current g_rooms state to disk.  Caller must hold g_rooms_mtx. */
static void sh_save_state_locked(void)
{
    sh_ensure_dir();

    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < SH_MAX_ROOMS; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", g_rooms[i].name);
        cJSON_AddBoolToObject(item, "on", g_rooms[i].on);
        cJSON_AddNumberToObject(item, "brightness", g_rooms[i].brightness);
        cJSON_AddStringToObject(item, "color", g_rooms[i].color);
        cJSON_AddItemToArray(arr, item);
    }

    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!json) return;

    FILE *f = fopen(AGENT_SMARTHOME_FILE, "w");
    if (f) {
        fputs(json, f);
        fclose(f);
        syslog(LOG_INFO, "[smarthome] state saved to %s\n",
               AGENT_SMARTHOME_FILE);
    } else {
        syslog(LOG_ERR, "[smarthome] failed to save %s, errno=%d\n",
               AGENT_SMARTHOME_FILE, errno);
    }
    free(json);
}

/* Load room state from disk into g_rooms.  Non-matching rooms keep defaults.
 * Caller must hold g_rooms_mtx. */
static void sh_load_state_locked(void)
{
    if (g_sh_loaded) return;
    g_sh_loaded = true;

    FILE *f = fopen(AGENT_SMARTHOME_FILE, "r");
    if (!f) {
        syslog(LOG_INFO, "[smarthome] no saved state at %s, using defaults\n",
               AGENT_SMARTHOME_FILE);
        return;
    }

    /* Read entire file. */
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || len > 64 * 1024) {
        fclose(f);
        return;
    }
    char *buf = malloc((size_t)len + 1);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, (size_t)len, f);
    buf[n] = '\0';
    fclose(f);

    cJSON *arr = cJSON_Parse(buf);
    free(buf);
    if (!arr || !cJSON_IsArray(arr)) {
        if (arr) cJSON_Delete(arr);
        return;
    }

    cJSON *item;
    cJSON_ArrayForEach(item, arr)
    {
        cJSON *j_name = cJSON_GetObjectItem(item, "name");
        if (!j_name || !cJSON_IsString(j_name)) continue;
        sh_room_t *room = sh_find_room(j_name->valuestring);
        if (!room) continue;

        cJSON *j_on = cJSON_GetObjectItem(item, "on");
        if (j_on) room->on = cJSON_IsTrue(j_on);

        cJSON *j_bright = cJSON_GetObjectItem(item, "brightness");
        if (j_bright && cJSON_IsNumber(j_bright)) {
            int b = (int)j_bright->valuedouble;
            if (b < 0) b = 0;
            if (b > 100) b = 100;
            room->brightness = b;
        }

        cJSON *j_color = cJSON_GetObjectItem(item, "color");
        if (j_color && cJSON_IsString(j_color)) {
            strncpy(room->color, j_color->valuestring,
                    sizeof(room->color) - 1);
            room->color[sizeof(room->color) - 1] = '\0';
        }
    }
    cJSON_Delete(arr);
    syslog(LOG_INFO, "[smarthome] state loaded from %s\n",
           AGENT_SMARTHOME_FILE);
}

static void sh_ensure_loaded(void)
{
    if (g_sh_loaded) return;
    pthread_mutex_lock(&g_rooms_mtx);
    sh_load_state_locked();
    pthread_mutex_unlock(&g_rooms_mtx);
}

/* Default environment baseline per room (temperature C, humidity %). */
typedef struct
{
    const char *name;
    double base_temp;
    double base_humid;
} sh_env_t;

static const sh_env_t g_env[SH_MAX_ROOMS] = {
    {"living_room", 24.5, 52.0},
    {"bedroom",      23.0, 48.0},
    {"kitchen",      27.0, 58.0},
    {"bathroom",     25.5, 65.0},
    {"study",        23.5, 45.0},
};

/* Normalise a room name for case-insensitive, punctuation-agnostic match.
 * Strips whitespace, lowercases, and converts spaces to underscores so that
 * "Living Room"  ==  "living_room"  ==  "LIVINGROOM"  ==  "living room". */
static void sh_normalise_name(const char *in, char *out, size_t out_size)
{
    if (!in || !out || out_size == 0) return;
    size_t w = 0;
    for (const char *s = in; *s && w + 1 < out_size; s++) {
        char c = *s;
        if (c == ' ' || c == '_' || c == '-' || c == '.') continue;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        out[w++] = c;
    }
    out[w] = '\0';
}

static sh_room_t *sh_find_room(const char *name)
{
    if (!name) return NULL;

    char needle[32];
    sh_normalise_name(name, needle, sizeof(needle));

    for (int i = 0; i < SH_MAX_ROOMS; i++) {
        char canon[32];
        /* Match against the canonical id first (fast path). */
        sh_normalise_name(g_rooms[i].name, canon, sizeof(canon));
        if (strcmp(canon, needle) == 0)
            return &g_rooms[i];
        /* Also try the human-readable label. */
        sh_normalise_name(g_rooms[i].label, canon, sizeof(canon));
        if (strcmp(canon, needle) == 0)
            return &g_rooms[i];
    }
    return NULL;
}

static const sh_env_t *sh_find_env(const char *name)
{
    if (!name) return NULL;

    char needle[32];
    sh_normalise_name(name, needle, sizeof(needle));

    for (int i = 0; i < SH_MAX_ROOMS; i++) {
        char canon[32];
        sh_normalise_name(g_env[i].name, canon, sizeof(canon));
        if (strcmp(canon, needle) == 0)
            return &g_env[i];
    }
    return NULL;
}

/* Simple deterministic pseudo-random drift around a base value.
 * Uses a time-seeded linear congruential generator so that consecutive
 * reads within the same second stay consistent while still varying over
 * time — mimicking a real sensor. */
static double sh_drift(double base, double amplitude, unsigned int seed)
{
    static unsigned int s_state = 0;
    if (s_state == 0)
        s_state = (unsigned int)time(NULL);

    s_state ^= seed + 362437;
    s_state = s_state * 1103515245u + 12345u;
    double r = (double)(s_state % 10000) / 10000.0;  /* [0,1) */
    return base + (r - 0.5) * 2.0 * amplitude;
}

/* ── Tool 1: home_light_control ─────────────────────────────────── */

int tool_home_light_control_execute(const char *input_json,
                                    char *output, size_t output_size)
{
    cJSON *root = cJSON_Parse(input_json);
    if (!root)
        {
            snprintf(output, output_size,
                     "{\"error\":\"invalid JSON input\"}");
            return ERROR;
        }

    cJSON *j_room   = cJSON_GetObjectItem(root, "room");
    cJSON *j_action = cJSON_GetObjectItem(root, "action");
    cJSON *j_bright = cJSON_GetObjectItem(root, "brightness");
    cJSON *j_color  = cJSON_GetObjectItem(root, "color");

    const char *room_name = (j_room && cJSON_IsString(j_room))
                            ? j_room->valuestring : NULL;

    /* Default to the first room when omitted, so "turn on the light" works. */
    sh_room_t *room = room_name ? sh_find_room(room_name) : &g_rooms[0];
    if (!room)
        {
            cJSON_Delete(root);
            snprintf(output, output_size,
                     "{\"error\":\"unknown room '%s'. "
                     "Valid: living_room,bedroom,kitchen,bathroom,study\"}",
                     room_name ? room_name : "");
            return ERROR;
        }

    const char *action_raw = (j_action && cJSON_IsString(j_action))
                             ? j_action->valuestring : "status";

    /* Normalise action to lowercase for case-insensitive matching. */
    char action[16];
    size_t ai = 0;
    for (const char *s = action_raw; *s && ai + 1 < sizeof(action); s++) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        action[ai++] = c;
    }
    action[ai] = '\0';

    g_sh_loaded = false;
    sh_load_state_locked();

    if (strcmp(action, "on") == 0)
        {
            room->on = true;
            if (j_bright && cJSON_IsNumber(j_bright))
                {
                    int b = (int)j_bright->valuedouble;
                    if (b < 0) b = 0;
                    if (b > 100) b = 100;
                    room->brightness = b;
                }
            if (j_color && cJSON_IsString(j_color))
                {
                    strncpy(room->color, j_color->valuestring,
                            sizeof(room->color) - 1);
                    room->color[sizeof(room->color) - 1] = '\0';
                }
        }
    else if (strcmp(action, "off") == 0)
        {
            room->on = false;
        }
    else if (strcmp(action, "status") != 0)
        {
            cJSON_Delete(root);
            snprintf(output, output_size,
                     "{\"error\":\"unknown action '%s'. "
                     "Valid: on, off, status\"}", action_raw);
            return ERROR;
        }

    /* Snapshot state under lock so we can build the response safely. */
    const char *out_name   = room->name;
    const char *out_label  = room->label;
    bool        out_on     = room->on;
    int         out_bright = room->on ? room->brightness : 0;
    char        out_color[8];
    memcpy(out_color, room->color, sizeof(out_color));

    sh_save_state_locked();

    cJSON_Delete(root);

    /* Build response JSON describing the resulting state. */
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "room", out_name);
    cJSON_AddStringToObject(r, "label", out_label);
    cJSON_AddStringToObject(r, "on", out_on ? "1" : "0");
    cJSON_AddNumberToObject(r, "brightness", out_bright);
    cJSON_AddStringToObject(r, "color", out_color);

    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);

    if (s)
        {
            strncpy(output, s, output_size - 1);
            output[output_size - 1] = '\0';
            free(s);
        }

    syslog(LOG_INFO, "[smarthome] light %s -> on=%d bright=%d color=%s\n",
           out_name, out_on, out_bright, out_color);
    return OK;
}

/* ── Tool 2: home_get_environment ────────────────────────────────── */

int tool_home_get_environment_execute(const char *input_json,
                                      char *output, size_t output_size)
{
    cJSON *root = cJSON_Parse(input_json);
    if (!root)
        {
            snprintf(output, output_size,
                     "{\"error\":\"invalid JSON input\"}");
            return ERROR;
        }

    cJSON *j_room = cJSON_GetObjectItem(root, "room");
    const char *room_name = (j_room && cJSON_IsString(j_room))
                            ? j_room->valuestring : NULL;

    const sh_env_t *env = room_name ? sh_find_env(room_name) : &g_env[0];
    if (!env)
        {
            cJSON_Delete(root);
            snprintf(output, output_size,
                     "{\"error\":\"unknown room '%s'. "
                     "Valid: living_room,bedroom,kitchen,bathroom,study\"}",
                     room_name ? room_name : "");
            return ERROR;
        }

    cJSON_Delete(root);

    sh_ensure_loaded();  /* lazy-load from disk on first access */

    /* Simulate slow sensor drift so values look alive but not noisy. */
    unsigned int seed = (unsigned int)time(NULL) + (unsigned int)env->base_temp;
    double temp   = sh_drift(env->base_temp, 0.6, seed);
    double humid  = sh_drift(env->base_humid, 2.5, seed ^ 0x55aa55aa);
    int air_quality = (int)sh_drift(420.0, 40.0, seed ^ 0xaa55aa55);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "room", env->name);
    cJSON_AddNumberToObject(r, "temperature", temp);
    cJSON_AddNumberToObject(r, "humidity", humid);
    cJSON_AddNumberToObject(r, "air_quality_ppm", air_quality);
    cJSON_AddStringToObject(r, "unit", "celsius");

    /* Provide a short human-readable hint the agent can relay. */
    char hint[64];
    if (temp > 26.0)
        snprintf(hint, sizeof(hint), "warm");
    else if (temp < 20.0)
        snprintf(hint, sizeof(hint), "cool");
    else
        snprintf(hint, sizeof(hint), "comfortable");
    cJSON_AddStringToObject(r, "comfort", hint);

    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);

    if (s)
        {
            strncpy(output, s, output_size - 1);
            output[output_size - 1] = '\0';
            free(s);
        }

    syslog(LOG_INFO, "[smarthome] env %s -> %.1fC %.1f%% %dppm\n",
           env->name, temp, humid, air_quality);
    return OK;
}
