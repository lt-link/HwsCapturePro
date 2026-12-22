/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_CONFIG_H
#define HWS_CONFIG_H
/* Default for direct loads. Installers select the fixed_fps module parameter.
 * 0: deliver on source DMA completion, ignoring negotiated output FPS.
 * 1: deliver at negotiated FPS, dropping/repeating the latest complete frame.
 */
#define VideoLive 0
#if VideoLive != 0 && VideoLive != 1
#error "VideoLive must be 0 or 1"
#endif
/* 0: normal formats and hardware-gated H10P.
 * 1: limit 8-bit capture to YUY2 (YUYV/NV12). Native H10P remains independent.
 * RGB24/BGR24/XBGR32 are disabled. YUYV/NV12 readers share the same wire format.
 * This is a driver-wide compile-time setting; it does not write MCU Flash.
 */
#define HWS_YUY2_ONLY 0
#if HWS_YUY2_ONLY != 0 && HWS_YUY2_ONLY != 1
#error "HWS_YUY2_ONLY must be 0 or 1"
#endif
#endif
