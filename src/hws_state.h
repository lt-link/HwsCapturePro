/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_STATE_H
#define HWS_STATE_H
static u64 hws_time(void){return div_u64(ktime_get_ns(),100);}
static void hws_event(struct hws *d,u32 kind,u32 subject,u32 a,u32 b,u32 c,u32 data)
{
 struct HWS_CAPTURE_EVENT_REPORT *r=&d->events;
 struct HWS_CAPTURE_EVENT e={hws_time(),kind,subject,a,b,c,data};
 unsigned long flags;
 spin_lock_irqsave(&d->event_lock,flags);
 if(r->Count==HWS_CAPTURE_EVENT_COUNT){
  memmove(r->Events,r->Events+1,(r->Count-1)*sizeof(e));
  r->Count--;
 }
 r->Events[r->Count++]=e;r->Total++;
 spin_unlock_irqrestore(&d->event_lock,flags);
 if(READ_ONCE(media_debug))
  dev_info_ratelimited(&d->pci->dev,"[HWS] event=%u subject=%u data=%x/%x/%x/%x\n",kind,subject,a,b,c,data);
}
static bool hws_fixed(struct hws *d){return fixed_fps;}
static bool hws_yuy_only(struct hws *d){return HWS_YUY2_ONLY || (d->policy&1);}
static u32 hws_demand(struct hws *d,u32 f)
{
 if(hws_ten(f))return 2;
 return hws_is_rgb(f) && !hws_yuy_only(d)?0:1;
}
static bool hws_conflict(struct hws *d,u32 f)
{
 return !(d->features&HWS_PRO_H10P) && hws_demand(d,f)!=d->wire;
}
static bool hws_geometry(struct hws *d,u32 status,u32 timing)
{
 u32 w=timing&65535,h=timing>>16;
 return status!=~0U && (status&video_config(d)->status_mask) && w>=64 && w<=4096 &&
        h>=32 && h<=2160 && !(h&1) && !(w&(d->pad_dma?1:7)) &&
        (!(status&0x100) || (w==1920 && h==1080));
}
static bool hws_source(struct hws *d,u32 *generation,u32 *color)
{
 u32 before,wire,source,live,after;
 if(!(d->features&HWS_PRO_H10P)){
  live=rd(d,0x415c);*generation=0;*color=0;
  if((live&0xffffff80)==0x43530080)
   *color=128|((live&8)?4:2)|((!(live&3)||(live&4))?1:0);
  return true;
 }
 before=rd(d,0x42a8);wire=rd(d,0x4028);source=rd(d,0x42a4);
 live=rd(d,0x415c);after=rd(d,0x42a8);
 *generation=before;*color=(source>>16)&255;
 return before!=~0U && before==after && live!=~0U && (live&128) &&
        wire==d->wire && (source&255)==(wire==2);
}
static bool hws_current(struct hws *d,u32 generation)
{
 u32 now,color;
 u32 status=rd(d,video_config(d)->status_reg);
 return status!=~0U && (status&video_config(d)->status_mask) &&
  hws_source(d,&now,&color) && now==generation &&
  rd(d,video_config(d)->timing_reg)==(d->source_width|(d->source_height<<16));
}
static bool hws_tail_release(struct hws *d)
{
 return d->pci->device==0x9001 && (d->release==0x26112901 ||
        d->release==0x26113001 || d->release==0x26113002);
}
#endif
