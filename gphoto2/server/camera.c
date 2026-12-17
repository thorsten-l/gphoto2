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

/* server time when the camera last reported its clock: some cameras (Canon
 * EOS) report the date/time property only when connected or when it is set,
 * libgphoto2 then returns this value until the next report */
time_t camera_clock_read_at = 0;

/* the "claimed by another program" hint was printed since the last connect */
static int claim_hint_shown = FALSE;

/*
 * Some cameras (seen with a Canon EOS R100 connected while it was still
 * starting up) answer every request with "camera busy" until the PTP session
 * is opened again. camera_note_result() counts such results of the API
 * calls; camera_check() reconnects when the camera was busy for
 * CAMERA_BUSY_RECONNECT_COUNT results in a row over at least
 * CAMERA_BUSY_RECONNECT_MS. Busy results while the server itself keeps the
 * camera busy (job, sequence, pressed shutter) do not count.
 */
static int busy_count = 0;
static unsigned long busy_since = 0;

int
camera_note_result(int r)
{
  if (!camera_connected || job_active() || seq_active() ||
      shutter_get_state() != SHUTTER_STATE_RELEASED)
    return r;

  if (r == GP_ERROR_CAMERA_BUSY)
  {
    if (busy_count++ == 0)
      busy_since = mg_millis();
  }
  else if (r >= GP_OK)
    busy_count = 0;

  return r;
}
int camera_fixed_port = FALSE;
unsigned long camera_check_at = 0;

static int
camera_lost_error(int r)
{
  return r == GP_ERROR_IO || r == GP_ERROR_TIMEOUT || r == GP_ERROR_MODEL_NOT_FOUND ||
         (r <= GP_ERROR_IO_SUPPORTED_SERIAL && r >= GP_ERROR_IO_LOCK);
}

/*
 * Close the camera. An auto detected camera gets a new camera object without
 * model and port: API calls then search for a camera (and answer "no
 * camera") instead of opening a USB device that is gone, see camera_renew().
 */
void
camera_close(void)
{
  CameraAbilities a;

  memset(&a, 0, sizeof(a));
  gp_camera_get_abilities(gp_params.camera, &a);
  if (camera_fixed_port || a.model[0] == 0)
    gp_camera_exit(gp_params.camera, gp_params.context);
  else
    camera_renew();
}

static int
camera_connect(void)
{
  CameraList *list = NULL;
  const char *model = NULL, *path = NULL;
  int r;

  camera_close();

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

/*
 * Settings that must not be written on some camera models: writing them
 * hangs the camera (no reaction, not even to the power switch, until the
 * battery is removed). Seen with a Canon EOS R100 (firmware 1.0.2,
 * libgphoto2 2.5.34): setting "artist" fails with PTP error 0x02ff and the
 * camera stops answering - also for plain ASCII text.
 */
static const struct
{
  const char *model;
  const char *settings[4]; /* widget names, NULL-terminated */
} write_blocked[] = {
  { "Canon EOS R100", { "ownername", "artist", "copyright", NULL } },
};

/* the blocked settings of the connected camera (NULL-terminated), or NULL */
static const char * const *
camera_write_blocked_list(void)
{
  CameraAbilities a;
  size_t i;

  if (!camera_connected || gp_camera_get_abilities(gp_params.camera, &a) != GP_OK)
    return NULL;
  for (i = 0; i < sizeof(write_blocked) / sizeof(write_blocked[0]); i++)
    if (strcmp(a.model, write_blocked[i].model) == 0)
      return write_blocked[i].settings;
  return NULL;
}

int
camera_write_blocked(const char *name)
{
  const char * const *list = camera_write_blocked_list();
  const char *widget = strrchr(name, '/');

  widget = widget ? widget + 1 : name; /* last path element = widget name */
  for (; list != NULL && *list != NULL; list++)
    if (strcmp(widget, *list) == 0)
      return TRUE;
  return FALSE;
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
  time_t now = time(NULL);
  struct tm lt;

  localtime_r(&now, &lt);
  /* server_utc_offset: seconds east of UTC of the server's local time - the
   * camera's local "datetime" is converted with it (libgphoto2) */
  JSON_PRINTF(c, "\"connected\":%s,\"model\":\"%s\",\"port\":\"%s\","
                 "\"server_time\":%ld,\"server_utc_offset\":%ld,\"clock_read_at\":%ld",
              camera_connected ? "true" : "false", camera_connected ? a.model : "",
              camera_connected ? path : "", (long)now, (long)lt.tm_gmtoff,
              camera_connected ? (long)camera_clock_read_at : 0L);

  /* settings this camera must not write (see write_blocked) */
  {
    const char * const *list = camera_write_blocked_list();
    const char *sep = "";

    JSON_PRINTF(c, ",\"write_blocked\":[");
    for (; list != NULL && *list != NULL; list++, sep = ",")
      JSON_PRINTF(c, "%s\"%s\"", sep, *list);
    JSON_PRINTF(c, "]");
  }
}

/*
 * Close and open the camera connection again (/api/camera/reconnect).
 * Canon EOS cameras report most properties (e.g. the date/time, also after a
 * change of time zone or daylight saving time in the camera menu) only
 * when they are connected; libgphoto2 returns the values of that report
 * until the camera sends a change event. A new connection reads them fresh.
 * The caller makes sure that no job, sequence or pressed shutter is active.
 */
int
camera_reconnect(void)
{
  int r;

  camera_connected = FALSE;
  r = camera_connect();
  if (r == GP_OK)
  {
    camera_connected = TRUE;
    camera_clock_read_at = time(NULL);
    claim_hint_shown = FALSE;
    busy_count = 0;
    printf("camera: reconnected\n");
  }
  else
  {
    camera_close(); /* camera_check() tries again */
    printf("camera: reconnect failed (%s), searching ...\n", gp_result_as_string(r));
  }
  fflush(stdout);
  camera_check_at = mg_millis() + CAMERA_CHECK_MS;
  return r;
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

  if (camera_connected && busy_count >= CAMERA_BUSY_RECONNECT_COUNT &&
      now - busy_since >= CAMERA_BUSY_RECONNECT_MS)
  {
    printf("camera: busy for %lu s (%d requests), reconnecting ...\n",
           (now - busy_since) / 1000, busy_count);
    fflush(stdout);
    camera_connected = FALSE;
  }
  else if (camera_connected)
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
    camera_clock_read_at = time(NULL);
    claim_hint_shown = FALSE;
    busy_count = 0;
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
    camera_close(); /* try again next time */
  }
}
