// Diagnosis of where a short statement waits: with SE_LAT_TRACE=<file> in the
// environment, one line per event (monotonic microseconds, thread, what, two
// numbers). Without it, one test of a cached flag.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
static inline void vLatTrace(const char* szWhat, long a, long b)
{
  static int iFd = -2;
  if (iFd == -2) {
    const char* sz = getenv("SE_LAT_TRACE");
    iFd = (sz && *sz) ? open(sz, O_WRONLY | O_CREAT | O_APPEND, 0644) : -1;
  }
  if (iFd < 0)
    return;
  struct timespec x;
  clock_gettime(CLOCK_MONOTONIC, &x);
  char az[160];
  int n = snprintf(az, sizeof(az), "%lld %ld %s %ld %ld\n", (long long) x.tv_sec * 1000000LL + x.tv_nsec / 1000,
                   (long) syscall(SYS_gettid), szWhat, a, b);
  if (n > 0) { ssize_t r = write(iFd, az, (size_t) n); (void) r; }
}
