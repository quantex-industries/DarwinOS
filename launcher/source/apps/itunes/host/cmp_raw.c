/* cmp_raw a.raw b.raw: best alignment of two s16le stereo streams (b delayed
   by 0..6000 frames relative to a, either way) and the SNR of a vs b. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
static short *load(const char *p, long *n){FILE*f=fopen(p,"rb");fseek(f,0,2);long b=ftell(f);fseek(f,0,0);short*d=malloc(b);fread(d,1,b,f);fclose(f);*n=b/4;return d;}
int main(int c,char**v){long na,nb;short*a=load(v[1],&na),*b=load(v[2],&nb);
 long best=0;double bestE=1e300;
 for(long off=-6000;off<=6000;off++){double e=0;for(long i=200000;i<200000+20000;i++){long j=i+off;if(j<0||j>=nb)continue;double d=a[2*i]-b[2*j];e+=d*d;}if(e<bestE){bestE=e;best=off;}}
 double s=0,e=0;long cnt=0;int maxd=0;
 for(long i=0;i<na;i++){long j=i+best;if(j<0||j>=nb)continue;for(int ch=0;ch<2;ch++){double x=a[2*i+ch],d=x-b[2*j+ch];s+=x*x;e+=d*d;if(fabs(d)>maxd)maxd=(int)fabs(d);}cnt++;}
 printf("alignment: b = a shifted by %ld frames; compared %ld frames; SNR %.1f dB; max|diff| %d\n",best,cnt,10*log10(s/(e>0?e:1e-9)),maxd);return 0;}
