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

#include <string.h>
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
    {"living_room", "Living Room", false, 80, "warm"},
    {"bedroom",     "Bedroom",      false, 60, "warm"},
    {"kitchen",     "Kitchen",      false, 90, "cool"},
    {"bathroom",    "Bathroom",     false, 70, "white"},
    {"study",       "Study",        false, 75, "cool"},
};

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

static sh_room_t *sh_find_room(const char *name)
{
    if (!name) return NULL;
    for (int i = 0; i < SH_MAX_ROOMS; i++)
        {
            if (strcmp(g_rooms[i].name, name) == 0)
                return &g_rooms[i];
        }
    return NULL;
}

static const sh_env_t *sh_find_env(const char *name)
{
    if (!name) return NULL;
    for (int i = 0; i < SH_MAX_ROOMS; i++)
        {
            if (strcmp(g_env[i].name, name) == 0)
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

    const char *action = (j_action && cJSON_IsString(j_action))
                         ? j_action->valuestring : "status";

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
                     "Valid: on, off, status\"}", action);
            return ERROR;
        }

    cJSON_Delete(root);

    /* Build response JSON describing the resulting state. */
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "room", room->name);
    cJSON_AddStringToObject(r, "label", room->label);
    cJSON_AddBoolToObject(r, "on", room->on);
    cJSON_AddNumberToObject(r, "brightness", room->on ? room->brightness : 0);
    cJSON_AddStringToObject(r, "color", room->color);

    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);

    if (s)
        {
            strncpy(output, s, output_size - 1);
            output[output_size - 1] = '\0';
            free(s);
        }

    syslog(LOG_INFO, "[smarthome] light %s -> on=%d bright=%d color=%s\n",
           room->name, room->on, room->brightness, room->color);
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
