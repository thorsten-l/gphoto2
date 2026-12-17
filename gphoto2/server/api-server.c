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
 * api-server.c - API calls: server and camera information
 *
 * /api/auth/token, /api/camera/status, /api/version, /api/server/info,
 * /api/server/shutdown, /api/auto-detect.
 */

#include "webapi-common.h"

/* /api/version (and "/" without --html-root): the server version and the
 * versions of gphoto2, libgphoto2, libgphoto2_port and mongoose */
int
server_http_version(struct mg_connection *c)
{
  MG_HTTP_CHUNK_START;
  JSON_PRINTF(c, "{ \"result\": [");
  JSON_PRINTF(c, "{ \"name\": \"webapi_server\", \"version\": \"%s\"}", WEBAPI_SERVER_VERSION);

  int n;

  for (n = 0; module_versions[n].name != NULL; n++)
  {
    int i;
    const char **v = NULL;
    char *name = module_versions[n].name;
    GPVersionFunc func = module_versions[n].version_func;
    CHECK_NULL(name);
    CHECK_NULL(func);
    v = func(GP_VERSION_SHORT);
    CHECK_NULL(v);
    CHECK_NULL(v[0]);

    mg_http_printf_chunk(c, ", { \"name\": \"%s\", \"version\": \"%s\", \"libs\": \"", name, v[0]);

    for (i = 1; v[i] != NULL; i++)
    {
      if (v[i + 1] != NULL)
        mg_http_printf_chunk(c, "%s, ", v[i]);
      else
        mg_http_printf_chunk(c, "%s", v[i]);
    }

    mg_http_printf_chunk(c, "\"}");
  }

  mg_http_printf_chunk(c, "]}\n");
  MG_HTTP_CHUNK_END;
  return 0;
}

/* the server calls; TRUE if hm was one of them (and is answered) */
int
api_server(struct mg_connection *c, struct mg_http_message *hm)
{
  if (http_match_uri(hm, "/api/auth/token"))
  {
    /* auth enabled: the session token; disabled: no token needed */
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{\"auth_enabled\":%s,\"token\":\"%s\",\"return_code\":0}\n",
                         webcfg.auth_enabled ? "true" : "false",
                         webcfg.auth_enabled ? auth_token : "");
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/camera/reconnect"))
  {
    int r;

    if (camera_busy(c, TRUE))
      return TRUE;
    if (shutter_get_state() != SHUTTER_STATE_RELEASED)
    {
      mg_http_reply(c, 409, content_type_application_json,
                    "{\"error_message\":\"camera busy: the shutter is pressed\",\"return_code\":%d}\n",
                    GP_ERROR_CAMERA_BUSY);
      return TRUE;
    }
    close_movie_streams(c->mgr, NULL, NULL);
    r = camera_reconnect();

    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{");
    camera_print_info(c);
    mg_http_printf_chunk(c, ",\"return_code\":%d}\n", r);
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/camera/status"))
  {
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{");
    camera_print_info(c);
    mg_http_printf_chunk(c, ",\"return_code\":0}\n");
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/version"))
  {
    server_http_version(c);
  }

  else if (http_match_uri(hm, "/api/server/info"))
  {
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{");
    host_print_info(c);
    mg_http_printf_chunk(c, ",\"return_code\":0}\n");
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/server/shutdown"))
  {
    http_200(c,0);
    webcfg.server_done = TRUE;
  }

  else if (http_match_uri(hm, "/api/auto-detect"))
  {
    MG_HTTP_CHUNK_START;
    auto_detect_action(c, &gp_params);
    MG_HTTP_CHUNK_END;
  }

  else
    return FALSE;

  return TRUE;
}
