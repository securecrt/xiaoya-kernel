#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/gpio.h>
int main(int argc,char**argv){
 int fd=open("/dev/gpiochip0",O_RDWR);
 if(fd<0){perror("open chip");return 1;}
 struct gpio_v2_line_request req; memset(&req,0,sizeof req);
 req.offsets[0]=68; req.num_lines=1;
 strcpy(req.consumer,"bt-power-off");
 int hold = argc>1 && !strcmp(argv[1],"hold");
 if(hold){
   req.config.flags=GPIO_V2_LINE_FLAG_OUTPUT;
   req.config.num_attrs=1;
   req.config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
   req.config.attrs[0].attr.values=0;
   req.config.attrs[0].mask=1;
 } else {
   req.config.flags=GPIO_V2_LINE_FLAG_INPUT;
 }
 if(ioctl(fd,GPIO_V2_GET_LINE_IOCTL,&req)<0){perror("get line");return 1;}
 struct gpio_v2_line_values v; memset(&v,0,sizeof v); v.mask=1;
 if(ioctl(req.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,&v)<0){perror("get values");return 1;}
 printf("gpio68=%llu %s\n",(unsigned long long)(v.bits&1),hold?"driven-low-holding":"input-read");
 fflush(stdout);
 if(hold) for(;;) pause();
 return 0;
}
