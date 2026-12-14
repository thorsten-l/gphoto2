/*
 * Copyright 2002 Lutz Mueller <lutz@users.sourceforge.net>
 * Copyright 2004-2013 Marcus Meissner <marcus@jet.franken.de>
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
 * capture.c - capturing images and collecting the new files
 *
 * New files of a capture are announced by the camera as GP_EVENT_FILE_ADDED
 * events. drain_stale_events() drops old events before a capture,
 * collect_captured_files() waits for the new files and reports each one
 * with save_captured_file() as element of the "images" JSON array.
 * capture_generic() is the synchronous capture of capture-image(-download).
 * Also the time helpers used by the jobs (timediff_now(), ms_since(), ...).
 */

#include "webapi-common.h"

/* temp test function */
int trigger_capture(void)
{
  int result = gp_camera_trigger_capture(gp_params.camera, gp_params.context);
  if (result != GP_OK)
  {
    cli_error_print(_("Could not trigger capture."));
    return (result);
  }
  return GP_OK;
}

long
timediff_now(struct timeval *target)
{
  struct timeval now;

  gettimeofday(&now, NULL);
  return (target->tv_sec - now.tv_sec) * 1000 +
         (target->tv_usec - now.tv_usec) / 1000;
}

/*
 * Report one new file of a capture as element of the "images" JSON array:
 * { "info": { name, folder, path, mtime, size, [height, width,] type },
 *   "download": bool [, "local_folder", "keeping_file_on_camera"] }
 * filenumber 0 = first element (no leading comma).
 * download: save the file in the working directory of the server (like
 * the CLI) and delete it on the camera unless --keep is given.
 */
int
save_captured_file(struct mg_connection *c, CameraFilePath *path, int download, int filenumber )
{
  char *pathsep;
  static CameraFilePath last;
  int result = GP_OK;

  if (strcmp(path->folder, "/") == 0)
    pathsep = "";
  else
    pathsep = "/";

  CameraFileInfo info;
  CR(gp_camera_file_get_info(gp_params.camera, path->folder, path->name, &info, gp_params.context));

  JSON_PRINTF(c, "%s{\"info\":{", (filenumber==0) ? "" : "," );
  JSON_PRINTF(c, "\"name\": \"%s\",", path->name);
  JSON_PRINTF(c, "\"folder\": \"%s\",", path->folder);
  JSON_PRINTF(c, "\"path\": \"%s%s%s\",", path->folder, pathsep, path->name);
  JSON_PRINTF(c, "\"mtime\":%ld,", info.file.mtime);
  JSON_PRINTF(c, "\"size\":%ld,", info.file.size);
  if ( info.file.height > 0 ) JSON_PRINTF(c, "\"height\":%d,", info.file.height);
  if ( info.file.width > 0 ) JSON_PRINTF(c, "\"width\":%d,", info.file.width);
  JSON_PRINTF(c, "\"type\":\"%s\"\n", info.file.type);
  JSON_PRINTF(c, "},");
  JSON_PRINTF(c, "\"download\": %s", (download) ? "true" : "false");

  if (download)
  {
    char *cwd;
    if ((cwd = getcwd(NULL, 0)) != NULL)
    {
      JSON_PRINTF(c, ",\"local_folder\": \"%s\"", cwd);
      free(cwd);
    }

    if (strcmp(path->folder, last.folder))
    {
      memcpy(&last, path, sizeof(last));

      result = set_folder_action(&gp_params, path->folder);
      if (result != GP_OK)
      {
        cli_error_print(_("Could not set folder."));
        goto out; /* close the JSON element */
      }
    }

    result = get_file_common(c, path->name, GP_FILE_TYPE_NORMAL);

    if (result != GP_OK)
    {
      cli_error_print(_("Could not get image."));
      if (result == GP_ERROR_FILE_NOT_FOUND)
      {
        /* Buggy libcanon.so?
         * Can happen if this was the first capture after a
         * CF card format, or during a directory roll-over,
         * ie: CANON100 -> CANON101
         */
        cli_error_print(_("Buggy libcanon.so?"));
      }
      goto out; /* close the JSON element */
    }

    JSON_PRINTF(c, ",\"keeping_file_on_camera\": %s", (gp_params.flags & FLAGS_KEEP) ? "true" : "false");

    if (!(gp_params.flags & FLAGS_KEEP))
    {
      if (!(gp_params.flags & FLAGS_QUIET))
        printf(_("Deleting file %s%s%s on the camera\n"),
               path->folder, pathsep, path->name);

      result = delete_file_action(&gp_params, path->folder, path->name);
      if (result != GP_OK)
      {
        cli_error_print(_("Could not delete image."));
        goto out; /* close the JSON element */
      }
    }
  }

out:
  JSON_PRINTF( c, "}" );
  return result;
}

/* wait up to waittime ms for one camera event; a new file is reported
 * with save_captured_file() (CLI code, used by capture_generic's
 * interval / bulb options) */
static int
wait_and_handle_event(struct mg_connection *c, long waittime, CameraEventType *type, int download)
{
  int result;
  CameraEventType evtype;
  void *data;
  CameraFilePath *path;

  if (!type)
    type = &evtype;
  evtype = GP_EVENT_UNKNOWN;
  data = NULL;
  result = gp_camera_wait_for_event(gp_params.camera, waittime, type, &data, gp_params.context);
  if (result == GP_ERROR_NOT_SUPPORTED)
  {
    *type = GP_EVENT_TIMEOUT;
    usleep(waittime * 1000);
    return GP_OK;
  }
  if (result != GP_OK)
    return result;
  path = data;
  switch (*type)
  {
  case GP_EVENT_TIMEOUT:
    break;
  case GP_EVENT_CAPTURE_COMPLETE:
    break;
  case GP_EVENT_FOLDER_ADDED:
    if (!(gp_params.flags & FLAGS_QUIET))
      printf(_("Event FOLDER_ADDED %s/%s during wait, ignoring.\n"), path->folder, path->name);
    free(data);
    break;
  case GP_EVENT_FILE_CHANGED:
    //if (!(gp_params.flags & FLAGS_QUIET))
    //	printf(_("Event FILE_CHANGED %s/%s during wait, ignoring.\n"), path->folder, path->name);
    free(data);
    break;
  case GP_EVENT_FILE_ADDED:
  {
    result = save_captured_file(c, path, download, 1 );
    free(data);
    /* result will fall through to final return */
  }
    break;
  case GP_EVENT_UNKNOWN:
#if 0 /* too much spam for the common usage */
    printf (_("Event UNKNOWN %s during wait, ignoring.\n"), (char*)data);
#endif
    free(data);
    break;
  default:
    if (!(gp_params.flags & FLAGS_QUIET))
      printf(_("Unknown event type %d during bulb wait, ignoring.\n"), *type);
    break;
  }
  return result;
}


void
timeval_add_ms(struct timeval *tv, long ms)
{
  tv->tv_sec += ms / 1000;
  tv->tv_usec += (ms % 1000) * 1000;
  if (tv->tv_usec >= 1000000)
  {
    tv->tv_sec++;
    tv->tv_usec -= 1000000;
  }
}

long
ms_since(const struct timeval *start)
{
  return -timediff_now((struct timeval *)start);
}

/*
 * Drop camera events that are still queued from earlier actions (a photo
 * taken at the camera body, late files of an earlier capture, ...), so the
 * next capture does not report old files. Nobody reads the event queue
 * while the server is idle.
 */
void
drain_stale_events(void)
{
  int i;

  for (i = 0; i < 100; i++)
  {
    CameraEventType evtype = GP_EVENT_UNKNOWN;
    void *data = NULL;

    if (gp_camera_wait_for_event(gp_params.camera, 1, &evtype, &data, gp_params.context) != GP_OK)
      break;
    free(data); /* NULL for TIMEOUT and CAPTURE_COMPLETE */
    if (evtype == GP_EVENT_TIMEOUT)
      break;
  }
}

/*
 * Wait for the files of a capture (synchronous, used by capture_generic).
 *
 * The new files are announced as GP_EVENT_FILE_ADDED (RAW+JPEG = two
 * events). Collect them until no file arrived for TRIGGER_IDLE_MS (counted
 * from the start, if files were reported before) or until timeout_ms has
 * passed. Prints the elements of an "images" JSON array.
 */
static int
collect_captured_files(struct mg_connection *c, long timeout_ms, int *filenumber, int download)
{
  struct timeval deadline, idle_deadline;
  int result;

  gettimeofday(&deadline, NULL);
  idle_deadline = deadline;
  timeval_add_ms(&deadline, timeout_ms);
  timeval_add_ms(&idle_deadline, TRIGGER_IDLE_MS);

  for (;;)
  {
    CameraEventType evtype = GP_EVENT_UNKNOWN;
    void *data = NULL;
    long waittime = timediff_now(&deadline);

    if (*filenumber > 0)
    {
      long idle = timediff_now(&idle_deadline);
      if (idle < waittime)
        waittime = idle;
    }
    if (waittime <= 0)
      break;

    result = gp_camera_wait_for_event(gp_params.camera, waittime, &evtype, &data, gp_params.context);
    if (result != GP_OK)
      return result;

    if (evtype == GP_EVENT_FILE_ADDED)
    {
      result = save_captured_file(c, (CameraFilePath *)data, download, (*filenumber)++);
      free(data);
      if (result != GP_OK)
        return result;
      gettimeofday(&idle_deadline, NULL);
      timeval_add_ms(&idle_deadline, TRIGGER_IDLE_MS);
    }
    else if (evtype != GP_EVENT_TIMEOUT && evtype != GP_EVENT_CAPTURE_COMPLETE)
    {
      free(data);
    }
  }

  return GP_OK;
}

/*
 * capture-image / capture-image-download: synchronous capture (blocks the
 * server for the capture, ~2-5 s). Drops stale events first, captures with
 * gp_camera_capture() (or trigger + events for the CLI interval/bulb
 * options), reports the file(s) and then collects further files (RAW +
 * JPEG = two files) for at most 3 s, ending 1 s after the last one.
 * Prints the elements of the "images" array; the caller writes the array
 * brackets and return_code / error_message (capture_response_end()).
 */
int capture_generic(struct mg_connection *c, CameraCaptureType type, const char __unused__ *name, int download)
{
  CameraFilePath path;
  int result, frames = 0;
  CameraAbilities a;
  CameraEventType evtype;
  long waittime;
  struct timeval next_pic_time, expose_end_time;
  int fileNumber = 0;

  result = gp_camera_get_abilities(gp_params.camera, &a);
  if (result != GP_OK)
  {
    cli_error_print(_("Could not get capabilities?"));
    return (result);
  }
  gettimeofday(&next_pic_time, NULL);
  next_pic_time.tv_sec += glob_interval;
  if (glob_interval)
  {
    if (!(gp_params.flags & FLAGS_QUIET))
    {
      if (glob_interval != -1)
        printf(_("Time-lapse mode enabled (interval: %ds).\n"),
               glob_interval);
      else
        printf(_("Standing by waiting for SIGUSR1 to capture.\n"));
    }
  }

  if (glob_bulblength)
  {
    if (!(gp_params.flags & FLAGS_QUIET))
    {
      printf(_("Bulb mode enabled (exposure time: %ds).\n"),
             glob_bulblength);
    }
  }

  /* do not report files of earlier actions */
  drain_stale_events();

  while (++frames)
  {
    if (!(gp_params.flags & FLAGS_QUIET) && glob_interval)
    {
      if (!glob_frames)
        printf(_("Capturing frame #%d...\n"), frames);
      else
        printf(_("Capturing frame #%d/%d...\n"), frames, glob_frames);
    }

    fflush(stdout);

    /* Now handle the different capture methods */
    if (glob_bulblength)
    {
      /* Bulb mode is special ... we enable it, wait disable it */
      result = set_config_action(&gp_params, "bulb", "1");
      if (result != GP_OK)
      {
        cli_error_print(_("Could not set bulb capture, result %d."), result);
        return (result);
      }
      gettimeofday(&expose_end_time, NULL);
      expose_end_time.tv_sec += glob_bulblength;
      waittime = timediff_now(&expose_end_time);
      while (waittime > 0)
      {
        result = wait_and_handle_event(c, waittime, &evtype, download);
        if (result != GP_OK)
          return result;
        waittime = timediff_now(&expose_end_time);
      }
      result = set_config_action(&gp_params, "bulb", "0");
      if (result != GP_OK)
      {
        cli_error_print(_("Could not end capture (bulb mode)."));
        return (result);
      }
      /* The actual download will happen down below in the interval wait
       * or the loop exit.
       */
    }
    else
    {
      result = GP_ERROR_NOT_SUPPORTED;
#if 0
      /* Not a good idea, as we do not know how long to wait after capture ... */
      if (a.operations & GP_OPERATION_TRIGGER_CAPTURE) {
        result = gp_camera_trigger_capture (gp_params.camera, gp_params.context);
        if ((result != GP_OK) && (result != GP_ERROR_NOT_SUPPORTED))
          cli_error_print(_("Could not trigger image capture."));
        /* The downloads will be handled by wait_event */
      }
#endif
      if (result == GP_ERROR_NOT_SUPPORTED)
      {
        result = gp_camera_capture(gp_params.camera, type, &path, gp_params.context);
        if (result != GP_OK)
        {
          printf("(%s:%d) result=%d\n", __FILE__, __LINE__, result);
          cli_error_print(_("Could not capture image."));
        }
        else
        {
          /* If my Canon EOS 10D is set to auto-focus and it is unable to
           * get focus lock - it will return with *UNKNOWN* as the filename.
           */
          if (glob_interval && strcmp(path.name, "*UNKNOWN*") == 0)
          {
            if (!(gp_params.flags & FLAGS_QUIET))
            {
              printf(_("Capture failed (auto-focus problem?)...\n"));
              sleep(1);
              continue;
            }
          }
          result = save_captured_file(c, &path, download, fileNumber++ );
          if (result != GP_OK)
            break;
        }
      }
      if (result != GP_OK)
      {
        printf("(%s:%d) result=%d\n", __FILE__, __LINE__, result);
        cli_error_print(_("Could not capture."));
        /* the caller adds the error message after the "images" array */
        return (result);
      }
    }

    /* Break if we've reached the requested number of frames
     * to capture.
     */
    if (!glob_interval)
      break;

    if (glob_frames && frames == glob_frames)
      break;

    /* Break if we've been told to end before the next frame */
    if (end_next)
      break;

    /*
     * Even if the interval is set to -1, it is better to take a
     * picture first to prepare the camera driver for faster
     * response when a signal is caught.
     * [alesan]
     */
    if (glob_interval != -1)
    {
      waittime = timediff_now(&next_pic_time);
      result = GP_OK;
      if (waittime > 0)
      {
        if (!(gp_params.flags & FLAGS_QUIET) && glob_interval)
          printf(_("Waiting for next capture slot %ld seconds...\n"), waittime / 1000);
        /* We're not sure about sleep() semantics when catching a signal */
        do
        {
          /* granularity in which we can receive signals is 200 */
          if (waittime > 200)
            waittime = 200;
          result = wait_and_handle_event(c, waittime, NULL, download);
          if (result != GP_OK)
            break;
          if (capture_now && !(gp_params.flags & FLAGS_QUIET) && glob_interval)
          {
            printf(_("Awakened by SIGUSR1...\n"));
            break;
          }
          waittime = timediff_now(&next_pic_time);
        } while (waittime > 0);
      }
      else
      {
        /* drain the queue first though, even though there is no time. */
        while (1)
        {
          result = wait_and_handle_event(c, 1, &evtype, download);
          if ((result != GP_OK) || (evtype == GP_EVENT_TIMEOUT))
            break;
        }
        if (!(gp_params.flags & FLAGS_QUIET) && glob_interval)
          printf(_("not sleeping (%ld seconds behind schedule)\n"), -waittime / 1000);
      }
      if (result != GP_OK)
        break;
      if (capture_now && (gp_params.flags & FLAGS_RESET_CAPTURE_INTERVAL))
      {
        gettimeofday(&next_pic_time, NULL);
        next_pic_time.tv_sec += glob_interval;
      }
      else if (!capture_now)
      {
        /*
         * In the case of a (huge) time-sync while gphoto is running,
         * gphoto could percieve an extremely large amount of time and
         * stay "behind schedule" quite forever. That's why I reduce the
         * difference of time with the following loop.
         * [alesan]
         */
        do
        {
          next_pic_time.tv_sec += glob_interval;
        } while (glob_interval && (timediff_now(&next_pic_time) < 0));
      }
      capture_now = 0;
    }
    else
    {
      /* wait indefinitely for SIGUSR1 */
      do
      {
        result = wait_and_handle_event(c, 200, &evtype, download);
      } while (!capture_now && (result == GP_OK));
      if (result != GP_OK)
        break;
      capture_now = 0;
      if (!(gp_params.flags & FLAGS_QUIET))
        printf(_("Awakened by SIGUSR1...\n"));
    }
  }
  /* The final capture will fall out of the loop into this case: collect
   * the remaining files (e.g. the JPEG of RAW+JPEG) until no new file came
   * for TRIGGER_IDLE_MS, at most 3 s. */
  if (result == GP_OK)
    result = collect_captured_files(c, 3000L, &fileNumber, download);
  return result;
}
