// SPDX-License-Identifier: BSD-2-Clause-Patent
// unixnu-sshd (launchd job org.unixnu.sshd): prepares /private/var/db/unixnu-ssh and becomes dropbear. The programs are in the add-on's libexec/, shown
// over /usr/libexec, where iOS lets them run; the command names (ls, cat, ...) are links to them, last in PATH so that iOS's own ones win.
// Only the owner's key opens it: authorized_keys comes with the add-on, passwords are not compiled in, and without that file nothing starts.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "applets.h"   // kApplets[], from toybox's own list (build-zeus-ssh.sh)

#define DIR "/private/var/db/unixnu-ssh"
#define KEYS "/private/var/ngpu/etc/wifi/ssh"

static void name(const char *command, const char *program) {
  char path[256], target[256]; snprintf(path, sizeof path, DIR "/bin/%s", command); snprintf(target, sizeof target, "/usr/libexec/%s", program);
  unlink(path);
  if (symlink(target, path)) fprintf(stderr, "unixnu-sshd: %s: %s\n", command, strerror(errno));
}
int main(void) {
  struct stat keys;
  if (stat(KEYS "/authorized_keys", &keys) || !keys.st_size) { fprintf(stderr, "unixnu-sshd: no key, not starting\n"); sleep(3600); return 0; }
  mkdir(DIR, 0700); mkdir(DIR "/bin", 0755);
  if (chown(DIR, 0, 0) || chmod(DIR, 0700)) perror("unixnu-sshd: " DIR);
  for (unsigned i = 0; kApplets[i]; i++) name(kApplets[i], "unixnu-toybox");
  name("sh", "unixnu-sh"); name("scp", "unixnu-dropbear"); name("oslogstream", "unixnu-oslogstream"); name("appinst", "unixnu-appinst");
  char *arguments[] = {"dropbear", "-F", "-E", "-R", "-s", "-j", "-k", "-p", "22", "-D", KEYS, NULL};
  execv("/usr/libexec/unixnu-dropbear", arguments);
  perror("unixnu-sshd: dropbear"); return 1;
}
