// Read or set one kernel setting: unixnu-sysctl NAME | unixnu-sysctl NAME=NUMBER (iOS has no sysctl command).
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>

static int show(const char *name) {
  int mib[CTL_MAXNAME + 2], query[CTL_MAXNAME + 2] = {0, 4};
  size_t n = CTL_MAXNAME, size = 0;
  char format[256] = "";
  if (sysctlnametomib(name, mib, &n) || sysctl(mib, (u_int)n, NULL, &size, NULL, 0)) { perror(name); return 1; }
  memcpy(query + 2, mib, n * sizeof *mib);
  size_t length = sizeof format;
  if (sysctl(query, (u_int)n + 2, format, &length, NULL, 0) || length <= sizeof(unsigned)) { perror("format"); return 1; }
  const unsigned kind = *(unsigned *)(void *)format & CTLTYPE;
  char *value = calloc(1, size + 1);
  if (!value || sysctl(mib, (u_int)n, value, &size, NULL, 0)) { perror(name); return 1; }
  if (kind == CTLTYPE_STRING) printf("%s: %s\n", name, value);
  else if (size == 4) printf("%s: %d\n", name, *(int *)(void *)value);
  else if (size == 8) printf("%s: %lld\n", name, *(long long *)(void *)value);
  else printf("%s: %zu bytes\n", name, size);
  free(value);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 2) { fprintf(stderr, "usage: %s NAME[=NUMBER]\n", argv[0]); return 2; }
  char *equals = strchr(argv[1], '=');
  if (!equals) return show(argv[1]);
  *equals = 0;
  char *end;
  const long long wanted = strtoll(equals + 1, &end, 0);
  if (end == equals + 1 || *end) { fprintf(stderr, "%s is not a number\n", equals + 1); return 2; }
  size_t size = 0;
  if (sysctlbyname(argv[1], NULL, &size, NULL, 0)) {
    if (errno != ERANGE) { perror(argv[1]); return 1; }
    size = sizeof(int);   // debug.panic_test: a test switch that refuses to be read, an int
  }
  int small = (int)wanted;
  if (size == 4 && small != wanted) { fprintf(stderr, "number too large\n"); return 2; }
  if (size != 4 && size != 8) { fprintf(stderr, "%s does not hold a number\n", argv[1]); return 1; }
  if (sysctlbyname(argv[1], NULL, NULL, size == 4 ? (void *)&small : (void *)(uintptr_t)&wanted, size)) { perror(argv[1]); return 1; }
  return show(argv[1]);
}
