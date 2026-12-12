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
 * auth.c - authentication of the /api calls
 *
 * HTTP Basic auth with auth_user/auth_password, or the session token of
 * /api/auth/token as "Authorization: Bearer <token>" or "?token=<token>".
 */

#include "webapi-common.h"

/*
 * Authentication (auth_enabled): every /api call needs HTTP Basic auth with
 * auth_user/auth_password, or the session token of /api/auth/token as
 * "Authorization: Bearer <token>" or as query parameter "token=<token>"
 * (for <img src> and links, which can not send a header). The token is
 * random and valid until the server stops.
 */
char auth_token[33];

void
auth_token_init(void)
{
  unsigned char r[16];
  int i;

  mg_random(r, sizeof(r));
  for (i = 0; i < 16; i++)
    snprintf(auth_token + 2 * i, 3, "%02x", r[i]);
}

/* constant time compare (does not tell how many characters matched) */
static int
secret_equal(const char *a, size_t alen, const char *b)
{
  size_t blen = strlen(b), i;
  unsigned char diff = (alen != blen);

  for (i = 0; i < alen; i++)
    diff |= (unsigned char)a[i] ^ (unsigned char)b[blen ? i % blen : 0];
  return blen > 0 && diff == 0;
}

int
auth_ok(struct mg_http_message *hm)
{
  char user[WEBCFG_STR_LEN + 1], pass[WEBCFG_STR_LEN + 1], token[64];
  struct mg_str *h = mg_http_get_header(hm, "Authorization");

  if (h != NULL && h->len > 7 && strncasecmp(h->buf, "Bearer ", 7) == 0)
    return secret_equal(h->buf + 7, h->len - 7, auth_token);

  if (mg_http_get_var(&hm->query, "token", token, sizeof(token)) > 0)
    return secret_equal(token, strlen(token), auth_token);

  user[0] = pass[0] = 0;
  mg_http_creds(hm, user, sizeof(user), pass, sizeof(pass));
  return secret_equal(user, strlen(user), webcfg.auth_user) &&
         secret_equal(pass, strlen(pass), webcfg.auth_password);
}
