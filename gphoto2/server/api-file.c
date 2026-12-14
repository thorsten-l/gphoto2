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
 * api-file.c - API calls: files on the camera
 *
 * /api/file/get/..., /api/file/download/..., /api/file/delete/...,
 * /api/file/list/..., /api/file/exif/...
 */

#include "webapi-common.h"

/* /api/file/list/<folder>: folders (isFolder true) and files of a camera
 * folder; prints the members "path", "files", "entries" of the JSON
 * object, the caller adds "return_code" */
static int list_files(struct mg_connection *c, const char *path)
{
  CameraList *list;
  const char *name;

  CHECK(gp_list_new(&list));
  CL(gp_camera_folder_list_folders(gp_params.camera, path, list, gp_params.context), list);

  JSON_PRINTF(c, "\"path\":\"%s\",\"files\":[", path);

  int sizeD = gp_list_count(list);
  for (int i = 0; i < sizeD; i++)
  {
    CL(gp_list_get_name(list, i, &name), list);
    JSON_PRINTF(c, "%s{ \"name\":\"%s\",\"isFolder\": true }", (i > 0) ? "," : "", name);
  }

  CL(gp_camera_folder_list_files(gp_params.camera, path, list, gp_params.context), list);

  int sizeF = gp_list_count(list);
  for (int i = 0; i < sizeF; i++)
  {
    CL(gp_list_get_name(list, i, &name), list);
    JSON_PRINTF(c, "%s{ \"name\":\"%s\",\"isFolder\": false }", (sizeD + i > 0) ? "," : "", name);
  }

  JSON_PRINTF(c, "],");
  JSON_PRINTF(c, "\"entries\":%d,", sizeD + sizeF);

  gp_list_free(list);
  return GP_OK;
}

/* the file calls; TRUE if hm was one of them (and is answered) */
int
api_file(struct mg_connection *c, struct mg_http_message *hm)
{
  if (http_match_uri(hm, "/api/file/get/#"))
  {
    if (hm->uri.len >= 14)
    {
      char buffer[256];
      strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 255));
      buffer[MIN((int)hm->uri.len, 255)] = 0;
      char *path = buffer + 13;
      if (get_file_http_common(c, path, GP_FILE_TYPE_NORMAL, FALSE ) != GP_OK)
      {
        mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
      }
    }
    else
    {
      mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
    }
  }

  else if (http_match_uri(hm, "/api/file/download/#"))
  {
    if (hm->uri.len >= 19)
    {
      char buffer[256];
      strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 255));
      buffer[MIN((int)hm->uri.len, 255)] = 0;
      char *path = buffer + 18;
      if (get_file_http_common(c, path, GP_FILE_TYPE_NORMAL, TRUE ) != GP_OK)
      {
        mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
      }
    }
    else
    {
      mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
    }
  }

  else if (http_match_uri(hm, "/api/file/delete/#"))
  {
    if (hm->uri.len >= 17)
    {
      char buffer[256];
      char *filename = NULL, *folder = NULL;

      strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 255));
      buffer[MIN((int)hm->uri.len, 255)] = 0;
      char *path = buffer + 16;

      char *lr = strrchr(path, '/');
      if (lr != NULL)
      {
        *lr = 0;
        folder = path;
        filename = lr + 1;
      }

      MG_HTTP_CHUNK_START;
      if (filename != NULL && strlen(filename) > 0)
      {
        mg_http_printf_chunk(c, "{");
        mg_http_printf_chunk(c, "\"return_code\":%d}\n", delete_file_action(&gp_params, folder, filename));
      }
      else
      {
        mg_http_printf_chunk(c, "{ \"return_code\": -1 }\n");
      }
      MG_HTTP_CHUNK_END;
    }
    else
    {
      mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
    }
  }

  else if (http_match_uri(hm, "/api/file/list/#"))
  {
    if (hm->uri.len >= 15) /* "/api/file/list/" = root folder */
    {
      char buffer[256]; /* room for the '/' appended below */
      strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 254));
      buffer[MIN((int)hm->uri.len, 254)] = 0;
      char *path = buffer + 14;
      char *lastChar = path + strlen(path) - 1;

      if (*lastChar != '/')
      {
        strcat(lastChar, "/");
      }

      MG_HTTP_CHUNK_START;
      mg_http_printf_chunk(c, "{");
      mg_http_printf_chunk(c, "\"return_code\":%d}\n", list_files(c, path));
      MG_HTTP_CHUNK_END;
    }
    else
    {
      mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
    }
  }

#ifdef HAVE_LIBEXIF
  else if (http_match_uri(hm, "/api/file/exif/#"))
  {
    if (hm->uri.len >= 15)
    {
      char *newfilename = NULL, *newfolder = NULL;

      char buffer[256];
      strncpy(buffer, hm->uri.buf, MIN((int)hm->uri.len, 255));
      buffer[MIN((int)hm->uri.len, 255)] = 0;
      char *path = buffer + 14;

      char *lr = strrchr(path, '/');
      if (lr != NULL)
      {
        *lr = 0;
        newfolder = path;
        newfilename = lr + 1;
      }

      if (newfilename != NULL && strlen(newfilename) > 0)
      {
        MG_HTTP_CHUNK_START;
        mg_http_printf_chunk(c, "{");
        mg_http_printf_chunk(c, "\"return_code\":%d}\n", print_exif_action(c, &gp_params, newfolder, newfilename));
        MG_HTTP_CHUNK_END;
      }
      else
      {
        mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
      }
    }
    else
    {
      mg_http_reply(c, 404, content_type_application_json, "{ \"error\":\"file not found\",\"return_code\":-1}\n");
    }
  }
#endif

  else
    return FALSE;

  return TRUE;
}
