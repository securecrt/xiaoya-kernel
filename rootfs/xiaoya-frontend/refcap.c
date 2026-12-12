/* refcap: isolate loopback capture coherence variables.
 * usage: refcap MODE OUTFILE SECONDS
 *  A: ref only, arecord-like params, blocking period reads
 *  B: ref only, daemon params, nonblock poll + drain
 *  C: mic+ref, daemon params/pattern (mic read+discard)
 *  D: ref only, daemon params, blocking reads
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sound/asound.h>
static void mask_set(struct snd_pcm_hw_params *p,int param,unsigned bit){
    struct snd_mask*m=&p->masks[param-SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m,0,sizeof*m);m->bits[bit>>5]=1u<<(bit&31);p->rmask|=1u<<param;}
static void interval_set(struct snd_pcm_hw_params *p,int param,unsigned mn,unsigned mx){
    struct snd_interval*iv=&p->intervals[param-SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    iv->min=mn;iv->max=mx;iv->openmin=iv->openmax=iv->empty=0;iv->integer=1;
    p->rmask|=1u<<param;}
static int pcm_open(const char*dev,int ch,int rate,unsigned buf_min,
                    unsigned period_min,unsigned avail_min,int nonblock){
    int fd=open(dev,O_RDONLY|(nonblock?O_NONBLOCK:0));
    if(fd<0){perror("open");return -1;}
    struct snd_pcm_hw_params p;memset(&p,0,sizeof p);
    for(int i=0;i<=SNDRV_PCM_HW_PARAM_LAST_MASK-SNDRV_PCM_HW_PARAM_FIRST_MASK;i++)
        memset(&p.masks[i],0xff,sizeof p.masks[i]);
    for(int i=0;i<=SNDRV_PCM_HW_PARAM_LAST_INTERVAL-SNDRV_PCM_HW_PARAM_FIRST_INTERVAL;i++){
        p.intervals[i].min=0;p.intervals[i].max=UINT_MAX;}
    mask_set(&p,SNDRV_PCM_HW_PARAM_ACCESS,SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    mask_set(&p,SNDRV_PCM_HW_PARAM_FORMAT,SNDRV_PCM_FORMAT_S32_LE);
    mask_set(&p,SNDRV_PCM_HW_PARAM_SUBFORMAT,SNDRV_PCM_SUBFORMAT_STD);
    interval_set(&p,SNDRV_PCM_HW_PARAM_SAMPLE_BITS,32,32);
    interval_set(&p,SNDRV_PCM_HW_PARAM_FRAME_BITS,32*ch,32*ch);
    interval_set(&p,SNDRV_PCM_HW_PARAM_CHANNELS,ch,ch);
    interval_set(&p,SNDRV_PCM_HW_PARAM_RATE,rate,rate);
    interval_set(&p,SNDRV_PCM_HW_PARAM_PERIOD_SIZE,period_min,8192);
    interval_set(&p,SNDRV_PCM_HW_PARAM_PERIODS,4,16);
    interval_set(&p,SNDRV_PCM_HW_PARAM_BUFFER_SIZE,buf_min,65536);
    if(ioctl(fd,SNDRV_PCM_IOCTL_HW_PARAMS,&p)<0){perror("hw");close(fd);return -1;}
    unsigned period=p.intervals[SNDRV_PCM_HW_PARAM_PERIOD_SIZE-SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    unsigned buffer=p.intervals[SNDRV_PCM_HW_PARAM_BUFFER_SIZE-SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    fprintf(stderr,"%s period=%u buffer=%u\n",dev,period,buffer);
    struct snd_pcm_sw_params sw;memset(&sw,0,sizeof sw);
    sw.tstamp_mode=SNDRV_PCM_TSTAMP_NONE;sw.period_step=1;
    sw.avail_min=avail_min;sw.xfer_align=1;sw.start_threshold=1;
    sw.boundary=(snd_pcm_uframes_t)buffer*65536;sw.stop_threshold=sw.boundary;
    sw.proto=SNDRV_PCM_VERSION;
    if(ioctl(fd,SNDRV_PCM_IOCTL_SW_PARAMS,&sw)<0){perror("sw");close(fd);return -1;}
    if(ioctl(fd,SNDRV_PCM_IOCTL_PREPARE)<0||ioctl(fd,SNDRV_PCM_IOCTL_START)<0){
        perror("start");close(fd);return -1;}
    return fd;
}
static double now_s(void){struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    return ts.tv_sec+ts.tv_nsec/1e9;}
int main(int argc,char**argv){
    char mode=argv[1][0];const char*out=argv[2];double secs=atof(argv[3]);
    FILE*f=fopen(out,"wb");if(!f){perror("out");return 1;}
    int mic_fd=-1,ref_fd;
    if(mode=='A') ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24000,6000,6000,0);
    else if(mode=='B') ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24576,4096,960,1);
    else if(mode=='D') ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24576,4096,960,0);
    else if(mode=='E'){ /* arecord params both */
        mic_fd=pcm_open("/dev/snd/pcmC0D3c",4,16000,8000,2000,2000,1);
        ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24000,6000,6000,1);
    } else if(mode=='F'){ /* mic daemon, ref arecord */
        mic_fd=pcm_open("/dev/snd/pcmC0D3c",4,16000,16384,256,320,1);
        ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24000,6000,6000,1);
    } else if(mode=='G'){ /* mic arecord, ref daemon */
        mic_fd=pcm_open("/dev/snd/pcmC0D3c",4,16000,8000,2000,2000,1);
        ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24576,4096,960,1);
    } else if(mode=='H'){ /* mic open, never read */
        mic_fd=pcm_open("/dev/snd/pcmC0D3c",4,16000,16384,256,320,1);
        ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24576,4096,960,1);
    } else if(mode=='I'){ /* mic 48k daemon-ish */
        mic_fd=pcm_open("/dev/snd/pcmC0D3c",4,48000,49152,768,960,1);
        ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24576,4096,960,1);
    } else if(mode=='J'){ /* exact periods, daemon avail/read pattern */
        mic_fd=pcm_open("/dev/snd/pcmC0D3c",4,16000,32000,2000,320,1);
        ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,60000,6000,960,1);
    } else { /* C */
        mic_fd=pcm_open("/dev/snd/pcmC0D3c",4,16000,16384,256,320,1);
        ref_fd=pcm_open("/dev/snd/pcmC0D4c",2,48000,24576,4096,960,1);
    }
    if(ref_fd<0||(mode=='C'&&mic_fd<0))return 1;
    static uint8_t buf[262144];
    long total=0;double t0=now_s();
    while(now_s()-t0<secs){
        if(mode=='A'||mode=='D'){
            ssize_t r=read(ref_fd,buf,6000*8);
            if(r>0){fwrite(buf,1,r,f);total+=r/8;}
            else if(r<0&&errno!=EINTR){perror("read");break;}
        }else{
            if(mode=='J'){
                for(;;){ssize_t r=read(ref_fd,buf,sizeof buf);
                    if(r>0){fwrite(buf,1,r,f);total+=r/8;if(r<4096)break;}
                    else break;}
                for(;;){ssize_t r=read(mic_fd,buf,sizeof buf);
                    if(r<=0)break;}
            }
            struct pollfd pf[2];int np=0;
            pf[np].fd=ref_fd;pf[np].events=POLLIN;pf[np].revents=0;np++;
            if(mic_fd>=0){pf[np].fd=mic_fd;pf[np].events=POLLIN;pf[np].revents=0;np++;}
            poll(pf,np,100);
            for(;;){
                ssize_t r=read(ref_fd,buf,sizeof buf);
                if(r>0){fwrite(buf,1,r,f);total+=r/8;if(r<4096)break;}
                else break;
            }
            if(mic_fd>=0&&mode!='H')for(;;){ssize_t r=read(mic_fd,buf,sizeof buf);
                if(r<=0)break;}
        }
    }
    fclose(f);
    fprintf(stderr,"mode %c ref frames=%ld (%.2fs)\n",mode,total,total/48000.0);
    return 0;
}
