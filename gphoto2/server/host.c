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
 * host.c - information about the host the server runs on
 *
 * host_print_info(): host name, operating system, CPU and memory for
 * /api/server/info. Linux reads /etc/os-release and /proc, macOS uses
 * sysctl and the Mach VM statistics. Values that can not be determined are
 * empty strings or 0.
 */

/* before webapi-common.h: its __unused__ macro breaks the Mach headers */
#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

#include "webapi-common.h"

#include <sys/utsname.h>

#define HOST_STR_LEN 256

struct host_memory
{
  unsigned long long total;        /* bytes */
  unsigned long long available;    /* usable without swapping */
  unsigned long long swap_total;
  unsigned long long swap_free;
};

#ifdef __APPLE__

static void
sysctl_string(const char *name, char *dst, size_t size)
{
  size_t len = size;

  if (sysctlbyname(name, dst, &len, NULL, 0) != 0)
    dst[0] = 0;
  dst[size - 1] = 0;
}

static void
host_os_name(char *dst, size_t size)
{
  char version[64];

  sysctl_string("kern.osproductversion", version, sizeof(version));
  snprintf(dst, size, "macOS%s%s", version[0] ? " " : "", version);
}

static void
host_cpu_model(char *dst, size_t size)
{
  sysctl_string("machdep.cpu.brand_string", dst, size);
}

static void
host_memory_info(struct host_memory *m)
{
  uint64_t total = 0;
  size_t len = sizeof(total);
  struct xsw_usage swap;
  vm_statistics64_data_t vm;
  mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
  mach_port_t host = mach_host_self();
  vm_size_t page = 0;

  if (sysctlbyname("hw.memsize", &total, &len, NULL, 0) == 0)
    m->total = total;

  /* used memory as shown by the Activity Monitor: app + wired + compressed */
  if (host_page_size(host, &page) == KERN_SUCCESS &&
      host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&vm, &count) == KERN_SUCCESS)
  {
    unsigned long long used = ((unsigned long long)vm.internal_page_count
                               + vm.wire_count + vm.compressor_page_count) * page;
    unsigned long long purgeable = (unsigned long long)vm.purgeable_count * page;

    used = used > purgeable ? used - purgeable : 0;
    m->available = m->total > used ? m->total - used : 0;
  }
  mach_port_deallocate(mach_task_self(), host);

  len = sizeof(swap);
  if (sysctlbyname("vm.swapusage", &swap, &len, NULL, 0) == 0)
  {
    m->swap_total = swap.xsu_total;
    m->swap_free = swap.xsu_avail;
  }
}

#else /* Linux */

/* value of the first line "<key> <separator> <value>" of a file, without
 * surrounding blanks and quotes; FALSE if there is none */
static int
file_value(const char *path, const char *key, char separator, char *dst, size_t size)
{
  char line[1024];
  size_t key_len = strlen(key);
  int found = FALSE;
  FILE *f = fopen(path, "r");

  dst[0] = 0;
  if (f == NULL)
    return FALSE;

  while (!found && fgets(line, sizeof(line), f) != NULL)
  {
    char *v = line + key_len;
    char *end;

    if (strncmp(line, key, key_len) != 0)
      continue;
    v += strspn(v, " \t");
    if (*v != separator)
      continue;
    v++;
    v += strspn(v, " \t\"'");
    end = v + strlen(v);
    while (end > v && strchr(" \t\r\n\"'", end[-1]) != NULL)
      end--;
    *end = 0;
    snprintf(dst, size, "%s", v);
    found = TRUE;
  }
  fclose(f);
  return found;
}

static void
host_os_name(char *dst, size_t size)
{
  if (!file_value("/etc/os-release", "PRETTY_NAME", '=', dst, size))
    file_value("/usr/lib/os-release", "PRETTY_NAME", '=', dst, size);
}

/* many ARM kernels have no "model name": empty then */
static void
host_cpu_model(char *dst, size_t size)
{
  file_value("/proc/cpuinfo", "model name", ':', dst, size);
}

static unsigned long long
meminfo_bytes(const char *key)
{
  char value[64];

  if (!file_value("/proc/meminfo", key, ':', value, sizeof(value)))
    return 0;
  return strtoull(value, NULL, 10) * 1024; /* "16303428 kB" */
}

static void
host_memory_info(struct host_memory *m)
{
  m->total = meminfo_bytes("MemTotal");
  m->available = meminfo_bytes("MemAvailable");
  m->swap_total = meminfo_bytes("SwapTotal");
  m->swap_free = meminfo_bytes("SwapFree");
}

#endif

/* "hostname", "os", "cpu" and "memory" members of a JSON object */
void
host_print_info(struct mg_connection *c)
{
  char hostname[HOST_STR_LEN] = "";
  char os_name[HOST_STR_LEN] = "";
  char cpu_model[HOST_STR_LEN] = "";
  struct utsname uts;
  struct host_memory m;
  long cores = sysconf(_SC_NPROCESSORS_ONLN);

  memset(&uts, 0, sizeof(uts));
  memset(&m, 0, sizeof(m));
  uname(&uts);
  if (gethostname(hostname, sizeof(hostname)) != 0)
    hostname[0] = 0;
  hostname[sizeof(hostname) - 1] = 0;
  host_os_name(os_name, sizeof(os_name));
  host_cpu_model(cpu_model, sizeof(cpu_model));
  host_memory_info(&m);

  JSON_PRINTF(c, "\"hostname\":%m", MG_ESC(hostname));
  JSON_PRINTF(c, ",\"os\":{\"name\":%m,\"kernel\":%m,\"kernel_release\":%m}",
              MG_ESC(os_name[0] ? os_name : uts.sysname), MG_ESC(uts.sysname), MG_ESC(uts.release));
  JSON_PRINTF(c, ",\"cpu\":{\"architecture\":%m,\"model\":%m,\"cores\":%ld}",
              MG_ESC(uts.machine), MG_ESC(cpu_model), cores > 0 ? cores : 0L);
  JSON_PRINTF(c, ",\"memory\":{\"total\":%llu,\"available\":%llu,\"used\":%llu,"
                 "\"swap_total\":%llu,\"swap_used\":%llu}",
              m.total, m.available, m.total > m.available ? m.total - m.available : 0ULL,
              m.swap_total, m.swap_total > m.swap_free ? m.swap_total - m.swap_free : 0ULL);
}
