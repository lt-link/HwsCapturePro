/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_COMPAT_H
#define HWS_COMPAT_H
#include <linux/version.h>
#include <linux/fs.h>
#include <linux/hrtimer.h>
#include <media/v4l2-fh.h>
#include <media/videobuf2-v4l2.h>
/* Central upstream API boundaries, matching the reference driver for FH/VB2.
 * A vendor kernel backport may override the feature macros to match its actual
 * headers. A version branch is not a claim that every kernel was compiled. */
#ifndef HWS_V4L2_FH_HAS_FILE_ARG
#define HWS_V4L2_FH_HAS_FILE_ARG (LINUX_VERSION_CODE >= KERNEL_VERSION(6,18,0))
#endif
#ifndef HWS_HAVE_HRTIMER_SETUP
#define HWS_HAVE_HRTIMER_SETUP (LINUX_VERSION_CODE >= KERNEL_VERSION(6,13,0))
#endif
#ifndef HWS_VB2_HAS_WAIT_OPS
#define HWS_VB2_HAS_WAIT_OPS (LINUX_VERSION_CODE < KERNEL_VERSION(6,19,0))
#endif
/* New media core passes NULL as the legacy ioctl fh/priv argument. The
 * file's private_data remains the real v4l2_fh on both old and new kernels.
 * Use our accessor rather than file_to_v4l2_fh(), absent on older kernels. */
static inline struct v4l2_fh *hws_file_to_fh(struct file *file)
{
 return file->private_data;
}
static inline void hws_v4l2_fh_add(struct v4l2_fh *fh,struct file *file)
{
#if HWS_V4L2_FH_HAS_FILE_ARG
 v4l2_fh_add(fh,file); /* New core assigns file->private_data. */
#else
 file->private_data=fh;
 v4l2_fh_add(fh);
#endif
}
static inline void hws_v4l2_fh_del(struct v4l2_fh *fh,struct file *file)
{
#if HWS_V4L2_FH_HAS_FILE_ARG
 v4l2_fh_del(fh,file); /* New core clears file->private_data. */
#else
 v4l2_fh_del(fh);
 file->private_data=NULL;
#endif
}
static inline void hws_hrtimer_init(struct hrtimer *timer,
 enum hrtimer_restart (*callback)(struct hrtimer *))
{
#if HWS_HAVE_HRTIMER_SETUP
 hrtimer_setup(timer,callback,CLOCK_MONOTONIC,HRTIMER_MODE_ABS);
#else
 hrtimer_init(timer,CLOCK_MONOTONIC,HRTIMER_MODE_ABS);
 timer->function=callback;
#endif
}
#if HWS_VB2_HAS_WAIT_OPS
#define HWS_VB2_WAIT_OPS \
 .wait_prepare=vb2_ops_wait_prepare, \
 .wait_finish=vb2_ops_wait_finish,
#else
#define HWS_VB2_WAIT_OPS
#endif
#endif
