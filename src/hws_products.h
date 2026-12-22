/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HWS_PRODUCTS_H
#define HWS_PRODUCTS_H
/* Product topology selected once from PCI identity. Never derive physical
 * channel numbers, IRQ bits, or LineIn presence from an audio array index. */
#define HWS_MAX_VIDEO_CHANNELS 4
#define HWS_MAX_AUDIO_CHANNELS 8
#define HWS_MAX_SG_CHANNELS 8
#define HWS_NO_VIDEO 0xff

enum hws_input_type {
 HWS_INPUT_HDMI=1,HWS_INPUT_SDI=2,
 HWS_INPUT_HDMI_SDI=HWS_INPUT_HDMI|HWS_INPUT_SDI,
};
enum hws_audio_type { HWS_AUDIO_EMBEDDED,HWS_AUDIO_LINEIN };
struct hws_sg_channel {
 unsigned int channel;u32 slot_base,desc_base,irq_mask,enable_mask;
};
/* Current ABI1 slot/descriptor layout. IRQ and legacy enable bits are explicit:
 * they are not 1<<channel (HDMI audio IRQ is bit8, LineIn is bit12). */
#define HWS_SG_CHANNEL(ch,irq,en) \
 { .channel=(ch),.slot_base=0x5120+(ch)*0x100, \
   .desc_base=0x8000+(ch)*0x1000,.irq_mask=(irq),.enable_mask=(en) }
struct hws_channel_config {
 const char *name;enum hws_input_type input;
 struct hws_sg_channel sg;
 u32 status_reg,status_mask,timing_reg,format_reg;
};
struct hws_audio_config {
 const char *name;enum hws_audio_type type;
 unsigned int video_channel; /* HWS_NO_VIDEO for independent LineIn. */
 struct hws_sg_channel sg;
};
struct hws_product {
 const char *name;u32 caps;
 unsigned int video_channels,audio_streams;
 const struct hws_channel_config *channels;
 const struct hws_audio_config *audio;
};
static const struct hws_channel_config hws_channels_hdmi[]={
 { .name="UHD Video",.input=HWS_INPUT_HDMI,
   .sg=HWS_SG_CHANNEL(0,0x0001,0x01),
   .status_reg=0x4014,.status_mask=0x01,.timing_reg=0x4168,.format_reg=0x4028 },
};
static const struct hws_audio_config hws_audio_9001[]={
 { .name="UHD Audio",.type=HWS_AUDIO_EMBEDDED,.video_channel=0,
   .sg=HWS_SG_CHANNEL(1,0x0100,0x01) },
 { .name="UHD Line In",.type=HWS_AUDIO_LINEIN,.video_channel=HWS_NO_VIDEO,
   .sg=HWS_SG_CHANNEL(2,0x1000,0x10) },
};
static const struct hws_audio_config hws_audio_9011[]={
 { .name="UHD Audio",.type=HWS_AUDIO_EMBEDDED,.video_channel=0,
   .sg=HWS_SG_CHANNEL(1,0x0100,0x01) },
};
static const struct hws_product hws_profile_9001={
 .name="HwsCapturePro Card",.caps=0x00800203,
 .video_channels=ARRAY_SIZE(hws_channels_hdmi),.channels=hws_channels_hdmi,
 .audio_streams=ARRAY_SIZE(hws_audio_9001),.audio=hws_audio_9001,
};
static const struct hws_product hws_profile_9011={
 .name="HwsCapturePro Card",.caps=0x00800202,
 .video_channels=ARRAY_SIZE(hws_channels_hdmi),.channels=hws_channels_hdmi,
 .audio_streams=ARRAY_SIZE(hws_audio_9011),.audio=hws_audio_9011,
};
/* Equivalent to the reference driver's SetHardWareInfo: unknown PID has no
 * fallback topology. For products sharing PID, branch on subsystem IDs here
 * and add exact subsystem matches to hws_pci_ids as appropriate. */
static const struct hws_product *hws_product_for_pci(const struct pci_dev *pci)
{
 switch(((u32)pci->vendor<<16)|pci->device) {
 case 0x1f339001:return &hws_profile_9001;
 case 0x1f339011:return &hws_profile_9011;
 default:return NULL;
 }
}
static const char *hws_input_name(enum hws_input_type input)
{
 switch(input) {
 case HWS_INPUT_HDMI:return "HDMI";
 case HWS_INPUT_SDI:return "SDI";
 case HWS_INPUT_HDMI_SDI:return "HDMI/SDI";
 default:return "Unknown";
 }
}
static unsigned int hws_linein_count(const struct hws_product *p)
{
 unsigned int c,n=0;
 for(c=0;c<p->audio_streams;c++)if(p->audio[c].type==HWS_AUDIO_LINEIN)n++;
 return n;
}
static u32 hws_product_irq_mask(const struct hws_product *p)
{
 unsigned int c;u32 mask=0;
 for(c=0;c<p->video_channels;c++)mask|=p->channels[c].sg.irq_mask;
 for(c=0;c<p->audio_streams;c++)mask|=p->audio[c].sg.irq_mask;
 return mask;
}
static u32 hws_product_audio_enable(const struct hws_product *p)
{
 unsigned int c;u32 mask=0;
 for(c=0;c<p->audio_streams;c++)mask|=p->audio[c].sg.enable_mask;
 return mask;
}
static bool hws_sg_config_valid(const struct hws_sg_channel *sg)
{
 return sg->channel<HWS_MAX_SG_CHANNELS &&
  sg->slot_base==0x5120+sg->channel*0x100 &&
  sg->desc_base==0x8000+sg->channel*0x1000 &&
  sg->desc_base+0x1000<=0x10000 &&
  sg->irq_mask && !(sg->irq_mask&(sg->irq_mask-1)) && !(sg->irq_mask&~0xffffU) &&
  sg->enable_mask && !(sg->enable_mask&(sg->enable_mask-1));
}
static bool hws_video_reg_valid(u32 reg)
{
 return reg>=0x4000 && reg<0x4800 && !(reg&3);
}
/* Topology validation is separate from hardware ABI/backend support. It can
 * validate a future 2-video + 3-audio description without enabling its DMA. */
static bool hws_product_config_valid(const struct hws_product *p)
{
 unsigned int c;u32 used=0,irq=0,ven=0,aen=0;
 if(!p || !p->name || !p->video_channels || p->video_channels>HWS_MAX_VIDEO_CHANNELS ||
    p->audio_streams>HWS_MAX_AUDIO_CHANNELS || !p->channels || (p->audio_streams && !p->audio))return false;
 for(c=0;c<p->video_channels;c++) {
  const struct hws_channel_config *v=&p->channels[c];const struct hws_sg_channel *sg=&v->sg;
  if(!v->name || v->input<HWS_INPUT_HDMI || v->input>HWS_INPUT_HDMI_SDI || !hws_sg_config_valid(sg) ||
     !hws_video_reg_valid(v->status_reg) || !v->status_mask ||
     !hws_video_reg_valid(v->timing_reg) || !hws_video_reg_valid(v->format_reg))return false;
  if((used&(1U<<sg->channel)) || (irq&sg->irq_mask) || (ven&sg->enable_mask))return false;
  used|=1U<<sg->channel;irq|=sg->irq_mask;ven|=sg->enable_mask;
 }
 for(c=0;c<p->audio_streams;c++) {
  const struct hws_audio_config *a=&p->audio[c];const struct hws_sg_channel *sg=&a->sg;
  if(!a->name || !hws_sg_config_valid(sg))return false;
  if(a->type==HWS_AUDIO_EMBEDDED) {
   if(a->video_channel>=p->video_channels)return false;
  }else if(a->type==HWS_AUDIO_LINEIN) {
   if(a->video_channel!=HWS_NO_VIDEO)return false;
  }else return false;
  if((used&(1U<<sg->channel)) || (irq&sg->irq_mask) || (aen&sg->enable_mask))return false;
  used|=1U<<sg->channel;irq|=sg->irq_mask;aen|=sg->enable_mask;
 }
 return true;
}
/* Match only authorized current HWS products, never the reference old DMA IDs
 * or JW. Adding a product requires both a PID case above and a PCI match. */
static const struct pci_device_id hws_pci_ids[]={
 { PCI_DEVICE(0x1f33,0x9001) },
 { PCI_DEVICE(0x1f33,0x9011) },
 { }
};
#endif
