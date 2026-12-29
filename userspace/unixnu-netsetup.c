// SPDX-License-Identifier: BSD-2-Clause-Patent
// unixnu-netsetup: gives iOS a Wi-Fi network service (en0, DHCP) when it has none.
// iOS writes /var/preferences/SystemConfiguration/preferences.plist at its first start. When en0 did not exist then, there is no network set and
// configd never asks for an address: joined, but nothing is ever sent. The entries are those configd makes itself; the same cure as ios-guacamole's
// "netprefs" and ios-redfin's sunfish-netprefs.py, but through iOS's own preferences lock and notification, and only when en0 has no service yet:
// settings made later in the Settings app stay. Runs once at each start as a launchd job; its log has no addresses or network names.
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// Exported by SystemConfiguration on iOS; its SDK header hides them.
typedef const struct __SCPreferences *Prefs;
extern Prefs SCPreferencesCreate(CFAllocatorRef, CFStringRef name, CFStringRef id);
extern Boolean SCPreferencesLock(Prefs, Boolean wait);
extern Boolean SCPreferencesUnlock(Prefs);
extern Boolean SCPreferencesCommitChanges(Prefs);
extern Boolean SCPreferencesApplyChanges(Prefs);
extern CFPropertyListRef SCPreferencesGetValue(Prefs, CFStringRef);
extern Boolean SCPreferencesSetValue(Prefs, CFStringRef, CFPropertyListRef);
extern int SCError(void);
extern const char *SCErrorString(int);

#define SERVICE "5EE7C0DE-5EE7-4000-8000-00000000E000"
#define SET "5EE7C0DE-5EE7-4000-8000-00000000A000"
static const char kDefaults[] =
  "<plist version=\"1.0\"><dict>"
  "<key>service</key><dict><key>DNS</key><dict/><key>IPv4</key><dict><key>ConfigMethod</key><string>DHCP</string></dict>"
  "<key>IPv6</key><dict><key>ConfigMethod</key><string>Automatic</string></dict>"
  "<key>Proxies</key><dict><key>ExceptionsList</key><array><string>*.local</string><string>169.254/16</string></array><key>FTPPassive</key><integer>1</integer></dict>"
  "<key>Interface</key><dict><key>DeviceName</key><string>en0</string><key>Hardware</key><string>AirPort</string><key>Type</key><string>Ethernet</string>"
  "<key>UserDefinedName</key><string>Wi-Fi</string></dict><key>UserDefinedName</key><string>Wi-Fi</string></dict>"
  "<key>set</key><dict><key>Network</key><dict><key>Global</key><dict><key>IPv4</key><dict><key>ServiceOrder</key><array/></dict></dict>"
  "<key>Interface</key><dict/><key>Service</key><dict/></dict><key>UserDefinedName</key><string>Automatic</string></dict>"
  "<key>link</key><dict><key>__LINK__</key><string>/NetworkServices/" SERVICE "</string></dict></dict></plist>";

static CFMutableDictionaryRef child(CFMutableDictionaryRef parent, CFStringRef key) {   // the mutable dictionary at key, made when missing
  CFTypeRef v = CFDictionaryGetValue(parent, key);
  if (v && CFGetTypeID(v) == CFDictionaryGetTypeID()) return (CFMutableDictionaryRef)v;
  CFMutableDictionaryRef made = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue(parent, key, made);
  CFRelease(made);
  return made;
}
static CFMutableDictionaryRef copyMutable(Prefs p, CFStringRef key) {
  CFTypeRef v = SCPreferencesGetValue(p, key);
  if (v && CFGetTypeID(v) == CFDictionaryGetTypeID())
    return (CFMutableDictionaryRef)CFPropertyListCreateDeepCopy(NULL, v, kCFPropertyListMutableContainers);
  return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}
static void findEn0(const void *key, const void *value, void *found) {
  (void)key;
  if (CFGetTypeID(value) != CFDictionaryGetTypeID()) return;
  CFTypeRef interface = CFDictionaryGetValue(value, CFSTR("Interface"));
  if (!interface || CFGetTypeID(interface) != CFDictionaryGetTypeID()) return;
  CFTypeRef name = CFDictionaryGetValue(interface, CFSTR("DeviceName"));
  if (name && CFEqual(name, CFSTR("en0"))) *(Boolean *)found = true;
}
static int fail(const char *step) { fprintf(stderr, "netsetup: %s: %s\n", step, SCErrorString(SCError())); return 1; }

// Adds the service to the preferences' three entries. -1 unreadable, 0 en0 has a service already, 1 added to the current set, 2 added with a new set.
static int merge(CFMutableDictionaryRef services, CFMutableDictionaryRef sets, CFTypeRef current) {
  Boolean found = false;
  CFDictionaryApplyFunction(services, findEn0, &found);
  if (found) return 0;
  CFDataRef xml = CFDataCreate(NULL, (const UInt8 *)kDefaults, sizeof kDefaults - 1);
  CFDictionaryRef defaults = CFPropertyListCreateWithData(NULL, xml, kCFPropertyListMutableContainers, NULL, NULL);
  CFRelease(xml);
  if (!defaults) return -1;
  CFDictionarySetValue(services, CFSTR(SERVICE), CFDictionaryGetValue(defaults, CFSTR("service")));
  CFMutableDictionaryRef set = NULL;
  if (current && CFGetTypeID(current) == CFStringGetTypeID() && CFStringHasPrefix(current, CFSTR("/Sets/"))) {
    CFStringRef id = CFStringCreateWithSubstring(NULL, current, CFRangeMake(6, CFStringGetLength(current) - 6));
    CFTypeRef v = CFDictionaryGetValue(sets, id);
    if (v && CFGetTypeID(v) == CFDictionaryGetTypeID()) set = (CFMutableDictionaryRef)v;
    CFRelease(id);
  }
  const int result = set ? 1 : 2;
  if (!set) {
    CFDictionarySetValue(sets, CFSTR(SET), CFDictionaryGetValue(defaults, CFSTR("set")));
    set = (CFMutableDictionaryRef)CFDictionaryGetValue(sets, CFSTR(SET));
  }
  CFMutableDictionaryRef network = child(set, CFSTR("Network"));
  CFDictionarySetValue(child(network, CFSTR("Service")), CFSTR(SERVICE), CFDictionaryGetValue(defaults, CFSTR("link")));
  CFMutableDictionaryRef order = child(child(network, CFSTR("Global")), CFSTR("IPv4"));
  CFTypeRef old = CFDictionaryGetValue(order, CFSTR("ServiceOrder"));
  CFMutableArrayRef list = old && CFGetTypeID(old) == CFArrayGetTypeID() ? CFArrayCreateMutableCopy(NULL, 0, old) : CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
  CFArrayAppendValue(list, CFSTR(SERVICE));
  CFDictionarySetValue(order, CFSTR("ServiceOrder"), list);
  CFRelease(list); CFRelease(defaults);
  return result;
}
static int setup(void) {   // through iOS's preferences: configd is told at once. 0 done, 1 try again
  Prefs p = SCPreferencesCreate(NULL, CFSTR("unixnu-netsetup"), NULL);
  if (!p) return fail("open");
  if (!SCPreferencesLock(p, true)) { const int r = fail("lock"); CFRelease(p); return r; }
  CFMutableDictionaryRef services = copyMutable(p, CFSTR("NetworkServices")), sets = copyMutable(p, CFSTR("Sets"));
  const int added = merge(services, sets, SCPreferencesGetValue(p, CFSTR("CurrentSet")));
  int result = 1;
  if (added < 0) fprintf(stderr, "netsetup: defaults unreadable\n");
  else if (!added) { fprintf(stderr, "netsetup: en0 already has a service, nothing changed\n"); result = 0; }
  else if (!SCPreferencesSetValue(p, CFSTR("NetworkServices"), services) || !SCPreferencesSetValue(p, CFSTR("Sets"), sets) ||
           (added == 2 && !SCPreferencesSetValue(p, CFSTR("CurrentSet"), CFSTR("/Sets/" SET)))) fail("set");
  else if (!SCPreferencesCommitChanges(p)) fail("save");
  else {
    result = 0;
    if (!SCPreferencesApplyChanges(p)) fail("apply (saved: used from the next start)");
    fprintf(stderr, "netsetup: Wi-Fi service added for en0, %s\n", added == 2 ? "in a new set" : "in the current set");
  }
  SCPreferencesUnlock(p);
  CFRelease(services); CFRelease(sets); CFRelease(p);
  return result;
}
static int setupFile(const char *path) {   // the fallback: the file itself, replaced in one step; configd reads it at the next start. 0 done
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
  CFReadStreamRef in = CFReadStreamCreateWithFile(NULL, url);
  CFRelease(url);
  CFMutableDictionaryRef root = NULL;
  if (in && CFReadStreamOpen(in)) { root = (CFMutableDictionaryRef)CFPropertyListCreateWithStream(NULL, in, 0, kCFPropertyListMutableContainers, NULL, NULL); CFReadStreamClose(in); }
  if (in) CFRelease(in);
  if (!root || CFGetTypeID(root) != CFDictionaryGetTypeID()) { fprintf(stderr, "netsetup: file unreadable, left alone\n"); if (root) CFRelease(root); return 1; }
  const int added = merge(child(root, CFSTR("NetworkServices")), child(root, CFSTR("Sets")), CFDictionaryGetValue(root, CFSTR("CurrentSet")));
  int result = 1;
  if (!added) { fprintf(stderr, "netsetup: en0 already has a service, nothing changed\n"); result = 0; }
  else if (added > 0) {
    if (added == 2) CFDictionarySetValue(root, CFSTR("CurrentSet"), CFSTR("/Sets/" SET));
    CFDataRef out = CFPropertyListCreateData(NULL, root, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    char temporary[1024];
    snprintf(temporary, sizeof temporary, "%s.unixnu", path);
    const int fd = out ? open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
    const Boolean written = fd >= 0 && write(fd, CFDataGetBytePtr(out), (size_t)CFDataGetLength(out)) == CFDataGetLength(out) && !fsync(fd);
    if (fd >= 0) close(fd);
    if (written && !rename(temporary, path)) { result = 0; fprintf(stderr, "netsetup: Wi-Fi service written to the file, used from the next start\n"); }
    else { fprintf(stderr, "netsetup: write failed (%d)\n", errno); unlink(temporary); }
    if (out) CFRelease(out);
  }
  CFRelease(root);
  return result;
}
int main(int argc, char **argv) {
  if (argc > 1) return setupFile(argv[1]);   // scripts/check-zeus-netsetup.py
  for (int i = 0; i < 6; ++i) {   // configd may still be starting
    if (!setup()) return 0;
    sleep(5);
  }
  setupFile("/private/var/preferences/SystemConfiguration/preferences.plist");
  return 0;   // launchd does not start it again before the next start of the phone
}
