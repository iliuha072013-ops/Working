// SPDX-License-Identifier: GPL-3.0-or-later

// Host big.LITTLE CPU topology detection for the hw.perflevel* sysctls.
// Initialized once in main() before launchd forks so all guest processes inherit the
// parsed cluster counts without re-reading sysfs.
#pragma once

#include <dirent.h>
#include <sched.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace idroid::cpu_topo {

struct Info {
  int total = 1;
  int p_cpus = 1;
  int e_cpus = 0;
  bool heterogeneous = false;
  cpu_set_t all_mask;
  cpu_set_t p_mask;
  cpu_set_t e_mask;
};

inline Info g_info;
inline bool g_initialized = false;

inline void parse_cpu_list(const char* s, cpu_set_t* out, int* count) {
  const char* p = s;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n' || *p == '\r') ++p;
    if (!*p) break;
    char* end = nullptr;
    long a = strtol(p, &end, 10);
    if (end == p) break;
    p = end;
    long b = a;
    if (*p == '-') {
      b = strtol(p + 1, &end, 10);
      if (end > p + 1) p = end;
    }
    for (long c = a; c <= b && c >= 0 && c < CPU_SETSIZE; ++c) {
      if (!CPU_ISSET(static_cast<int>(c), out)) {
        CPU_SET(static_cast<int>(c), out);
        ++(*count);
      }
    }
  }
}

inline void init() {
  if (g_initialized) return;
  g_initialized = true;

  int ncpu = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF));
  if (ncpu < 1) ncpu = 1;
  if (ncpu > CPU_SETSIZE) ncpu = CPU_SETSIZE;

  g_info.total = ncpu;
  g_info.p_cpus = ncpu;
  g_info.e_cpus = 0;
  g_info.heterogeneous = false;
  CPU_ZERO(&g_info.all_mask);
  CPU_ZERO(&g_info.p_mask);
  CPU_ZERO(&g_info.e_mask);
  for (int i = 0; i < ncpu; ++i) CPU_SET(i, &g_info.all_mask);

  // Read cpufreq policy max frequencies to distinguish efficiency vs performance clusters.
  struct Policy {
    long max_khz;
    cpu_set_t mask;
    int count;
  };
  Policy policies[16]{};
  int npol = 0;
  long min_khz = 0, max_khz = 0;

  DIR* dir = opendir("/sys/devices/system/cpu/cpufreq");
  if (!dir) return;
  while (dirent* e = readdir(dir)) {
    if (strncmp(e->d_name, "policy", 6) != 0 || npol >= 16) continue;
    char path[256], buf[256];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/%s/cpuinfo_max_freq", e->d_name);
    FILE* f = fopen(path, "r");
    if (!f) continue;
    long khz = 0;
    if (fscanf(f, "%ld", &khz) != 1) khz = 0;
    fclose(f);
    if (khz <= 0) continue;

    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/%s/related_cpus", e->d_name);
    f = fopen(path, "r");
    if (!f) continue;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';

    Policy& pol = policies[npol];
    pol.max_khz = khz;
    CPU_ZERO(&pol.mask);
    pol.count = 0;
    parse_cpu_list(buf, &pol.mask, &pol.count);
    if (pol.count <= 0) continue;
    if (min_khz == 0 || khz < min_khz) min_khz = khz;
    if (khz > max_khz) max_khz = khz;
    ++npol;
  }
  closedir(dir);

  // Need at least two distinct frequency clusters (at least 10% apart).
  if (npol < 2 || max_khz <= min_khz + min_khz / 10) return;

  // A partial or overlapping read (a policy that vanished, related_cpus listing a CPU
  // twice) must not produce totals that disagree with the masks: count from the masks,
  // and abandon the split entirely if any CPU is claimed by two policies.
  cpu_set_t seen;
  CPU_ZERO(&seen);
  bool overlap = false;
  for (int i = 0; i < npol; ++i) {
    // Lowest-frequency cluster(s) are efficiency cores; all faster clusters are performance cores.
    bool is_e = (policies[i].max_khz <= min_khz + min_khz / 20);
    for (int c = 0; c < ncpu; ++c) {
      if (!CPU_ISSET(c, &policies[i].mask)) continue;
      if (CPU_ISSET(c, &seen)) overlap = true;
      CPU_SET(c, &seen);
      if (is_e)
        CPU_SET(c, &g_info.e_mask);
      else
        CPU_SET(c, &g_info.p_mask);
    }
  }
  const int pc = CPU_COUNT(&g_info.p_mask), ec = CPU_COUNT(&g_info.e_mask);
  // Require a complete, disjoint partition of all reported CPUs so incomplete cpufreq
  // reads never report a cluster smaller than the host has.
  if (!overlap && pc > 0 && ec > 0 && pc + ec == ncpu) {
    g_info.p_cpus = pc;
    g_info.e_cpus = ec;
    g_info.heterogeneous = true;
  } else {
    CPU_ZERO(&g_info.p_mask);
    CPU_ZERO(&g_info.e_mask);
  }
}

inline const Info& info() {
  if (!g_initialized) init();
  return g_info;
}

}  // namespace idroid::cpu_topo
