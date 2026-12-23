#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <kos/fs.h>
#include <kos/blockdev.h>
#include <fat/fs_fat.h>
#include "../../vcard_model.h"
static vfs_handler_t *H; int nmmgr_handler_add(nmmgr_handler_t*h){H=(vfs_handler_t*)h;return 0;} int nmmgr_handler_remove(nmmgr_handler_t*h){(void)h;return 0;}
static int fails;
#define CHECK(c) do{if(!(c)){printf("FAIL %d: %s errno %d\n",__LINE__,#c,errno);fails++;}}while(0)
static struct{char p[VC_PATH];uint8_t*d;uint32_t n;bool l;}pf[500];static int npf;
static int fnd(const char*p){for(int i=0;i<npf;i++)if(pf[i].l&&!strcasecmp(pf[i].p,p))return i;return -1;}
static bool ls(void*c,int i,char*o,size_t cap,uint32_t*s,uint32_t*id){for(int k=0,m=0;k<npf;k++)if(pf[k].l&&m++==i){snprintf(o,cap,"%s",pf[k].p);*s=pf[k].n;*id=k;return true;}return false;}
static bool rdp(void*c,uint32_t id,uint32_t o,uint8_t*b,uint32_t n){memcpy(b,pf[id].d+o,n);return true;}
static bool st(void*c,const char*p,const uint8_t*d,uint32_t n,uint32_t*id,uint32_t*so){int i=fnd(p);if(i<0){i=npf++;snprintf(pf[i].p,VC_PATH,"%s",p);}pf[i].d=malloc(n+1);memcpy(pf[i].d,d,n);pf[i].n=n;pf[i].l=true;*id=i;*so=n;return true;}
static bool rm(void*c,const char*p){int i=fnd(p);if(i<0)return false;pf[i].l=false;return true;}
static bool ac(void*c,const char*p){return !strncasecmp(p,"OPENMENU/",9);}
static vc_t v;
static int in(kos_blockdev_t*d){return 0;}
static int rb(const kos_blockdev_t*d,uint64_t b,size_t n,void*x){for(size_t i=0;i<n;i++)if(!vc_read(&v,VC_PART+b+i,(uint8_t*)x+512*i))return -1;return 0;}
static int wb(const kos_blockdev_t*d,uint64_t b,size_t n,const void*x){for(size_t i=0;i<n;i++)if(!vc_write(&v,VC_PART+b+i,(const uint8_t*)x+512*i)){vc_commit(&v);if(!vc_write(&v,VC_PART+b+i,(const uint8_t*)x+512*i)){printf("card full\n");return -1;}}return 0;}
static uint64_t cb(const kos_blockdev_t*d){return VC_PSECT;}
static kos_blockdev_t dev={NULL,9,in,in,rb,wb,cb,in};
static bool put(const char*p,const void*d,size_t n){void*f=H->open(H,p,O_WRONLY|O_CREAT|O_TRUNC);if(!f)return false;bool ok=H->write(f,d,n)==(ssize_t)n;H->close(f);fs_fat_sync("/sd");return ok;}
static uint8_t img[131072],bk[131072];
static bool same(const char*p,const void*d,size_t n){void*f=H->open(H,p,O_RDONLY);if(!f)return false;ssize_t r=H->read(f,bk,sizeof bk);H->close(f);if(r!=(ssize_t)n){printf("short %zd\n",r);return false;} int bad=0,f1=-1; for(size_t i=0;i<n;i+=512)if(memcmp(bk+i,(const uint8_t*)d+i,n-i<512?n-i:512)){if(f1<0)f1=i/512;bad++;} if(bad)printf("%s: %d bad blocks from %d; there %02x want %02x\n",p,bad,f1,bk[f1*512],((uint8_t*)d)[f1*512]); return !bad;}
int main(void){
 vc_prov_t p={0,ls,rdp,st,rm,ac};uint32_t id,so;st(0,"OPENMENU/OPENMENU.CFG",(uint8_t*)"settings",8,&id,&so);
 CHECK(vc_init(&v,&p,352)); fs_fat_init(); CHECK(fs_fat_mount("/sd",&dev,FS_FAT_MOUNT_READWRITE)==0); if(!H)return 1;
 CHECK(same("/OPENMENU/OPENMENU.CFG","settings",8));
 struct stat s; CHECK(H->stat(H,"/OPENMENU",&s,0)==0);
 /* dccheck's SD step, twice: a 128 KB file in openMenu's folder, kept, read after a new mount, removed */
 for(int k=0;k<2;k++){for(size_t i=0;i<sizeof img;i++)img[i]=(uint8_t)(i*7+(i>>8)+k);CHECK(put("/OPENMENU/DCCHECK.BIN",img,sizeof img));CHECK(same("/OPENMENU/DCCHECK.BIN",img,sizeof img));
  fs_fat_unmount("/sd");CHECK(vc_commit(&v)>0);CHECK(fnd("OPENMENU/DCCHECK.BIN")>=0);CHECK(fs_fat_mount("/sd",&dev,FS_FAT_MOUNT_READWRITE)==0);CHECK(same("/OPENMENU/DCCHECK.BIN",img,sizeof img));
  CHECK(H->unlink(H,"/OPENMENU/DCCHECK.BIN")==0);fs_fat_sync("/sd");vc_commit(&v);CHECK(fnd("OPENMENU/DCCHECK.BIN")<0);CHECK(v.ovn<64);}
 CHECK(H->stat(H,"/OPENMENU/SAVES",&s,0)!=0);
 CHECK(H->mkdir(H,"/OPENMENU/SAVES")==0);
 for(int r=0;r<12;r++){for(int g=0;g<60;g++){char q[100];snprintf(q,100,"/OPENMENU/SAVES/HDR-%04d",g);
   if(!r)CHECK(H->mkdir(H,q)==0); for(size_t i=0;i<sizeof img;i++)img[i]=(uint8_t)(i*7+g*3+r+(i>>9));
   snprintf(q,100,"/OPENMENU/SAVES/HDR-%04d/SLOT%d.VMU",g,1+g%5);CHECK(put(q,img,sizeof img));
   snprintf(q,100,"/OPENMENU/SAVES/HDR-%04d/TITLE.TXT",g);CHECK(put(q,"A game",6));
   CHECK(put("/OPENMENU/LASTDISC.TXT","HDR-0001-1",10)); if(g%7==0)vc_commit(&v);
   snprintf(q,100,"/OPENMENU/SAVES/HDR-%04d/SLOT%d.VMU",g,1+g%5);CHECK(same(q,img,sizeof img)); CHECK(H->stat(H,q,&s,0)==0&&s.st_size==131072);}
  CHECK(H->unlink(H,"/OPENMENU/LASTDISC.TXT")==0); fs_fat_sync("/sd"); vc_commit(&v); CHECK(fnd("OPENMENU/LASTDISC.TXT")<0);
  for(int g=0;g<60;g++){char q[100];for(size_t i=0;i<sizeof img;i++)img[i]=(uint8_t)(i*7+g*3+r+(i>>9));snprintf(q,100,"OPENMENU/SAVES/HDR-%04d/SLOT%d.VMU",g,1+g%5);int k=fnd(q);CHECK(k>=0&&pf[k].n==131072&&!memcmp(pf[k].d,img,131072));}
  fs_fat_unmount("/sd"); CHECK(r!=1||vc_fresh(&v)); if(r==2)vc_rebuild(&v); CHECK(fs_fat_mount("/sd",&dev,1)==0); CHECK(same("/OPENMENU/OPENMENU.CFG","settings",8));
  printf("round %d: %d files, %u blocks held, refused %u\n",r,npf,v.ovn,v.refused);}
 puts(fails?"FAILED":"KallistiOS's FAT driver on the virtual card: all ok");return fails!=0;}
