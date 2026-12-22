/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_PIXELS_H
#define HWS_PIXELS_H
/* H10P is NOT a V4L2 layout. The fifth byte holds four pairs of MSBs. */
struct hws_pair { u32 y0,u,y1,v; };
static inline struct hws_pair hws_unpack(const u8 *p,bool ten)
{
 struct hws_pair q;
 if(ten){
  q.y0=p[0]|((p[4]&3)<<8);q.u=p[1]|((p[4]&12)<<6);
  q.y1=p[2]|((p[4]&48)<<4);q.v=p[3]|((p[4]&192)<<2);
 }else{
  q.y0=p[0]<<2;q.u=p[1]<<2;q.y1=p[2]<<2;q.v=p[3]<<2;
 }
 return q;
}
static void hws_rgb_pixel(u8 *p,u32 f,int y,int u,int v,u32 color)
{
 /* Q8, 601/709/2020 non-constant luminance, no transfer remapping. */
 static const int coeff[2][3][5]={
  {{256,359,88,183,454},{256,403,48,120,475},{256,377,42,146,482}},
  {{298,409,100,208,516},{298,459,55,136,541},{298,430,48,167,548}}
 };
 unsigned m=(color>>1)&3;
 bool limited=!(color&128)||(color&1);
 const int *k=coeff[limited][(color&128)&&m?m-1:1];
 int l=(y-(limited?64:0))*k[0]+512;
 u-=512;v-=512;
 p[f==V4L2_PIX_FMT_RGB24?0:2]=clamp((l+k[1]*v)>>10,0,255);
 p[1]=clamp((l-k[2]*u-k[3]*v)>>10,0,255);
 p[f==V4L2_PIX_FMT_RGB24?2:0]=clamp((l+k[4]*u)>>10,0,255);
 if(f==V4L2_PIX_FMT_XBGR32)p[3]=0;
}
/* Integer box filtering for common 4K -> 1080/720 reductions. */
static bool hws_box(const u8 *src,u8 *dst,u32 wire,u32 f,u32 sw,u32 sh,u32 dw,u32 dh)
{
 u32 scale=sw/dw,x,y,i,j,n=scale*scale;
 if((scale!=2 && scale!=3) || sw!=scale*dw || sh!=scale*dh || wire>1 ||
    hws_ten(f) || hws_is_rgb(f)!=(wire==0))return false;
 for(y=0;y<dh;y++){
  if(!wire){
   u32 bpp=f==V4L2_PIX_FMT_XBGR32?4:3;
   for(x=0;x<dw;x++){
    u8 *out=dst+(y*dw+x)*bpp;
    u32 sum[3]={0};
    for(i=0;i<scale;i++)for(j=0;j<scale;j++){
     const u8 *p=src+((y*scale+i)*sw+x*scale+j)*3;
     sum[0]+=p[0];sum[1]+=p[1];sum[2]+=p[2];
    }
    for(i=0;i<3;i++)out[i]=(sum[f==V4L2_PIX_FMT_RGB24?2-i:i]+n/2)/n;
    if(bpp==4)out[3]=0;
   }
  }else for(x=0;x<dw;x+=2){
   u32 a=0,b=0,u=0,v=0;
   for(i=0;i<scale;i++)for(j=0;j<scale;j++){
    const u8 *p=src+((y*scale+i)*sw+x*scale)*2;
    a+=p[j*2];b+=p[(scale+j)*2];u+=p[j*4+1];v+=p[j*4+3];
   }
   a=(a+n/2)/n;b=(b+n/2)/n;u=(u+n/2)/n;v=(v+n/2)/n;
   if(f==V4L2_PIX_FMT_YUYV){
    u8 *out=dst+(y*dw+x)*2;
    out[0]=a;out[1]=u;out[2]=b;out[3]=v;
   }else{
    u8 *uv=dst+(dh+y/2)*dw+x;
    dst[y*dw+x]=a;dst[y*dw+x+1]=b;
    if(y&1){u=(u+uv[0]+1)/2;v=(v+uv[1]+1)/2;}
    uv[0]=u;uv[1]=v;
   }
  }
 }
 return true;
}
/* Output size is validated by deliver(). */
static void hws_convert(const u8 *src,u8 *dst,u32 wire,u32 f,u32 sw,u32 sh,
                        u32 dw,u32 dh,u32 color)
{
 u32 w=dw,h=dh,ox,oy,x,y,stride=hws_stride(f,dw);
 u32 bpp=f==V4L2_PIX_FMT_XBGR32?4:3;
 bool planar=hws_planar(f),ten=hws_ten(f);
 if(sw*dh>dw*sh)h=(sh*dw/sw)&~1u;
 else w=(sw*dh/sh)&~1u;
 ox=((dw-w)/2)&~1u;oy=((dh-h)/2)&~1u;
 if(w!=dw || h!=dh){
  hws_message_background(dst,f,dw,dh);
  if(!hws_is_rgb(f) && (color&129)==128){
   for(y=0;y<dh;y++)for(x=0;x<dw;x++)
    memset(dst+y*stride+x*(ten?2:1)*(planar?1:2),0,ten?2:1);
  }
 }
 if(!w || !h)return;
 for(y=0;y<h;y++){
  u32 row=y*sh/h;
  u32 row2=planar && !(y&1)?(y+1)*sh/h:row;
  u8 *line=dst+(oy+y)*stride;
  u32 pair=0,err=0,step=sw/w,rem=sw%w;
  for(x=0;x<w;x+=2){
   u32 col=ox+x;
   if(!wire){
    const u8 *p=src+(row*sw+2*pair)*3;
    u32 j;
    for(j=0;j<2;j++,p+=3){
     u8 *to=line+(col+j)*bpp;
     to[0]=p[f==V4L2_PIX_FMT_RGB24?2:0];to[1]=p[1];to[2]=p[f==V4L2_PIX_FMT_RGB24?0:2];
     if(bpp==4)to[3]=0;
    }
   }else{
    u32 n=wire==2?5:4;
    struct hws_pair q=hws_unpack(src+(row*(sw/2)+pair)*n,wire==2);
    if(hws_is_rgb(f)){
     hws_rgb_pixel(line+col*bpp,f,q.y0,q.u,q.v,color);
     hws_rgb_pixel(line+(col+1)*bpp,f,q.y1,q.u,q.v,color);
    }else if(planar){
     if(ten){hws_store10(line+col*2,q.y0);hws_store10(line+col*2+2,q.y1);}
     else{line[col]=q.y0>>2;line[col+1]=q.y1>>2;}
     if(!(y&1)){
      struct hws_pair r=hws_unpack(src+(row2*(sw/2)+pair)*n,wire==2);
      u8 *uv=dst+(dh+(oy+y)/2)*stride+col*(ten?2:1);
      if(ten){hws_store10(uv,(q.u+r.u+1)/2);hws_store10(uv+2,(q.v+r.v+1)/2);}
      else{uv[0]=(q.u+r.u+1)>>3;uv[1]=(q.v+r.v+1)>>3;}
     }
    }else if(ten){
     u8 *p=line+col*4;
     hws_store10(p,q.y0);hws_store10(p+2,q.u);hws_store10(p+4,q.y1);hws_store10(p+6,q.v);
    }else{
     u8 *p=line+col*2;
     p[0]=q.y0>>2;p[1]=q.u>>2;p[2]=q.y1>>2;p[3]=q.v>>2;
    }
   }
   hws_scale_advance(&pair,&err,step,rem,w);
  }
 }
}
#endif
