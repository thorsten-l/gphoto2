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
 * api-config.c - API calls: camera configuration
 *
 * /api/config/get-multi, /api/config/list, /api/config/list-all,
 * /api/config/get/..., /api/config/set/..., /api/config/set-index/...
 */

#include "webapi-common.h"

/* the config calls; TRUE if hm was one of them (and is answered) */
int
api_config(struct mg_connection *c, struct mg_http_message *hm)
{
  if (http_match_uri(hm, "/api/config/get-multi"))
  {
    /* ?paths=<path>,<path>,...: several config/get in one request */
    char paths[2048], *name, *next;
    int n = 0;

    paths[0] = 0;
    mg_http_get_var(&hm->query, "paths", paths, sizeof(paths));

    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{\"results\":[");
    for (name = paths; name != NULL && *name != 0; name = next)
    {
      next = strchr(name, ',');
      if (next != NULL)
        *next++ = 0;
      if (*name == 0)
        continue;
      mg_http_printf_chunk(c, "%s{ \"path\": \"%s\"", n++ > 0 ? "," : "", name);
      mg_http_printf_chunk(c, ",\"return_code\":%d}", camera_note_result(get_config_action(c, &gp_params, name)));
    }
    mg_http_printf_chunk(c, "],\"return_code\":%d}\n", n > 0 ? GP_OK : GP_ERROR_BAD_PARAMETERS);
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/config/list"))
  {
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{");
    mg_http_printf_chunk(c, "\"return_code\":%d}", camera_note_result(list_config_action(c, &gp_params)));
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/config/list-all"))
  {
    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{");
    mg_http_printf_chunk(c, "\"return_code\":%d}", camera_note_result(list_all_config_action(c, &gp_params)));
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/config/set-index/#"))
  {
    int ret = -1;

    if (hm->query.len >= 2 && hm->query.buf[1] == '=' && hm->uri.len >= 22)
    {
      char buffer[256];
      char index[4];
      strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 255));
      buffer[MIN((int)hm->uri.len, 255)] = 0;
      char *name = buffer + 21;

      if (camera_write_blocked(name))
      {
        printf("config: writing %s is blocked for this camera model (hangs it)\n", name);
        ret = GP_ERROR_NOT_SUPPORTED;
      }
      else if (mg_http_get_var(&hm->query, "i", index, sizeof(index)) > 0)
      {
        ret = set_config_index_action(&gp_params, name, index);
      }
    }
    http_200( c, ret );
  }

  else if (http_match_uri(hm, "/api/config/get/#"))
  {
    char buffer[256];
    strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 255));
    buffer[MIN((int)hm->uri.len, 255)] = 0;
    char *name = buffer + 15;

    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{ \"path\": \"%s\"", name);
    mg_http_printf_chunk(c, ",\"return_code\":%d}", camera_note_result(get_config_action(c, &gp_params, name)));
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/config/set/#"))
  {
    int ret = -1;
    if (hm->query.len >= 2 && hm->query.buf[1] == '=' && hm->uri.len >= 16)
    {
      char buffer[256];
      char value[1024];
      strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 255));
      buffer[MIN((int)hm->uri.len, 255)] = 0;
      char *name = buffer + 15;

      if (camera_write_blocked(name))
      {
        printf("config: writing %s is blocked for this camera model (hangs it)\n", name);
        ret = GP_ERROR_NOT_SUPPORTED;
      }
      /* >= 0: an empty value is allowed (clears a text setting) */
      else if (mg_http_get_var(&hm->query, "v", value, sizeof(value)) >= 0)
      {
        ret = set_config_action(&gp_params, name, value);
        /* the camera's date/time property now holds the value just set */
        if (ret == GP_OK && strstr(name, "datetime") != NULL)
          camera_clock_read_at = time(NULL);
      }
    }

    http_200( c, ret );
  }

  else
    return FALSE;

  return TRUE;
}
