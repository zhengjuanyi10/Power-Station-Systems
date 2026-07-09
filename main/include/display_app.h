/*
 * Starts and controls the local display UI task.
 */

#pragma once

#include <stdbool.h>

void display_app_start(void);

void display_app_set_220v_output_connected(bool connected);
void display_app_set_fan_manual(bool on);
void display_app_set_tracker_enabled(bool enabled);
