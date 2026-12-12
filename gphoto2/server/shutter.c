/*
 * Copyright 2002 Lutz Mueller <lutz@users.sourceforge.net>
 * Copyright 2004-2013 Marcus Meissner <marcus@jet.franken.de>
 * Copyright 2022-2026 Thorsten Ludewig <t.ludewig@gmail.com>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA
 */

/*
 * shutter.c - Canon EOS remote release and manual shutter control
 *
 * set_remote_release() sets "eosremoterelease" with the single config call
 * (fast and with constant delay - important for bulb timing).
 * shutter_half_press() / shutter_full_press() keep the shutter pressed; the
 * release is a job (job_start_release() in jobs.c). bulb_mode_active()
 * checks the shutter speed "Bulb".
 */

#include "webapi-common.h"

/* libgphoto2 compares config values with its own (translated) strings */
#ifdef ENABLE_NLS
#define LIBGPHOTO2_STR(s) dgettext("libgphoto2-6", s)
#else
#define LIBGPHOTO2_STR(s) (s)
#endif

/* TRUE if the shutter speed is set to Bulb (Canon EOS: mode M only) */
int bulb_mode_active(void)
{
  CameraWidget *widget = NULL;
  const char *value = NULL;
  int active = FALSE;

  if (gp_camera_get_single_config(gp_params.camera, "shutterspeed", &widget, gp_params.context) != GP_OK)
    return FALSE;

  if (gp_widget_get_value(widget, &value) == GP_OK && value != NULL)
  {
    active = (strcasecmp(value, "bulb") == 0) ||
             (strcmp(value, LIBGPHOTO2_STR("Bulb")) == 0);
  }

  gp_widget_free(widget);
  return active;
}

/* press/release the Canon EOS remote release. Uses the single config call:
 * set_config_action() reads the whole config tree first, which delays the
 * command by a variable amount and would falsify the bulb timing. */
int
set_remote_release(const char *value)
{
  CameraWidget *widget = NULL;
  int ret;

  ret = gp_camera_get_single_config(gp_params.camera, "eosremoterelease", &widget, gp_params.context);
  if (ret != GP_OK)
    return ret;

  ret = gp_widget_set_value(widget, LIBGPHOTO2_STR(value));
  if (ret == GP_OK)
    ret = gp_camera_set_single_config(gp_params.camera, "eosremoterelease", widget, gp_params.context);

  gp_widget_free(widget);
  return ret;
}

/*
 * Manual shutter control (Canon EOS remote release), like the shutter
 * button: half press (autofocus/metering), full press (with AF; opens the
 * shutter, e.g. for bulb exposures of any length), release.
 * After a full press the release (job_start_release) reports the new files.
 * A full press is released automatically after shutter_max_hold_ms (the
 * client may be gone) and when the server stops.
 */
struct timeval shutter_pressed_at;
int shutter_state = SHUTTER_STATE_RELEASED;
long shutter_max_hold_ms = SHUTTER_MAX_HOLD_DEFAULT * 1000L;

/* can be repeated: an already half pressed shutter is released half and
 * pressed again, so the camera focuses again */
int shutter_half_press(void)
{
  if (shutter_state == SHUTTER_STATE_FULL)
    return GP_ERROR_CAMERA_BUSY; /* shutter is open, release first */

  if (shutter_state == SHUTTER_STATE_HALF)
  {
    CR(set_remote_release("Release Half"));
  }
  else
  {
    drain_stale_events();
  }

  CR(set_remote_release("Press Half AF"));
  shutter_state = SHUTTER_STATE_HALF;
  return GP_OK;
}

/* max_hold_s: automatic release after this time (<= 0: default) */
int shutter_full_press(long max_hold_s)
{
  if (shutter_state == SHUTTER_STATE_RELEASED)
    drain_stale_events();

  CR(set_remote_release("Press Full AF"));
  gettimeofday(&shutter_pressed_at, NULL);
  shutter_max_hold_ms = (max_hold_s > 0 ? max_hold_s : SHUTTER_MAX_HOLD_DEFAULT) * 1000L;
  shutter_state = SHUTTER_STATE_FULL;
  return GP_OK;
}

int shutter_get_state(void)
{
  return shutter_state;
}
