/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The note that lets iOS keep its app database (LaunchServices) from one start to the next: patches/xnu-12377/zeus-staged-union.patch drops the
 * database at each start unless this file says "clean", because one written back before a sudden power-off can miss apps. ZeusGpuProbe.cpp's CPU
 * monitor writes "clean" once lsd has been quiet for a minute and "busy" as soon as it works again (an app being installed). */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
int zeus_ls_store_note(int clean);
int zeus_ls_store_note(int clean) {
  /* the same length, so that the file is only ever overwritten */
  static const char text[2][17] = {"busy  23F84 v1 \n", "clean 23F84 v1 \n"};
  vfs_context_t ctx = vfs_context_kernel(); vnode_t vp = NULL; int resid = 0;
  int error = vnode_open("/private/var/ngpu/zeus-ls-store", FWRITE | O_CREAT | O_NOFOLLOW, 0644, 0, &vp, ctx);
  if (error) return error;
  if (vnode_vtype(vp) != VREG) error = EINVAL;
  else error = vn_rdwr(UIO_WRITE, vp, (caddr_t)(uintptr_t)text[clean ? 1 : 0], 16, 0, UIO_SYSSPACE, IO_NOAUTH | IO_SYNC,
      vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
  if (!error && resid) error = EIO;
  int closing = vnode_close(vp, FWRITE, ctx);
  return error ? error : closing;
}
