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
 * http.c - HTTP response helpers
 *
 * URI matching, the chunked JSON response header and content types,
 * http_200(), camera_busy() (409 answer) and parse_seconds_ms()
 * (locale independent number parsing of query values).
 */

#include "webapi-common.h"

/* http_match_uri() was removed in mongoose 7.14; mg_match() uses the same glob syntax */
bool
http_match_uri(const struct mg_http_message *hm, const char *glob)
{
  return mg_match(hm->uri, mg_str(glob), NULL);
}

const char *http_chunked_header = "HTTP/1.1 200 OK\r\n"
                                         "Access-Control-Allow-Origin: *\r\n"
                                         "Content-Type: application/json\r\n"
                                         "Transfer-Encoding: chunked\r\n\r\n";

const char *content_type_application_json = "Content-Type: application/json\r\n"
                                                   "Access-Control-Allow-Origin: *\r\n";
const char *content_type_text_html = "Content-Type: text/html\r\n";

/* complete response { "return_code": ret } (HTTP 200, also for errors:
 * the gphoto2 result is in return_code) */
void
http_200(struct mg_connection *c, int ret)
{
  camera_note_result(ret);
  MG_HTTP_CHUNK_START;
  mg_http_printf_chunk(c, "{\"return_code\": %d}", ret );
  MG_HTTP_CHUNK_END;
}


/*
 * A long running job (bulb exposure, waiting for the files of a capture) or
 * an open shutter (full press) blocks the camera for other captures:
 * answer 409 with GP_ERROR_CAMERA_BUSY.
 */
int
camera_busy(struct mg_connection *c, int shutter_open_too)
{
  const char *why = NULL;

  if (seq_active())
    why = "a sequence is running";
  else if (job_active())
    why = "another capture is running";
  else if (shutter_open_too && shutter_get_state() == SHUTTER_STATE_FULL)
    why = "the shutter is pressed (full press), release it first";

  if (why == NULL)
    return FALSE;

  mg_http_reply(c, 409, content_type_application_json,
                "{\"images\":[],\"error_message\":\"camera busy: %s\",\"return_code\":%d}\n",
                why, GP_ERROR_CAMERA_BUSY);
  return TRUE;
}

/* "1.5" -> 1500: seconds with an optional fraction, independent of the
 * locale (atof() expects a decimal comma in e.g. a German locale);
 * -1 if invalid */
long
parse_seconds_ms(const char *value)
{
  long ms = 0, scale = 100;
  const char *v = value;

  if (*v < '0' || *v > '9')
    return -1;
  for (; *v >= '0' && *v <= '9'; v++)
  {
    ms = ms * 10 + (*v - '0');
    if (ms > 100000000L)
      return -1;
  }
  ms *= 1000;
  if (*v == '.' || *v == ',')
  {
    for (v++; *v >= '0' && *v <= '9'; v++, scale /= 10)
      ms += (*v - '0') * scale;
  }
  return *v == 0 ? ms : -1;
}
