// SPDX-License-Identifier: BSD-2-Clause-Patent
// unixnu-ipawatch: installs an IPA that the owner downloaded in Safari (Files, On My iPhone, Downloads) with UniXNU's unixnu-appinst.
// Only files named install-*.ipa count, so that no other download ever installs itself. A file is taken once it has kept its size and date for
// two looks. Afterwards it is renamed (.installed or .failed, with the reason in a .txt next to it) and never deleted. No network, no listening port.
// usage: unixnu-ipawatch [GROUPS_DIR INSTALLER ROUNDS SECONDS]   (the arguments are for scripts/check-zeus-ipawatch.py)
#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static void say(NSString *text) {
  fprintf(stderr, "unixnu-ipawatch: %s\n", text.UTF8String); fflush(stderr);
  int console = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
  if (console >= 0) { dprintf(console, "zeus-ipa: %s\n", text.UTF8String); close(console); }
}
static NSArray<NSString *> *candidates(NSString *groups) {
  NSFileManager *files = NSFileManager.defaultManager; NSMutableArray *found = [NSMutableArray array];
  for (NSString *group in [files contentsOfDirectoryAtPath:groups error:NULL])
    for (NSString *folder in @[@"File Provider Storage/Downloads", @"File Provider Storage"]) {
      NSString *directory = [[groups stringByAppendingPathComponent:group] stringByAppendingPathComponent:folder];
      for (NSString *name in [files contentsOfDirectoryAtPath:directory error:NULL])
        if ([name hasPrefix:@"install-"] && [name.pathExtension.lowercaseString isEqual:@"ipa"])
          [found addObject:[directory stringByAppendingPathComponent:name]];
    }
  return found;
}
// Regular files only: a link in a shared folder must not point the installer at anything else.
static NSString *stamp(NSString *path) {
  struct stat info;
  if (lstat(path.fileSystemRepresentation, &info) || !S_ISREG(info.st_mode) || info.st_size < 1024) return nil;
  return [NSString stringWithFormat:@"%lld %ld", (long long)info.st_size, info.st_mtimespec.tv_sec];
}
static BOOL isArchive(NSString *path) {
  unsigned char head[4] = {0}; int fd = open(path.fileSystemRepresentation, O_RDONLY | O_NOFOLLOW);
  if (fd < 0) return NO;
  ssize_t got = read(fd, head, 4); close(fd); return got == 4 && !memcmp(head, "PK\3\4", 4);
}
static int install(NSString *installer, NSString *path, NSMutableData *output) {
  int ends[2]; if (pipe(ends)) return -1;
  posix_spawn_file_actions_t actions; posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, ends[1], 1); posix_spawn_file_actions_adddup2(&actions, ends[1], 2);
  posix_spawn_file_actions_addclose(&actions, ends[0]); posix_spawn_file_actions_addclose(&actions, ends[1]);
  char *arguments[] = {(char *)installer.fileSystemRepresentation, (char *)path.fileSystemRepresentation, NULL};
  pid_t child; int error = posix_spawn(&child, arguments[0], &actions, NULL, arguments, environ);
  posix_spawn_file_actions_destroy(&actions); close(ends[1]);
  if (error) { close(ends[0]); [output appendData:[[NSString stringWithFormat:@"spawn: %s", strerror(error)] dataUsingEncoding:NSUTF8StringEncoding]]; return -1; }
  char buffer[2048]; ssize_t got;
  while ((got = read(ends[0], buffer, sizeof buffer)) > 0) if (output.length < 16384) [output appendBytes:buffer length:(NSUInteger)got];
  close(ends[0]); int status = 0;
  while (waitpid(child, &status, 0) < 0 && errno == EINTR) { }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
int main(int argc, char **argv) {
  NSString *groups = @"/private/var/mobile/Containers/Shared/AppGroup", *installer = @"/usr/libexec/unixnu-appinst"; long rounds = -1; unsigned seconds = 5;
  if (argc == 5) { groups = @(argv[1]); installer = @(argv[2]); rounds = atol(argv[3]); seconds = (unsigned)atoi(argv[4]); }
  NSMutableDictionary<NSString *, NSString *> *seen = [NSMutableDictionary dictionary];
  say(@"waiting for install-*.ipa in Downloads");
  for (long round = 0; rounds < 0 || round < rounds; round++, sleep(seconds)) @autoreleasepool {
    NSMutableDictionary *now = [NSMutableDictionary dictionary];
    for (NSString *path in candidates(groups)) {
      NSString *current = stamp(path);
      if (!current) continue;
      now[path] = current;
      if (![seen[path] isEqual:current]) continue;
      [now removeObjectForKey:path];
      NSMutableData *output = [NSMutableData data]; int result;
      if (!isArchive(path)) { result = 1; [output appendData:[@"This is not an IPA (no zip header)." dataUsingEncoding:NSUTF8StringEncoding]]; }
      else { say([NSString stringWithFormat:@"installing, %@ bytes", [current componentsSeparatedByString:@" "][0]]); result = install(installer, path, output); }
      NSString *done = [path stringByAppendingString:result ? @".failed" : @".installed"];
      if (rename(path.fileSystemRepresentation, done.fileSystemRepresentation)) { say([NSString stringWithFormat:@"rename: %s; stopped", strerror(errno)]); return 1; }
      if (result) {
        NSString *reason = [path stringByAppendingString:@".failed.txt"];
        [output writeToFile:reason atomically:YES]; chown(reason.fileSystemRepresentation, 501, 501);
      }
      NSString *text = [[NSString alloc] initWithData:output encoding:NSUTF8StringEncoding] ?: @"";
      say(result ? [NSString stringWithFormat:@"install failed (%d): %@", result, text.length > 700 ? [text substringToIndex:700] : text] : @"installed");
    }
    seen = now;
  }
  return 0;
}
