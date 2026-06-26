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
 * Smart home custom tools for the AI Agent.
 *
 * These tools simulate a smart home environment on the openvela QEMU
 * emulator. Device state is kept in memory so that repeated calls reflect
 * consistent, realistic values — enabling the full natural-language control
 * loop (intent -> tool call -> result feedback) without real hardware.
 *
 *   - home_light_control   : switch / dim / color lights per room
 *   - home_get_environment : read simulated temperature, humidity and air quality
 */

#pragma once
#include <stddef.h>

/* Control a smart light: turn on/off, set brightness or color, or query state.
 *
 * Input JSON:
 *   {
 *     "room":       "<living_room|bedroom|kitchen|bathroom|study>",
 *     "action":     "<on|off|status>",
 *     "brightness": <0-100>,   // optional, only with action=on
 *     "color":      "<warm|cool|red|green|blue|white>"  // optional
 *   }
 */
int tool_home_light_control_execute(const char *input_json,
                                    char *output, size_t output_size);

/* Read simulated room environment sensors.
 *
 * Input JSON:
 *   { "room": "<living_room|bedroom|kitchen|bathroom|study>" }
 *
 * Output JSON:
 *   { "room":"living_room","temperature":25.3,"humidity":52.0,
 *     "air_quality_ppm":420,"unit":"celsius" }
 */
int tool_home_get_environment_execute(const char *input_json,
                                      char *output, size_t output_size);
