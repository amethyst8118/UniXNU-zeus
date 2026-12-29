// SPDX-License-Identifier: BSD-2-Clause-Patent
// unixnu-appinst for iOS 26.5.2 (23F84): installs an IPA the way Apple's mobile_installation_proxy does. UniXNU's own tool calls
// LSApplicationWorkspace installApplication:withOptions:error:, which 23F84 left empty (always -4, "not implemented"; LSApplicationWorkspace.m:3015).
// Needs com.apple.private.InstallCoordination.allowed and mobileinstall.allowedSPI. usage: unixnu-appinst FILE.ipa | FOLDER.app
// A folder (an unpacked app) is moved, not copied: that needs room for the app once, an IPA needs room for itself and the unpacked app.
#import <Foundation/Foundation.h>
#include <copyfile.h>
#include <dlfcn.h>
#include <grp.h>
#include <objc/runtime.h>
#include <sys/stat.h>
#include <unistd.h>

@interface NSObject (UniXNUInstall)
- (id)initWithLegacyOptionsDictionary:(NSDictionary *)options;
+ (void)installApplication:(NSURL *)url consumeSource:(BOOL)consume options:(id)options
       legacyProgressBlock:(void (^)(NSDictionary *))progress completion:(void (^)(void))completion;
@end

int main(int argc, char **argv) {
  @autoreleasepool {
    if (argc != 2) { fprintf(stderr, "usage: unixnu-appinst FILE.ipa | FOLDER.app\n"); return 2; }
    NSString *source = [NSFileManager.defaultManager stringWithFileSystemRepresentation:argv[1] length:strlen(argv[1])];
    // The place Apple's installer uses; the service takes the copy away, the owner's file stays. On one volume the copy is a clone.
    NSString *staging = @"/private/var/mobile/Media/PublicStaging", *copy = [NSString stringWithFormat:@"%@/unixnu-%@.ipa", staging, NSUUID.UUID.UUIDString];
    struct stat info; if (stat(source.fileSystemRepresentation, &info)) { perror(source.fileSystemRepresentation); return 4; }
    const BOOL folder = S_ISDIR(info.st_mode);
    if (folder) {
      copy = source;   // must be readable and movable by user mobile
      if (geteuid() == 0) { setenv("HOME", "/private/var/mobile", 1); unsetenv("TMPDIR"); if (initgroups("mobile", 501) || setgid(501) || setuid(501)) { perror("user"); return 4; } }
    } else if (geteuid() == 0) {
      if (mkdir(staging.fileSystemRepresentation, 0755) == 0) chown(staging.fileSystemRepresentation, 501, 501);
      if (copyfile(source.fileSystemRepresentation, copy.fileSystemRepresentation, NULL, COPYFILE_CLONE)) { perror("copy"); return 4; }
      chown(copy.fileSystemRepresentation, 501, 501); chmod(copy.fileSystemRepresentation, 0644);
      // As mobile, like Apple's installer: the service keeps its state for each user.
      setenv("HOME", "/private/var/mobile", 1); unsetenv("TMPDIR");
      if (initgroups("mobile", 501) || setgid(501) || setuid(501)) { perror("user"); (folder ? 0 : unlink(copy.fileSystemRepresentation)); return 4; }
    } else if (copyfile(source.fileSystemRepresentation, copy.fileSystemRepresentation, NULL, COPYFILE_CLONE)) { perror("copy"); return 4; }
    dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);
    dlopen("/System/Library/PrivateFrameworks/InstallCoordination.framework/InstallCoordination", RTLD_NOW);
    Class installer = objc_getClass("IXAppInstallCoordinator"), options = objc_getClass("MIInstallOptions");
    if (!class_getClassMethod(installer, @selector(installApplication:consumeSource:options:legacyProgressBlock:completion:)) ||
        !class_getInstanceMethod(options, @selector(initWithLegacyOptionsDictionary:))) {
      fprintf(stderr, "this iOS has no such install service\n"); (folder ? 0 : unlink(copy.fileSystemRepresentation)); return 3;
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block BOOL finished = NO; __block NSDictionary *failure = nil; __block int shown = -100;
    id request = [[options alloc] initWithLegacyOptionsDictionary:@{@"PackageType": folder ? @"Developer" : @"Customer", @"AllowInstallLocalProvisioned": @YES}];
    [installer installApplication:[NSURL fileURLWithPath:copy] consumeSource:YES options:request legacyProgressBlock:^(NSDictionary *state) {
      if (state[@"Error"]) { failure = state; return; }   // the only place an error is told: the completion has no arguments
      int percent = [state[@"PercentComplete"] intValue];
      if (percent >= shown + 10) { shown = percent; fprintf(stderr, "%3d%% %s\n", percent, [[state[@"Status"] description] UTF8String]); }
    } completion:^{ finished = YES; dispatch_semaphore_signal(done); }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 600ll * NSEC_PER_SEC));
    (folder ? 0 : unlink(copy.fileSystemRepresentation));
    if (!finished) { fprintf(stderr, "no answer from the install service in 10 minutes\n"); return 5; }
    if (failure) { fprintf(stderr, "install failed: %s\n", failure.description.UTF8String); return 1; }
    fprintf(stderr, "installed\n"); return 0;
  }
}
