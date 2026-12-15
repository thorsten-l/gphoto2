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
 * server.c - the main loop of the gphoto2-webapi HTTP server
 *
 * webapi_server() (called by "--server") listens on webcfg.server_url and
 * runs until /api/server/shutdown or SIGINT/SIGTERM:
 *
 *     mg_mgr_poll()          handle network events, call fn() per request
 *     job_step()             advance a long running capture / a sequence
 *     stream_movie_frames()  send one live view frame to the open streams
 *     camera_check()         notice a lost camera, connect a new one
 *
 * Everything runs in this one thread. The other parts of the HTTP side:
 * router.c (request routing), api-*.c (the API calls), http.c (response
 * helpers), auth.c, camera.c (connection), stream.c (MJPEG), webcfg.c.
 */

#include "webapi-common.h"

static const char *s_http_addr = "http://0.0.0.0:8866";

/* SIGINT/SIGTERM: stop the server loop, release the shutter and close the
 * camera cleanly (gphoto2's own handler only sets glob_cancel, which the
 * server loop never sees and which cancels the next camera operation).
 * A second signal terminates at once (default action). */
static volatile sig_atomic_t server_signal = 0;

static void
server_stop_signal(int sig)
{
  server_signal = sig;
  signal(sig, SIG_DFL);
}

/*
 * --server: run the HTTP server until /api/server/shutdown or a signal.
 *
 * Start: write the config file, listen on webcfg.server_url, create the
 * session token, connect the camera (or wait for one). Then the main loop
 * (see the top of this file). At the end a running job / sequence is ended
 * and a pressed shutter released (job_shutdown()), so the camera is left
 * in a clean state.
 */
int webapi_server(GPParams *params)
{
  struct mg_mgr mgr;

  if (!webcfg.server_url[0])
  {
    strcpy(webcfg.server_url, s_http_addr);
  }

  printf("\nStarting GPhoto2 " VERSION " - WebAPI server " WEBAPI_SERVER_VERSION " - %s\n", webcfg.server_url);
  webcfg_write_config();

  mg_log_set(MG_LL_INFO);
  mg_mgr_init(&mgr);
  if (mg_http_listen(&mgr, webcfg.server_url, fn, NULL) == NULL)
  {
    fprintf(stderr, "ERROR: Can not listen on %s (address in use?)\n", webcfg.server_url);
    mg_mgr_free(&mgr);
    return GP_ERROR;
  }

  signal(SIGINT, server_stop_signal);
  signal(SIGTERM, server_stop_signal);

  auth_token_init();
  if (webcfg.auth_enabled && (webcfg.auth_user[0] == 0 || webcfg.auth_password[0] == 0))
    puts("WARNING: authentication is enabled, but user or password is empty - nobody can log in.");
  else if (!webcfg.auth_enabled)
    puts("WARNING: authentication is disabled - everybody in the network can use the camera.");

  {
    /* a camera given with a fixed non-USB port (e.g. --port disk:/tmp) is
     * not searched by auto detection */
    GPPortInfo info;
    GPPortType type = GP_PORT_NONE;
    if (gp_camera_get_port_info(gp_params.camera, &info) == GP_OK)
      gp_port_info_get_type(info, &type);
    camera_fixed_port = (type != GP_PORT_NONE && type != GP_PORT_USB);
    camera_connected = (gp_camera_init(gp_params.camera, gp_params.context) == GP_OK);
    camera_clock_read_at = time(NULL);
    if (camera_connected)
    {
      CameraAbilities a;
      gp_camera_get_abilities(gp_params.camera, &a);
      printf("camera: connected %s\n", a.model);
    }
    else
    {
      puts("camera: none connected, waiting for one ...");
      gp_camera_exit(gp_params.camera, gp_params.context);
    }
    camera_check_at = mg_millis() + CAMERA_CHECK_MS;
    fflush(stdout);
  }

  int streams = 0;
  do
  {
    /* a job does its own waiting (max. 50 ms per step); during the pauses
     * of a sequence poll every 20 ms; poll quickly while a capture-movie
     * stream wants frames (a live view frame takes ~30 ms anyway), slow
     * down after a camera error */
    int wait = 1000;
    if (job_active())
      wait = 0;
    else if (seq_is_burst())
      wait = 0; /* a burst step waits for camera events itself */
    else if (seq_active())
      wait = 20;
    else if (streams > 0)
      wait = movie_wait_ms > 1 ? (int)movie_wait_ms : 1;
    else if (streams < 0)
      wait = 200;
    mg_mgr_poll(&mgr, wait);
    job_step();
    streams = stream_movie_frames(&mgr);
    camera_check(streams);
  } while (webcfg.server_done == FALSE && server_signal == 0);

  if (server_signal != 0)
    printf("Signal %d received, stopping.\n", (int)server_signal);

  job_shutdown(); /* end a running job, release the shutter */

  mg_mgr_poll(&mgr, 100);
  mg_mgr_free(&mgr);

  puts("WebAPI server stopped.");
  fflush(stdout);
  return GP_OK;
}
