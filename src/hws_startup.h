/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_STARTUP_H
#define HWS_STARTUP_H
/* Only probe reads these capture settings. No user transport or Flash writes. */
struct hws_startup_reply {
 u32 output_length,mcu_status;
 u8 data[96];
};
static u32 hws_le(const u8 *p)
{
 return (u32)p[0]|((u32)p[1]<<8)|((u32)p[2]<<16)|((u32)p[3]<<24);
}
static void hws_put_le(u8 *p,u32 v)
{
 p[0]=v;p[1]=v>>8;p[2]=v>>16;p[3]=v>>24;
}
static int hws_read_cfg(struct hws *d,struct hws_startup_reply *p,u32 cmd,u32 off,u32 cap)
{
 u32 state,seq,i,n,value;
 unsigned long deadline;
 if((cmd!=0x23 && cmd!=0x25) || cap>sizeof(p->data))return -EINVAL;
 if(READ_ONCE(d->stopping))return -ENODEV;
 if(rd(d,0x4400)!=0x48434647 || rd(d,0x4404)!=1)return -EOPNOTSUPP;
 state=rd(d,0x4408);
 if(state==3){wr(d,0x4408,0);state=rd(d,0x4408);}
 if(state)return state==~0U?-ENODEV:-EBUSY;
 seq=rd(d,0x440c)+1;if(!seq)seq=1;
 wr(d,0x440c,seq);wr(d,0x4410,cmd);wr(d,0x4414,off);
 wr(d,0x4418,0);wr(d,0x441c,cap);
 if(rd(d,0x440c)!=seq)return -EIO;
 wr(d,0x4408,1);
 deadline=jiffies+msecs_to_jiffies(1500);
 do{
  if(READ_ONCE(d->stopping))return -ENODEV;
  state=rd(d,0x4408);
  if(state==~0U)return -ENODEV;
  if(state==3){
   n=rd(d,0x4424);value=rd(d,0x4420);
   if(rd(d,0x4428)!=seq || n>cap || value==~0U){
    wr(d,0x4408,0);return -EPROTO;
   }
   for(i=0;i<n;i+=4)hws_put_le(p->data+i,rd(d,0x4440+i));
   memset(p->data+n,0,sizeof(p->data)-n);
   p->output_length=n;p->mcu_status=value;
   wr(d,0x4408,0);
   return 0;
  }
  msleep(10);
 }while(time_before(jiffies,deadline));
 return -ETIMEDOUT;
}
static int hws_caps(struct hws *d,struct hws_startup_reply *p)
{
 u8 *b=p->data;
 u32 known,features,count,mode,ports,local;
 int ret=hws_read_cfg(d,p,0x23,0,96);
 if(ret)return ret;
 if(p->mcu_status==11)return -EBUSY;
 if(p->mcu_status==6){
  /* Only the two legacy HDMI IDs, only explicit unsupported. */
  if(d->pci->device!=0x9001 && d->pci->device!=0x9011)return -EOPNOTSUPP;
  memset(b,0,sizeof(p->data));p->mcu_status=0;p->output_length=48;
  hws_put_le(b,0x31504348);b[4]=1;b[8]=48;b[12]=b[16]=0x4f;b[20]=1;
  hws_put_le(b+32,0x101);b[36]=0x4e;
 }
 if(p->mcu_status || p->output_length<32 || hws_le(b)!=0x31504348 ||
    hws_le(b+4)!=1 || hws_le(b+8)!=p->output_length || hws_le(b+28))return -EPROTO;
 known=hws_le(b+12);features=hws_le(b+16);count=hws_le(b+20);mode=hws_le(b+24);
 if(count>1 || p->output_length!=32+16*count || mode>1 || (features&~known) ||
    (mode && (count || (features&~0x100u))) || (!count && (features&0x20e)))return -EPROTO;
 if(count){
  ports=hws_le(b+32);local=hws_le(b+36);
  if(!ports || hws_le(b+40) || hws_le(b+44) || (local&~known) ||
     (features&14&~local) || ((local&2) && !(ports&1)) ||
     ((local&4) && !(ports&0x100)))return -EPROTO;
 }
 return 0;
}
static void hws_load_options(struct hws *d)
{
 struct hws_startup_reply p;
 u32 policy,release,mask=7;
 int ret;
 d->options=4;d->wire=1;
 if(rd(d,0x5080)==0x48575652){
  release=rd(d,0x5084);if(release!=~0U)d->release=release;
 }
 if(rd(d,0x42a0)==0x31503148)d->features|=HWS_PRO_H10P;
 /* Retain the board's DMA byte alignment even for uncropped frames. */
 d->pad_dma=rd(d,0x4280)==0x31494f52;
 if(hws_tail_release(d) && rd(d,0x50d0)==0x314c4154)d->features|=HWS_PRO_TAL1;
 if(rd(d,0x4400)==0x48434647 && rd(d,0x4404)==1)d->features|=HWS_PRO_HCFG;
 policy=rd(d,0x4164);
 if((policy&0xffffff00)==0x594f0100){
  ret=hws_wait_bits(d,0x4164,128,128,10000,5000000,&policy);
  if(ret || (policy&~1u)!=0x594f0180)d->blocked=true;
  else d->policy=policy&1;
 }
 if(!(d->features&HWS_PRO_HCFG))return;
 ret=hws_caps(d,&p);
 if(!ret && hws_le(p.data+24)==1)d->blocked=true;
 if(d->blocked || ret)return;
 ret=hws_read_cfg(d,&p,0x25,1,1);
 if(!ret && (p.mcu_status==1 || p.mcu_status==6)){
  mask=3;ret=hws_read_cfg(d,&p,0x25,0,1);
 }
 if(!ret && !p.mcu_status && p.output_length==1 && p.data[0]<=mask)d->options=p.data[0]&4;
 if(!fixed_fps && !hws_read_cfg(d,&p,0x25,2,1) && !p.mcu_status && p.output_length==1 && p.data[0]<=2)
  d->latency=p.data[0];
}
#endif
