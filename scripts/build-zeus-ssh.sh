#!/bin/bash
# SSH for zeus: dropbear, dash (iOS has no /bin/sh), toybox and iOSPlus10's oslogstream, arm64e for iOS 26.0, signed ad hoc. After akshaynexus/iOSPlus10
# userland/ssh/build.sh (MIT). usage: build-zeus-ssh.sh WORK   (WORK/src/{dropbear,dash,toybox} unpacked, WORK/gsed = GNU sed) -> WORK/ios
set -euo pipefail
W=$(cd "$1" && pwd); H=$(cd "$(dirname "$0")/../userspace/ssh" && pwd); B=$W/build; O=$W/ios
SDK=$(xcrun --sdk iphoneos --show-sdk-path); CC=$(xcrun --sdk iphoneos --find clang)
rm -rf "$B" "$O"; mkdir -p "$B/gnubin" "$O"; ln -s "$W/gsed" "$B/gnubin/sed"
printf '#!/bin/sh\nexec "%s" -target arm64e-apple-ios26.0 -isysroot "%s" -I"%s/compat" "$@"\n' "$CC" "$SDK" "$H" > "$B/ios-cc"; chmod +x "$B/ios-cc"
dropbear() {
  cp -R "$W/src/dropbear" "$B/dropbear"; cd "$B/dropbear"; cp "$H/localoptions.h" .
  # root's shell in iOS's passwd is /bin/sh, which iOS does not have
  python3 - <<'P'
p='src/common-session.c'; s=open(p).read(); a='const char* get_user_shell() {\n'; assert s.count(a)==1
open(p,'w').write(s.replace(a,a+'\tif (1) return "/usr/libexec/unixnu-sh";\n'))
P
  CC="$B/ios-cc" ./configure --host=aarch64-apple-darwin --disable-zlib --disable-lastlog --disable-utmp --disable-utmpx --disable-wtmp --disable-wtmpx \
    --disable-pututline --disable-pututxline --disable-pam --enable-bundled-libtom CFLAGS=-O2 > configure.log 2>&1
  make PROGRAMS="dropbear dropbearkey scp" MULTI=1 -j6 > make.log 2>&1; cp dropbearmulti "$O/unixnu-dropbear"
}
dash() {
  cp -R "$W/src/dash" "$B/dash"; cd "$B/dash"
  CC="$B/ios-cc" CC_FOR_BUILD=clang ac_cv_func_strchrnul=no ./configure --host=aarch64-apple-darwin --without-libedit CFLAGS=-O2 > configure.log 2>&1
  make -j6 > make.log 2>&1; cp src/dash "$O/unixnu-sh"
}
toybox() {
  cp -R "$W/src/toybox" "$B/toybox"; cd "$B/toybox"
  { grep -v '^CONFIG_READAHEAD=' scripts/macos_miniconfig; printf 'CONFIG_%s=y\n' DD DIFF TR GZIP GUNZIP SYNC; } > zeus.miniconfig
  export PATH="$B/gnubin:$PATH"
  KCONFIG_ALLCONFIG=zeus.miniconfig HOSTCC=clang scripts/genconfig.sh -n > config.log 2>&1
  CC="$B/ios-cc" HOSTCC=clang SED="$W/gsed" make -j6 toybox > make.log 2>&1; cp toybox "$O/unixnu-toybox"
  # the applets of this build, one name each
  { echo 'static const char *const kApplets[] = {'; "$W/gsed" -nE 's/^USE_[A-Z0-9_]+\((NEWTOY|OLDTOY)\(([a-z0-9_-]+),.*/\1 \2/p' generated/newtoys.h | while read -r _ n; do
      c=$(echo "$n" | tr 'a-z-' 'A-Z_'); grep -q "^#define CFG_$c 1" generated/config.h && [ "$n" != toybox ] && [ "$n" != sh ] && echo "\"$n\","; done; echo '0};'; } > "$B/applets.h"
}
(dropbear) & a=$!; (dash) & b=$!; (toybox) & c=$!; r=0; for p in $a $b $c; do wait $p || r=1; done
[ $r = 0 ] || { tail -4 "$B"/*/make.log; exit 1; }
"$B/ios-cc" -Os -Wall -Wextra -Werror -I"$B" "$H/unixnu-sshd.c" -o "$O/unixnu-sshd"
"$B/ios-cc" -Os -fobjc-arc -framework Foundation "$H/oslogstream.m" -o "$O/unixnu-oslogstream"
chmod 755 "$O"/*; for f in "$O"/*; do xcrun strip -x "$f" 2>/dev/null; xcrun vtool -show-build "$f" | grep -q 'minos 26.0'; echo "$(basename "$f") $(stat -f %z "$f")"; done
echo "$(grep -c '^"' "$B/applets.h") commands"; echo ZEUS_SSH_BUILD_OK
