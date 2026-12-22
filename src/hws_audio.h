/* SPDX-License-Identifier: GPL-2.0-only */
/* Private implementation included after the SG/video helpers in hws_sg.c. */
#ifndef HWS_AUDIO_H
#define HWS_AUDIO_H
#define HWS_AUDIO_BYTES 4096U
#define HWS_AUDIO_FRAMES (HWS_AUDIO_BYTES / 4)
static void hws_put(struct hws *d);
static void hws_audio_poll(struct work_struct *work);
static u32 hws_irq_mask(struct hws *d)
{
 return hws_product_irq_mask(d->product);
}
static u32 audio_slot(struct hws_audio *a,unsigned int b)
{
 return a->config->sg.slot_base+b*0x20;
}
static int audio_publish(struct hws_audio *a,unsigned int b)
{
 struct hws *d=a->dev;struct audio_bank *bank=&a->bank[b];
 u32 ctl=audio_slot(a,b),desc=a->config->sg.desc_base+b*0x800;
 if(rd(d,ctl)&1)return -EBUSY;
 bank->cookie=(u32)atomic_inc_return(&d->cookies);
 wr(d,desc,lower_32_bits(bank->block.dma));
 wr(d,desc+4,upper_32_bits(bank->block.dma));
 wr(d,desc+8,HWS_AUDIO_BYTES);wr(d,desc+12,3);
 wr(d,ctl+4,1);wr(d,ctl+8,HWS_AUDIO_BYTES);wr(d,ctl+12,bank->cookie);
 dma_wmb();rd(d,0x5000);wr(d,ctl,1);return 0;
}
static bool hws_audio_prepared(struct hws *d)
{
 unsigned int c;
 /* Prepared ownership is changed only under d->lock, never in trigger. */
 for(c=0;c<d->product->audio_streams;c++)
  if(d->audio[c].prepared)return true;
 return false;
}
/* The write is serialized across all PCM triggers and engine drains. */
static void hws_audio_gate(struct hws *d)
{
 unsigned long flags;
 unsigned int c;
 u32 mask=0;
 spin_lock_irqsave(&d->gate_lock,flags);
 if(!READ_ONCE(d->running) || READ_ONCE(d->stopping))goto out;
 for(c=0;c<d->product->audio_streams;c++){
  struct hws_audio *a=&d->audio[c];
  if(READ_ONCE(a->users) && !READ_ONCE(a->retry_gate) && !READ_ONCE(a->fault))
   mask|=a->config->sg.enable_mask;
 }
 mask&=hws_product_audio_enable(d->product);
 if(mask==d->audio_mask)goto out;
 for(c=0;c<d->product->audio_streams;c++)
  if((d->audio_mask&~mask)&d->audio[c].config->sg.enable_mask)
   WRITE_ONCE(d->audio[c].gate_closed,3);
 d->audio_mask=mask;wr(d,0x400c,mask);rd(d,0x400c);
out:
 spin_unlock_irqrestore(&d->gate_lock,flags);
}
/* Caller holds lock, has already drained all workers and verified ownership. */
static int hws_start_drained(struct hws *d)
{
 unsigned int c,b;int ret;
 if(d->removed || d->quarantine || d->blocked)return -ENODEV;
 ret=validate(d);if(ret)goto out;
 wr(d,0x5028,0x48575253);rd(d,0x5000);usleep_range(1000,2000);
 if(d->features&HWS_PRO_TAL1){
  if(rd(d,0x50d0)!=0x314c4154)return -EIO;
  wr(d,0x50d4,d->tail);
  if(rd(d,0x50d4)!=d->tail)return -EIO;
 }
 wr(d,video_config(d)->format_reg,d->wire);
 if(rd(d,0x5000)!=MAGIC)return -ENODEV;
 wr(d,0x5010,lower_32_bits(d->fence.dma));
 wr(d,0x5014,upper_32_bits(d->fence.dma));wr(d,0x4004,hws_irq_mask(d));
 d->next=0;d->cached=false;
 if(d->video_active && !d->no_video)for(b=0;b<2;b++) {
  d->bank[b].seq=rd(d,video_slot(d,b)+24);ret=publish(d,b);if(ret)goto fail;
 }
 for(c=0;c<d->product->audio_streams;c++) {
  struct hws_audio *a=&d->audio[c];a->next=0;a->gate_closed=0;WRITE_ONCE(a->fault,false);
  spin_lock_irq(&a->lock);
  a->retry_gate=false;a->fill=0;a->last_data=jiffies;
  spin_unlock_irq(&a->lock);
  for(b=0;b<2;b++) {
   a->bank[b].seq=rd(d,audio_slot(a,b)+24);
   ret=audio_publish(a,b);if(ret)goto fail;
  }
 }
 d->ever_run=true;d->fault_pending=false;d->last_frame=jiffies;
 d->diag.Recovery.Base.StartId++;
 spin_lock_irq(&d->gate_lock);
 d->audio_mask=0;WRITE_ONCE(d->running,true);
 spin_unlock_irq(&d->gate_lock);
 wr(d,0x500c,1);wr(d,0x4008,(d->video_active && !d->no_video)?video_config(d)->sg.enable_mask:0);
 hws_audio_gate(d);
 wr(d,0x4000,3);
 if(rd(d,0x4000)==~0U){quiesce(d);return -ENODEV;}
 if(d->product->audio_streams) {
  schedule_delayed_work(&d->audio_poll,msecs_to_jiffies(20));
 }
 ret=0;
 goto out;
fail:
 wr(d,0x4000,0);wr(d,0x4008,0);wr(d,0x400c,0);
out:return ret;
}
static int hws_engine_start(struct hws *d)
{
 int ret;
 if(d->removed || d->quarantine || d->blocked)return -ENODEV;
 WRITE_ONCE(d->reconfiguring,true);
 ret=quiesce(d);
 if(!ret)ret=hws_start_drained(d);
 WRITE_ONCE(d->reconfiguring,false);
 return ret;
}
/* IRQ and watchdog both queue this single consumer. No PCM pointer is
 * advanced on completion. A bounded software FIFO absorbs the 1024-frame
 * SG granularity and separates clock delivery from video engine drains. */
static void hws_audio_work(struct work_struct *work)
{
 struct hws_audio *a=container_of(work,struct hws_audio,work);
 struct hws *d=a->dev;
 unsigned int attempt;
 for(attempt=0;attempt<2 && READ_ONCE(d->running) && !READ_ONCE(a->fault);attempt++){
  unsigned int b=a->next;
  struct audio_bank *bank=&a->bank[b];
  u32 ctl=audio_slot(a,b),seq,result,actual,cookie;
  unsigned long flags;
  bool discard,valid;
  spin_lock_irqsave(&d->gate_lock,flags);
  if(rd(d,ctl)&1){spin_unlock_irqrestore(&d->gate_lock,flags);break;}
  seq=rd(d,ctl+24);
  if(seq==bank->seq){spin_unlock_irqrestore(&d->gate_lock,flags);break;}
  result=rd(d,ctl+16);actual=rd(d,ctl+20);cookie=rd(d,ctl+12);
  /* A full completion can precede an aborted bank at gate close.
   * Retire each old descriptor once, even across rapid stop/start. */
  discard=!!(a->gate_closed&BIT(b));
  valid=cookie==bank->cookie && ((result==1 && actual==HWS_AUDIO_BYTES) ||
        (discard && result==2 && actual<=HWS_AUDIO_BYTES && !(actual&15)));
  if(valid)WRITE_ONCE(a->gate_closed,a->gate_closed&~BIT(b));
  spin_unlock_irqrestore(&d->gate_lock,flags);
  if(!valid){
   hws_event(d,HwsEventRejectedCompletion,a->channel,b,result,actual,seq);
   WRITE_ONCE(a->fault,true);
   dev_err_ratelimited(&d->pci->dev,"[HWS] invalid audio completion ch%u, bank held\n",a->channel);
   break;
  }
  dma_rmb();
  spin_lock_irqsave(&a->lock,flags);
  if(!discard && a->users && !(READ_ONCE(a->gate_closed)&BIT(b))){
   unsigned int tail,first;
   if(a->fill>HWS_FIFO_FRAMES-HWS_AUDIO_FRAMES){
    a->head=(a->head+a->fill+HWS_AUDIO_FRAMES)%HWS_FIFO_FRAMES;
    a->fill=HWS_FIFO_FRAMES-HWS_AUDIO_FRAMES;
    atomic_inc(&d->audio_drops);
   }
   tail=(a->head+a->fill)%HWS_FIFO_FRAMES;
   first=min_t(unsigned int,HWS_AUDIO_FRAMES,HWS_FIFO_FRAMES-tail);
   memcpy(a->fifo+tail,bank->block.cpu,first*4);
   memcpy(a->fifo,bank->block.cpu+first*4,HWS_AUDIO_BYTES-first*4);
   a->fill+=HWS_AUDIO_FRAMES;a->completed++;a->last_data=jiffies;
  }else atomic_inc(&d->audio_drops);
  spin_unlock_irqrestore(&a->lock,flags);
  bank->seq=seq;a->next^=1;
  if(READ_ONCE(d->running) && audio_publish(a,b)){
   WRITE_ONCE(a->fault,true);
   dev_err_ratelimited(&d->pci->dev,"[HWS] Audio SG channel %u requeue failed\n",a->channel);
   break;
  }
 }
}

/* One monotonic timeline for real and silent samples. 2 ms = 96 stereo
 * frames exactly. Coalesced work consumes only elapsed ticks, never an
 * extra packet on input recovery. Long scheduling stalls drop backlog. */
#define HWS_TICK_NS 2000000U
#define HWS_TICK_FRAMES 96U
static enum hrtimer_restart hws_audio_tick(struct hrtimer *timer)
{
 struct hws_audio *a=container_of(timer,struct hws_audio,clock);
 unsigned long flags;
 spin_lock_irqsave(&a->lock,flags);
 if(!a->users || READ_ONCE(a->dev->stopping)){
  a->clock_on=false;
  spin_unlock_irqrestore(&a->lock,flags);
  return HRTIMER_NORESTART;
 }
 schedule_work(&a->pump);
 hrtimer_forward_now(timer,ns_to_ktime(HWS_TICK_NS));
 spin_unlock_irqrestore(&a->lock,flags);
 return HRTIMER_RESTART;
}
static void hws_audio_pump(struct work_struct *work)
{
 struct hws_audio *a=container_of(work,struct hws_audio,pump);
 struct snd_pcm_substream *notify[HWS_READERS];
 unsigned int step;
 for(step=0;step<10;step++){
  u32 samples[HWS_TICK_FRAMES]={0};
  unsigned long flags;
  unsigned int n=0,i,real,first;
  u64 now=ktime_get_ns();
  spin_lock_irqsave(&a->lock,flags);
  if(!a->users || READ_ONCE(a->dev->stopping) || now<a->deadline){
   spin_unlock_irqrestore(&a->lock,flags);return;
  }
  if(now-a->deadline>=10*HWS_TICK_NS){
   a->deadline=now;
   a->fill=0;
  }
  a->deadline+=HWS_TICK_NS;
  real=min(a->fill,HWS_TICK_FRAMES);
  first=min(real,HWS_FIFO_FRAMES-a->head);
  memcpy(samples,a->fifo+a->head,first*4);
  memcpy(samples+first,a->fifo,(real-first)*4);
  a->head=(a->head+real)%HWS_FIFO_FRAMES;a->fill-=real;
  a->frames+=HWS_TICK_FRAMES;a->silence+=HWS_TICK_FRAMES-real;
  for(i=0;i<HWS_READERS;i++){
   struct hws_reader *r=&a->reader[i];
   struct snd_pcm_runtime *rt;
   if(!r->active)continue;
   rt=r->sub->runtime;
   first=min_t(snd_pcm_uframes_t,HWS_TICK_FRAMES,rt->buffer_size-r->pos);
   memcpy(rt->dma_area+r->pos*4,samples,first*4);
   memcpy(rt->dma_area,samples+first,(HWS_TICK_FRAMES-first)*4);
   WRITE_ONCE(r->pos,(r->pos+HWS_TICK_FRAMES)%rt->buffer_size);
   r->partial+=HWS_TICK_FRAMES;
   if(r->partial>=rt->period_size){
    r->partial-=rt->period_size;
    notify[n++]=r->sub;
   }
  }
  spin_unlock_irqrestore(&a->lock,flags);
  /* No channel or device mutex across ALSA. hw_free clears active
   * before flushing this worker, including any outstanding callback. */
  for(i=0;i<n;i++)snd_pcm_period_elapsed(notify[i]);
 }
}
static const struct snd_pcm_hardware hws_pcm_hardware={
 .info=SNDRV_PCM_INFO_MMAP|SNDRV_PCM_INFO_MMAP_VALID|SNDRV_PCM_INFO_INTERLEAVED,
 .formats=SNDRV_PCM_FMTBIT_S16_LE,.rates=SNDRV_PCM_RATE_48000,
 .rate_min=48000,.rate_max=48000,.channels_min=2,.channels_max=2,
 .buffer_bytes_max=HWS_AUDIO_BYTES*64,
 .period_bytes_min=128*4,.period_bytes_max=HWS_AUDIO_BYTES*16,
 .periods_min=2,.periods_max=64,
};
static int hws_pcm_open(struct snd_pcm_substream *sub)
{
 struct hws_audio *a=snd_pcm_substream_chip(sub);
 struct hws *d=a->dev;
 int ret;
 if(sub->number>=HWS_READERS)return -EINVAL;
 mutex_lock(&d->lock);
 if(d->removed || !d->ready || d->stopping){ret=-ENODEV;goto out;}
 sub->runtime->hw=hws_pcm_hardware;
 ret=snd_pcm_hw_constraint_integer(sub->runtime,SNDRV_PCM_HW_PARAM_PERIODS);
 if(ret>=0){
  a->reader[sub->number].sub=sub;
  ret=0;
 }
out:
 mutex_unlock(&d->lock);return ret;
}
static void hws_reader_stop(struct hws_audio *a,struct hws_reader *r)
{
 if(!r->active)return;
 r->active=false;
 if(!--a->users){a->fill=0;a->retry_gate=false;}
}
static int hws_pcm_hw_free(struct snd_pcm_substream *sub)
{
 struct hws_audio *a=snd_pcm_substream_chip(sub);
 struct hws *d=a->dev;
 struct hws_reader *r=&a->reader[sub->number];
 unsigned long flags;
 mutex_lock(&d->lock);
 spin_lock_irqsave(&a->lock,flags);
 hws_reader_stop(a,r);
 if(r->prepared){r->prepared=false;a->prepared--;}
 spin_unlock_irqrestore(&a->lock,flags);
 if(!a->prepared){hrtimer_cancel(&a->clock);a->clock_on=false;}
 flush_work(&a->pump);
 if(!d->removed && !d->video_active && !hws_audio_prepared(d) && d->running)quiesce(d);
 else if(!d->removed)hws_audio_gate(d);
 mutex_unlock(&d->lock);return 0;
}
static int hws_pcm_close(struct snd_pcm_substream *sub)
{
 struct hws_audio *a=snd_pcm_substream_chip(sub);
 hws_pcm_hw_free(sub);
 a->reader[sub->number].sub=NULL;
 return 0;
}
static int hws_pcm_prepare(struct snd_pcm_substream *sub)
{
 struct hws_audio *a=snd_pcm_substream_chip(sub);
 struct hws *d=a->dev;
 struct hws_reader *r=&a->reader[sub->number];
 unsigned long flags;
 int ret=0;
 mutex_lock(&d->lock);
 if(d->removed || d->stopping || d->quarantine || d->blocked || hws_offline(d)){
  ret=-ENODEV;goto out;
 }
 spin_lock_irqsave(&a->lock,flags);
 hws_reader_stop(a,r);
 spin_unlock_irqrestore(&a->lock,flags);
 flush_work(&a->pump);
 if(!READ_ONCE(d->running))ret=d->video_users?-EIO:hws_engine_start(d);
 if(!ret){
  spin_lock_irqsave(&a->lock,flags);
  r->pos=r->partial=0;
  if(!r->prepared){r->prepared=true;a->prepared++;}
  spin_unlock_irqrestore(&a->lock,flags);
  hws_audio_gate(d);
 }
out:
 mutex_unlock(&d->lock);return ret;
}
/* Atomic trigger. Only toggle the independent audio gate, never reset SG. */
static int hws_pcm_trigger(struct snd_pcm_substream *sub,int cmd)
{
 struct hws_audio *a=snd_pcm_substream_chip(sub);
 struct hws_reader *r=&a->reader[sub->number];
 unsigned long flags;
 int ret=0;
 spin_lock_irqsave(&a->lock,flags);
 switch(cmd){
 case SNDRV_PCM_TRIGGER_START:
  if(READ_ONCE(a->dev->stopping) || !r->prepared || r->sub!=sub){ret=-ENODEV;break;}
  if(!r->active){
   r->active=true;
   if(!a->users++){
    a->head=a->fill=0;a->last_data=jiffies;
    a->deadline=ktime_get_ns()+HWS_TICK_NS;
    if(!a->clock_on){
     a->clock_on=true;
     hrtimer_start(&a->clock,ns_to_ktime(a->deadline),HRTIMER_MODE_ABS);
    }
   }
  }
  break;
 case SNDRV_PCM_TRIGGER_STOP:hws_reader_stop(a,r);break;
 default:ret=-EINVAL;break;
 }
 spin_unlock_irqrestore(&a->lock,flags);
 if(!ret)hws_audio_gate(a->dev);
 return ret;
}
static snd_pcm_uframes_t hws_pcm_pointer(struct snd_pcm_substream *sub)
{
 struct hws_audio *a=snd_pcm_substream_chip(sub);
 if(READ_ONCE(a->dev->stopping))return SNDRV_PCM_POS_XRUN;
 return READ_ONCE(a->reader[sub->number].pos);
}
static const struct snd_pcm_ops hws_pcm_ops={
 .open=hws_pcm_open,.close=hws_pcm_close,.ioctl=snd_pcm_lib_ioctl,
 .hw_free=hws_pcm_hw_free,.prepare=hws_pcm_prepare,
 .trigger=hws_pcm_trigger,.pointer=hws_pcm_pointer,
};
static void hws_sound_free(struct snd_card *card){hws_put(card->private_data);}
/* Lost MSI: poll completions as well. Starvation retries only the
 * affected gate. An unverified DMA bank is never forcibly reclaimed. */
static void hws_audio_poll(struct work_struct *work)
{
 struct hws *d=container_of(to_delayed_work(work),struct hws,audio_poll);
 unsigned int c;
 if(!READ_ONCE(d->running) || READ_ONCE(d->stopping))return;
 for(c=0;c<d->product->audio_streams;c++){
  struct hws_audio *a=&d->audio[c];
  unsigned long flags;
  schedule_work(&a->work);
  spin_lock_irqsave(&a->lock,flags);
  if(a->retry_gate)a->retry_gate=false;
  else if(a->users && !READ_ONCE(a->fault) && time_after(jiffies,a->last_data+3*HZ)){
   a->retry_gate=true;a->last_data=jiffies;
   hws_event(d,HwsEventAudioStall,a->channel,a->users,a->fill,0,0);
  }
  if(media_debug && a->users && time_after(jiffies,a->last_report+2*HZ)){
   a->last_report=jiffies;
   dev_info(&d->pci->dev,"[HWS] audio ch%u irq=%d dma=%llu users=%u queued=%u frames=%llu silent=%llu gate_retry=%u fault=%u\n",
    a->channel,atomic_read(&a->irq_count),a->completed,a->users,a->fill,
    a->frames,a->silence,a->retry_gate,a->fault);
  }
  spin_unlock_irqrestore(&a->lock,flags);
 }
 hws_audio_gate(d);
 if(READ_ONCE(d->running) && READ_ONCE(d->video_active) && !READ_ONCE(d->no_video) &&
    time_after(jiffies,READ_ONCE(d->last_frame)+msecs_to_jiffies(40)))
  queue_work(d->video_wq,&d->work);
 if(READ_ONCE(d->running))schedule_delayed_work(&d->audio_poll,msecs_to_jiffies(20));
}
/* Caller holds d->lock. Never reset a live video or unaffected prepared
 * input for a bad audio completion. Retry only after a verified drain. */
static void hws_audio_recover_idle(struct hws *d)
{
 unsigned int c;
 bool fault=false;
 if(hws_offline(d) || (d->retry_at && time_before(jiffies,d->retry_at)))return;
 for(c=0;c<d->product->audio_streams;c++){
  struct hws_audio *a=&d->audio[c];
  if(!a->prepared)continue;
  if(!READ_ONCE(a->fault) && READ_ONCE(d->running))return;
  fault=true;
 }
 if(!fault)return;
 d->retry_at=jiffies+3*HZ;
 hws_engine_start(d);
}
static void hws_audio_shutdown(struct hws *d)
{
 unsigned int c,i;
 for(c=0;c<d->product->audio_streams;c++){
  struct hws_audio *a=&d->audio[c];
  unsigned long flags;
  spin_lock_irqsave(&a->lock,flags);
  for(i=0;i<HWS_READERS;i++)hws_reader_stop(a,&a->reader[i]);
  spin_unlock_irqrestore(&a->lock,flags);
  hrtimer_cancel(&a->clock);
  cancel_work_sync(&a->pump);
 }
}
static void hws_sound_destroy(struct hws *d)
{
 unsigned int c;
 for(c=0;c<d->product->audio_streams;c++)if(d->sound[c]) {
  struct snd_card *card=d->sound[c];d->sound[c]=NULL;
  snd_card_disconnect(card);snd_card_free_when_closed(card);
 }
}
static int hws_sound_create(struct hws *d)
{
 unsigned int c;int ret;
 /* Separate ALSA cards make both physical sources discoverable to desktop
  * audio servers, which may expose only device0 of a multi-PCM sound card. */
 for(c=0;c<d->product->audio_streams;c++) {
  struct snd_card *card;struct snd_pcm *pcm;
  char name[32],id[16];
  /* Keep Windows audio DIP 1..4 and show the matching video DIP 1..8.
   * The packed domain/bus/devfn suffix disambiguates identical boards. */
  snprintf(id,sizeof(id),"HWS%c%u%04x%02x%02x",
   d->audio[c].config->type==HWS_AUDIO_LINEIN?'L':'A',1+(d->dip&7),
   pci_domain_nr(d->pci->bus)&0xffff,d->pci->bus->number,d->pci->devfn);
  snprintf(name,sizeof(name),"%s %u V%u %s",d->audio[c].config->name,1+(d->dip&3),
   1+(d->dip&7),pci_name(d->pci));
  ret=snd_card_new(&d->pci->dev,-1,id,THIS_MODULE,0,&card);if(ret)goto fail;
  d->sound[c]=card;kref_get(&d->refs);card->private_data=d;card->private_free=hws_sound_free;
  strscpy(card->driver,"HwsCapturePro",sizeof(card->driver));
  strscpy(card->shortname,name,sizeof(card->shortname));
  snprintf(card->longname,sizeof(card->longname),"%s capture (%s)",name,id);
  ret=snd_pcm_new(card,name,0,0,HWS_READERS,&pcm);if(ret)goto fail;
  pcm->private_data=&d->audio[c];strscpy(pcm->name,name,sizeof(pcm->name));
  snd_pcm_set_ops(pcm,SNDRV_PCM_STREAM_CAPTURE,&hws_pcm_ops);
  ret=snd_pcm_set_managed_buffer_all(pcm,SNDRV_DMA_TYPE_VMALLOC,NULL,0,0);if(ret)goto fail;
  ret=snd_card_register(card);if(ret)goto fail;
  dev_info(&d->pci->dev,"[HWS] Audio registered: %s card=%d device=0 SGchannel=%u 48000Hz stereo S16_LE\n",
   name,card->number,d->audio[c].channel);
 }
 return 0;
fail:return ret;
}
#endif
