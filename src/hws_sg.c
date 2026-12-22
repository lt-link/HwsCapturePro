// SPDX-License-Identifier: GPL-2.0-only
/* HWS native SG ABI1 video and ALSA capture backend. */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/dma-mapping.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/vmalloc.h>
#include <linux/delay.h>
#include <linux/version.h>
#include <linux/hrtimer.h>
#include <linux/math64.h>
#include <linux/kref.h>
#include <linux/jiffies.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <media/v4l2-device.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-fh.h>
#include <media/v4l2-event.h>
#include <media/videobuf2-vmalloc.h>
#include <media/videobuf2-v4l2.h>
#include "hws_diagnostics.h"
#include "hws_compat.h"
#include "hws_formats.h"
#include "hws_pixels.h"
#include "hws_products.h"
#include "hws_modes.h"
/* One read-only setting per module load, shared across cards. */
static bool fixed_fps = VideoLive;
module_param(fixed_fps, bool, 0444);
MODULE_PARM_DESC(fixed_fps, "0: source cadence (default), 1: negotiated V4L2 cadence");
static bool media_debug;
module_param(media_debug, bool, 0644);
MODULE_PARM_DESC(media_debug, "Enable media lifecycle and periodic audio statistics");
#define MAGIC 0x48575347
#define ABI 0x00010001
#define CHUNK (1024*1024)
#define BLOCKS 26
struct block { void *cpu; dma_addr_t dma; size_t len; };
struct bank { struct block block[BLOCKS]; u32 count,bytes,cookie,seq,generation,color;bool valid; };
struct buffer { struct vb2_v4l2_buffer vb; struct list_head node; };
struct hws;
struct hws_client {
 struct v4l2_fh fh;struct hws *dev;struct list_head node,buffers;
 struct vb2_queue queue;spinlock_t qlock;
 struct hrtimer cadence_timer;struct work_struct cadence_work;
 struct v4l2_fract interval;u64 cadence_epoch,ticks,period_ns,last_stamp;
 u32 width,height,fourcc,sequence;bool streaming,timer_started,format_conflict;
};
struct audio_bank { struct block block; u32 cookie,seq; };
#define HWS_READERS 8
#define HWS_FIFO_FRAMES 4096U
struct hws_reader {
 struct snd_pcm_substream *sub;
 snd_pcm_uframes_t pos,partial;
 bool prepared,active;
};
struct hws_audio {
 struct hws *dev;
 const struct hws_audio_config *config;
 struct audio_bank bank[2];
 unsigned int channel,next,users,prepared;
 bool fault,retry_gate,clock_on;
 u8 gate_closed; /* Outstanding banks at the last gate close. */
 struct hws_reader reader[HWS_READERS];
 spinlock_t lock;
 struct work_struct work,pump;
 struct hrtimer clock;
 u32 *fifo;
 u32 head,fill;
 u64 deadline,completed,silence,frames;
 unsigned long last_data,last_report;
 atomic_t irq_count;
};
struct hws {
 bool fault_pending,blocked,pad_dma,tail,stopping;
 u32 dip,features,release,policy,options,latency,wire,color,generation;
 spinlock_t event_lock;
 struct HWS_CAPTURE_EVENT_REPORT events;
 struct HWS_CAPTURE_DIAGNOSTICS_V3 diag;
 atomic_t irqs,audio_drops;
 spinlock_t gate_lock;
 bool offline;
 u32 audio_mask;
 unsigned long last_frame,retry_at,last_output_check;
 u32 checked_claims,checked_submits;
 bool recovering;
 struct kref refs;
 struct snd_card *sound[HWS_MAX_AUDIO_CHANNELS];struct hws_audio audio[HWS_MAX_AUDIO_CHANNELS];
 struct delayed_work audio_poll,signal_poll;
 struct list_head clients;unsigned int video_users,client_count;
 bool video_active,ready,reconfiguring,no_video;
 atomic_t cookies;
 const struct hws_product *product;
 struct pci_dev *pci; void __iomem *bar; struct v4l2_device v4l2;
 struct video_device video;struct mutex lock;
 struct work_struct work;struct workqueue_struct *video_wq;
 struct bank bank[2]; struct block fence; u8 *latest;
 struct mutex frame_lock;

 u32 source_width,source_height;bool cached;
 u32 fourcc,next; bool running,removed,quarantine,ever_run;
};
/* Only an invariant signature or removal state, never arbitrary data,
 * can mark the BAR inaccessible. All-ones is valid payload elsewhere. */
static bool hws_offline(struct hws *d)
{
 return READ_ONCE(d->offline) || pci_channel_offline(d->pci);
}
static u32 rd(struct hws *d,u32 off)
{
 u32 val;
 if(hws_offline(d))return ~0U;
 val=readl(d->bar+off);
 if(val==~0U && (off==0x5000 || off==0x4004 || off==0x501c || off==0x4000))
  WRITE_ONCE(d->offline,true);
 return val;
}
static void wr(struct hws *d,u32 off,u32 value)
{
 if(!hws_offline(d))writel(value,d->bar+off);
}
/* Sleepable control paths only. Recheck BAR availability at each read,
 * including on kernels without the generic read_poll_timeout macro. */
static int hws_wait_bits(struct hws *d,u32 off,u32 mask,u32 expected,
                         unsigned int delay_us,unsigned int timeout_us,u32 *value)
{
 ktime_t deadline=ktime_add_us(ktime_get(),timeout_us);
 for(;;){
  *value=rd(d,off);
  if(*value==~0U)return -ENODEV;
  if((*value&mask)==expected)return 0;
  if(ktime_compare(ktime_get(),deadline)>=0)return -ETIMEDOUT;
  usleep_range(delay_us/2,delay_us);
 }
}
/* The current backend implements one logical video (profile index0). Topology carries
 * the channel map; future multi-video backends must use the corresponding
 * config per hardware channel, not infer it from the ALSA/V4L2 node index. */
static const struct hws_channel_config *video_config(struct hws *d)
{
 return &d->product->channels[0];
}
static u32 video_slot(struct hws *d,unsigned int b){return video_config(d)->sg.slot_base+b*0x20;}
static u32 video_desc(struct hws *d,unsigned int b){return video_config(d)->sg.desc_base+b*0x800;}
#include "hws_state.h"
static u32 wire_bytes(struct hws *d)
{
 u32 pixels=d->source_width*d->source_height;
 u32 bytes=d->wire==2?pixels/2*5:pixels*(d->wire?2:3);
 return d->pad_dma?ALIGN(bytes,16):bytes;
}
static int validate(struct hws *d)
{
 u32 caps;
 if(!hws_product_config_valid(d->product))return -EINVAL;
 caps=d->product->caps;
 if(d->product->video_channels!=1)return -EOPNOTSUPP;
 if(rd(d,0x5000)!=MAGIC || rd(d,0x5004)!=ABI || rd(d,0x5008)!=caps || rd(d,0x5024)!=4096)return -ENODEV;
 if(((rd(d,0x4160)>>8)&0xffff)!=0x037b)return -EPROTO;
 return 0;
}
static int publish(struct hws *d,unsigned b)
{
 struct bank *s=&d->bank[b];u32 left=wire_bytes(d),n=0,off=video_desc(d,b);
 if(rd(d,video_slot(d,b))&1 || !left || (left&15))return -EIO;
 while(left && n<s->count){u32 bytes=min_t(u32,left,s->block[n].len);
  wr(d,off+n*16,lower_32_bits(s->block[n].dma));
  wr(d,off+n*16+4,upper_32_bits(s->block[n].dma));
  wr(d,off+n*16+8,bytes);wr(d,off+n*16+12,(n==0?1:0)|(bytes==left?2:0));left-=bytes;n++;
 }
 if(left)return -EOVERFLOW;
 s->valid=hws_source(d,&s->generation,&s->color);
 s->bytes=wire_bytes(d);s->cookie=(u32)atomic_inc_return(&d->cookies);
 wr(d,video_slot(d,b)+4,n);wr(d,video_slot(d,b)+8,s->bytes);wr(d,video_slot(d,b)+12,s->cookie);
 dma_wmb();rd(d,0x5000);wr(d,video_slot(d,b),1);return 0;
}
/* Must not free DMA memory after failed fence/drain, even if software stopped. */
static int quiesce(struct hws *d)
{
 u32 ctl,link,error;int ret;unsigned b,c;struct hws_client *client;
 unsigned long flags;
 spin_lock_irqsave(&d->gate_lock,flags);
 WRITE_ONCE(d->running,false);wr(d,0x4000,0);rd(d,0x4000);
 spin_unlock_irqrestore(&d->gate_lock,flags);
 synchronize_irq(pci_irq_vector(d->pci,0));
 cancel_delayed_work_sync(&d->audio_poll);
 cancel_work_sync(&d->work);
 list_for_each_entry(client,&d->clients,node) {
  hrtimer_cancel(&client->cadence_timer);cancel_work_sync(&client->cadence_work);
  client->timer_started=false;
 }
 for(c=0;c<d->product->audio_streams;c++)cancel_work_sync(&d->audio[c].work);
 if(hws_offline(d)){d->quarantine=true;return -ENODEV;}
 ret=hws_wait_bits(d,0x4000,8,0,1000,200000,&ctl);
 link=rd(d,0x501c);error=rd(d,0x5018);
 if(ctl==~0U || link==~0U || (link&3)!=3 || (link&8) || (error&0x11))ret=-EIO;
 for(b=0;b<2;b++)if(rd(d,video_slot(d,b)+16)&0x10)ret=-EIO;
 for(c=0;c<d->product->audio_streams;c++)for(b=0;b<2;b++)
  if(rd(d,d->audio[c].config->sg.slot_base+b*0x20+16)&0x10)ret=-EIO;
 if(ret){d->quarantine=true;
  hws_event(d,HwsEventQuarantine,0,ctl,link,error,0);dev_err(&d->pci->dev,"[HWS] SG drain failed; DMA allocations retained\n");return ret;}
 wr(d,0x500c,0);wr(d,0x4008,0);wr(d,0x400c,0);return 0;
}
static void return_buffers(struct hws_client *c,enum vb2_buffer_state state)
{
 struct buffer *b,*tmp;unsigned long flags;
 spin_lock_irqsave(&c->qlock,flags);
 list_for_each_entry_safe(b,tmp,&c->buffers,node){list_del(&b->node);vb2_buffer_done(&b->vb.vb2_buf,state);}
 spin_unlock_irqrestore(&c->qlock,flags);
}
/* Call with frame_lock. One queue per file: a stalled reader never takes
 * another reader's buffer and cannot stop the shared hardware engine. */
static void video_error(struct hws *d)
{
 struct hws_client *c;
 list_for_each_entry(c,&d->clients,node)if(c->streaming)vb2_queue_error(&c->queue);
}
static void deliver(struct hws_client *c,u64 stamp)
{
 struct hws *d=c->dev;struct buffer *b=NULL;unsigned long flags;void *out;u32 size;
 if(!c->streaming || (!d->cached && !d->no_video && !c->format_conflict) || !READ_ONCE(d->running))return;
 spin_lock_irqsave(&c->qlock,flags);
 if(!list_empty(&c->buffers)){b=list_first_entry(&c->buffers,struct buffer,node);list_del(&b->node);}
 spin_unlock_irqrestore(&c->qlock,flags);if(!b)return;
 size=hws_image_size(c->fourcc,c->width,c->height);out=vb2_plane_vaddr(&b->vb.vb2_buf,0);
 if(!out || vb2_plane_size(&b->vb.vb2_buf,0)<size){vb2_buffer_done(&b->vb.vb2_buf,VB2_BUF_STATE_ERROR);return;}
 if(!c->format_conflict && !d->no_video &&
    (hws_demand(d,c->fourcc)>d->wire || (!d->wire && !hws_is_rgb(c->fourcc))))goto requeue;
 if(c->format_conflict)hws_render_conflict(out,c->fourcc,c->width,c->height);
 else if(d->no_video)hws_render_novideo(out,c->fourcc,c->width,c->height);
 else{
  u32 sw=d->source_width,sh=d->source_height;
  if(!hws_current(d,d->generation))goto stale;
  if(!(d->options&4) &&
     hws_box(d->latest,out,d->wire,c->fourcc,sw,sh,c->width,c->height))goto rendered;
  if(d->wire!=2 && !hws_ten(c->fourcc) && c->fourcc!=V4L2_PIX_FMT_XBGR32 &&
     (!d->wire || !hws_is_rgb(c->fourcc)) && sw*c->height==sh*c->width)
   hws_render_frame(d->latest,out,c->fourcc,sw,sh,c->width,c->height);
  else hws_convert(d->latest,out,d->wire,c->fourcc,sw,sh,c->width,c->height,d->color);
rendered:
  if(!hws_current(d,d->generation))goto stale;
  d->diag.Recovery.Base.LastSubmit=hws_time();d->diag.Recovery.Base.Submitted++;
  d->diag.Recovery.Base.LastFourCC=c->fourcc;
 }
 vb2_set_plane_payload(&b->vb.vb2_buf,0,size);
 stamp=max_t(u64,stamp,c->last_stamp+1);c->last_stamp=stamp;
 b->vb.vb2_buf.timestamp=stamp;b->vb.sequence=c->sequence++;b->vb.field=V4L2_FIELD_NONE;
 vb2_buffer_done(&b->vb.vb2_buf,VB2_BUF_STATE_DONE);return;
stale:
 d->cached=false;
requeue:
 spin_lock_irqsave(&c->qlock,flags);list_add(&b->node,&c->buffers);spin_unlock_irqrestore(&c->qlock,flags);
}
static void cadence_work(struct work_struct *work)
{
 struct hws_client *c=container_of(work,struct hws_client,cadence_work);
 mutex_lock(&c->dev->frame_lock);deliver(c,ktime_get_ns());mutex_unlock(&c->dev->frame_lock);
}
static u64 cadence_deadline(struct hws_client *c,u64 tick)
{
 u32 rem;u64 seconds=div_u64_rem(tick,c->interval.denominator,&rem);
 return c->cadence_epoch+seconds*c->interval.numerator*NSEC_PER_SEC+
  div64_u64((u64)rem*c->interval.numerator*NSEC_PER_SEC,c->interval.denominator);
}
static enum hrtimer_restart cadence_tick(struct hrtimer *timer)
{
 struct hws_client *c=container_of(timer,struct hws_client,cadence_timer);u64 now;
 if(!READ_ONCE(c->streaming) || !READ_ONCE(c->dev->running))return HRTIMER_NORESTART;
 if(hws_fixed(c->dev) || READ_ONCE(c->dev->no_video) || READ_ONCE(c->format_conflict)) {
  queue_work(c->dev->video_wq,&c->cadence_work);
 }
 now=ktime_get_ns();
 c->ticks=max_t(u64,c->ticks+1,div64_u64(now-c->cadence_epoch,c->period_ns)+1);
 hrtimer_set_expires(timer,ns_to_ktime(cadence_deadline(c,c->ticks)));return HRTIMER_RESTART;
}
static void start_client_timer(struct hws_client *c)
{
 if((!hws_fixed(c->dev) && !c->dev->no_video && !c->format_conflict) || c->timer_started)return;
 c->timer_started=true;c->cadence_epoch=ktime_get_ns();c->ticks=1;
 hrtimer_start(&c->cadence_timer,ns_to_ktime(cadence_deadline(c,1)),HRTIMER_MODE_ABS);
}
/* Called by the video worker with frame_lock. Only the control worker
 * can drain and restart. Never reuse a rejected slot directly. */
static void hws_fault(struct hws *d)
{
 struct HWS_CAPTURE_DIAGNOSTICS *q=&d->diag.Recovery.Base;
 q->FaultTime=hws_time();q->FaultHardwareError=rd(d,0x5018);q->FaultLink=rd(d,0x501c);
 q->FaultSoftwareErrors=++q->SoftwareErrors;d->cached=false;
 spin_lock_irq(&d->gate_lock);
 WRITE_ONCE(d->running,false);wr(d,0x4000,0);WRITE_ONCE(d->fault_pending,true);
 spin_unlock_irq(&d->gate_lock);
}
static void consume(struct work_struct *work)
{
 struct hws *d=container_of(work,struct hws,work);unsigned attempts;
 mutex_lock(&d->frame_lock);
 for(attempts=0;attempts<2 && READ_ONCE(d->running) && READ_ONCE(d->video_active);attempts++){
  unsigned bank=d->next,n;struct bank *slot=&d->bank[bank];u32 seq,remaining,timing,result,actual,cookie;size_t offset=0;
  if(d->no_video || !(rd(d,video_config(d)->status_reg)&video_config(d)->status_mask))break;
  if(rd(d,video_slot(d,bank))&1)break;
  seq=rd(d,video_slot(d,bank)+24);if(seq==slot->seq)break;
  timing=rd(d,video_config(d)->timing_reg);
  if((timing&0xffff)!=d->source_width || (timing>>16)!=d->source_height)break;
  result=rd(d,video_slot(d,bank)+16);actual=rd(d,video_slot(d,bank)+20);
  cookie=rd(d,video_slot(d,bank)+12);
  if((result!=1 && !(result==0x21 && d->tail && (d->features&HWS_PRO_TAL1))) ||
     actual!=slot->bytes || cookie!=slot->cookie){
   struct HWS_CAPTURE_DIAGNOSTICS *r=&d->diag.Recovery.Base;
   r->RejectTime=hws_time();r->RejectBank=bank;r->RejectResult=result;r->RejectExpected=slot->bytes;
   r->RejectActual=actual;r->RejectSequence=seq;r->RejectCookieMismatch=cookie!=slot->cookie;
   hws_event(d,HwsEventRejectedCompletion,0,bank,result,actual,seq);
   hws_fault(d);break;
  }
  if(!slot->valid || !hws_current(d,slot->generation)){
   d->cached=false;slot->seq=seq;d->next^=1;
   if(READ_ONCE(d->running) && publish(d,bank)){hws_fault(d);break;}
   continue;
  }
  /* Ultra-low latency: if the next bank is already complete, recycle
   * this validated older bank. Check the other bank normally on iteration 2. */
  if(d->latency==2 && !attempts && !(rd(d,video_slot(d,bank^1))&1) &&
     rd(d,video_slot(d,bank^1)+24)!=d->bank[bank^1].seq && d->bank[bank^1].valid &&
     d->bank[bank^1].generation==slot->generation){
   slot->seq=seq;d->next^=1;
   if(READ_ONCE(d->running) && publish(d,bank)){hws_fault(d);break;}
   continue;
  }
  d->generation=slot->generation;d->color=slot->color;
  d->diag.Recovery.Base.LastClaim=hws_time();d->diag.Recovery.Base.Claimed++;
  WRITE_ONCE(d->last_frame,jiffies);
  if(d->recovering){
   d->recovering=false;d->diag.Recovery.FirstRecoveredClaim=hws_time();
   d->diag.Recovery.RecoveryConsecutiveFailures=0;
   hws_event(d,HwsEventFirstRecoveredFrame,0,bank,seq,0,0);
  }
  dma_rmb();remaining=slot->bytes;
  for(n=0;n<slot->count && remaining;n++){u32 len=min_t(u32,remaining,slot->block[n].len);memcpy(d->latest+offset,slot->block[n].cpu,len);remaining-=len;offset+=len;}
  /* Keep a complete native-wire image for all file-local output queues. */
  d->cached=!remaining && hws_current(d,d->generation);
  /* The native image is safely copied after validated completion/fence.
   * Return the SG bank before expensive per-client scaling. */
  slot->seq=seq;d->next^=1;
  if(READ_ONCE(d->running) && publish(d,bank)) {
   hws_event(d,HwsEventRequeueFailed,0,bank,seq,0,0);hws_fault(d);break;
  }
  {
   struct hws_client *c;
   list_for_each_entry(c,&d->clients,node)if(c->streaming) {
    if(hws_fixed(d) || c->format_conflict)start_client_timer(c);else deliver(c,ktime_get_ns());
   }
  }
 }
 mutex_unlock(&d->frame_lock);
}
/* ALSA helpers share the native SG engine, never the V4L2 delivery worker. */
#include "hws_audio.h"
static irqreturn_t irq(int number,void *opaque)
{
 struct hws *d=opaque;u32 pending=rd(d,0x4004),mask=hws_irq_mask(d);unsigned int c;
 if(pending==~0U || !(pending&mask))return IRQ_NONE;
 wr(d,0x4004,pending&mask);rd(d,0x4004);
 if(READ_ONCE(d->running)) {
  if((pending&video_config(d)->sg.irq_mask) && READ_ONCE(d->video_active)){atomic_inc(&d->irqs);queue_work(d->video_wq,&d->work);}
  for(c=0;c<d->product->audio_streams;c++)
   if(pending&d->audio[c].config->sg.irq_mask){
    atomic_inc(&d->audio[c].irq_count);
    schedule_work(&d->audio[c].work);
   }
 }
 return IRQ_HANDLED;
}
/* File-local VB2 queues and shared hardware start/stop. */
#include "hws_video.h"
#include "hws_startup.h"
static int querycap(struct file *f,void *fh,struct v4l2_capability *c)
{
 struct hws *d=video_drvdata(f);strscpy(c->driver,"HwsCapturePro",sizeof(c->driver));strscpy(c->card,d->video.name,sizeof(c->card));snprintf(c->bus_info,sizeof(c->bus_info),"PCI:%s",pci_name(d->pci));
 c->device_caps=d->video.device_caps;c->capabilities|=c->device_caps|V4L2_CAP_DEVICE_CAPS;
 return 0;
}
static const u32 formats[]={
 V4L2_PIX_FMT_YUYV,V4L2_PIX_FMT_NV12,
#if !HWS_YUY2_ONLY
 V4L2_PIX_FMT_RGB24,V4L2_PIX_FMT_BGR24,V4L2_PIX_FMT_XBGR32,
#endif
 V4L2_PIX_FMT_Y210,V4L2_PIX_FMT_P010,
};
static bool known_format(struct hws *d,u32 f)
{
 unsigned i;
 if(hws_ten(f) && !(d->features&HWS_PRO_H10P))return false;
 for(i=0;i<ARRAY_SIZE(formats);i++)if(formats[i]==f)return true;
 return false;
}
static int enum_fmt(struct file *file,void *fh,struct v4l2_fmtdesc *v)
{
 unsigned i,n=0;
 for(i=0;i<ARRAY_SIZE(formats);i++)if(known_format(video_drvdata(file),formats[i]) && n++==v->index){
  v->pixelformat=formats[i];return 0;
 }
 return -EINVAL;
}
static const struct hws_size *hws_size_at(struct hws *d,u32 f,unsigned index)
{
 unsigned i,n=0;
 for(i=0;i<ARRAY_SIZE(hws_sizes);i++){
  const struct hws_size *s=&hws_sizes[i];
  if(hws_is_rgb(f) && hws_yuy_only(d) &&
     (s->width!=1920 || s->height!=1080))continue;
  if(n++==index)return s;
 }
 return NULL;
}
static bool known_size(struct hws *d,u32 f,u32 w,u32 h)
{
 unsigned i;
 const struct hws_size *s;
 for(i=0;(s=hws_size_at(d,f,i))!=NULL;i++)if(s->width==w && s->height==h)return true;
 return false;
}
static bool hws_rate(struct hws *d,u32 f,u32 w,u32 h,const struct v4l2_fract *t)
{
 if(hws_is_rgb(f) && hws_yuy_only(d))return t->numerator==1 && t->denominator==30;
 return hws_rate_allowed(w,h,t);
}
static int try_fmt(struct file *f,void *fh,struct v4l2_format *v)
{
 struct hws *d=video_drvdata(f);
 struct v4l2_pix_format *p=&v->fmt.pix;
 if(!known_format(d,p->pixelformat))p->pixelformat=V4L2_PIX_FMT_YUYV;
 if(!known_size(d,p->pixelformat,p->width,p->height)){p->width=1920;p->height=1080;}
 p->field=V4L2_FIELD_NONE;p->bytesperline=hws_stride(p->pixelformat,p->width);p->sizeimage=hws_image_size(p->pixelformat,p->width,p->height);
 p->colorspace=V4L2_COLORSPACE_REC709;p->quantization=hws_is_rgb(p->pixelformat)?V4L2_QUANTIZATION_FULL_RANGE:V4L2_QUANTIZATION_LIM_RANGE;
 p->xfer_func=V4L2_XFER_FUNC_DEFAULT;p->ycbcr_enc=V4L2_YCBCR_ENC_DEFAULT;
 if((d->features&HWS_PRO_H10P) && !hws_is_rgb(p->pixelformat) && !d->removed){
  u32 g=rd(d,0x42a8),source=rd(d,0x42a4),live=rd(d,0x415c),color=(source>>16)&255;
  if(g!=~0U && source!=~0U && live!=~0U && (live&128) && rd(d,0x42a8)==g){
   if(color&128){
    u32 matrix=(color>>1)&3;
    p->quantization=color&1?V4L2_QUANTIZATION_LIM_RANGE:V4L2_QUANTIZATION_FULL_RANGE;
    if(matrix==1)p->ycbcr_enc=V4L2_YCBCR_ENC_601;
    if(matrix==2)p->ycbcr_enc=V4L2_YCBCR_ENC_709;
    if(matrix==3){p->colorspace=V4L2_COLORSPACE_BT2020;p->ycbcr_enc=V4L2_YCBCR_ENC_BT2020;}
   }
   if((color&0x78)==0x50)p->xfer_func=V4L2_XFER_FUNC_SMPTE2084;
  }
 }
 return 0;
}
static int get_fmt(struct file *f,void *fh,struct v4l2_format *v){struct hws_client *d=hws_client(f);v->fmt.pix.width=d->width;v->fmt.pix.height=d->height;v->fmt.pix.pixelformat=d->fourcc;return try_fmt(f,NULL,v);}
static int set_fmt(struct file *f,void *fh,struct v4l2_format *v){struct hws_client *d=hws_client(f);int ret;if(vb2_is_busy(&d->queue))return -EBUSY;ret=try_fmt(f,NULL,v);if(ret)return ret;d->width=v->fmt.pix.width;d->height=v->fmt.pix.height;d->fourcc=v->fmt.pix.pixelformat;if(!hws_rate(d->dev,d->fourcc,d->width,d->height,&d->interval)){d->interval.numerator=1;d->interval.denominator=hws_rate(d->dev,d->fourcc,d->width,d->height,&(struct v4l2_fract){1,60})?60:30;}return 0;}
static int enum_sizes(struct file *file,void *fh,struct v4l2_frmsizeenum *f)
{
 struct hws *d=video_drvdata(file);
 const struct hws_size *s=hws_size_at(d,f->pixel_format,f->index);
 if(!s || !known_format(d,f->pixel_format))return -EINVAL;
 f->type=V4L2_FRMSIZE_TYPE_DISCRETE;f->discrete.width=s->width;f->discrete.height=s->height;return 0;
}
static int enum_intervals(struct file *file,void *fh,struct v4l2_frmivalenum *f)
{
 unsigned i,index=0;
 if(!known_format(video_drvdata(file),f->pixel_format) || !known_size(video_drvdata(file),f->pixel_format,f->width,f->height))return -EINVAL;
 for(i=0;i<ARRAY_SIZE(hws_intervals);i++) {
  if(!hws_rate(video_drvdata(file),f->pixel_format,f->width,f->height,&hws_intervals[i]))continue;
  if(index++==f->index){f->type=V4L2_FRMIVAL_TYPE_DISCRETE;f->discrete=hws_intervals[i];return 0;}
 }
 return -EINVAL;
}
static int get_parm(struct file *file,void *fh,struct v4l2_streamparm *p)
{
 struct hws_client *d=hws_client(file);
 if(p->type!=V4L2_BUF_TYPE_VIDEO_CAPTURE)return -EINVAL;
 memset(&p->parm.capture,0,sizeof(p->parm.capture));
 p->parm.capture.capability=V4L2_CAP_TIMEPERFRAME;p->parm.capture.timeperframe=d->interval;p->parm.capture.readbuffers=2;return 0;
}
static int set_parm(struct file *file,void *fh,struct v4l2_streamparm *p)
{
 struct hws_client *d=hws_client(file);struct v4l2_fract t;unsigned i;
 if(p->type!=V4L2_BUF_TYPE_VIDEO_CAPTURE)return -EINVAL;
 if(vb2_is_streaming(&d->queue))return -EBUSY;
 t=p->parm.capture.timeperframe;
 if(!t.numerator || !t.denominator){t.numerator=1;t.denominator=60;}
 for(i=0;i<ARRAY_SIZE(hws_intervals);i++) {
  const struct v4l2_fract *v=&hws_intervals[i];
  if((u64)t.numerator*v->denominator==(u64)t.denominator*v->numerator && hws_rate(d->dev,d->fourcc,d->width,d->height,v)){
   d->interval=*v;return get_parm(file,NULL,p);
  }
 }
 return -EINVAL;
}
static int enum_input(struct file *f,void *fh,struct v4l2_input *i){struct hws *d=video_drvdata(f);if(d->removed)return -ENODEV;if(i->index)return -EINVAL;strscpy(i->name,d->video.name,sizeof(i->name));i->type=V4L2_INPUT_TYPE_CAMERA;if(!(rd(d,video_config(d)->status_reg)&video_config(d)->status_mask))i->status=V4L2_IN_ST_NO_SIGNAL;return 0;}
static int get_input(struct file *f,void *fh,unsigned *i){*i=0;return 0;}
static int set_input(struct file *f,void *fh,unsigned i){return i?-EINVAL:0;}
static const struct v4l2_ioctl_ops ioctls={.vidioc_querycap=querycap,.vidioc_enum_framesizes=enum_sizes,.vidioc_enum_frameintervals=enum_intervals,.vidioc_g_parm=get_parm,.vidioc_s_parm=set_parm,.vidioc_enum_fmt_vid_cap=enum_fmt,.vidioc_g_fmt_vid_cap=get_fmt,.vidioc_try_fmt_vid_cap=try_fmt,.vidioc_s_fmt_vid_cap=set_fmt,.vidioc_enum_input=enum_input,.vidioc_g_input=get_input,.vidioc_s_input=set_input,.vidioc_reqbufs=hws_ioctl_reqbufs,.vidioc_create_bufs=hws_ioctl_create_bufs,.vidioc_prepare_buf=hws_ioctl_prepare_buf,.vidioc_querybuf=hws_ioctl_querybuf,.vidioc_qbuf=hws_ioctl_qbuf,.vidioc_dqbuf=hws_ioctl_dqbuf,.vidioc_streamon=hws_ioctl_streamon,.vidioc_streamoff=hws_ioctl_streamoff};
static const struct v4l2_file_operations fops={.owner=THIS_MODULE,.open=hws_video_open,.release=hws_video_close,.read=hws_video_read,.poll=hws_video_poll,.mmap=hws_video_mmap,.unlocked_ioctl=video_ioctl2};
static void free_dma(struct hws *d)
{
 unsigned b,n,c;
 /* Removal already disabled bus mastering and freed IRQs. Missing
  * endpoints cannot issue DMA. For a live failed drain verify both
  * the command register and completion of pending PCIe transactions. */
 if(d->quarantine && pci_device_is_present(d->pci)){
  u16 cmd;
  if(pci_read_config_word(d->pci,PCI_COMMAND,&cmd) || (cmd&PCI_COMMAND_MASTER) ||
     !pci_wait_for_pending_transaction(d->pci)){
   dev_err(&d->pci->dev,"[HWS] cannot prove DMA idle, retaining DMA buffers\n");
   return;
  }
 }
 for(b=0;b<2;b++)for(n=0;n<d->bank[b].count;n++){struct block *v=&d->bank[b].block[n];dma_free_coherent(&d->pci->dev,v->len,v->cpu,v->dma);}
 for(c=0;c<d->product->audio_streams;c++)for(b=0;b<2;b++) {
  struct block *v=&d->audio[c].bank[b].block;
  if(v->cpu)dma_free_coherent(&d->pci->dev,v->len,v->cpu,v->dma);
 }
 if(d->fence.cpu)dma_free_coherent(&d->pci->dev,d->fence.len,d->fence.cpu,d->fence.dma);
}
static void release_hws(struct kref *ref)
{
 struct hws *d=container_of(ref,struct hws,refs);
 unsigned int i;
 for(i=0;i<HWS_MAX_AUDIO_CHANNELS;i++)kfree(d->audio[i].fifo);
 if(media_debug && d->pci)dev_info(&d->pci->dev,"[HWS] last reference released\n");
 if(d->video_wq)destroy_workqueue(d->video_wq);
 vfree(d->latest);put_device(&d->pci->dev);kfree(d);
}
static void hws_put(struct hws *d){kref_put(&d->refs,release_hws);}
static void release_video(struct video_device *v){hws_put(container_of(v,struct hws,video));}
static int probe(struct pci_dev *pci,const struct pci_device_id *id)
{
 struct hws *d;unsigned b,n,c;int ret;
 ret=pci_enable_device_mem(pci);if(ret)return ret;
 ret=pci_request_regions(pci,"HwsCapturePro");if(ret)goto disable;
 if(pci_resource_len(pci,0)<0x10000){ret=-ENODEV;goto regions;}
 ret=dma_set_mask_and_coherent(&pci->dev,DMA_BIT_MASK(64));if(ret)ret=dma_set_mask_and_coherent(&pci->dev,DMA_BIT_MASK(32));if(ret)goto regions;
 d=kzalloc(sizeof(*d),GFP_KERNEL);if(!d){ret=-ENOMEM;goto regions;}
 kref_init(&d->refs);atomic_set(&d->cookies,0);
 d->pci=pci;get_device(&pci->dev);
 d->product=hws_product_for_pci(pci);
 if(!hws_product_config_valid(d->product)){ret=-ENODEV;goto memory;}
 if(d->product->video_channels!=1) {
  dev_err(&pci->dev,"[HWS] Product topology has %u video channels; paired multi-video SG backend required\n",d->product->video_channels);
  ret=-EOPNOTSUPP;goto memory;
 }
 d->bar=pci_iomap(pci,0,0);if(!d->bar){ret=-ENOMEM;goto memory;}
 ret=validate(d);if(ret)goto unmap;
 /* Never take ownership from another host driver or an unknown active core. */
 if(rd(d,0x4000)&9){ret=-EBUSY;goto unmap;}
 spin_lock_init(&d->gate_lock);spin_lock_init(&d->event_lock);atomic_set(&d->irqs,0);atomic_set(&d->audio_drops,0);
 d->events.Size=sizeof(d->events);d->events.Version=1;
 d->dip=(rd(d,0x4160)>>24)&7;
 hws_load_options(d);
 if(rd(d,0x5000)!=MAGIC){ret=-ENODEV;goto unmap;}
 if(d->blocked){
  dev_err(&pci->dev,"[HWS] capture unavailable: check MCU boot and capture policy\n");
  ret=-EAGAIN;goto unmap;
 }
 mutex_init(&d->lock);INIT_LIST_HEAD(&d->clients);INIT_WORK(&d->work,consume);
 mutex_init(&d->frame_lock);INIT_DELAYED_WORK(&d->audio_poll,hws_audio_poll);
 INIT_DELAYED_WORK(&d->signal_poll,hws_signal_poll);
 d->video_wq=alloc_workqueue("hws-video-%s",WQ_UNBOUND,0,pci_name(pci));
 if(!d->video_wq){ret=-ENOMEM;goto unmap;}
 for(c=0;c<d->product->audio_streams;c++) {
  struct hws_audio *a=&d->audio[c];a->dev=d;a->config=&d->product->audio[c];a->channel=a->config->sg.channel;
  spin_lock_init(&a->lock);INIT_WORK(&a->work,hws_audio_work);
  INIT_WORK(&a->pump,hws_audio_pump);hws_hrtimer_init(&a->clock,hws_audio_tick);
  atomic_set(&a->irq_count,0);
  a->fifo=kmalloc_array(HWS_FIFO_FRAMES,sizeof(u32),GFP_KERNEL);
  if(!a->fifo){ret=-ENOMEM;goto unmap;}
 }
 d->fourcc=V4L2_PIX_FMT_YUYV;
 d->latest=vzalloc(4096*2160*3);if(!d->latest){ret=-ENOMEM;goto unmap;}
 for(b=0;b<2;b++)for(n=0;n<BLOCKS;n++){
  struct block *v=&d->bank[b].block[n];v->len=CHUNK;v->cpu=dma_alloc_coherent(&pci->dev,v->len,&v->dma,GFP_KERNEL);
  if(!v->cpu){ret=-ENOMEM;goto dma;}d->bank[b].count++;
 }
 for(c=0;c<d->product->audio_streams;c++)for(b=0;b<2;b++) {
  struct block *v=&d->audio[c].bank[b].block;v->len=4096;
  v->cpu=dma_alloc_coherent(&pci->dev,v->len,&v->dma,GFP_KERNEL);
  if(!v->cpu){ret=-ENOMEM;goto dma;}
 }
 d->fence.len=4096;d->fence.cpu=dma_alloc_coherent(&pci->dev,4096,&d->fence.dma,GFP_KERNEL);if(!d->fence.cpu){ret=-ENOMEM;goto dma;}
 ret=pci_alloc_irq_vectors(pci,1,1,PCI_IRQ_MSI);if(ret<0)goto dma;
 ret=request_irq(pci_irq_vector(pci,0),irq,0,"HwsCapturePro",d);if(ret)goto vectors;
 pci_set_master(pci);ret=v4l2_device_register(&pci->dev,&d->v4l2);if(ret)goto irq;
 snprintf(d->video.name,sizeof(d->video.name),"%s %u CH1 %s",video_config(d)->name,1+(d->dip&7),pci_name(pci));d->video.v4l2_dev=&d->v4l2;d->video.fops=&fops;d->video.ioctl_ops=&ioctls;d->video.release=release_video;
 d->video.lock=&d->lock;d->video.device_caps=V4L2_CAP_VIDEO_CAPTURE|V4L2_CAP_STREAMING|V4L2_CAP_READWRITE;
 /* Desktop probes may open card 0 before card 1 or video registration.
  * Serialize open with publication; never disconnect while holding lock. */
 mutex_lock(&d->lock);
 ret=hws_sound_create(d);if(ret)goto sound;
 video_set_drvdata(&d->video,d);ret=video_register_device(&d->video,VFL_TYPE_VIDEO,-1);if(ret)goto sound;
 dev_info(&pci->dev,"[HWS] Product %04x:%04x sub=%04x:%04x video=%u embedded-audio=%u LineIn=%u input0=%s\n",
  pci->vendor,pci->device,pci->subsystem_vendor,pci->subsystem_device,d->product->video_channels,
  d->product->audio_streams-hws_linein_count(d->product),hws_linein_count(d->product),hws_input_name(video_config(d)->input));
 pci_set_drvdata(pci,d);
 WRITE_ONCE(d->ready,true);mutex_unlock(&d->lock);
 schedule_delayed_work(&d->signal_poll,msecs_to_jiffies(250));
 dev_info(&pci->dev,"[HWS] HwsCapturePro ABI1 FPGA=%08x features=%x fixed_fps=%d YUY2Only=%d latency=%u blocked=%u\n",
  d->release,d->features,hws_fixed(d),hws_yuy_only(d),d->latency,d->blocked);
 return 0;
sound:
 WRITE_ONCE(d->stopping,true);WRITE_ONCE(d->removed,true);
 mutex_unlock(&d->lock);
 hws_sound_destroy(d);
 v4l2_device_unregister(&d->v4l2);
irq:pci_clear_master(pci);free_irq(pci_irq_vector(pci,0),d);
vectors:pci_free_irq_vectors(pci);
dma:free_dma(d);
unmap:pci_iounmap(pci,d->bar);
memory:hws_put(d);
regions:pci_release_regions(pci);
disable:pci_disable_device(pci);return ret;
}
static void remove_card(struct pci_dev *pci)
{
 struct hws *d=pci_get_drvdata(pci);struct hws_client *c;
 WRITE_ONCE(d->stopping,true);
 pci_set_drvdata(pci,NULL);
 if(!pci_device_is_present(pci))WRITE_ONCE(d->offline,true);
 if(media_debug)dev_info(&pci->dev,"[HWS] disconnect %s\n",pci_name(pci));
 mutex_lock(&d->lock);WRITE_ONCE(d->removed,true);d->ready=false;
 /* The poll only trylocks lock. It cannot block waiting for removal. */
 cancel_delayed_work_sync(&d->signal_poll);
 hws_audio_shutdown(d);
 quiesce(d);
 mutex_lock(&d->frame_lock);video_error(d);
 list_for_each_entry(c,&d->clients,node)return_buffers(c,VB2_BUF_STATE_ERROR);
 mutex_unlock(&d->frame_lock);mutex_unlock(&d->lock);
 hws_sound_destroy(d);
 v4l2_device_disconnect(&d->v4l2);v4l2_device_unregister(&d->v4l2);pci_clear_master(pci);free_irq(pci_irq_vector(pci,0),d);pci_free_irq_vectors(pci);
 free_dma(d);vfree(d->latest);d->latest=NULL;
 if(media_debug)dev_info(&pci->dev,"[HWS] retired IRQ and DMA paths\n");
 WRITE_ONCE(d->offline,true);
 pci_iounmap(pci,d->bar);pci_release_regions(pci);pci_disable_device(pci);
 video_unregister_device(&d->video); /* Last access: release may free d immediately. */
}
MODULE_DEVICE_TABLE(pci,hws_pci_ids);
static struct pci_driver hws_pci_driver={.name="HwsCapturePro",.id_table=hws_pci_ids,.probe=probe,.remove=remove_card};
module_pci_driver(hws_pci_driver);
MODULE_LICENSE("GPL");MODULE_DESCRIPTION("HwsCapturePro native SG DMA V4L2 and ALSA capture driver");MODULE_VERSION("2026.12.22.2");
