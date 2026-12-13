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
 * router.c - request routing
 *
 * handle_event(): CORS preflight, "/" (version without --html-root),
 * authentication of /api/..., then the api_* handlers of api-*.c, static
 * files of --html-root, 404. fn() wraps it for mongoose and marks every
 * answered request as complete (keep-alive, see there).
 */

#include "webapi-common.h"

/*
 * The request router: called by fn() for every mongoose event; handles
 * MG_EV_HTTP_MSG (a complete HTTP request).
 *
 * Order: CORS preflight (OPTIONS) -> "/" without web root -> authentication
 * of /api/... -> one "else if" per API call (see README_WEBAPI_SERVER.md)
 * -> static files of --html-root -> 404.
 *
 * Every handler must either complete its response here, or mark the
 * connection ('M' stream, 'J' job) and complete it later from the main
 * loop - see fn().
 */
static void
handle_event(struct mg_connection *c, int ev, void *ev_data)
{
  if (ev == MG_EV_HTTP_MSG)
  {
    struct mg_http_message *hm = (struct mg_http_message *)ev_data;

    /* CORS preflight: a browser asks before it sends "Authorization" */
    if (mg_strcmp(hm->method, mg_str("OPTIONS")) == 0)
    {
      mg_printf(c, "HTTP/1.1 204 No Content\r\n"
                   "Access-Control-Allow-Origin: *\r\n"
                   "Access-Control-Allow-Methods: GET, OPTIONS\r\n"
                   "Access-Control-Allow-Headers: Authorization\r\n"
                   "Access-Control-Max-Age: 86400\r\n"
                   "Content-Length: 0\r\n\r\n");
      return;
    }

    if ( webcfg.html_root[0] == 0 && http_match_uri(hm, "/"))
    {
      server_http_version(c);
      return;
    }

    if (webcfg.auth_enabled && http_match_uri(hm, "/api/#") && !auth_ok(hm))
    {
      const char *body = "{\"error_message\":\"authentication required\",\"return_code\":-1}\n";
      mg_printf(c, "HTTP/1.1 401 Unauthorized\r\n"
                   "WWW-Authenticate: Basic realm=\"gphoto2-webapi\"\r\n"
                   "Access-Control-Allow-Origin: *\r\n"
                   "Content-Type: application/json\r\n"
                   "Content-Length: %d\r\n\r\n%s", (int)strlen(body), body);
      return;
    }

    if (api_server(c, hm) || api_capture(c, hm) || api_preview(c, hm) ||
        api_config(c, hm) || api_file(c, hm))
    {
      /* answered by one of the api_* handlers */
    }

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
void
fn(struct mg_connection *c, int ev, void *ev_data)
{
  mg_event_handler_t pfn = c->pfn;

  handle_event(c, ev, ev_data);

  /* 'M': capture-movie stream, 'J': response of a running job
   * (finished by job_step() - its last chunk clears pfn_data).
   * A changed protocol handler means mongoose sends a file of the web root
   * (mg_http_serve_dir: pfn = static_cb, pfn_data = the open file); it
   * restores both when the file is sent, clearing pfn_data would crash. */
  if (ev == MG_EV_HTTP_MSG && c->data[0] != 'M' && c->data[0] != 'J' && c->pfn == pfn)
  {
    c->pfn_data = NULL;
  }
}
