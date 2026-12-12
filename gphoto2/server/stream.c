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
 * stream.c - capture-movie MJPEG streams
 *
 * The streams are served from the main loop: stream_movie_frames() captures
 * one live view frame and sends it to all open stream connections
 * (c->data[0] == 'M', struct movie_state), honoring their ?fps limit.
 */

#include "webapi-common.h"

/*
 * capture-movie: motion JPEG stream (multipart/x-mixed-replace)
 *
 * Streams are served from the server's main loop, not from threads: after
 * every mg_mgr_poll() one live view frame is captured and sent to all open
 * stream connections (c->data[0] == 'M'). So only one thread uses the
 * camera, closed connections simply disappear from mgr->conns, and other
 * API calls are handled between the frames.
 * (The former producer thread kept a pointer to the connection, which
 * mongoose frees on close: the thread never stopped and several threads
 * used the camera at the same time - the stream froze.)
 */

/* ms until the stream c wants its next frame (<= 0: now) */
static long
movie_due_ms(struct mg_connection *c, uint64_t now)
{
  struct movie_state *m = (struct movie_state *)c->data;

  if (m->fps == 0 || m->last_ms == 0)
    return 0;
  return (long)(m->last_ms + 1000 / m->fps) - (long)now;
}

/* ms until the next frame of any stream, for the main loop (-1: none) */
long movie_wait_ms = -1;

void close_movie_streams(struct mg_mgr *mgr, struct mg_connection *except, int *closed)
{
  struct mg_connection *s;

  for (s = mgr->conns; s != NULL; s = s->next)
  {
    if (s != except && s->data[0] == 'M' && !s->is_closing && !s->is_draining)
    {
      s->is_draining = 1; /* no more frames, close after sending */
      if (closed != NULL)
        (*closed)++;
    }
  }
}

/* returns the number of served stream connections, -1 on a camera error,
 * 0 while paused (job running or shutter open: no live view possible) */
int stream_movie_frames(struct mg_mgr *mgr)
{
  static CameraFile *file = NULL;
  static int errors = 0;
  struct mg_connection *c;
  const char *data = NULL;
  unsigned long int size = 0;
  int streams = 0, ready = 0;
  uint64_t now = mg_millis();

  movie_wait_ms = -1;
  for (c = mgr->conns; c != NULL; c = c->next)
  {
    if (c->data[0] == 'M' && !c->is_closing && !c->is_draining)
    {
      long due = movie_due_ms(c, now);
      streams++;
      if (c->send.len < MOVIE_MAX_QUEUED && due <= 0)
        ready++;
      else if (due > 0 && (movie_wait_ms < 0 || due < movie_wait_ms))
        movie_wait_ms = due;
    }
  }

  if (ready == 0)
    return streams;

  if (job_active() || seq_active() || shutter_get_state() == SHUTTER_STATE_FULL)
    return 0;

  if (file == NULL && gp_file_new(&file) != GP_OK)
    return -1;

  if (gp_camera_capture_preview(gp_params.camera, file, gp_params.context) != GP_OK ||
      gp_file_get_data_and_size(file, &data, &size) != GP_OK ||
      data == NULL || size == 0)
  {
    if (++errors >= MOVIE_MAX_ERRORS)
    {
      puts("capture-movie: no live view frames, closing the streams");
      fflush(stdout);
      close_movie_streams(mgr, NULL, NULL);
      errors = 0;
    }
    return -1;
  }
  errors = 0;

  now = mg_millis();
  for (c = mgr->conns; c != NULL; c = c->next)
  {
    if (c->data[0] == 'M' && !c->is_closing && !c->is_draining && c->send.len < MOVIE_MAX_QUEUED &&
        movie_due_ms(c, now) <= 0)
    {
      ((struct movie_state *)c->data)->last_ms = now;
      mg_printf(c, "--" MOVIE_BOUNDARY "\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n", size);
      mg_send(c, data, size);
      mg_send(c, "\r\n", 2);
    }
  }

  return streams;
}
