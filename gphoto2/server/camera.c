/*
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
 * camera.c - camera connection
 *
 * The server starts without a camera and notices a lost one: camera_check()
 * probes the camera while idle and connects a new one (auto detection).
 */

#include "webapi-common.h"

/*
 * Camera connection: the server starts without a camera and notices when
 * the camera is switched off or unplugged (I/O errors). While idle it
 * checks the camera every CAMERA_CHECK_MS; a lost camera is searched again
 * (auto detection, the USB device number changes when it is plugged in
 * again). A camera given with a fixed non-USB port (--port) is just
 * initialized again.
 */
int camera_connected = FALSE;

/* the "claimed by another program" hint was printed since the last connect */
static int claim_hint_shown = FALSE;
int camera_fixed_port = FALSE;
unsigned long camera_check_at = 0;

static int
camera_lost_error(int r)
{
  return r == GP_ERROR_IO || r == GP_ERROR_TIMEOUT || r == GP_ERROR_MODEL_NOT_FOUND ||
         (r <= GP_ERROR_IO_SUPPORTED_SERIAL && r >= GP_ERROR_IO_LOCK);
}

static int
camera_connect(void)
{
  CameraList *list = NULL;
  const char *model = NULL, *path = NULL;
  int r;

  gp_camera_exit(gp_params.camera, gp_params.context);

  if (!camera_fixed_port)
  {
    /* reload the port list: it holds the USB devices present at loading */
    if (gp_params.portinfo_list != NULL)
    {
      gp_port_info_list_free(gp_params.portinfo_list);
      gp_params.portinfo_list = NULL;
    }
    _get_portinfo_list(&gp_params);
    if (gp_params.portinfo_list == NULL)
      return GP_ERROR;

    CR(gp_list_new(&list));
    r = gp_abilities_list_detect(gp_params_abilities_list(&gp_params), gp_params.portinfo_list, list, gp_params.context);
    if (r >= GP_OK && gp_list_count(list) > 0)
    {
      gp_list_get_name(list, 0, &model);
      gp_list_get_value(list, 0, &path);
      r = action_camera_set_model(&gp_params, model);
      if (r == GP_OK)
        r = action_camera_set_port(&gp_params, path);
    }
    else if (r >= GP_OK)
      r = GP_ERROR_MODEL_NOT_FOUND;
    gp_list_free(list);
    if (r != GP_OK)
      return r;
  }

  return gp_camera_init(gp_params.camera, gp_params.context);
}

void
camera_print_info(struct mg_connection *c)
{
  CameraAbilities a;
  GPPortInfo info;
  char *path = "";

  memset(&a, 0, sizeof(a));
  gp_camera_get_abilities(gp_params.camera, &a);
  if (gp_camera_get_port_info(gp_params.camera, &info) == GP_OK)
    gp_port_info_get_path(info, &path);
  JSON_PRINTF(c, "\"connected\":%s,\"model\":\"%s\",\"port\":\"%s\"",
              camera_connected ? "true" : "false", camera_connected ? a.model : "",
              camera_connected ? path : "");
}

/* called from the main loop: notice a lost camera, connect a new one */
void
camera_check(int streams)
{
  unsigned long now = mg_millis();
  int r;

  if (now < camera_check_at)
    return;
  camera_check_at = now + CAMERA_CHECK_MS;

  if (job_active() || seq_active() || shutter_get_state() != SHUTTER_STATE_RELEASED || streams > 0)
    return;

  if (camera_connected)
  {
    CameraEventType evtype = GP_EVENT_UNKNOWN;
    void *data = NULL;

    r = gp_camera_wait_for_event(gp_params.camera, 1, &evtype, &data, gp_params.context);
    free(data);
    if (r >= GP_OK || r == GP_ERROR_NOT_SUPPORTED || !camera_lost_error(r))
      return;

    printf("camera: lost (%s), searching ...\n", gp_result_as_string(r));
    fflush(stdout);
    camera_connected = FALSE;
  }

  r = camera_connect();
  if (r == GP_OK)
  {
    CameraAbilities a;
    gp_camera_get_abilities(gp_params.camera, &a);
    printf("camera: connected %s\n", a.model);
    fflush(stdout);
    camera_connected = TRUE;
    claim_hint_shown = FALSE;
  }
  else
  {
    /* another program holds the camera: say which one, once per streak */
    if (r == GP_ERROR_IO_USB_CLAIM && !claim_hint_shown)
    {
#ifdef __APPLE__
      printf("camera: USB device claimed by another program, "
             "stop it with: killall -9 ptpcamerad\n");
#else
      printf("camera: USB device claimed by another program "
             "(gvfs-gphoto2-volume-monitor?)\n");
#endif
      fflush(stdout);
      claim_hint_shown = TRUE;
    }
    gp_camera_exit(gp_params.camera, gp_params.context); /* try again next time */
  }
}
