// SPDX-License-Identifier: GPL-2.0-or-later
// Four predecoded voices share one event stream; taps never queue new streams.
// OmonullOS, November 2026: also the phone's audio policy, as Android's
// streams are. The speakers' sink stays at 100 %; "media + apps" (any stream
// not the system's own: these, the ringtone, a call's) is set on each media
// stream instead, from ztMETRO's media_volume (~/.config/ztmetro/config), so
// that it no longer turns the ringer and the notifications down with it.
// While a call rings or lasts (zcell's call= in /run/ztoscorenetworking/status)
// media streams are muted, MPRIS players playing are paused (and played again
// after), and the system's chimes are not played over it; the keypad's are.
// Modified for OmonullOS, December 2026: per-app volume and output routing
// (~/.config/ztmetro/audio-rules.conf) with safe fallback to the default sink,
// notification ducking (notify_duck), and live app export ($XDG_RUNTIME_DIR/ztos-audio-apps).
#define _GNU_SOURCE
#include <pulse/pulseaudio.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/inotify.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "../audio_rules.h"

#define VOICES 4
#define RATE 48000
#define IDLE_MS 500
#define DUCK_PERCENT 30
#define DUCK_MS 1500
struct sound { int16_t *pcm; size_t frames; };
struct voice { int sound; size_t position; double gain; uint64_t age; bool active; };
#define SOUNDS 23
#define SOUND_NOTIFY 5
#define SOUND_BATTERY_LOW 8
#define SOUND_DTMF 10	/* the keypad's twelve, cut short: a press is a blip, one at a time */
#define DTMF_FRAMES (RATE*150/1000)
#define DTMF_FADE (RATE*10/1000)
static struct sound sounds[SOUNDS];
static struct voice voices[VOICES];
static uint64_t next_age, last_tap;
static pa_context *context;
static pa_stream *stream;
static pa_mainloop *loop;
static pa_mainloop_api *api;
static pa_time_event *idle_event, *scan_event, *duck_event;
static bool corked = true, scanning, again;
static int fd, playing, reported = -1;
static char socket_path[108], ctl_path[256];
static pa_time_event *retry_event, *watch_event;
static int media_percent = 100;
static bool notify_duck = true, ducked;
static bool in_call;
#define MUTED_MAX 64
static uint32_t muted[MUTED_MAX];	/* the media streams this call muted */
static int n_muted;
static uint32_t routed[MUTED_MAX];	/* sink-inputs moved by a per-app rule */
static int n_routed;
static uint32_t ducked_notif[16];	/* notification stream indices already ducked */
static int n_ducked_notif;
static int notify_fd = -1, config_watch = -1, status_watch = -1;
static char config_dir[256];
#ifndef STATUS_DIR
#define STATUS_DIR "/run/ztoscorenetworking"
#endif

#define MAX_SINKS 16
struct sink_rec { uint32_t index; char name[160], desc[96]; };
static struct sink_rec sinks[MAX_SINKS];
static int n_sinks;
static char default_sink_name[160];
static uint32_t default_sink_idx = PA_INVALID_INDEX;
static bool sinks_refreshing, default_changed;

static struct audio_rule rules[AUDIO_RULES_MAX];
static int n_rules;
static struct audio_app_state seen_apps[AUDIO_APPS_MAX];
static int n_seen_apps;
static char last_apps_digest[4096];
static char last_outputs_digest[2048];

// Indices are the shell's protocol (ztmetro.c, enum ui_sound): keyboard 0..2,
// then the Windows Phone system sounds, converted to 48 kHz 16-bit.
static const char *const files[SOUNDS] = {
 "keyboard/KbdKeyTap.wav", "keyboard/KbdSpacebar.wav", "keyboard/KbdFunction.wav",
 "system/lock.wav", "system/unlock.wav", "system/notify.wav", "system/copy.wav",
 "system/menu.wav", "system/battery-low.wav", "system/pip.wav",
 "phone/dtmf0.wav", "phone/dtmf1.wav", "phone/dtmf2.wav", "phone/dtmf3.wav", "phone/dtmf4.wav",
 "phone/dtmf5.wav", "phone/dtmf6.wav", "phone/dtmf7.wav", "phone/dtmf8.wav", "phone/dtmf9.wav",
 "phone/dtmfast.wav", "phone/dtmfpd.wav",
 "system/shutter.wav",
};

static uint64_t now_ms(void) {
 struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
 return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static struct timeval after_ms(int ms) {
 struct timeval tv; gettimeofday(&tv, NULL);
 tv.tv_sec += ms / 1000; tv.tv_usec += (ms % 1000) * 1000;
 if (tv.tv_usec >= 1000000) { tv.tv_sec++; tv.tv_usec -= 1000000; }
 return tv;
}
static uint32_t le32(const unsigned char *p) {
 return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static void load_sound(int index) {
 char path[256]; snprintf(path, sizeof(path), "/usr/local/share/sounds/ztos/%s", files[index]);
 FILE *f = fopen(path, "rb"); if (!f) return;
 unsigned char header[12], chunk[8], *raw = NULL;
 uint32_t rate = 0, size = 0; unsigned channels = 0;
 if (fread(header,1,12,f)!=12 || memcmp(header,"RIFF",4) || memcmp(header+8,"WAVE",4)) goto done;
 while (fread(chunk,1,8,f)==8) {
  uint32_t n=le32(chunk+4); if(n>4*1024*1024) break;
  if(!memcmp(chunk,"fmt ",4) && n>=16) {
   unsigned char fmt[16]; if(fread(fmt,1,16,f)!=16) break;
   if(fmt[0]!=1 || fmt[1] || fmt[14]!=16 || fmt[15]) break;
   channels=fmt[2] | (unsigned)fmt[3]<<8; rate=le32(fmt+4);
   if(fseek(f,n-16+(n&1),SEEK_CUR)) break;
  } else if(!memcmp(chunk,"data",4)) {
   size=n; raw=malloc(n);
   if(!raw || fread(raw,1,n,f)!=n) { free(raw); raw=NULL; }
   break;
  } else if(fseek(f,n+(n&1),SEEK_CUR)) break;
 }
 if(raw && (channels==1 || channels==2) && (rate==44100 || rate==48000) && size%(channels*2)==0) {
  size_t count=size/(channels*2);
  size_t frames=count ? (count*RATE+rate-1)/rate : 0;
  int16_t *pcm=frames ? malloc(frames*2*sizeof(*pcm)) : NULL;
  if(pcm) {
   for(size_t i=0;i<frames;i++) {
    double at=(double)i*rate/RATE; size_t a=(size_t)at, b=a+1<count?a+1:a;
    if(a>=count) a=b=count-1;
    double fraction=at-a;
    for(unsigned c=0;c<2;c++) {
     unsigned channel=channels==1?0:c;
     int16_t x=(int16_t)((unsigned)raw[(a*channels+channel)*2] | (unsigned)raw[(a*channels+channel)*2+1]<<8);
     int16_t y=(int16_t)((unsigned)raw[(b*channels+channel)*2] | (unsigned)raw[(b*channels+channel)*2+1]<<8);
     pcm[i*2+c]=(int16_t)(x+(y-x)*fraction);
    }
   }
   if(index>=SOUND_DTMF && frames>DTMF_FRAMES) {
    frames=DTMF_FRAMES;
    for(size_t i=0;i<DTMF_FADE;i++) for(unsigned c=0;c<2;c++)
     pcm[(frames-1-i)*2+c]=(int16_t)(pcm[(frames-1-i)*2+c]*(double)i/DTMF_FADE);
   }
   sounds[index]=(struct sound){pcm,frames};
  }
 }
done:
 free(raw); fclose(f);
}
static void trigger_voice(int sound, unsigned volume) {
 int pick=-1;
 // A new key replaces the key before it: tones never pile up.
 if(sound>=SOUND_DTMF) for(int i=0;i<VOICES;i++) if(voices[i].active && voices[i].sound>=SOUND_DTMF) voices[i].active=false;
 for(int i=0;i<VOICES;i++) if(!voices[i].active) {pick=i;break;}
 if(pick<0) {
  pick=0;
  for(int i=1;i<VOICES;i++) if(voices[i].age<voices[pick].age)pick=i;
 }
 voices[pick]=(struct voice){sound,0,volume/100.0,++next_age,true};
 last_tap=now_ms();
}
static void mix(int16_t *out, size_t frames) {
 memset(out,0,frames*2*sizeof(*out));
 for(size_t frame=0;frame<frames;frame++) {
  int sum[2]={0,0}, count=0;
  for(int i=0;i<VOICES;i++) {
   struct voice *v=&voices[i]; if(!v->active)continue;
   struct sound *s=&sounds[v->sound];
   if(v->position>=s->frames) {v->active=false;continue;}
   count++;
   for(int c=0;c<2;c++)sum[c]+=(int)(s->pcm[v->position*2+c]*v->gain);
   if(++v->position==s->frames)v->active=false;
  }
  // A lone key uses its requested volume. Only overlapping voices share
  // headroom, instead of permanently attenuating every tap by 11 dB.
  if(count>1)for(int c=0;c<2;c++)sum[c]/=count;
  for(int c=0;c<2;c++)out[frame*2+c]=sum[c]>32767?32767:sum[c]<-32768?-32768:sum[c];
 }
}
static void write_audio(pa_stream *s,size_t bytes,void *data) {
 if(pa_stream_get_state(s)!=PA_STREAM_READY)return;
 void *buffer=NULL;
 if(pa_stream_begin_write(s,&buffer,&bytes)<0 || !buffer)return;
 bytes-=bytes%4;
 if(!bytes) {pa_stream_cancel_write(s);return;}
 // Always supply the entire requested block, padding the tail with silence.
 // Short, underfilled writes followed by immediate corking caused underruns.
 mix(buffer,bytes/4);
 if(pa_stream_write(s,buffer,bytes,NULL,0,PA_SEEK_RELATIVE)<0)pa_stream_cancel_write(s);
}
static void idle(pa_mainloop_api *a,pa_time_event *event,const struct timeval *tv,void *data) {
 bool active=false;
 for(int i=0;i<VOICES;i++)active|=voices[i].active;
 if(active || now_ms()-last_tap<IDLE_MS) {
  struct timeval next=after_ms(50); a->time_restart(event,&next); return;
 }
 a->time_free(event);idle_event=NULL;
 if(stream && pa_stream_get_state(stream)==PA_STREAM_READY && !corked) {
  // The grace period exceeds our maximum buffered audio; only silence remains.
  corked=true;pa_operation *op=pa_stream_cork(stream,1,NULL,NULL);
  if(op)pa_operation_unref(op);
 }
}
static void stream_state(pa_stream *s,void *data) {
 pa_stream_state_t state=pa_stream_get_state(s);
 if(state==PA_STREAM_FAILED || state==PA_STREAM_TERMINATED) {
  pa_stream_set_state_callback(s,NULL,NULL);pa_stream_set_write_callback(s,NULL,NULL);
  if(stream==s)stream=NULL;
  pa_stream_unref(s);memset(voices,0,sizeof(voices));corked=true;
 }
}
static void create_stream(void) {
 if(stream)return;
 pa_sample_spec spec={PA_SAMPLE_S16LE,RATE,2};
 pa_buffer_attr attr={.maxlength=2048*4,.tlength=512*4,.prebuf=0,.minreq=128*4,.fragsize=(uint32_t)-1};
 pa_proplist *props=pa_proplist_new();
 pa_proplist_sets(props,PA_PROP_MEDIA_ROLE,"event");
 pa_proplist_sets(props,PA_PROP_APPLICATION_ID,"os.ztos.sounds");
 stream=pa_stream_new_with_proplist(context,"Keyboard taps (4 voices)",&spec,NULL,props);
 pa_proplist_free(props);if(!stream)return;
 pa_stream_set_write_callback(stream,write_audio,NULL);
 pa_stream_set_state_callback(stream,stream_state,NULL);corked=true;
 if(pa_stream_connect_playback(stream,NULL,&attr,PA_STREAM_START_CORKED|PA_STREAM_ADJUST_LATENCY,NULL,NULL)<0) {
  pa_stream_set_state_callback(stream,NULL,NULL);pa_stream_unref(stream);stream=NULL;
 }
}
static void tell_audio(void);
static void tell_again(pa_mainloop_api *a,pa_time_event *event,const struct timeval *tv,void *data) {
 a->time_free(event);retry_event=NULL;tell_audio();
}
static void tell_audio(void) {
 int value=playing>0;if(value==reported)return;
 int out=open(ctl_path,O_WRONLY|O_NONBLOCK|O_CLOEXEC);
 if(out>=0) {
  char text[48];int n=snprintf(text,sizeof(text),"audio-active %d\n",value);
  if(write(out,text,n)==n)reported=value;
  close(out);
 }
 // the shell's pipe full or not open yet: say it again in a second, or the
 // volume keys go on taking media for the ringer until the next stream change
 if(reported!=value && !retry_event){struct timeval tv=after_ms(1000);retry_event=api->time_new(api,&tv,tell_again,NULL);}
}
static void scan(void);

static void duck_end(pa_mainloop_api *a,pa_time_event *event,const struct timeval *tv,void *data) {
 a->time_free(event);duck_event=NULL;
 if(ducked){ducked=false;if(context && pa_context_get_state(context)==PA_CONTEXT_READY)scan();}
}
static void trigger_duck(void) {
 if(!notify_duck || in_call || !playing)return;
 bool was=ducked;ducked=true;
 struct timeval due=after_ms(DUCK_MS);
 if(duck_event)api->time_restart(duck_event,&due);else duck_event=api->time_new(api,&due,duck_end,NULL);
 if(!was && context && pa_context_get_state(context)==PA_CONTEXT_READY)scan();
}

static int find_sink_by_name(const char *name) {
 if(!name || !name[0])return -1;
 for(int i=0;i<n_sinks;i++)if(!strcmp(sinks[i].name,name))return i;
 return -1;
}
static int find_sink_by_index(uint32_t idx) {
 for(int i=0;i<n_sinks;i++)if(sinks[i].index==idx)return i;
 return -1;
}
static struct audio_rule *rule_for(const char *key) {
 for(int i=0;i<n_rules;i++)if(!strcmp(rules[i].key,key))return &rules[i];
 return NULL;
}
static bool is_generic_binary(const char *bin) {
 if(!bin || !bin[0])return true;
 return !strcmp(bin,"pw-play") || !strcmp(bin,"paplay") || !strcmp(bin,"pw-cat")
  || !strcmp(bin,"python") || !strcmp(bin,"python3") || !strcmp(bin,"sh")
  || !strcmp(bin,"bash") || !strcmp(bin,"gst-launch-1.0");
}
static void stream_identity(const pa_sink_input_info *info, char *key, size_t kcap, char *label, size_t lcap) {
 const char *aid=pa_proplist_gets(info->proplist,PA_PROP_APPLICATION_ID);
 const char *bin=pa_proplist_gets(info->proplist,PA_PROP_APPLICATION_PROCESS_BINARY);
 const char *aname=pa_proplist_gets(info->proplist,PA_PROP_APPLICATION_NAME);
 const char *mname=pa_proplist_gets(info->proplist,PA_PROP_MEDIA_NAME);
 const char *raw_key=(aid && aid[0]) ? aid
  : (bin && !is_generic_binary(bin)) ? bin
  : (aname && aname[0]) ? aname
  : (mname && mname[0]) ? mname : "app";
 audio_sanitize_field(key,kcap,raw_key,true);
 if(!key[0])snprintf(key,kcap,"app");
 const char *raw_lbl=(aname && aname[0] && strncmp(aname,"ALSA plug-in",12)) ? aname
  : (bin && !is_generic_binary(bin)) ? bin : key;
 audio_sanitize_field(label,lcap,raw_lbl,false);
 if(!label[0])snprintf(label,lcap,"%s",key);
 if(islower((unsigned char)label[0]))label[0]=(char)toupper((unsigned char)label[0]);
}

// The system's own streams: these, ztOS's routing, a role of its own, and
// the files pw-play plays for the system: the ringtone (zcell, Settings' preview:
// pw-play says "music" for them) and zcell's silence that keeps a call's graph.
static bool system_stream(const pa_sink_input_info *info) {
 const char *role=pa_proplist_gets(info->proplist,PA_PROP_MEDIA_ROLE);
 const char *app=pa_proplist_gets(info->proplist,PA_PROP_APPLICATION_ID);
 if(app && !strcmp(app,"os.ztos.sounds"))return true;
 // ztOS's own routing (ztos-speaker.out, a loopback with no role) uncorks
 // whenever anything plays, the volume pip too: it is not media playing.
 const char *node=pa_proplist_gets(info->proplist,"node.name");
 if(node && !strncmp(node,"ztos-",5))return true;
 if(role && (!strcmp(role,"event") || !strcmp(role,"phone") || !strcmp(role,"a11y") || !strcmp(role,"notification")))return true;
 const char *keys[]={PA_PROP_MEDIA_FILENAME,PA_PROP_MEDIA_NAME};
 for(int k=0;k<2;k++) {
  const char *f=pa_proplist_gets(info->proplist,keys[k]);
  if(f && (!strncmp(f,"/usr/local/share/sounds/",24) || !strncmp(f,"/usr/share/sounds/",18) || !strncmp(f,"/run/zcell-",11)))return true;
 }
 return false;
}
static bool was_muted(uint32_t index) {
 for(int i=0;i<n_muted;i++)if(muted[i]==index)return true;
 return false;
}
static bool was_routed(uint32_t index) {
 for(int i=0;i<n_routed;i++)if(routed[i]==index)return true;
 return false;
}
static void mark_routed(uint32_t index) {
 if(was_routed(index) || n_routed>=MUTED_MAX)return;
 routed[n_routed++]=index;
}
static void unmark_routed(uint32_t index) {
 for(int i=0;i<n_routed;i++)if(routed[i]==index){routed[i]=routed[--n_routed];return;}
}
static bool seen_notif_idx(uint32_t index) {
 for(int i=0;i<n_ducked_notif;i++)if(ducked_notif[i]==index)return true;
 if(n_ducked_notif<16)ducked_notif[n_ducked_notif++]=index;
 else { memmove(ducked_notif,ducked_notif+1,15*sizeof(uint32_t)); ducked_notif[15]=index; }
 return false;
}

static void record_app(const char *key,const char *label,int vol,const char *rule_sink,uint32_t sink_idx,bool active) {
 int idx=-1;
 for(int i=0;i<n_seen_apps;i++)if(!strcmp(seen_apps[i].key,key)){idx=i;break;}
 if(idx<0) {
  if(n_seen_apps<AUDIO_APPS_MAX)idx=n_seen_apps++;
  else {
   // evict the oldest inactive entry if full
   for(int i=0;i<n_seen_apps;i++)if(!seen_apps[i].active){idx=i;break;}
   if(idx<0)return;
  }
  memset(&seen_apps[idx],0,sizeof(seen_apps[idx]));
  snprintf(seen_apps[idx].key,sizeof(seen_apps[idx].key),"%s",key);
 }
 snprintf(seen_apps[idx].label,sizeof(seen_apps[idx].label),"%s",label);
 seen_apps[idx].vol=vol;
 snprintf(seen_apps[idx].rule_sink,sizeof(seen_apps[idx].rule_sink),"%s",(rule_sink && rule_sink[0]) ? rule_sink : "auto");
 int si=find_sink_by_index(sink_idx);
 if(si>=0) {
  snprintf(seen_apps[idx].cur_sink,sizeof(seen_apps[idx].cur_sink),"%s",sinks[si].name);
  snprintf(seen_apps[idx].cur_desc,sizeof(seen_apps[idx].cur_desc),"%s",sinks[si].desc);
 } else {
  snprintf(seen_apps[idx].cur_sink,sizeof(seen_apps[idx].cur_sink),"%s",default_sink_name);
  snprintf(seen_apps[idx].cur_desc,sizeof(seen_apps[idx].cur_desc),"phone");
 }
 if(active)seen_apps[idx].active=true;
}

static void publish_apps(void) {
 // refresh saved-rule fields for inactive seen apps too
 for(int i=0;i<n_seen_apps;i++) {
  struct audio_rule *r=rule_for(seen_apps[i].key);
  seen_apps[i].vol=r ? r->vol : 100;
  snprintf(seen_apps[i].rule_sink,sizeof(seen_apps[i].rule_sink),"%s",(r && r->sink[0]) ? r->sink : "auto");
 }
 char digest[sizeof(last_apps_digest)];size_t at=0;digest[0]=0;
 for(int i=0;i<n_seen_apps && at+16<sizeof(digest);i++) {
  int n=snprintf(digest+at,sizeof(digest)-at,"%d|%s|%s|%d|%s|%s|%s\n",
   seen_apps[i].active?1:0,seen_apps[i].key,seen_apps[i].label,
   seen_apps[i].vol,seen_apps[i].rule_sink,seen_apps[i].cur_sink,seen_apps[i].cur_desc);
  if(n>0)at+=(size_t)n;
 }
 if(strcmp(digest,last_apps_digest)==0)return;
 snprintf(last_apps_digest,sizeof(last_apps_digest),"%s",digest);
 audio_apps_write(seen_apps,n_seen_apps);
}

static void publish_outputs(void) {
 const char *rt=getenv("XDG_RUNTIME_DIR");if(!rt)return;
 char digest[sizeof(last_outputs_digest)];size_t at=0;digest[0]=0;
 for(int i=0;i<n_sinks && at+16<sizeof(digest);i++) {
  bool cur=!strcmp(sinks[i].name,default_sink_name);
  int n=snprintf(digest+at,sizeof(digest)-at,"%c|%s|%s\n",cur?'*':'-',sinks[i].name,sinks[i].desc);
  if(n>0)at+=(size_t)n;
 }
 if(!at || strcmp(digest,last_outputs_digest)==0)return;
 snprintf(last_outputs_digest,sizeof(last_outputs_digest),"%s",digest);
 char path[256],tmp[280];
 snprintf(path,sizeof(path),"%s/ztos-outputs",rt);
 snprintf(tmp,sizeof(tmp),"%s.tmp.%ld",path,(long)getpid());
 FILE *f=fopen(tmp,"w");if(!f)return;
 fwrite(digest,1,at,f);
 if(fflush(f)==0 && fclose(f)==0) {
  if(rename(tmp,path)!=0)unlink(tmp);
 } else {
  fclose(f);unlink(tmp);
 }
}

static void media_policy(const pa_sink_input_info *info) {
 char key[64],label[64];
 stream_identity(info,key,sizeof(key),label,sizeof(label));
 struct audio_rule *r=rule_for(key);
 int app_vol=r ? r->vol : 100;
 const char *rsink=(r && r->sink[0]) ? r->sink : "auto";
 int eff=media_percent*app_vol/100;
 if(ducked && !in_call)eff=eff*DUCK_PERCENT/100;
 pa_volume_t want=(pa_volume_t)((uint64_t)PA_VOLUME_NORM*eff/100);
 bool off=false;
 for(unsigned c=0;c<info->volume.channels;c++) {
  pa_volume_t v=info->volume.values[c];
  if((v>want?v-want:want-v)>2)off=true;
 }
 if(off && info->volume.channels) {
  pa_cvolume cv;pa_cvolume_set(&cv,info->volume.channels,want);
  pa_operation *op=pa_context_set_sink_input_volume(context,info->index,&cv,NULL,NULL);
  if(op)pa_operation_unref(op);
 }
 // Per-app output routing with safe fallback to the default sink when unavailable.
 if(strcmp(rsink,"auto")!=0) {
  int ti=find_sink_by_name(rsink);
  if(ti>=0) {
   if(info->sink!=sinks[ti].index) {
    pa_operation *op=pa_context_move_sink_input_by_index(context,info->index,sinks[ti].index,NULL,NULL);
    if(op)pa_operation_unref(op);
   }
   mark_routed(info->index);
  } else if(default_sink_idx!=PA_INVALID_INDEX && info->sink!=default_sink_idx) {
   pa_operation *op=pa_context_move_sink_input_by_index(context,info->index,default_sink_idx,NULL,NULL);
   if(op)pa_operation_unref(op);
  }
 } else if(was_routed(info->index) || default_changed) {
  if(default_sink_idx!=PA_INVALID_INDEX && info->sink!=default_sink_idx) {
   pa_operation *op=pa_context_move_sink_input_by_index(context,info->index,default_sink_idx,NULL,NULL);
   if(op)pa_operation_unref(op);
  }
  unmark_routed(info->index);
 }
 if(in_call && !info->mute && !was_muted(info->index) && n_muted<MUTED_MAX) {
  muted[n_muted++]=info->index;
  pa_operation *op=pa_context_set_sink_input_mute(context,info->index,1,NULL,NULL);
  if(op)pa_operation_unref(op);
 }
 record_app(key,label,app_vol,rsink,info->sink,!info->corked);
}
static void input_info(pa_context *c,const pa_sink_input_info *info,int eol,void *data) {
 if(eol) {scanning=false;default_changed=false;tell_audio();publish_apps();if(again){again=false;scan();}return;}
 if(!info)return;
 if(system_stream(info)) {
  // Guard filter-chain loopback: keep ztos-speakers-wide.out anchored to zrn-speakers
  // so it can never be moved onto its own input sink (feedback loop).
  const char *node=pa_proplist_gets(info->proplist,"node.name");
  if(node && !strcmp(node,"ztos-speakers-wide.out")) {
   int spk=find_sink_by_name("zrn-speakers");
   if(spk>=0 && info->sink!=sinks[spk].index) {
    pa_operation *op=pa_context_move_sink_input_by_index(context,info->index,sinks[spk].index,NULL,NULL);
    if(op)pa_operation_unref(op);
   }
  }
  // WirePlumber gives a new stream the last volume of its application.name:
  // the ringtone's pw-play took a media pw-play's level (11-21). The system's
  // levels are their players' own (pw-play --volume, these voices' gain).
  const char *role=pa_proplist_gets(info->proplist,PA_PROP_MEDIA_ROLE);
  if(role && !strcmp(role,"notification") && !info->corked && !seen_notif_idx(info->index))
   trigger_duck();
  const char *app=pa_proplist_gets(info->proplist,PA_PROP_APPLICATION_ID);
  if(info->volume.channels && pa_cvolume_min(&info->volume)!=PA_VOLUME_NORM
     && !(app && !strcmp(app,"os.ztos.sounds")) && !(node && !strncmp(node,"ztos-",5))) {
   pa_cvolume cv;pa_cvolume_set(&cv,info->volume.channels,PA_VOLUME_NORM);
   pa_operation *op=pa_context_set_sink_input_volume(context,info->index,&cv,NULL,NULL);
   if(op)pa_operation_unref(op);
  }
  return;
 }
 media_policy(info);
 if(!info->corked)playing++;
}
static void scan(void) {
 if(scanning){again=true;return;}
 playing=0;scanning=true;
 for(int i=0;i<n_seen_apps;i++)seen_apps[i].active=false;
 pa_operation *op=pa_context_get_sink_input_info_list(context,input_info,NULL);
 if(op)pa_operation_unref(op);else scanning=false;
}
static void scan_due(pa_mainloop_api *a,pa_time_event *event,const struct timeval *tv,void *data) {
 a->time_free(event);scan_event=NULL;
 if(pa_context_get_state(context)==PA_CONTEXT_READY)scan();
}
static void refresh_sinks(void);
static void subscription(pa_context *c,pa_subscription_event_type_t type,uint32_t index,void *data) {
 pa_subscription_event_type_t fac=type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
 if(fac==PA_SUBSCRIPTION_EVENT_SINK || fac==PA_SUBSCRIPTION_EVENT_SERVER)refresh_sinks();
 if(!scan_event){struct timeval tv=after_ms(30);scan_event=api->time_new(api,&tv,scan_due,NULL);}
}
static void reconnect(pa_mainloop_api *a,pa_time_event *event,const struct timeval *tv,void *data);
// The speakers' sinks stay at 100 %: media's level is its streams' (media_policy),
// the ringer's and the chimes' their players' own. ztMETRO set the sink for
// media before, and the ringtone went down with it.
static void sink_list_cb(pa_context *c,const pa_sink_info *info,int eol,void *data) {
 if(eol) {
  sinks_refreshing=false;
  default_sink_idx=PA_INVALID_INDEX;
  int di=find_sink_by_name(default_sink_name);
  if(di>=0)default_sink_idx=sinks[di].index;
  else if(n_sinks>0)default_sink_idx=sinks[0].index;
  publish_outputs();
  if(context && pa_context_get_state(context)==PA_CONTEXT_READY)scan();
  return;
 }
 if(!info || !info->name)return;
 if(info->volume.channels &&
    (pa_cvolume_max(&info->volume)!=PA_VOLUME_NORM || pa_cvolume_min(&info->volume)!=PA_VOLUME_NORM || info->mute)) {
  pa_cvolume cv;pa_cvolume_set(&cv,info->volume.channels,PA_VOLUME_NORM);
  pa_operation *op=pa_context_set_sink_volume_by_index(c,info->index,&cv,NULL,NULL);
  if(op)pa_operation_unref(op);
  op=pa_context_set_sink_mute_by_index(c,info->index,0,NULL,NULL);
  if(op)pa_operation_unref(op);
 }
 if(strstr(info->name,"auto_null"))return;
 if(n_sinks<MAX_SINKS) {
  sinks[n_sinks].index=info->index;
  snprintf(sinks[n_sinks].name,sizeof(sinks[n_sinks].name),"%s",info->name);
  const char *d=(info->description && info->description[0]) ? info->description : info->name;
  audio_sanitize_field(sinks[n_sinks].desc,sizeof(sinks[n_sinks].desc),d,false);
  n_sinks++;
 }
}
static void server_info_cb(pa_context *c,const pa_server_info *info,void *data) {
 if(info && info->default_sink_name) {
  if(default_sink_name[0] && strcmp(default_sink_name,info->default_sink_name)!=0)
   default_changed=true;
  snprintf(default_sink_name,sizeof(default_sink_name),"%s",info->default_sink_name);
 }
 n_sinks=0;
 pa_operation *op=pa_context_get_sink_info_list(c,sink_list_cb,NULL);
 if(op)pa_operation_unref(op);else sinks_refreshing=false;
}
static void refresh_sinks(void) {
 if(sinks_refreshing || !context || pa_context_get_state(context)!=PA_CONTEXT_READY)return;
 sinks_refreshing=true;
 pa_operation *op=pa_context_get_server_info(context,server_info_cb,NULL);
 if(op)pa_operation_unref(op);else sinks_refreshing=false;
}
static void state(pa_context *c,void *data) {
 pa_context_state_t s=pa_context_get_state(c);
 if(s==PA_CONTEXT_READY) {
  create_stream();pa_context_set_subscribe_callback(c,subscription,NULL);
  pa_operation *op=pa_context_subscribe(c,
   PA_SUBSCRIPTION_MASK_SINK_INPUT|PA_SUBSCRIPTION_MASK_SINK|PA_SUBSCRIPTION_MASK_SERVER,NULL,NULL);
  if(op)pa_operation_unref(op);
  reported=-1;refresh_sinks();
 } else if(s==PA_CONTEXT_FAILED || s==PA_CONTEXT_TERMINATED) {
  if(stream) {
   pa_stream_set_state_callback(stream,NULL,NULL);pa_stream_set_write_callback(stream,NULL,NULL);
   pa_stream_disconnect(stream);pa_stream_unref(stream);stream=NULL;
  }
  memset(voices,0,sizeof(voices));corked=true;sinks_refreshing=false;
  pa_context_set_state_callback(c,NULL,NULL);scanning=again=false;playing=0;tell_audio();
  struct timeval tv=after_ms(2000);api->time_new(api,&tv,reconnect,NULL);
 }
}
static void connect_audio(void) {
 if(context)pa_context_unref(context);
 context=pa_context_new(api,"ztOS system sounds");
 pa_context_set_state_callback(context,state,NULL);
 pa_context_connect(context,NULL,PA_CONTEXT_NOAUTOSPAWN,NULL);
}
static void reconnect(pa_mainloop_api *a,pa_time_event *event,const struct timeval *tv,void *data) {
 a->time_free(event);connect_audio();
}
static void tap(pa_mainloop_api *a,pa_io_event *event,int socket_fd,pa_io_event_flags_t flags,void *data) {
 unsigned char packet[2];ssize_t received;
 // Keep the newest four pending taps if the socket accumulated a burst while
 // busy. Never replay an old backlog after the user has finished typing.
 unsigned char recent[VOICES][2];int count=0;
 bool got_notify=false;
 while((received=recv(socket_fd,packet,sizeof(packet),0))>=0) {
  if(!received){reported=-1;if(pa_context_get_state(context)==PA_CONTEXT_READY)scan();continue;}
  if(received!=2 || packet[0]>=SOUNDS || packet[1]>100 || !packet[1] || !sounds[packet[0]].pcm)continue;
  // in a call only the keypad's tones: a chime would land on top of it
  if(in_call && (packet[0]<SOUND_DTMF || packet[0]>SOUND_DTMF+11))continue;
  if(packet[0]==SOUND_NOTIFY || packet[0]==SOUND_BATTERY_LOW)got_notify=true;
  memcpy(recent[count%VOICES],packet,2);count++;
 }
 if(!count || pa_context_get_state(context)!=PA_CONTEXT_READY)return;
 if(got_notify)trigger_duck();
 if(!stream)create_stream();
 if(!stream || pa_stream_get_state(stream)!=PA_STREAM_READY)return;
 int first=count>VOICES?count-VOICES:0;
 for(int i=first;i<count;i++)trigger_voice(recent[i%VOICES][0],recent[i%VOICES][1]);
 struct timeval due=after_ms(IDLE_MS);
 if(idle_event)api->time_restart(idle_event,&due);else idle_event=api->time_new(api,&due,idle,NULL);
 if(corked) {
  // Clear silence left from the previous idle period before waking.
  pa_operation *flush=pa_stream_flush(stream,NULL,NULL);
  if(flush)pa_operation_unref(flush);
  corked=false;pa_operation *op=pa_stream_cork(stream,0,NULL,NULL);
  if(op)pa_operation_unref(op);
 }
}
// media_volume = 0..100, notify_duck = on|off, from ztMETRO's config
static void read_config(void) {
 char path[300],line[256];snprintf(path,sizeof(path),"%s/config",config_dir);
 FILE *f=fopen(path,"r");if(!f)return;
 int value=media_percent;
 bool duck=notify_duck;
 while(fgets(line,sizeof(line),f)) {
  char *p=line+strspn(line," \t");
  char *eq=strchr(p,'=');if(!eq)continue;
  char *v=eq+1;v+=strspn(v," \t");
  v[strcspn(v,"\r\n")]=0;
  if(!strncmp(p,"media_volume",12) && (p[12]==' ' || p[12]=='=' || p[12]=='\t')) {
   value=atoi(v);
  } else if(!strncmp(p,"notify_duck",11) && (p[11]==' ' || p[11]=='=' || p[11]=='\t')) {
   duck=strcmp(v,"off")!=0 && strcmp(v,"0")!=0;
  }
 }
 fclose(f);
 value=value<0?0:value>100?100:value;
 bool changed=(value!=media_percent) || (duck!=notify_duck);
 media_percent=value;notify_duck=duck;
 if(!notify_duck && ducked){ducked=false;changed=true;}
 if(changed && context && pa_context_get_state(context)==PA_CONTEXT_READY){refresh_sinks();}
}
static void read_rules(void) {
 n_rules=audio_rules_load(rules,AUDIO_RULES_MAX);
 if(context && pa_context_get_state(context)==PA_CONTEXT_READY)scan();
}
// MPRIS players playing as a call comes are paused, and played again after it
static const char *const PAUSE_SH=
 "f=$XDG_RUNTIME_DIR/ztos-call-paused; : >\"$f\"; "
 "for n in $(busctl --user list --no-legend 2>/dev/null | awk '$1 ~ /^org\\.mpris\\.MediaPlayer2\\./ {print $1}'); do "
 "s=$(busctl --user get-property \"$n\" /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player PlaybackStatus 2>/dev/null); "
 "[ \"$s\" = 's \"Playing\"' ] && busctl --user call \"$n\" /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Pause 2>/dev/null && echo \"$n\" >>\"$f\"; "
 "done";
// 2 s after: the call's route back to the speakers first (zcell)
static const char *const PLAY_SH=
 "f=$XDG_RUNTIME_DIR/ztos-call-paused; [ -s \"$f\" ] || exit 0; sleep 2; "
 "while read -r n; do busctl --user call \"$n\" /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Play 2>/dev/null; done <\"$f\"; rm -f \"$f\"";
static void run_sh(const char *script) {
 pid_t pid=fork();
 if(pid==0){setsid();execl("/bin/sh","sh","-c",script,(char*)NULL);_exit(127);}
}
static void call_changed(bool now) {
 if(now==in_call)return;
 in_call=now;
 fprintf(stderr,"ztos-sounds: call %s\n",now?"on: media muted":"over: media back");
 if(now) {
  memset(voices,0,sizeof(voices));	// a chime under way stops too
  ducked=false;
  run_sh(PAUSE_SH);
 } else {
  for(int i=0;i<n_muted;i++) {
   pa_operation *op=context && pa_context_get_state(context)==PA_CONTEXT_READY ?
    pa_context_set_sink_input_mute(context,muted[i],0,NULL,NULL) : NULL;
   if(op)pa_operation_unref(op);
  }
  n_muted=0;
  run_sh(PLAY_SH);
 }
 if(context && pa_context_get_state(context)==PA_CONTEXT_READY)scan();
}
static void read_status(void) {
 FILE *f=fopen(STATUS_DIR "/status","r");
 char line[160];bool call=false;
 while(f && fgets(line,sizeof(line),f)) {
  if(strncmp(line,"call=",5))continue;
  line[strcspn(line,"\n")]=0;
  call=line[5] && strcmp(line+5,"idle") && strcmp(line+5,"none");
 }
 if(f)fclose(f);
 call_changed(call);
}
static void add_watches(void) {
 if(config_watch<0)config_watch=inotify_add_watch(notify_fd,config_dir,IN_MOVED_TO|IN_CLOSE_WRITE);
 if(status_watch<0)status_watch=inotify_add_watch(notify_fd,STATUS_DIR,IN_MOVED_TO|IN_CLOSE_WRITE);
}
static void watch_again(pa_mainloop_api *a,pa_time_event *event,const struct timeval *tv,void *data) {
 add_watches();read_config();read_rules();read_status();
 if(config_watch>=0 && status_watch>=0){a->time_free(event);watch_event=NULL;return;}
 struct timeval next=after_ms(10000);a->time_restart(event,&next);
}
static void notified(pa_mainloop_api *a,pa_io_event *event,int nfd,pa_io_event_flags_t flags,void *data) {
 char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
 bool config=false,rules_ch=false,status=false;ssize_t n;
 while((n=read(nfd,buffer,sizeof(buffer)))>0) {
  for(char *p=buffer;p<buffer+n;) {
   struct inotify_event *e=(struct inotify_event*)p;
   if(e->mask&IN_IGNORED){if(e->wd==config_watch)config_watch=-1;if(e->wd==status_watch)status_watch=-1;}
   else if(e->len && e->wd==config_watch && !strcmp(e->name,"config"))config=true;
   else if(e->len && e->wd==config_watch && !strcmp(e->name,"audio-rules.conf"))rules_ch=true;
   else if(e->len && e->wd==status_watch && !strcmp(e->name,"status"))status=true;
   p+=sizeof(*e)+e->len;
  }
 }
 if(config)read_config();
 if(rules_ch)read_rules();
 if(status)read_status();
 if((config_watch<0 || status_watch<0) && !watch_event){struct timeval tv=after_ms(10000);watch_event=api->time_new(api,&tv,watch_again,NULL);}
}
int main(void) {
 const char *runtime=getenv("XDG_RUNTIME_DIR");if(!runtime)return 1;
 snprintf(socket_path,sizeof(socket_path),"%s/ztos-sounds.sock",runtime);
 snprintf(ctl_path,sizeof(ctl_path),"%s/ztmetro.ctl",runtime);
 fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);if(fd<0)return 1;
 struct sockaddr_un addr={.sun_family=AF_UNIX};snprintf(addr.sun_path,sizeof(addr.sun_path),"%s",socket_path);
 umask(0077);
 if(bind(fd,(struct sockaddr*)&addr,sizeof(addr))<0) {
  if(errno!=EADDRINUSE || sendto(fd,"",0,0,(struct sockaddr*)&addr,sizeof(addr))>=0)return 0;
  unlink(socket_path);if(bind(fd,(struct sockaddr*)&addr,sizeof(addr))<0)return 1;
 }
 for(int i=0;i<SOUNDS;i++)load_sound(i);
 loop=pa_mainloop_new();api=pa_mainloop_get_api(loop);
 signal(SIGCHLD,SIG_IGN);	// run_sh's children reap themselves
 api->io_new(api,fd,PA_IO_EVENT_INPUT,tap,NULL);
 const char *home=getenv("HOME");
 snprintf(config_dir,sizeof(config_dir),"%s/.config/ztmetro",home?home:"");
 read_config();read_rules();read_status();
 notify_fd=inotify_init1(IN_NONBLOCK|IN_CLOEXEC);
 if(notify_fd>=0) {
  api->io_new(api,notify_fd,PA_IO_EVENT_INPUT,notified,NULL);add_watches();
  if(config_watch<0 || status_watch<0){struct timeval tv=after_ms(10000);watch_event=api->time_new(api,&tv,watch_again,NULL);}
 }
 connect_audio();
 int result;pa_mainloop_run(loop,&result);unlink(socket_path);return result;
}
