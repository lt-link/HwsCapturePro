/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_FORMATS_H
#define HWS_FORMATS_H
#ifndef V4L2_PIX_FMT_Y210
#define V4L2_PIX_FMT_Y210 v4l2_fourcc('Y','2','1','0')
#endif
#ifndef V4L2_PIX_FMT_P010
#define V4L2_PIX_FMT_P010 v4l2_fourcc('P','0','1','0')
#endif
static bool hws_ten(u32 f)
{
 return f==V4L2_PIX_FMT_P010 || f==V4L2_PIX_FMT_Y210;
}
static bool hws_planar(u32 f)
{
 return f==V4L2_PIX_FMT_P010 || f==V4L2_PIX_FMT_NV12;
}
/* Pixel layout helpers for the native SG capture path. */
static bool hws_is_rgb(u32 fourcc)
{
 return fourcc==V4L2_PIX_FMT_XBGR32 || fourcc==V4L2_PIX_FMT_RGB24 || fourcc==V4L2_PIX_FMT_BGR24;
}
static unsigned int hws_stride(u32 fourcc, unsigned int w)
{
 if(fourcc==V4L2_PIX_FMT_Y210 || fourcc==V4L2_PIX_FMT_XBGR32)return w*4;
 return hws_is_rgb(fourcc) ? w * 3 :
        fourcc == V4L2_PIX_FMT_NV12 ? w : w * 2;
}
static unsigned int hws_image_size(u32 fourcc, unsigned int w, unsigned int h)
{
 return hws_stride(fourcc,w)*h*(hws_planar(fourcc)?3:2)/2;
}
/* Exact floor((index * source) / destination) stepping without division in
 * the pixel loop. Quotient/remainder are computed only once per frame. */
static inline void hws_scale_advance(u32 *pos,u32 *error,u32 step,u32 rem,u32 den)
{
 *pos+=step;*error+=rem;
 if(*error>=den){*error-=den;(*pos)++;}
}
/* Nearest-neighbour geometry, chroma selected as a 2-pixel pair.
 * Hardware RGB input is BGR; YUV input is Y0 U Y1 V.
 * Mapping and chroma rules match the previous division-based implementation.
 */
static void hws_render_frame(const u8 *src,u8 *dst,u32 fourcc,
                            u32 sw,u32 sh,u32 dw,u32 dh)
{
 u32 x,y,sy=0,ey=0,last_sy=~0U;
 u32 xstep=sw/dw,xrem=sw%dw,ystep=sh/dh,yrem=sh%dh;
 if(fourcc==V4L2_PIX_FMT_YUYV && sw==dw && sh==dh) {
  memcpy(dst,src,(size_t)dw*dh*2);return;
 }
 if(hws_is_rgb(fourcc)) {
  if(fourcc==V4L2_PIX_FMT_BGR24 && sw==dw && sh==dh) {
   memcpy(dst,src,(size_t)dw*dh*3);return;
  }
  for(y=0;y<dh;y++) {
   const u8 *line=src+(size_t)sy*sw*3;u8 *row=dst+(size_t)y*dw*3;
   u32 sx=0,ex=0;
   if(sy==last_sy)memcpy(row,row-(size_t)dw*3,(size_t)dw*3);
   else for(x=0;x<dw;x++) {
    const u8 *p=line+(size_t)sx*3;u8 *q=row+(size_t)x*3;
    if(fourcc==V4L2_PIX_FMT_RGB24){q[0]=p[2];q[1]=p[1];q[2]=p[0];}
    else {q[0]=p[0];q[1]=p[1];q[2]=p[2];}
    hws_scale_advance(&sx,&ex,xstep,xrem,dw);
   }
   last_sy=sy;hws_scale_advance(&sy,&ey,ystep,yrem,dh);
  }
 }else {
  u8 *uv=dst+(size_t)dw*dh;
  for(y=0;y<dh;y++) {
   u32 sx=0,ex=0,sy_next=sy+ystep+(ey+yrem>=dh);
   const u8 *line=src+(size_t)sy*sw*2;
   if(fourcc==V4L2_PIX_FMT_YUYV && sy==last_sy) {
    memcpy(dst+(size_t)y*dw*2,dst+(size_t)(y-1)*dw*2,(size_t)dw*2);
   }else for(x=0;x<dw;x+=2) {
    u32 sx0=sx,sx1,pair=sx0&~1U;u8 y0,y1;
    hws_scale_advance(&sx,&ex,xstep,xrem,dw);sx1=sx;
    hws_scale_advance(&sx,&ex,xstep,xrem,dw);
    y0=line[sx0*2];y1=line[sx1*2];
    if(fourcc==V4L2_PIX_FMT_YUYV) {
     u8 *q=dst+((size_t)y*dw+x)*2;
     q[0]=y0;q[1]=line[pair*2+1];q[2]=y1;q[3]=line[pair*2+3];
    }else {
     dst[(size_t)y*dw+x]=y0;dst[(size_t)y*dw+x+1]=y1;
     if(!(y&1)) {
      const u8 *next=src+(size_t)sy_next*sw*2;
      uv[(size_t)(y/2)*dw+x]=(line[pair*2+1]+next[pair*2+1]+1)/2;
      uv[(size_t)(y/2)*dw+x+1]=(line[pair*2+3]+next[pair*2+3]+1)/2;
     }
    }
   }
   last_sy=sy;hws_scale_advance(&sy,&ey,ystep,yrem,dh);
  }
 }
}
static inline void hws_store10(u8 *p,u32 sample)
{
 p[0]=(u8)(sample<<6);p[1]=(u8)(sample>>2);
}
#include "hws_text_masks.h"
/* Integer bilinear coverage scaling. No floating point or font APIs in kernel. */
static void hws_draw_text(u8 *dst,u32 fourcc,u32 w,u32 h,
 const struct hws_text_mask *mask,u32 text_height,u32 center_y)
{
 u32 th=max_t(u32,1,text_height),tw=max_t(u32,1,th*mask->width/mask->height);
 u32 maxw=max_t(u32,1,w*9/10),x0,y0,x,y,sx,sy=0,ex,ey=0;
 u32 xnum,ynum,xden,yden,xstep,xrem,ystep,yrem;
 if(tw>maxw){tw=maxw;th=max_t(u32,1,tw*mask->height/mask->width);}
 th=min(th,h);x0=(w-tw)/2;y0=center_y>th/2?center_y-th/2:0;
 if(y0+th>h)y0=h-th;
 xnum=(mask->width-1)*256;ynum=(mask->height-1)*256;
 xden=max_t(u32,1,tw-1);yden=max_t(u32,1,th-1);
 xstep=xnum/xden;xrem=xnum%xden;ystep=ynum/yden;yrem=ynum%yden;
 for(y=0;y<th;y++) {
  u32 iy=sy>>8,fy=sy&255,ny=min(iy+1,mask->height-1);sx=0;ex=0;
  for(x=0;x<tw;x++) {
   u32 ix=sx>>8,fx=sx&255,nx=min(ix+1,mask->width-1);
   u32 top=mask->pixels[iy*mask->width+ix]*(256-fx)+mask->pixels[iy*mask->width+nx]*fx;
   u32 bottom=mask->pixels[ny*mask->width+ix]*(256-fx)+mask->pixels[ny*mask->width+nx]*fx;
   u32 alpha=(top*(256-fy)+bottom*fy+32768)>>16;
   size_t pixel=(size_t)(y0+y)*w+x0+x;
   if(hws_ten(fourcc))hws_store10(dst+pixel*(hws_planar(fourcc)?2:4),64+(alpha*876+127)/255);
   else if(hws_is_rgb(fourcc))memset(dst+pixel*(fourcc==V4L2_PIX_FMT_XBGR32?4:3),alpha,3);
   else if(fourcc==V4L2_PIX_FMT_NV12)dst[pixel]=16+(alpha*219+127)/255;
   else dst[pixel*2]=16+(alpha*219+127)/255;
   hws_scale_advance(&sx,&ex,xstep,xrem,xden);
  }
  hws_scale_advance(&sy,&ey,ystep,yrem,yden);
 }
}
static void hws_message_background(u8 *dst,u32 fourcc,u32 w,u32 h)
{
 u32 i;
 if(hws_is_rgb(fourcc))memset(dst,0,hws_image_size(fourcc,w,h));
 else if(hws_ten(fourcc)){
  u32 count=hws_image_size(fourcc,w,h)/2;
  for(i=0;i<count;i++)hws_store10(dst+i*2,(hws_planar(fourcc)?i>=w*h:i&1)?512:64);
 }
 else if(fourcc==V4L2_PIX_FMT_NV12){memset(dst,16,w*h);memset(dst+w*h,128,w*h/2);}
 else for(i=0;i<w*h;i++){dst[i*2]=16;dst[i*2+1]=128;}
}
static void hws_render_novideo(u8 *dst,u32 fourcc,u32 w,u32 h)
{
 hws_message_background(dst,fourcc,w,h);
 hws_draw_text(dst,fourcc,w,h,&hws_text_novideo,max_t(u32,8,h/10),h/2);
}
static void hws_render_conflict(u8 *dst,u32 fourcc,u32 w,u32 h)
{
 hws_message_background(dst,fourcc,w,h);
 hws_draw_text(dst,fourcc,w,h,&hws_text_conflict,max_t(u32,6,h/20),h*45/100);
 hws_draw_text(dst,fourcc,w,h,&hws_text_hint,max_t(u32,4,h/38),h*55/100);
}
#endif
