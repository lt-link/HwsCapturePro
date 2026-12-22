/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_MODES_H
#define HWS_MODES_H
#include "hws_config.h"
struct hws_size { u32 width,height; };
static const struct hws_size hws_sizes[]={
 {1920,1080},{3840,2160},{1280,720},{720,480},{720,576},
 {800,600},{1024,768},{1280,768},{1280,800},{1280,1024},
 {1360,768},{1440,900},{1680,1050},{1920,1200},{2560,1080},
 {2560,1440},{4096,2160}
};
/* Time-per-frame fractions, including common NTSC fractional rates. */
static const struct v4l2_fract hws_intervals[]={
 {1,15},{1,24},{1001,24000},{1,25},{1,30},{1001,30000},
 {1,50},{1,60},{1001,60000},{1,100},{1,120},{1001,120000},
 {1,144},{1,165},{1,240}
};
static bool hws_rate_allowed(u32 w,u32 h,const struct v4l2_fract *t)
{
 u32 maxfps=(w>2560 || h>1440)?60:(w>1920 || h>1200)?144:240;
 return (u64)t->denominator <= (u64)maxfps*t->numerator;
}
#endif
