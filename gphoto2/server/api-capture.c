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
 * api-capture.c - API calls: capture
 *
 * /api/sequence/..., /api/trigger-capture, /api/shutter/...,
 * /api/capture-bulb, /api/capture-image, /api/capture-image-download.
 */

#include "webapi-common.h"

/* end of a capture response: the "images" array is open; on an error add
 * the libgphoto2 error text */
void
capture_response_end(struct mg_connection *c, int ret)
{
  camera_note_result(ret);
  mg_http_printf_chunk(c, "]");
  if (ret != GP_OK)
  {
    char msg[256];
    const char *e = gp_result_as_string(ret);
    size_t i, n = 0;

    for (i = 0; e[i] != 0 && n < sizeof(msg) - 2; i++)
    {
      if (e[i] == '"' || e[i] == '\\')
        msg[n++] = '\\';
      msg[n++] = (e[i] == '\n' || e[i] == '\t') ? ' ' : e[i];
    }
    msg[n] = 0;
    mg_http_printf_chunk(c, ",\"error_message\":\"%s\"", msg);
  }
  mg_http_printf_chunk(c, ",\"return_code\":%d}\n", ret);
}

/* the capture calls; TRUE if hm was one of them (and is answered) */
int
api_capture(struct mg_connection *c, struct mg_http_message *hm)
{
  if (http_match_uri(hm, "/api/sequence/start"))
  {
    /* ?count=<1..9999>&interval=<pause s, 0..86400>[&bulb=<1..BULB_MAX_SECONDS>]
     * or burst: &burst=1[&download=1], interval = start to start */
    char value[16];
    int count = 0, bulb = 0, burst = 0, download = 0;
    long interval_ms = 0;

    if (mg_http_get_var(&hm->query, "count", value, sizeof(value)) > 0)
      count = atoi(value);
    if (mg_http_get_var(&hm->query, "interval", value, sizeof(value)) > 0)
      interval_ms = parse_seconds_ms(value);
    if (mg_http_get_var(&hm->query, "bulb", value, sizeof(value)) > 0)
      bulb = atoi(value);
    if (mg_http_get_var(&hm->query, "burst", value, sizeof(value)) > 0)
      burst = atoi(value) != 0;
    if (mg_http_get_var(&hm->query, "download", value, sizeof(value)) > 0)
      download = atoi(value) != 0;

    if (burst && bulb > 0)
    {
      mg_http_reply(c, 400, content_type_application_json,
                    "{\"error_message\":\"burst and bulb cannot be combined\",\"return_code\":%d}\n",
                    GP_ERROR_BAD_PARAMETERS);
    }
    else if (count < 1 || count > 9999 || interval_ms < 0 || interval_ms > 86400000L || bulb < 0 || bulb > BULB_MAX_SECONDS)
    {
      mg_http_reply(c, 400, content_type_application_json,
                    "{\"error_message\":\"count 1..9999, interval 0..86400 s, bulb 0..%d s\",\"return_code\":%d}\n",
                    BULB_MAX_SECONDS, GP_ERROR_BAD_PARAMETERS);
    }
    else if (camera_busy(c, TRUE))
    {
    }
    else if (bulb > 0 && !bulb_mode_active())
    {
      mg_http_reply(c, 409, content_type_application_json,
                    "{\"error_message\":\"shutter speed is not set to Bulb (mode M)\",\"return_code\":%d}\n",
                    GP_ERROR_BAD_PARAMETERS);
    }
    else
    {
      http_200(c, seq_start(count, interval_ms, bulb, burst, download));
    }
  }

  else if (http_match_uri(hm, "/api/sequence/stop"))
  {
    seq_stop();
    MG_HTTP_CHUNK_START;
    seq_print_status(c);
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/sequence/status"))
  {
    MG_HTTP_CHUNK_START;
    seq_print_status(c);
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/trigger-capture"))
  {
    /* optional ?timeout=<ms>: max. time to wait for the new files (default 10s) */
    char value[16];
    long timeout_ms = 10000;
    if (mg_http_get_var(&hm->query, "timeout", value, sizeof(value)) > 0)
    {
      timeout_ms = atol(value);
      if (timeout_ms < 0)
        timeout_ms = 0;
      if (timeout_ms > 60000)
        timeout_ms = 60000;
    }
    if (!camera_busy(c, TRUE))
      job_start_trigger(c, timeout_ms); /* response is finished by job_step() */
  }

  else if (http_match_uri(hm, "/api/shutter/half-press"))
  {
    if (!camera_busy(c, FALSE))
      http_200(c, shutter_half_press());
  }

  /* /api/shutter/press: alias for full-press (server 0.0.16)
   * optional ?max_seconds=<n>: automatic release after n seconds
   * (default SHUTTER_MAX_HOLD_DEFAULT), in case the client is gone */

  else if (http_match_uri(hm, "/api/shutter/full-press") || http_match_uri(hm, "/api/shutter/press"))
  {
    char value[16];
    long max_hold_s = 0;
    if (mg_http_get_var(&hm->query, "max_seconds", value, sizeof(value)) > 0)
      max_hold_s = atol(value);
    if (!camera_busy(c, FALSE))
      http_200(c, shutter_full_press(max_hold_s));
  }

  else if (http_match_uri(hm, "/api/shutter/state"))
  {
    static const char *names[] = {"released", "half", "full"};
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{\"state\":\"%s\",\"return_code\":0}\n", names[shutter_get_state()]);
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/shutter/release"))
  {
    if (!camera_busy(c, FALSE))
      job_start_release(c); /* after a full press the job collects the files */
  }

  else if (http_match_uri(hm, "/api/capture-bulb"))
  {
    /* long exposure: ?seconds=<1..BULB_MAX_SECONDS>, needs shutter speed "Bulb" (mode M) */
    char value[16];
    int seconds = 0;
    if (mg_http_get_var(&hm->query, "seconds", value, sizeof(value)) > 0)
      seconds = atoi(value);

    if (seconds < 1 || seconds > BULB_MAX_SECONDS)
    {
      mg_http_reply(c, 400, content_type_application_json,
                    "{\"images\":[],\"error_message\":\"seconds must be 1..%d\",\"return_code\":%d}\n",
                    BULB_MAX_SECONDS, GP_ERROR_BAD_PARAMETERS);
    }
    else if (camera_busy(c, TRUE))
    {
    }
    else if (!bulb_mode_active())
    {
      mg_http_reply(c, 409, content_type_application_json,
                    "{\"images\":[],\"error_message\":\"shutter speed is not set to Bulb (mode M)\",\"return_code\":%d}\n",
                    GP_ERROR_BAD_PARAMETERS);
    }
    else
    {
      job_start_bulb(c, seconds); /* the exposure runs in the main loop */
    }
  }

  else if (http_match_uri(hm, "/api/capture-image"))
  {
    if (camera_busy(c, TRUE))
      return TRUE;
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{ \"images\":[");
    capture_response_end(c, capture_generic(c, GP_CAPTURE_IMAGE, NULL, 0));
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/capture-image-download"))
  {
    if (camera_busy(c, TRUE))
      return TRUE;
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{ \"images\":[");
    capture_response_end(c, capture_generic(c, GP_CAPTURE_IMAGE, NULL, 1));
    MG_HTTP_CHUNK_END;
  }

  else
    return FALSE;

  return TRUE;
}
