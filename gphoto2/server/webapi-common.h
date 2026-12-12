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
 * webapi-common.h - included first by every .c file of gphoto2-webapi
 *
 * System, libgphoto2, gphoto2 and mongoose headers, the small helper
 * macros and the globals of the main program. The functions are declared
 * in gphoto2-webapi.h (camera side) and server.h (HTTP side), which are
 * included here too.
 */

#ifndef GPHOTO2_WEBAPI_COMMON_H
#define GPHOTO2_WEBAPI_COMMON_H

#define _DARWIN_C_SOURCE
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/* tells editors / IntelliSense that this code is built with GPHOTO2_WEBAPI */
#ifndef GPHOTO2_WEBAPI
#define GPHOTO2_WEBAPI
#endif

#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <utime.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#ifdef HAVE_PTHREAD
#include <pthread.h>
#endif

#include <gphoto2/gphoto2-port-info-list.h>
#include <gphoto2/gphoto2-port-log.h>
#include <gphoto2/gphoto2-setting.h>

#include "actions.h"
#include "foreach.h"
#include "globals.h"
#include "gp-params.h"
#include "i18n.h"
#include "range.h"
#include "version.h"

#include "mongoose.h"

#include "gphoto2-webapi.h"
#include "server.h"

/* return a negative result (error) at once */
#define CR(result)      \
  {                     \
    int __r = (result); \
    if (__r < 0)        \
      return __r;       \
  }

#define CHECK(result) \
  {                   \
    int r = (result); \
    if (r < 0)        \
      return (r);     \
  }

#define CHECK_NULL(x) \
  {                   \
    if (x == NULL)    \
    {                 \
      return (-1);    \
    }                 \
  }

/* like CHECK, frees the CameraList on an error */
#define CL(result, list)  \
  {                       \
    int r = (result);     \
    if (r < 0)            \
    {                     \
      gp_list_free(list); \
      return (r);         \
    }                     \
  }

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

#ifdef __GNUC__
#define __unused__ __attribute__((unused))
#else
#define __unused__
#endif

/* the camera, context, folder, flags, ... of the program (webapi-main.c);
 * the server uses gp_params.camera / gp_params.context */
extern GPParams gp_params;

#endif /* !defined(GPHOTO2_WEBAPI_COMMON_H) */
