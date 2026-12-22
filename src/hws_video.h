/* SPDX-License-Identifier: GPL-2.0-only */
/* Included after hws_audio.h; all control callbacks use dev->lock. */
#ifndef HWS_VIDEO_H
#define HWS_VIDEO_H
static int try_fmt(struct file *file,void *fh,struct v4l2_format *v);
static struct hws_client *hws_client(struct file *file)
{
 return container_of(hws_file_to_fh(file),struct hws_client,fh);
}
static int setup(struct vb2_queue *q,unsigned *count,unsigned *planes,unsigned sizes[],struct device *devs[])
{
 struct hws_client *c=vb2_get_drv_priv(q);u32 size=hws_image_size(c->fourcc,c->width,c->height);
 if(*planes)return *planes==1 && sizes[0]>=size?0:-EINVAL;
 *count=clamp_t(unsigned int,*count,2,max_t(unsigned int,2,min_t(unsigned int,16,(128*1024*1024)/size)));
 *planes=1;sizes[0]=size;return 0;
}
static int prepare(struct vb2_buffer *vb)
{
 struct hws_client *c=vb2_get_drv_priv(vb->vb2_queue);u32 size=hws_image_size(c->fourcc,c->width,c->height);
 if(vb2_plane_size(vb,0)<size)return -EINVAL;
 vb2_set_plane_payload(vb,0,size);return 0;
}
static void enqueue(struct vb2_buffer *vb)
{
 struct hws_client *c=vb2_get_drv_priv(vb->vb2_queue);
 struct buffer *b=container_of(to_vb2_v4l2_buffer(vb),struct buffer,vb);unsigned long flags;
 spin_lock_irqsave(&c->qlock,flags);list_add_tail(&b->node,&c->buffers);spin_unlock_irqrestore(&c->qlock,flags);
}
/* ABI1 VSQ1, same wire format only. Stop publishing and wait for
 * the current video fence before retiring queued slots. The audio gate,
 * SG reset and audio bank sequences must remain untouched. */
static bool hws_retire_video(struct hws *d,u32 wire)
{
 struct hws_client *c;
 u32 state;
 if(!hws_audio_prepared(d) || !READ_ONCE(d->running) || wire!=d->wire ||
    rd(d,0x5030)!=0x56535131)return false;
 WRITE_ONCE(d->video_active,false);
 wr(d,0x4008,0);rd(d,0x4008);
 synchronize_irq(pci_irq_vector(d->pci,0));
 cancel_work_sync(&d->work);
 list_for_each_entry(c,&d->clients,node){
  hrtimer_cancel(&c->cadence_timer);cancel_work_sync(&c->cadence_work);
  c->timer_started=false;
 }
 if(!READ_ONCE(d->running) ||
    hws_wait_bits(d,0x5100,1,0,500,100000,&state))return false;
 wr(d,0x5030,0x56535131);
 state=rd(d,0x5100);
 if((state&0x0d) || (rd(d,0x501c)&15)!=7 || rd(d,0x5018))return false;
 d->next=(state>>1)&1;
 return true;
}
static int hws_resume_video(struct hws *d)
{
 unsigned int b;
 d->cached=false;d->last_frame=jiffies;
 if(!d->no_video){
  for(b=0;b<2;b++){
   d->bank[b].seq=rd(d,video_slot(d,b)+24);
   if(publish(d,b))goto fallback;
  }
 }
 WRITE_ONCE(d->video_active,true);
 if(!d->no_video){
  wr(d,0x4004,video_config(d)->sg.irq_mask);
  wr(d,0x4008,video_config(d)->sg.enable_mask);
  if(rd(d,0x4008)!=video_config(d)->sg.enable_mask)goto fallback;
 }
 return 0;
fallback:
 WRITE_ONCE(d->video_active,true);
 return hws_engine_start(d);
}
static int start(struct vb2_queue *q,unsigned count)
{
 struct hws_client *c=vb2_get_drv_priv(q);struct hws *d=c->dev;u32 timing,status;int ret;bool local;
 if(d->removed || d->blocked || READ_ONCE(d->stopping)){ret=-ENODEV;goto fail;}
 if(d->quarantine){
  if(d->video_users || hws_audio_prepared(d) || validate(d) || quiesce(d)){ret=-EIO;goto fail;}
  d->quarantine=false;
 }
 if(HWS_YUY2_ONLY && hws_is_rgb(c->fourcc)){ret=-EOPNOTSUPP;goto fail;}
 if(hws_ten(c->fourcc) && !(d->features&HWS_PRO_H10P)){ret=-EOPNOTSUPP;goto fail;}
 if(d->video_users) {
  if(!READ_ONCE(d->running)){ret=-EIO;goto fail;}
  /* A pending H10P upgrade must never render an 8-bit slot as ten-bit. */
  c->format_conflict=hws_conflict(d,c->fourcc);
 }else {
  c->format_conflict=false;
  ret=validate(d);if(ret)goto fail;
  timing=rd(d,video_config(d)->timing_reg);status=rd(d,video_config(d)->status_reg);
  if(status==~0U || timing==~0U){ret=-ENODEV;goto fail;}
  d->no_video=!hws_geometry(d,status,timing);
  d->source_width=d->no_video?c->width:timing&0xffff;d->source_height=d->no_video?c->height:timing>>16;
  /* Reuse an audio-only run on VSQ1 if the wire format matches. */
  WRITE_ONCE(d->reconfiguring,true);
  local=hws_retire_video(d,hws_demand(d,c->fourcc));
  ret=local?0:quiesce(d);
  if(ret){WRITE_ONCE(d->reconfiguring,false);goto fail;}
  d->fourcc=c->fourcc;d->wire=hws_demand(d,c->fourcc);
  d->recovering=false;d->diag.Recovery.RecoveryConsecutiveFailures=0;
  if(local)ret=hws_resume_video(d);
  else{WRITE_ONCE(d->video_active,true);ret=hws_start_drained(d);}
  WRITE_ONCE(d->reconfiguring,false);
  if(ret){
   WRITE_ONCE(d->video_active,false);
   if(hws_audio_prepared(d) && !hws_offline(d))hws_engine_start(d);
   goto fail;
  }
 }
 mutex_lock(&d->frame_lock);
 c->sequence=0;c->last_stamp=0;c->timer_started=false;
 c->period_ns=div64_u64((u64)NSEC_PER_SEC*c->interval.numerator,c->interval.denominator);
 WRITE_ONCE(c->streaming,true);d->video_users++;
 if(d->cached || d->no_video || c->format_conflict)start_client_timer(c);
 mutex_unlock(&d->frame_lock);
 if(media_debug)dev_info(&d->pci->dev,"[HWS] Video client started: %c%c%c%c %ux%u users=%u wire=%s\n",
  c->fourcc&255,(c->fourcc>>8)&255,(c->fourcc>>16)&255,(c->fourcc>>24)&255,
  c->width,c->height,d->video_users,d->wire==2?"H10P":d->wire?"YUY2":"BGR24");
 return 0;
fail:return_buffers(c,VB2_BUF_STATE_QUEUED);return ret;
}
static void stop(struct vb2_queue *q)
{
 struct hws_client *c=vb2_get_drv_priv(q);struct hws *d=c->dev;bool last=false;
 mutex_lock(&d->frame_lock);WRITE_ONCE(c->streaming,false);mutex_unlock(&d->frame_lock);
 hrtimer_cancel(&c->cadence_timer);cancel_work_sync(&c->cadence_work);
 mutex_lock(&d->frame_lock);
 c->timer_started=false;
 if(d->video_users && --d->video_users==0){WRITE_ONCE(d->video_active,false);last=true;}
 return_buffers(c,VB2_BUF_STATE_ERROR);mutex_unlock(&d->frame_lock);
 if(last && !d->removed) {
  if(hws_audio_prepared(d)) {
   /* Queued video banks remain allocated until VSQ1 or the next drain. */
   wr(d,0x4008,0);rd(d,0x4008);
   if(!READ_ONCE(d->running) && !hws_offline(d))hws_engine_start(d);
  }else quiesce(d);
 }
}
/* Control worker owns source transitions under dev->lock. Never wait for
 * that mutex: removal may cancel this work while completing a control path. */
static void hws_signal_poll(struct work_struct *work)
{
 struct hws *d=container_of(to_delayed_work(work),struct hws,signal_poll);
 struct hws_client *c,*candidate=NULL;
 struct HWS_CAPTURE_DIAGNOSTICS_V2 *r=&d->diag.Recovery;
 u32 status,timing,w,h,wire=0,errors,link;
 bool absent,matched=false,changed,stalled,fault,local;
 int ret;
 if(READ_ONCE(d->removed))return;
 if(!mutex_trylock(&d->lock))goto again;
 if(d->removed || !d->ready || d->quarantine || d->blocked)goto unlock;
 if(!d->video_users){
  hws_audio_recover_idle(d);
  goto unlock;
 }
 status=rd(d,video_config(d)->status_reg);timing=rd(d,video_config(d)->timing_reg);
 errors=rd(d,0x5018);link=rd(d,0x501c);
 if(status==~0U || timing==~0U || link==~0U || errors==~0U ||
    (link&3)!=3 || (link&8) || (errors&0x11)){
  hws_event(d,HwsEventDeviceLost,0,status,timing,link,errors);
  quiesce(d);d->quarantine=true;goto failed;
 }
 w=timing&0xffff;h=timing>>16;
 absent=!hws_geometry(d,status,timing);
 list_for_each_entry(c,&d->clients,node)if(c->streaming){
  u32 demand=hws_demand(d,c->fourcc);
  if(!candidate)candidate=c;
  if(demand==d->wire)matched=true;
  wire=max(wire,demand);
 }
 if(!candidate)goto unlock;
 if(!(d->features&HWS_PRO_H10P))wire=matched?d->wire:hws_demand(d,candidate->fourcc);
 changed=wire!=d->wire || absent!=d->no_video ||
         (!absent && (w!=d->source_width || h!=d->source_height));
 stalled=!absent && READ_ONCE(d->running) && time_after(jiffies,READ_ONCE(d->last_frame)+3*HZ);
 fault=READ_ONCE(d->fault_pending) || stalled;
 if(!changed && !fault){
  if(!absent && time_after(jiffies,d->last_output_check+2*HZ)){
   mutex_lock(&d->frame_lock);
   if(r->Base.Claimed!=d->checked_claims && r->Base.Submitted==d->checked_submits)
    hws_event(d,HwsEventVideoOutputStall,0,r->Base.Claimed,r->Base.Submitted,d->video_users,wire);
   d->last_output_check=jiffies;d->checked_claims=r->Base.Claimed;d->checked_submits=r->Base.Submitted;
   mutex_unlock(&d->frame_lock);
  }
  goto unlock;
 }
 if(fault && !changed && time_before(jiffies,d->retry_at))goto unlock;
 if(stalled)hws_event(d,HwsEventVideoStall,0,w,h,wire,0);
 if(fault && !changed && r->RecoveryConsecutiveFailures>=3){
  quiesce(d);d->quarantine=true;
  hws_event(d,HwsEventQuarantine,0,3,0,0,0);goto failed;
 }
 WRITE_ONCE(d->reconfiguring,true);
 local=!fault && hws_retire_video(d,wire);
 if(!local){
  ret=quiesce(d);
  if(ret)goto failed;
  WRITE_ONCE(d->video_active,true);
 }
 mutex_lock(&d->frame_lock);
 d->no_video=absent;d->cached=false;d->wire=wire;
 d->fourcc=wire==2?V4L2_PIX_FMT_Y210:wire?V4L2_PIX_FMT_YUYV:V4L2_PIX_FMT_BGR24;
 list_for_each_entry(c,&d->clients,node)if(c->streaming)c->format_conflict=hws_conflict(d,c->fourcc);
 if(!absent){d->source_width=w;d->source_height=h;}
 if(changed){
  hws_event(d,HwsEventInputChanged,0,w,h,wire,absent);
  r->RecoveryConsecutiveFailures=0;d->recovering=false;
 }else{
  r->LastRecoveryAttempt=hws_time();r->FirstRecoveredClaim=0;
  r->RecoveryAttempts++;r->RecoveryConsecutiveFailures++;
  r->RecoveryLastAutomatic=1;d->retry_at=jiffies+HZ;d->recovering=true;
 }
 mutex_unlock(&d->frame_lock);
 if(local)ret=hws_resume_video(d);
 else ret=hws_start_drained(d);
 WRITE_ONCE(d->reconfiguring,false);
 if(!changed){
  r->RecoveryLastStatus=ret;
  hws_event(d,HwsEventRecovery,0,ret,r->RecoveryAttempts,0,0);
 }
 if(ret)goto failed;
 mutex_lock(&d->frame_lock);
 list_for_each_entry(c,&d->clients,node)if(c->streaming && (absent || c->format_conflict))start_client_timer(c);
 mutex_unlock(&d->frame_lock);
 if(media_debug)dev_info(&d->pci->dev,"[HWS] input %ux%u absent=%d wire=%u\n",w,h,absent,wire);
 goto unlock;
failed:
 WRITE_ONCE(d->reconfiguring,false);
 mutex_lock(&d->frame_lock);video_error(d);mutex_unlock(&d->frame_lock);
unlock:mutex_unlock(&d->lock);
again:if(!READ_ONCE(d->removed))schedule_delayed_work(&d->signal_poll,msecs_to_jiffies(250));
}
static const struct vb2_ops qops={.queue_setup=setup,.buf_prepare=prepare,.buf_queue=enqueue,
 .start_streaming=start,.stop_streaming=stop,
 HWS_VB2_WAIT_OPS
};
static int hws_video_open(struct file *file)
{
 struct hws *d=video_drvdata(file);struct hws_client *c;int ret;
 if(mutex_lock_interruptible(&d->lock))return -ERESTARTSYS;
 if(d->removed || !d->ready){ret=-ENODEV;goto unlock;}
 if(d->client_count>=8){ret=-EBUSY;goto unlock;}
 c=kzalloc(sizeof(*c),GFP_KERNEL);if(!c){ret=-ENOMEM;goto unlock;}
 c->dev=d;c->width=1920;c->height=1080;c->fourcc=V4L2_PIX_FMT_YUYV;
 c->interval.numerator=1;c->interval.denominator=60;
 spin_lock_init(&c->qlock);INIT_LIST_HEAD(&c->buffers);INIT_WORK(&c->cadence_work,cadence_work);
 hws_hrtimer_init(&c->cadence_timer,cadence_tick);
 c->queue.type=V4L2_BUF_TYPE_VIDEO_CAPTURE;c->queue.io_modes=VB2_MMAP|VB2_READ|VB2_USERPTR|VB2_DMABUF;
 c->queue.drv_priv=c;c->queue.buf_struct_size=sizeof(struct buffer);c->queue.ops=&qops;c->queue.mem_ops=&vb2_vmalloc_memops;
 c->queue.timestamp_flags=V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;c->queue.lock=&d->lock;c->queue.dev=&d->pci->dev;
 ret=vb2_queue_init(&c->queue);if(ret){kfree(c);goto unlock;}
 v4l2_fh_init(&c->fh,&d->video);hws_v4l2_fh_add(&c->fh,file);
 kref_get(&d->refs);
 mutex_lock(&d->frame_lock);list_add_tail(&c->node,&d->clients);d->client_count++;mutex_unlock(&d->frame_lock);
 ret=0;
unlock:mutex_unlock(&d->lock);return ret;
}
static int hws_video_close(struct file *file)
{
 struct hws_client *c=hws_client(file);struct hws *d=c->dev;
 mutex_lock(&d->lock);vb2_queue_release(&c->queue);
 hrtimer_cancel(&c->cadence_timer);cancel_work_sync(&c->cadence_work);
 mutex_lock(&d->frame_lock);list_del(&c->node);d->client_count--;mutex_unlock(&d->frame_lock);
 hws_v4l2_fh_del(&c->fh,file);v4l2_fh_exit(&c->fh);mutex_unlock(&d->lock);
 kfree(c);hws_put(d);return 0;
}
static ssize_t hws_video_read(struct file *file,char __user *data,size_t count,loff_t *pos)
{
 struct hws_client *c=hws_client(file);ssize_t ret;
 if(mutex_lock_interruptible(&c->dev->lock))return -ERESTARTSYS;
 ret=c->dev->removed?-ENODEV:vb2_read(&c->queue,data,count,pos,file->f_flags&O_NONBLOCK);
 mutex_unlock(&c->dev->lock);return ret;
}
static __poll_t hws_video_poll(struct file *file,struct poll_table_struct *wait)
{
 struct hws_client *c=hws_client(file);__poll_t ret;
 mutex_lock(&c->dev->lock);
 ret=c->dev->removed?(EPOLLERR|EPOLLHUP):vb2_poll(&c->queue,file,wait);
 mutex_unlock(&c->dev->lock);return ret;
}
static int hws_video_mmap(struct file *file,struct vm_area_struct *vma)
{
 struct hws_client *c=hws_client(file);int ret;
 mutex_lock(&c->dev->lock);ret=c->dev->removed?-ENODEV:vb2_mmap(&c->queue,vma);mutex_unlock(&c->dev->lock);return ret;
}
static int hws_ioctl_reqbufs(struct file *f,void *fh,struct v4l2_requestbuffers *v){return vb2_reqbufs(&hws_client(f)->queue,v);}
static int hws_ioctl_create_bufs(struct file *f,void *fh,struct v4l2_create_buffers *v)
{
 int ret=try_fmt(f,NULL,&v->format);if(ret)return ret;
 /* CREATE_BUFS cannot silently allocate a format different from S_FMT. */
 if(v->format.fmt.pix.pixelformat!=hws_client(f)->fourcc || v->format.fmt.pix.width!=hws_client(f)->width || v->format.fmt.pix.height!=hws_client(f)->height)return -EINVAL;
 return vb2_create_bufs(&hws_client(f)->queue,v);
}
static int hws_ioctl_prepare_buf(struct file *f,void *fh,struct v4l2_buffer *v){return vb2_prepare_buf(&hws_client(f)->queue,NULL,v);}
static int hws_ioctl_querybuf(struct file *f,void *fh,struct v4l2_buffer *v){return vb2_querybuf(&hws_client(f)->queue,v);}
static int hws_ioctl_qbuf(struct file *f,void *fh,struct v4l2_buffer *v){return vb2_qbuf(&hws_client(f)->queue,NULL,v);}
static int hws_ioctl_dqbuf(struct file *f,void *fh,struct v4l2_buffer *v){return vb2_dqbuf(&hws_client(f)->queue,v,f->f_flags&O_NONBLOCK);}
static int hws_ioctl_streamon(struct file *f,void *fh,enum v4l2_buf_type type){return vb2_streamon(&hws_client(f)->queue,type);}
static int hws_ioctl_streamoff(struct file *f,void *fh,enum v4l2_buf_type type){return vb2_streamoff(&hws_client(f)->queue,type);}
#endif
