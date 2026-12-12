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
 * api-preview.c - API calls: live view
 *
 * /api/show-preview (one image), /api/capture-movie (MJPEG stream, served
 * by stream.c), /api/preview/stop.
 */

#include "webapi-common.h"

/* /api/show-preview: one live view image as complete image/jpeg response;
 * on an error nothing is sent (the caller answers with the result) */
static int
show_preview(struct mg_connection *c)
{
  CameraFile *file;
  const char *data = NULL;
  unsigned long int size = 0;
  int ret;

  CR(gp_file_new(&file));
  ret = gp_camera_capture_preview(gp_params.camera, file, gp_params.context);
  if (ret == GP_OK)
    ret = gp_file_get_data_and_size(file, &data, &size);

  if (ret == GP_OK)
  {
    mg_printf(c, "HTTP/1.1 200 OK\r\n"
                 "Access-Control-Allow-Origin: *\r\n"
                 "Content-Length: %lu\r\n"
                 "Content-Type: image/jpeg\r\n\r\n",
              size);
    mg_send(c, data, size);
  }

  gp_file_unref(file); /* the data belongs to the file */
  return ret;
}

/* the preview calls; TRUE if hm was one of them (and is answered) */
int
api_preview(struct mg_connection *c, struct mg_http_message *hm)
{
  if (http_match_uri(hm, "/api/show-preview"))
  {
    if (camera_busy(c, TRUE))
      return TRUE;

    int ret = show_preview(c);

    if (ret != GP_OK)
    {
      http_200(c,ret);
    }
  }

  else if (http_match_uri(hm, "/api/preview/stop"))
  {
    /* end all capture-movie streams and the live view (mirror down);
     * the next capture-movie / show-preview starts the live view again */
    int closed = 0, ret;

    close_movie_streams(c->mgr, c, &closed);
    ret = set_config_action(&gp_params, "viewfinder", "0");

    MG_HTTP_CHUNK_START;
    mg_http_printf_chunk(c, "{\"streams_closed\":%d,\"return_code\":%d}\n", closed, ret);
    MG_HTTP_CHUNK_END;
  }

  else if (http_match_uri(hm, "/api/capture-movie"))
  {
    /* frames are sent by stream_movie_frames() from the main loop;
     * optional ?fps=<1..60>: max. frames per second (default: all) */
    struct movie_state *m = (struct movie_state *)c->data;
    char value[16];
    int fps = 0;

    if (mg_http_get_var(&hm->query, "fps", value, sizeof(value)) > 0)
      fps = atoi(value);
    memset(m, 0, sizeof(*m));
    m->tag = 'M';
    m->fps = (unsigned char)(fps < 0 ? 0 : (fps > 60 ? 60 : fps));

    mg_printf(c, "%s", "HTTP/1.1 200 OK\r\n"
                       "Access-Control-Allow-Origin: *\r\n"
                       "Cache-Control: no-cache\r\n"
                       "Pragma: no-cache\r\nExpires: Thu, 01 Dec 1994 16:00:00 GMT\r\n"
                       "Content-Type: multipart/x-mixed-replace; boundary=" MOVIE_BOUNDARY "\r\n\r\n");
  }

  else
    return FALSE;

  return TRUE;
}
