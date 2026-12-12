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
 * webcfg.c - server settings and the config file
 *
 * $HOME/.gphoto/webapi.config: one "key=value" per line (server_url,
 * auth_enabled, auth_user, auth_password base64, html_root). Read before
 * the command line options are parsed, written when the server starts.
 */

#include "webapi-common.h"

WebAPIServerConfig webcfg;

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

/* ------------------------------------------------------------------
 * config file $HOME/.gphoto/webapi.config: one "key=value" per line
 * (server_url, auth_enabled, auth_user, auth_password base64, html_root).
 * Read before the command line options are parsed, written when the
 * server starts - so options given once are kept for the next start.
 */

/* remove trailing white space (in place) */
static char *rtrim(char *s)
{
  char *back = s + strlen(s);
  while (isspace(*--back))
    ;
  *(back + 1) = '\0';
  return s;
}

/* $HOME/.gphoto */
static void get_cfgfolder(char *cfgname)
{
  strcpy(cfgname, getenv("HOME"));
  strcat(cfgname, FILE_SEPARATOR);
  strcat(cfgname, CFG_FOLDER);
}

/* $HOME/.gphoto/webapi.config */
static void get_cfgname(char *cfgname)
{
  get_cfgfolder(cfgname);
  strcat(cfgname, FILE_SEPARATOR);
  strcat(cfgname, CFG_FILENAME);
}

/* write the settings in config file format to out */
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

/* write $HOME/.gphoto/webapi.config (creates $HOME/.gphoto) */
void webcfg_write_config(void)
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

/* read $HOME/.gphoto/webapi.config if it exists; unknown keys are ignored */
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
