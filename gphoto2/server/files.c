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
 * files.c - camera files: download into an HTTP response or to disk
 *
 * save_file_to_file() reads a camera file into memory and sends it as
 * response (file/get, file/download) or saves it under a name built from
 * the --filename pattern (get_path_for_file()); get_file_http_common() is
 * the entry point of the file/get and file/download API calls.
 */

#include "webapi-common.h"

/*! \brief Copy string almost like strncpy, converting to lower case.
 *
 * This function behaves like strncpy, but
 *  - convert chars to lower case
 *  - ensures the dst buffer is terminated with a '\0'
 *    (even if that means cutting the string short)
 *  - limits the string copy at a reasonable size (32K)
 *
 * Relies on tolower() which may be locale specific, but cannot be
 * multibyte encoding safe.
 */

size_t
strncpy_lower(char *dst, const char *src, size_t count)
{
  unsigned int i;
  if ((dst == NULL) || (src == NULL) || (((unsigned long)count) >= 0x7fff))
  {
    return -1;
  }
  for (i = 0; (i < count) && (src[i] != '\0'); i++)
  {
    dst[i] = (char)tolower((int)src[i]);
  }
  if (i < count)
  {
    dst[i] = '\0';
  }
  else
  {
    dst[count - 1] = '\0';
  }
  return i;
}

#undef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))

/*! \brief Create local filename for CameraFile according to pattern in gp_params
 *
 * \param folder Name of the folder on the camera the CameraFile is stored in
 * \param file CameraFile to find a local name for.
 * \param path The pointer to the generated complete path name of the local filename.
 * \return GPError code
 *
 * \warning This function reads the static variable gp_params.
 */

static int
get_path_for_file(const char *folder, const char *name, CameraFileType type, CameraFile *file, char **path)
{
  unsigned int i, l;
  const char *s = NULL;
  char b[1024];
  time_t t = 0;
  struct tm *tm;
  int hour12;

  if (!path)
    return GP_ERROR_BAD_PARAMETERS;

  *path = NULL;
  if (file)
  {
    CR(gp_file_get_mtime(file, &t));

    if (!t) /* use the current time as fallback if the camera did not return it. */
      t = time(NULL);
  }

  tm = localtime(&t);
  hour12 = tm->tm_hour % 12;
  if (hour12 == 0)
  {
    hour12 = 12;
  }

  /*
   * If the user didn't specify a filename, use the original name
   * (and prefix).
   */
  if (!gp_params.filename || !strcmp(gp_params.filename, ""))
  {
    if (file)
    {
      return gp_file_get_name_by_type(file, name, type, path);
    }
    else if ((type == GP_FILE_TYPE_NORMAL) && strchr(name, '.'))
    {
      /* return the original name */
      *path = strdup(name);
      return (GP_OK);
    }
    else
      /* Download required to get the path from CameraFile *file */
      return (GP_ERROR_BAD_PARAMETERS);
  }

  /* The user did specify a filename. Use it. */
  b[sizeof(b) - 1] = '\0';
  for (i = 0; i < strlen(gp_params.filename); i++)
  {
    if (gp_params.filename[i] == '%')
    {
      char padding = '0'; /* default padding character */
      int precision = 0;	/* default: no padding */
      i++;
      /* determine padding character */
      switch (gp_params.filename[i])
      {
        /* case ' ':
         * spaces are not supported everywhere, so we
         * restrict ourselves to padding with zeros.
         */
      case '0':
        padding = gp_params.filename[i];
        precision = 1; /* do padding */
        i++;
        break;
      }
      /* determine padding width */
      if (isdigit((int)gp_params.filename[i]))
      {
        char *cp;
        long int _prec;
        _prec = strtol(&gp_params.filename[i],
                       &cp, 10);
        if (_prec < 1)
          precision = 1;
        else if (_prec > 20)
          precision = 20;
        else
          precision = _prec;
        if (*cp != 'n')
        {
          /* make sure this is %n */
          gp_context_error(gp_params.context,
                           _("Zero padding numbers "
                             "in file names is only "
                             "possible with %%n."));
          return GP_ERROR_BAD_PARAMETERS;
        }
        /* go to first non-digit character */
        i += (cp - &gp_params.filename[i]);
      }
      else if (precision && (gp_params.filename[i] != 'n'))
      {
        gp_context_error(gp_params.context,
                         _("You cannot use %%n "
                           "zero padding "
                           "without a "
                           "precision value!"));
        return GP_ERROR_BAD_PARAMETERS;
      }
      switch (gp_params.filename[i])
      {
      case 'n':
        /*
         * Previously this used an folder index number.
         * Now this uses a linear increasing number.
         */
        if (precision > 1)
        {
          char padfmt[16];
          strcpy(padfmt, "%!.*i");
          padfmt[1] = padding;
          snprintf(b, sizeof(b), padfmt,
                   precision, gp_params.filenr);
        }
        else
        {
          snprintf(b, sizeof(b), "%i",
                   gp_params.filenr);
        }
        gp_params.filenr++;
        break;

      case 'C':
        /* Get the suffix of the original name */
        s = strrchr(name, '.');
        if (!s)
        {
          free(*path);
          *path = NULL;
          gp_context_error(gp_params.context,
                           _("The filename provided "
                             "by the camera ('%s') "
                             "does not contain a "
                             "suffix!"),
                           name);
          return (GP_ERROR_BAD_PARAMETERS);
        }
        strncpy(b, s + 1, sizeof(b) - 1);
        break;

      case 'f':
        /* Get the file name without suffix */
        s = strrchr(name, '.');
        if (!s)
          strncpy(b, name, sizeof(b) - 1);
        else
        {
          l = MIN((unsigned long)(sizeof(b) - 1),
                  (unsigned long)(s - name));
          strncpy(b, name, l);
          b[l] = '\0';
        }
        break;

      case 'F':
        /* Get the folder name */
        {
          const char *f = folder ? folder : "";
          if (f[0] == '/')
            f++; /* Skip first '/' */
          if (!f[0])
            f = "."; /* replace empty folder name by '.' */

          strncpy(b, f, sizeof(b) - 1 - strlen(b));
          b[sizeof(b) - 1] = '\0';
        }
        break;

      case 'a':
      case 'A':
      case 'b':
      case 'B':
      case 'd':
      case 'H':
      case 'k':
      case 'I':
      case 'l':
      case 'j':
      case 'm':
      case 'M':
      case 'S':
      case 'y':
      case 'Y':
      {
        char fmt[3] = {'%', '\0', '\0'};
        if (!file)
          return (GP_ERROR_BAD_PARAMETERS); /* mtime unknown */

        fmt[1] = gp_params.filename[i]; /* the letter of this 'case' */
        strftime(b, sizeof(b), fmt, tm);
        break;
      }
      case '%':
        strcpy(b, "%");
        break;
      case ':':
        strncpy_lower(b, name, sizeof(b));
        b[sizeof(b) - 1] = '\0';
        break;
      default:
        free(*path);
        *path = NULL;
        gp_context_error(gp_params.context,
                         _("Invalid format '%s' (error at "
                           "position %i)."),
                         gp_params.filename,
                         i + 1);
        return (GP_ERROR_BAD_PARAMETERS);
      }
    }
    else
    {
      b[0] = gp_params.filename[i];
      b[1] = '\0';
    }

    char *np = *path ? realloc(*path, strlen(*path) + strlen(b) + 1) : malloc(strlen(b) + 1);
    if (!np)
    {
      free(*path);
      *path = NULL;
      return (GP_ERROR_NO_MEMORY);
    }
    if (*path)
    {
      *path = np;
      strcat(*path, b);
    }
    else
    {
      *path = np;
      strcpy(*path, b);
    }
  }

  /**
   * If the file is a capture_preview,
   * apply prefix over the calculated basename
   */
  if (type == GP_FILE_TYPE_PREVIEW)
  {
    return gp_file_get_name_by_type(file, s, type, path);
  }

  return (GP_OK);
}

char last_saved_file[1024];

int save_camera_file_to_file(
    const char *folder, const char *name, CameraFileType type, CameraFile *file, const char *curname)
{
  char *path = NULL, s[1024];
  int res;
  time_t mtime;
  struct utimbuf u;

  CR(get_path_for_file(folder, name, type, file, &path));
  strncpy(s, path, sizeof(s) - 1);
  s[sizeof(s) - 1] = '\0';
  free(path);
  path = NULL;

  if ((gp_params.flags & FLAGS_SKIP_EXISTING) && gp_system_is_file(s))
  {
    if ((gp_params.flags & FLAGS_QUIET) == 0)
    {
      printf(_("Skip existing file %s\n"), s);
      fflush(stdout);
    }
    if (curname)
      unlink(curname);
    return (GP_OK);
  }
  /* The server has no terminal to ask "Overwrite?" (the CLI's prompt read
   * from stdin and failed). Without --force-overwrite an existing file is
   * kept and the new one is saved as name-1.ext, name-2.ext, ... (a camera
   * restarts its numbering, e.g. capt0000.jpg after a reconnect). */
  if ((gp_params.flags & FLAGS_FORCE_OVERWRITE) == 0 && gp_system_is_file(s))
  {
    char base[1024], unique[1024];
    const char *slash = strrchr(s, gp_system_dir_delim);
    const char *dot = strrchr(s, '.');
    int n;

    if (dot == NULL || (slash != NULL && dot < slash))
      dot = s + strlen(s);
    snprintf(base, sizeof(base), "%.*s", (int)(dot - s), s);
    for (n = 1; n < 10000; n++)
    {
      if (snprintf(unique, sizeof(unique), "%s-%d%s", base, n, dot) >= (int)sizeof(unique))
        return GP_ERROR_FILE_EXISTS; /* name too long */
      if (!gp_system_is_file(unique))
        break;
    }
    if (n == 10000)
      return GP_ERROR_FILE_EXISTS;
    strncpy(s, unique, sizeof(s) - 1);
    s[sizeof(s) - 1] = '\0';
  }
  strncpy(last_saved_file, s, sizeof(last_saved_file) - 1);
  last_saved_file[sizeof(last_saved_file) - 1] = '\0';
  path = s;
  while ((path = strchr(path, gp_system_dir_delim)))
  {
    *path = '\0';
    if (!gp_system_is_dir(s))
      gp_system_mkdir(s);
    *path++ = gp_system_dir_delim;
  }
  if (curname)
  {
    int x;

    unlink(s);
    if (-1 == rename(curname, s))
    {
      /* happens if the user specified a absolute path with --filename */
      /* EPERM happens on windows, see https://github.com/gphoto/libgphoto2/issues/97 */
      if ((errno == EXDEV) || (errno == EPERM))
      {
        char buf[8192];
        int in_fd, out_fd;

        in_fd = open(curname, O_RDONLY);
        if (in_fd < 0)
          perror("Can't open file for reading");

        out_fd = open(s, O_CREAT | O_WRONLY, 0644);
        if (out_fd < 0)
          perror("Can't open file for writing");

        while (1)
        {
          ssize_t result = read(in_fd, buf, sizeof(buf));
          if (!result)
            break;
          if (-1 == write(out_fd, buf, result))
          {
            perror("write");
            break;
          }
        }
        close(out_fd);
        close(in_fd);
        unlink(curname);
      }
      else
        perror("rename");
    }
    x = umask(0022); /* get umask */
    umask(x);				 /* set it back to the old value */
    chmod(s, 0666 & ~x);
  }
  res = gp_file_get_mtime(file, &mtime);
  if ((res == GP_OK) && (mtime))
  {
    u.actime = mtime;
    u.modtime = mtime;
    utime(s, &u);
  }
  gp_params_run_hook(&gp_params, "download", s);
  return (GP_OK);
}

int camera_file_exists(Camera *camera, GPContext *context, const char *folder,
                       const char *filename, CameraFileType type)
{
  CameraFileInfo info;
  CR(gp_camera_file_get_info(camera, folder, filename, &info,
                             context));
  switch (type)
  {
  case GP_FILE_TYPE_METADATA:
    return TRUE;
  case GP_FILE_TYPE_AUDIO:
    return (info.audio.fields != 0);
  case GP_FILE_TYPE_PREVIEW:
    return (info.preview.fields != 0);
  case GP_FILE_TYPE_RAW:
  case GP_FILE_TYPE_NORMAL:
    return (info.file.fields != 0);
  default:
    gp_context_error(context, "Unknown file type in camera_file_exists: %d", type);
    return FALSE;
  }
}

/* CameraFileHandler that reads/writes a file descriptor (used by the
 * CLI download path of save_file_to_file to test both methods) */
struct privstr
{
  int fd;
};

static int x_size(void *priv, uint64_t *size)
{
  struct privstr *ps = priv;
  int fd = ps->fd;
  off_t res;

  gp_log(GP_LOG_DEBUG, "x_size", "(%p,%u)", priv, (unsigned int)*size);
  res = lseek(fd, 0, SEEK_END);
  if (res == -1)
  {
    perror("x_size: lseek SEEK_END");
    return GP_ERROR_IO;
  }
  res = lseek(fd, 0, SEEK_CUR);
  if (res == -1)
  {
    perror("x_size: lseek SEEK_CUR");
    return GP_ERROR_IO;
  }
  *size = res;
  res = lseek(fd, 0, SEEK_SET);
  if (res == -1)
  {
    perror("x_size: lseek SEEK_SET");
    return GP_ERROR_IO;
  }
  return GP_OK;
}

static int x_read(void *priv, unsigned char *data, uint64_t *size)
{
  struct privstr *ps = priv;
  int fd = ps->fd;
  uint64_t curread = 0, xsize, res;

  gp_log(GP_LOG_DEBUG, "x_read", "(%p,%p,%u)", priv, data, (unsigned int)*size);
  xsize = *size;
  while (curread < xsize)
  {
    res = read(fd, data + curread, xsize - curread);
    if (res == -1)
      return GP_ERROR_IO_READ;
    if (!res)
      break;
    curread += res;
  }
  *size = curread;
  return GP_OK;
}

static int x_write(void *priv, unsigned char *data, uint64_t *size)
{
  struct privstr *ps = priv;
  int fd = ps->fd;
  uint64_t curwritten = 0, xsize, res;

  gp_log(GP_LOG_DEBUG, "x_write", "(%p,%p,%u)", priv, data, (unsigned int)*size);
  xsize = *size;
  while (curwritten < xsize)
  {
    res = write(fd, data + curwritten, xsize - curwritten);
    if (res == -1)
      return GP_ERROR_IO_WRITE;
    if (!res)
      break;
    curwritten += res;
  }
  *size = curwritten;
  return GP_OK;
}

static CameraFileHandler xhandler = {x_size, x_read, x_write};

/*
 * Download folder/filename from the camera.
 *  - flags FLAGS_STDOUT: write it to stdout (CLI)
 *  - webapi TRUE: send the bytes to c (the caller sent the header)
 *  - otherwise: save it under the CLI file name pattern (--filename),
 *    keeping the camera's mtime, and run the "download" hook
 * The file is first read through a temporary file (fd or handler based
 * CameraFile); with such a file gp_file_get_data_and_size() returns data
 * the caller has to free.
 */
int save_file_to_file(struct mg_connection *c, Camera *camera, GPContext *context, Flags flags,
                      const char *folder, const char *filename,
                      CameraFileType type, int webapi)
{
  int fd, res;
  CameraFile *file;
  char tmpname[20], *tmpfilename;
  struct privstr *ps = NULL;

  if (flags & FLAGS_SKIP_EXISTING && !(flags & FLAGS_STDOUT))
  {
    char *path = NULL;
    /* Check if the file is present before downloading it. */
    res = get_path_for_file(folder, filename, type, NULL, &path);
    if (res == (GP_OK) && gp_system_is_file(path))
    {
      /* File name pattern do not require CameraFile and target file
         exists: Skip this file. */
      if ((gp_params.flags & FLAGS_QUIET) == 0)
      {
        printf(_("Skip existing file %s\n"), path);
        fflush(stdout);
      }
      return (GP_OK);
    }
  }

  if (flags & FLAGS_NEW)
  {
    CameraFileInfo info;
    CR(gp_camera_file_get_info(camera, folder, filename, &info, context));

    switch (type)
    {
    case GP_FILE_TYPE_PREVIEW:
      if (info.preview.fields & GP_FILE_INFO_STATUS &&
          info.preview.status == GP_FILE_STATUS_DOWNLOADED)
        return (GP_OK);
      break;
    case GP_FILE_TYPE_NORMAL:
    case GP_FILE_TYPE_RAW:
    case GP_FILE_TYPE_EXIF:
      if (info.file.fields & GP_FILE_INFO_STATUS &&
          info.file.status == GP_FILE_STATUS_DOWNLOADED)
        return (GP_OK);
      break;
    case GP_FILE_TYPE_AUDIO:
      if (info.audio.fields & GP_FILE_INFO_STATUS &&
          info.audio.status == GP_FILE_STATUS_DOWNLOADED)
        return (GP_OK);
      break;
    default:
      return (GP_ERROR_NOT_SUPPORTED);
    }
  }

  strcpy(tmpname, "tmpfileXXXXXX");
  fd = mkstemp(tmpname);

  if (fd == -1)
  {
    if (errno == EACCES)
    {
      gp_context_error(context, _("Permission denied"));
      return GP_ERROR;
    }
    CR(gp_file_new(&file));
    tmpfilename = NULL;
  }
  else
  {
    if (time(NULL) & 1)
    { /* to test both methods. */
      gp_log(GP_LOG_DEBUG, "save_file_to_file", "using fd method");
      res = gp_file_new_from_fd(&file, fd);
      if (res < GP_OK)
      {
        close(fd);
        unlink(tmpname);
        return res;
      }
    }
    else
    {
      gp_log(GP_LOG_DEBUG, "save_file_to_file", "using handler method");
      ps = malloc(sizeof(*ps));
      if (!ps)
        return GP_ERROR_NO_MEMORY;
      ps->fd = fd;
      /* just pass in the file pointer as private */
      res = gp_file_new_from_handler(&file, &xhandler, ps);
      if (res < GP_OK)
      {
        close(fd);
        unlink(tmpname);
        return res;
      }
    }
    tmpfilename = tmpname;
  }

  res = gp_camera_file_get(camera, folder, filename, type, file, context);

  if (res < GP_OK)
  {
    free(ps);
    gp_file_unref(file);
    if (tmpfilename)
      unlink(tmpfilename);
    return res;
  }

  if (flags & FLAGS_STDOUT)
  {
    const char *data;
    unsigned long int size;

    CR(gp_file_get_data_and_size(file, &data, &size));

    if (flags & FLAGS_STDOUT_SIZE) /* this will be difficult in fd mode */
      printf("%li\n", size);

    if (1 != fwrite(data, size, 1, stdout))
      fprintf(stderr, "fwrite failed writing to stdout.\n");

    if (ps && ps->fd)
      close(ps->fd);

    free(ps);
    gp_file_unref(file);
    unlink(tmpname);
    return (GP_OK);
  }

  if (webapi)
  {
    const char *data;
    unsigned long int size;

    CR(gp_file_get_data_and_size(file, &data, &size));

    mg_send(c, data, size);
    /* fd/handler based files: the data belongs to the caller */
    if (tmpfilename)
      free((char *)data);

    if (ps && ps->fd)
      close(ps->fd);

    free(ps);
    gp_file_unref(file);
    unlink(tmpname);
    return (GP_OK);
  }

  res = save_camera_file_to_file(folder, filename, type, file, tmpfilename);

  if (ps && ps->fd)
    close(ps->fd);
  free(ps);
  gp_file_unref(file);
  if ((res != GP_OK) && tmpfilename)
    unlink(tmpfilename);
  return (res);
}

void dissolve_filename(
    const char *folder, const char *filename,
    char **newfolder, char **newfilename)
{
  char *nfolder;
  const char *s;

  s = strrchr(filename, '/');
  if (!s)
  {
    *newfolder = strdup(folder);
    *newfilename = strdup(filename);
    return;
  }
  while (filename[0] == '/')
    filename++;
  nfolder = malloc(strlen(folder) + 1 + (s - filename) + 1);
  strcpy(nfolder, folder);
  if (strcmp(nfolder, "/"))
    strcat(nfolder, "/"); /* if its not the root directory, append / */
  memcpy(nfolder + strlen(nfolder), filename, (s - filename));
  nfolder[strlen(folder) + 1 + (s - filename) - 1] = '\0';
  *newfolder = nfolder;
  *newfilename = strdup(s + 1);
#if 0
  fprintf (stderr, "%s - %s dissolved to %s - %s\n", folder, filename, *newfolder, *newfilename);
#endif
}

/*
 * file/get, file/download: read the file into memory and send it.
 * The HTTP header is sent only after the file was read, so an error can
 * still be answered with a 404 (the caller does that).
 */
int get_file_http_common(struct mg_connection *c, const char *path, CameraFileType type, uint8_t download)
{
  CameraFile *file = NULL;
  CameraFileInfo info;
  const char *data = NULL, *folder, *name, *mimetype;
  unsigned long int size = 0;
  char *buffer, *lr;
  int ret = GP_ERROR_BAD_PARAMETERS;

  gp_log(GP_LOG_DEBUG, "gphoto2-webapi", "Getting '%s'...", path);
  gp_params.download_type = type;

  buffer = strdup(path);
  if (buffer == NULL)
    return GP_ERROR_NO_MEMORY;

  lr = strrchr(buffer, '/');
  if (lr != NULL && lr[1] != 0)
  {
    *lr = 0;
    folder = (buffer[0] != 0) ? buffer : "/";
    name = lr + 1;

    ret = gp_camera_file_get_info(gp_params.camera, folder, name, &info, gp_params.context);
    if (ret == GP_OK)
      ret = gp_file_new(&file);
    if (ret == GP_OK)
      ret = gp_camera_file_get(gp_params.camera, folder, name, type, file, gp_params.context);
    if (ret == GP_OK)
      ret = gp_file_get_data_and_size(file, &data, &size);

    if (ret == GP_OK)
    {
      if (download == TRUE)
      {
        mg_printf(c, "HTTP/1.1 200 OK\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "Content-Type: application/octet-stream\r\n"
                     "Content-Disposition: attachment; filename=%s\r\n"
                     "Content-Length: %lu\r\n\r\n",
                  name, size);
      }
      else
      {
        mimetype = ((info.file.fields & GP_FILE_INFO_TYPE) && info.file.type[0] != 0)
                       ? info.file.type
                       : "application/octet-stream";
        mg_printf(c, "HTTP/1.1 200 OK\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %lu\r\n\r\n",
                  mimetype, size);
      }
      mg_send(c, data, size);
    }

    if (file != NULL)
      gp_file_unref(file); /* memory file: also frees data */
  }

  free(buffer);
  return ret;
}

/*! \brief parse range, download specified files, or their
 *         thumbnails according to thumbnail argument, and save to files.
 */

int get_file_common(struct mg_connection *c, const char *arg, CameraFileType type)
{
  unsigned int mightberange = 1, i;
  gp_log(GP_LOG_DEBUG, "main", "Getting '%s'...", arg);

  gp_params.download_type = type; /* remember for multi download */
  /*
   * If the user specified the file directly (and not a number),
   * get that file.
   */
  for (i = 0; i < strlen(arg); i++)
  {
    if ((arg[i] != '-') && ((arg[i] < '0') || (arg[i] > '9')))
    {
      mightberange = 0;
      break;
    }
  }

  if (!mightberange)
  {
    int ret;
    char *newfolder, *newfilename;

    dissolve_filename(gp_params.folder, arg, &newfolder, &newfilename);
    ret = save_file_to_file(c, gp_params.camera, gp_params.context, gp_params.flags,
                            newfolder, newfilename, type, FALSE);
    free(newfolder);
    free(newfilename);
    return ret;
  }

  switch (type)
  {
  case GP_FILE_TYPE_PREVIEW:
    CR(for_each_file_in_range(&gp_params, save_thumbnail_action, arg));
    break;
  case GP_FILE_TYPE_NORMAL:
    CR(for_each_file_in_range(&gp_params, save_file_action, arg));
    break;
  case GP_FILE_TYPE_RAW:
    CR(for_each_file_in_range(&gp_params, save_raw_action, arg));
    break;
  case GP_FILE_TYPE_AUDIO:
    CR(for_each_file_in_range(&gp_params, save_audio_action, arg));
    break;
  case GP_FILE_TYPE_EXIF:
    CR(for_each_file_in_range(&gp_params, save_exif_action, arg));
    break;
  case GP_FILE_TYPE_METADATA:
    CR(for_each_file_in_range(&gp_params, save_meta_action, arg));
    break;
  default:
    return (GP_ERROR_NOT_SUPPORTED);
  }

  return (GP_OK);
}
