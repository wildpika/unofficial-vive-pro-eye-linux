/* Optional workaround for HTC's platform name check on AMD Mesa Rusticl.
 * Do not rename other platforms or modify host configuration. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <string.h>
typedef int (*query)(void *,unsigned,size_t,void *,size_t *);
static pthread_once_t once=PTHREAD_ONCE_INIT;
static query actual;
static void resolve(void)
{
    void *icd=dlopen("libOpenCL.so.1",RTLD_NOW|RTLD_LOCAL);
    if (icd) actual=(query)dlsym(icd,"clGetPlatformInfo");
    if (!actual) actual=(query)dlsym(RTLD_NEXT,"clGetPlatformInfo");
}
int clGetPlatformInfo(void *p,unsigned key,size_t size,void *out,size_t *needed)
{
    pthread_once(&once,resolve);
    if (!actual) return -30;
    if (key==0x0902) {
        char name[64];
        size_t n=0;
        static const char alias[]="AMD rusticl";
        if (!actual(p,key,sizeof name,name,&n) && n==sizeof "rusticl" &&
            !memcmp(name,"rusticl",n)) {
            if (needed) *needed=sizeof alias;
            if (out && size<sizeof alias) return -30;
            if (out) memcpy(out,alias,sizeof alias);
            return 0;
        }
    }
    return actual(p,key,size,out,needed);
}
