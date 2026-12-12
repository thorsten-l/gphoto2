/*
 * Copyright 2022 Thorsten Ludewig <t.ludewig@gmail.com>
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

#define _DARWIN_C_SOURCE
#define _GNU_SOURCE

// this is definition not really nessesary, it is to tell
// intellisense (VScode) that GPHOTO2_WEBAPI is allways defined only.
// so we get less warnings within VScode
#ifndef GPHOTO2_WEBAPI
#define GPHOTO2_WEBAPI
#endif

#include "config.h"
#include "actions.h"
#include "globals.h"
#include "i18n.h"
#include "gphoto2-webapi.h"
#include "server.h"
#include "mongoose.h"
#include "version.h"

#include <ctype.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#define CR(result)      \
  {                     \
    int __r = (result); \
    if (__r < 0)        \
      return __r;       \
  }

#define CHECK_NULL(x) \
  {                   \
    if (x == NULL)    \
    {                 \
      return (-1);    \
    }                 \
  }

#define CHECK(result) \
  {                   \
    int r = (result); \
    if (r < 0)        \
      return (r);     \
  }
#define CL(result, list)  \
  {                       \
    int r = (result);     \
    if (r < 0)            \
    {                     \
      gp_list_free(list); \
      return (r);         \
    }                     \
  }

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

#if MG_ARCH == MG_ARCH_WIN32 && MG_ENABLE_WINSOCK
#define MG_SOCK_ERRNO WSAGetLastError()
#ifndef SO_EXCLUSIVEADDRUSE
#define SO_EXCLUSIVEADDRUSE ((int)(~SO_REUSEADDR))
#pragma comment(lib, "ws2_32.lib")
#endif
#elif MG_ARCH == MG_ARCH_FREERTOS_TCP
#define MG_SOCK_ERRNO errno
typedef Socket_t SOCKET;
#define INVALID_SOCKET FREERTOS_INVALID_SOCKET
#elif MG_ARCH == MG_ARCH_TIRTOS
#define MG_SOCK_ERRNO errno
#define closesocket(x) close(x)
#else
#define MG_SOCK_ERRNO errno
#ifndef closesocket
#define closesocket(x) close(x)
#endif
#define INVALID_SOCKET (-1)
typedef int SOCKET;
#endif

#define FD(c_) ((SOCKET)(size_t)(c_)->fd)

/* http_match_uri() was removed in mongoose 7.14; mg_match() uses the same glob syntax */
static bool
http_match_uri(const struct mg_http_message *hm, const char *glob)
{
  return mg_match(hm->uri, mg_str(glob), NULL);
}

//////////////////////////////////////////////////////////////////////////////////////

WebAPIServerConfig webcfg;

static GPParams *p = NULL;
static const char *s_http_addr = "http://0.0.0.0:8866";

static const char *http_chunked_header = "HTTP/1.1 200 OK\r\n"
                                         "Access-Control-Allow-Origin: *\r\n"
                                         "Content-Type: application/json\r\n"
                                         "Transfer-Encoding: chunked\r\n\r\n";

static const char *content_type_application_json = "Content-Type: application/json\r\n"
                                                   "Access-Control-Allow-Origin: *\r\n";
static const char *content_type_text_html = "Content-Type: text/html\r\n";

#define MG_HTTP_CHUNK_START mg_printf(c, http_chunked_header)
#define MG_HTTP_CHUNK_END mg_http_printf_chunk(c, "")

/* browsers may give up on a request whose response body stays incomplete
 * for ~5 minutes */
#define BULB_MAX_SECONDS 240


static void
http_200(struct mg_connection *c, int ret)
{
  MG_HTTP_CHUNK_START;
  mg_http_printf_chunk(c, "{\"return_code\": %d}", ret );
  MG_HTTP_CHUNK_END;
}


/*
 * A long running job (bulb exposure, waiting for the files of a capture) or
 * an open shutter (full press) blocks the camera for other captures:
 * answer 409 with GP_ERROR_CAMERA_BUSY.
 */
static int
camera_busy(struct mg_connection *c, int shutter_open_too)
{
  const char *why = NULL;

  if (job_active())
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

static int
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

static int list_files(struct mg_connection *c, const char *path)
{
  CameraList *list;
  const char *name;

  CHECK(gp_list_new(&list));
  CL(gp_camera_folder_list_folders(p->camera, path, list, p->context), list);

  JSON_PRINTF(c, "\"path\":\"%s\",\"files\":[", path);

  int sizeD = gp_list_count(list);
  for (int i = 0; i < sizeD; i++)
  {
    CL(gp_list_get_name(list, i, &name), list);
    JSON_PRINTF(c, "%s{ \"name\":\"%s\",\"isFolder\": true }", (i > 0) ? "," : "", name);
  }

  CL(gp_camera_folder_list_files(p->camera, path, list, p->context), list);

  int sizeF = gp_list_count(list);
  for (int i = 0; i < sizeF; i++)
  {
    CL(gp_list_get_name(list, i, &name), list);
    JSON_PRINTF(c, "%s{ \"name\":\"%s\",\"isFolder\": false }", (i > 0) ? "," : "", name);
  }

  JSON_PRINTF(c, "],");
  JSON_PRINTF(c, "\"entries\":%d,", sizeD + sizeF);

  gp_list_free(list);
  return GP_OK;
}

static int
show_preview(struct mg_connection *c)
{
  CameraFile *file;
  const char *data = NULL;
  unsigned long int size = 0;
  int ret;

  CR(gp_file_new(&file));
  ret = gp_camera_capture_preview(p->camera, file, p->context);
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
#define MOVIE_BOUNDARY "gphoto2webapi"
/* do not queue more than this per connection (slow client: skip frames) */
#define MOVIE_MAX_QUEUED (512 * 1024)
/* close the streams after this many failed frames in a row (~5 s) */
#define MOVIE_MAX_ERRORS 25

static void close_movie_streams(struct mg_mgr *mgr, struct mg_connection *except, int *closed)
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
static int stream_movie_frames(struct mg_mgr *mgr)
{
  static CameraFile *file = NULL;
  static int errors = 0;
  struct mg_connection *c;
  const char *data = NULL;
  unsigned long int size = 0;
  int streams = 0, ready = 0;

  for (c = mgr->conns; c != NULL; c = c->next)
  {
    if (c->data[0] == 'M' && !c->is_closing && !c->is_draining)
    {
      streams++;
      if (c->send.len < MOVIE_MAX_QUEUED)
        ready++;
    }
  }

  if (ready == 0)
    return streams;

  if (job_active() || shutter_get_state() == SHUTTER_STATE_FULL)
    return 0;

  if (file == NULL && gp_file_new(&file) != GP_OK)
    return -1;

  if (gp_camera_capture_preview(p->camera, file, p->context) != GP_OK ||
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

  for (c = mgr->conns; c != NULL; c = c->next)
  {
    if (c->data[0] == 'M' && !c->is_closing && !c->is_draining && c->send.len < MOVIE_MAX_QUEUED)
    {
      mg_printf(c, "--" MOVIE_BOUNDARY "\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n", size);
      mg_send(c, data, size);
      mg_send(c, "\r\n", 2);
    }
  }

  return streams;
}

static void
handle_event(struct mg_connection *c, int ev, void *ev_data)
{
  if (ev == MG_EV_HTTP_MSG)
  {
    struct mg_http_message *hm = (struct mg_http_message *)ev_data;

    if ( webcfg.html_root[0] == 0 && http_match_uri(hm, "/"))
    {
      server_http_version(c);
      return;
    }

    if (webcfg.auth_enabled)
    {
      char remote_user[WEBCFG_STR_LEN + 1], password[WEBCFG_STR_LEN + 1];
      remote_user[0] = 0;
      password[0] = 0;

      mg_http_creds(hm, remote_user, sizeof(remote_user), password, sizeof(password));

      if (http_match_uri(hm, "/api/#"))
      {
        if (remote_user[0] == 0 || strncmp(remote_user, webcfg.auth_user, WEBCFG_STR_LEN) != 0 || password[0] == 0 || strncmp(password, webcfg.auth_password, WEBCFG_STR_LEN) != 0)
        {
          mg_printf(c, "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"gphoto2-webapi\"\r\nContent-Length: 0\r\n\r\n");
          return;
        }
      }
    }

    if (http_match_uri(hm, "/api/version"))
    {
      server_http_version(c);
    }

    else if (http_match_uri(hm, "/api/server/shutdown"))
    {
      http_200(c,0);
      webcfg.server_done = TRUE;
    }

    else if (http_match_uri(hm, "/api/auto-detect"))
    {
      MG_HTTP_CHUNK_START;
      auto_detect_action(c, p);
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

    else if (http_match_uri(hm, "/api/show-preview"))
    {
      if (camera_busy(c, TRUE))
        return;

      int ret = show_preview(c);

      if (ret != GP_OK)
      {
        http_200(c,ret);
      }
    }

    else if (http_match_uri(hm, "/api/config/list"))
    {
      MG_HTTP_CHUNK_START;
      mg_http_printf_chunk(c, "{");
      mg_http_printf_chunk(c, "\"return_code\":%d}", list_config_action(c, p));
      MG_HTTP_CHUNK_END;
    }

    else if (http_match_uri(hm, "/api/config/list-all"))
    {
      MG_HTTP_CHUNK_START;
      mg_http_printf_chunk(c, "{");
      mg_http_printf_chunk(c, "\"return_code\":%d}", list_all_config_action(c, p));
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

        if (mg_http_get_var(&hm->query, "i", index, sizeof(index)) > 0)
        {
          ret = set_config_index_action(p, name, index);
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
      mg_http_printf_chunk(c, ",\"return_code\":%d}", get_config_action(c, p, name));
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

        if (mg_http_get_var(&hm->query, "v", value, sizeof(value)) > 0)
        {
          ret = set_config_action(p, name, value);
        }
      }

      http_200( c, ret );
    }

    else if (http_match_uri(hm, "/api/capture-image"))
    {
      if (camera_busy(c, TRUE))
        return;
      MG_HTTP_CHUNK_START;
      mg_http_printf_chunk(c, "{ \"images\":[");
      mg_http_printf_chunk(c, "],\"return_code\":%d}\n", capture_generic(c, GP_CAPTURE_IMAGE, NULL, 0));
      MG_HTTP_CHUNK_END;
    }

    else if (http_match_uri(hm, "/api/capture-image-download"))
    {
      if (camera_busy(c, TRUE))
        return;
      MG_HTTP_CHUNK_START;
      mg_http_printf_chunk(c, "{ \"images\":[");
      mg_http_printf_chunk(c, "],\"return_code\":%d}\n", capture_generic(c, GP_CAPTURE_IMAGE, NULL, 1));
      MG_HTTP_CHUNK_END;
    }

    else if (http_match_uri(hm, "/api/preview/stop"))
    {
      /* end all capture-movie streams and the live view (mirror down);
       * the next capture-movie / show-preview starts the live view again */
      int closed = 0, ret;

      close_movie_streams(c->mgr, c, &closed);
      ret = set_config_action(p, "viewfinder", "0");

      MG_HTTP_CHUNK_START;
      mg_http_printf_chunk(c, "{\"streams_closed\":%d,\"return_code\":%d}\n", closed, ret);
      MG_HTTP_CHUNK_END;
    }

    else if (http_match_uri(hm, "/api/capture-movie"))
    {
      /* frames are sent by stream_movie_frames() from the main loop */
      c->data[0] = 'M';

      mg_printf(c, "%s", "HTTP/1.1 200 OK\r\n"
                         "Access-Control-Allow-Origin: *\r\n"
                         "Cache-Control: no-cache\r\n"
                         "Pragma: no-cache\r\nExpires: Thu, 01 Dec 1994 16:00:00 GMT\r\n"
                         "Content-Type: multipart/x-mixed-replace; boundary=" MOVIE_BOUNDARY "\r\n\r\n");
    }

    else if (http_match_uri(hm, "/api/file/get/#"))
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
          mg_http_printf_chunk(c, "\"return_code\":%d}\n", delete_file_action(p, folder, filename));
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
          mg_http_printf_chunk(c, "\"return_code\":%d}\n", print_exif_action(c, p, newfolder, newfilename));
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

    else if ( strlen(webcfg.html_root) > 0 )
    {
      struct mg_http_serve_opts opts = {.root_dir = webcfg.html_root};
      mg_http_serve_dir(c, ev_data, &opts);
    }

    else
    {
      mg_http_reply(c, 404, content_type_text_html, "<html><head><title>404</title></head><body><h1>Error: 404</h1>Page not found.</body></html>");
    }
  }

/* for debugging only
  else if (ev == MG_EV_CLOSE)
  {
    printf("MG_EV_CLOSE connection label = %c (%d)\n", c->data[0], c->data[0]);
  }
*/
}

/*
 * Since mongoose 7.14 c->pfn_data marks "response in progress": while it is
 * set, mongoose does not parse the next request on a keep-alive connection.
 * Only mongoose's own reply functions clear it, but several handlers write
 * their response by hand (mg_printf/mg_send, e.g. file/get, show-preview,
 * 401). Every handler completes its response synchronously, so mark it done
 * here - except for the capture-movie stream ('M'), which keeps the
 * connection, and the response of a job ('J', see job_step()). Without this the browser's keep-alive connections hang.
 */
static void
fn(struct mg_connection *c, int ev, void *ev_data)
{
  handle_event(c, ev, ev_data);

  /* 'M': capture-movie stream, 'J': response of a running job
   * (finished by job_step() - its last chunk clears pfn_data) */
  if (ev == MG_EV_HTTP_MSG && c->data[0] != 'M' && c->data[0] != 'J')
  {
    c->pfn_data = NULL;
  }
}

#ifdef _WIN32
#define FILE_SEPARATOR "\\"
#else
#define FILE_SEPARATOR "/"
#endif

#define CFG_FOLDER ".gphoto"
#define CFG_FILENAME "webapi.config"
#define CFG_SERVER_URL "server_url="
#define CFG_AUTH_ENABLED "auth_enabled="
#define CFG_AUTH_USER "auth_user="
#define CFG_AUTH_PASSWORD "auth_password="
#define CFG_HTML_ROOT "html_root="
#define ISIZEOF(x) ((int)sizeof(x) - 1)

static char *rtrim(char *s)
{
  char *back = s + strlen(s);
  while (isspace(*--back))
    ;
  *(back + 1) = '\0';
  return s;
}

static void get_cfgfolder(char *cfgname)
{
  strcpy(cfgname, getenv("HOME"));
  strcat(cfgname, FILE_SEPARATOR);
  strcat(cfgname, CFG_FOLDER);
}

static void get_cfgname(char *cfgname)
{
  get_cfgfolder(cfgname);
  strcat(cfgname, FILE_SEPARATOR);
  strcat(cfgname, CFG_FILENAME);
}

static void webcfg_print_config(FILE *out)
{
  char cfgbuffer[256];
  mg_base64_encode((const unsigned char *)webcfg.auth_password, strlen(webcfg.auth_password), cfgbuffer, sizeof(cfgbuffer));
  fprintf(out, CFG_SERVER_URL "%s\n", webcfg.server_url);
  fprintf(out, CFG_AUTH_ENABLED "%s\n", webcfg.auth_enabled ? "true" : "false");
  fprintf(out, CFG_AUTH_USER "%s\n", webcfg.auth_user);
  fprintf(out, CFG_AUTH_PASSWORD "%s\n", cfgbuffer);
  fprintf(out, CFG_HTML_ROOT "%s\n", webcfg.html_root);
}

static void webcfg_write_config()
{
  char cfgname[256];
  get_cfgfolder(cfgname);
  mkdir(cfgname, 0755);
  get_cfgname(cfgname);
  FILE *cfgfile = fopen(cfgname, "w");
  if (cfgfile == NULL)
  {
    fprintf(stderr, "ERROR: Can not write %s file.", cfgname);
    return;
  }
  webcfg_print_config(cfgfile);
  fclose(cfgfile);
}

static void webcfg_read_config()
{
  char cfgname[256];
  char cfgbuffer[256];
  char *line = NULL;
  size_t len = 0;
  ssize_t read;

  get_cfgname(cfgname);
  FILE *cfgfile = fopen(cfgname, "r");

  if (cfgfile == NULL)
    return;

  while ((read = getline(&line, &len, cfgfile)) != -1)
  {
    rtrim(line);

    if (strncmp(CFG_SERVER_URL, line, ISIZEOF(CFG_SERVER_URL)) == 0)
    {
      strcpy(webcfg.server_url, line + ISIZEOF(CFG_SERVER_URL));
      continue;
    }

    if (strncmp(CFG_AUTH_ENABLED, line, ISIZEOF(CFG_AUTH_ENABLED)) == 0)
    {
      if (strcmp("true", line + ISIZEOF(CFG_AUTH_ENABLED)) == 0)
      {
        webcfg.auth_enabled = true;
      }
      continue;
    }

    if (strncmp(CFG_AUTH_USER, line, ISIZEOF(CFG_AUTH_USER)) == 0)
    {
      strcpy(webcfg.auth_user, line + ISIZEOF(CFG_AUTH_USER));
      continue;
    }

    if (strncmp(CFG_AUTH_PASSWORD, line, ISIZEOF(CFG_AUTH_PASSWORD)) == 0)
    {
      strcpy(cfgbuffer, line + ISIZEOF(CFG_AUTH_PASSWORD));
      mg_base64_decode( cfgbuffer, strlen(cfgbuffer), webcfg.auth_password, sizeof(webcfg.auth_password));
      continue;
    }

    if (strncmp(CFG_HTML_ROOT, line, ISIZEOF(CFG_HTML_ROOT)) == 0)
    {
      strcpy(webcfg.html_root, line + ISIZEOF(CFG_HTML_ROOT));
      continue;
    }
  }

  free(line);
  fclose(cfgfile);
}

void webapi_server_initialize()
{
  webcfg.server_url[0] = 0;
  webcfg.auth_enabled = FALSE;
  webcfg.auth_user[0] = 0;
  webcfg.auth_password[0] = 0;
  webcfg.html_root[0] = 0;
  webcfg.server_done = FALSE;
  webcfg_read_config();
}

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

int webapi_server(GPParams *params)
{
  struct mg_mgr mgr;

  p = params;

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

  int streams = 0;
  do
  {
    /* a job does its own waiting (max. 50 ms per step); poll quickly while a
     * capture-movie stream is open (a live view frame takes ~30 ms anyway),
     * slow down after a camera error */
    mg_mgr_poll(&mgr, job_active() ? 0 : (streams > 0 ? 1 : (streams < 0 ? 200 : 1000)));
    job_step();
    streams = stream_movie_frames(&mgr);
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
