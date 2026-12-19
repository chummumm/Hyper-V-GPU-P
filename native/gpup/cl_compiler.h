// SPDX-License-Identifier: MIT
// Invoke Intel's compiler with an argv vector and its own runtime libraries.
// This also works when the application and the compiler use different libcs.
#pragma once
#include <spawn.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <linux/magic.h>
#include "cl_zebin.h"

static const char *jit_compiler(void) {
   const char *path=secure_getenv("GPUP_OCLOC");
   return path && *path=='/' && !access(path,X_OK) ? path : NULL;
}
static bool jit_options(const char *opts) {
   if (!opts) return true;
   if (strlen(opts)>1024) return false;
   for (const char *s=opts;*s;) {
      if (*s==' ') { s++; continue; }
      size_t n=strcspn(s," ");
      if (n>=3 && s[0]=='-' && s[1]=='D') {
         if (strspn(s+2,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.=+-")!=n-2) return false;
      } else {
         const char *const flags[]={"-cl-std=CL1.2","-cl-fast-relaxed-math","-cl-mad-enable",
                                    "-cl-no-signed-zeros","-cl-finite-math-only","-cl-denorms-are-zero"};
         bool found=false;
         for (unsigned i=0;i<sizeof flags/sizeof flags[0];i++)
            if (strlen(flags[i])==n && !strncmp(s,flags[i],n)) found=true;
         if (!found) return false;
      }
      s+=n;
   }
   return true;
}
static bool jit_load(struct jit_module *m,unsigned ver,const char *path,char *log) {
   int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
   if (fd<0) return jit_error(log,"No output from Intel ocloc");
   struct stat st;
   bool ok=!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size>0 && st.st_size<=16*1024*1024;
   if (ok) {
      m->elf=malloc(st.st_size);
      size_t bytes=0;
      while (m->elf && bytes<(size_t)st.st_size) {
         ssize_t n=read(fd,m->elf+bytes,st.st_size-bytes);
         if (n<0 && errno==EINTR) continue;
         if (n<=0) break;
         bytes+=n;
      }
      ok=bytes==(size_t)st.st_size;
   }
   close(fd);
   return ok ? ze_read(m,st.st_size,ver,log) : jit_error(log,"Invalid compiler output size or read error");
}
static bool jit_compile(struct jit_module *m,unsigned ver,const char *compiler,const char *target,const char *src,size_t bytes,
                        const char *options,char *log) {
   const char *tmp=secure_getenv("TMPDIR"), *libs=secure_getenv("GPUP_OCLOC_LIBDIR");
   if (!tmp || !*tmp) tmp="/var/tmp";
   struct statfs fs;
   if (*tmp!='/' || strlen(tmp)>PATH_MAX-64 || statfs(tmp,&fs) ||
       fs.f_type==TMPFS_MAGIC || fs.f_type==RAMFS_MAGIC)
      return jit_error(log,"Set TMPDIR to a writable disk directory");
   // Allow reuse only inside an existing private directory of this user.
   const char *cache=secure_getenv("GPUP_CL_CACHE_DIR");
   struct stat st;
   bool persist=cache && *cache=='/' && strlen(cache)<PATH_MAX &&
                !lstat(cache,&st) && S_ISDIR(st.st_mode) && st.st_uid==geteuid() &&
                (st.st_mode&0777)==0700 && !statfs(cache,&fs) &&
                fs.f_type!=TMPFS_MAGIC && fs.f_type!=RAMFS_MAGIC && !access(cache,W_OK|X_OK);
   if (libs && strlen(libs)>=PATH_MAX) return jit_error(log,"Compiler library path too long");
   char dir[PATH_MAX-32],input[PATH_MAX],output[PATH_MAX],errors[PATH_MAX],spv[PATH_MAX];
   snprintf(dir,sizeof dir,"%s/gpup-cl-XXXXXX",tmp);
   if (!mkdtemp(dir)) return jit_error(log,"Cannot create private compiler directory");
   snprintf(input,sizeof input,"%s/program.cl",dir);
   snprintf(output,sizeof output,"%s/gpu.bin",dir);
   snprintf(errors,sizeof errors,"%s/build.log",dir);
   snprintf(spv,sizeof spv,"%s/gpu.spv",dir);
   bool ok=false;
   posix_spawn_file_actions_t actions;
   FILE *f=fopen(input,"wex");
   if (!f) goto done;
   size_t written=fwrite(src,1,bytes,f);
   if (fclose(f) || written!=bytes || posix_spawn_file_actions_init(&actions)) goto done;
   char flags[1200],temp[PATH_MAX+16],ld[PATH_MAX+32];
   snprintf(flags,sizeof flags,"%s -cl-intel-greater-than-4GB-buffer-required %s",
            strstr(options,"-cl-std=")?"":"-cl-std=CL1.2",options);
   snprintf(temp,sizeof temp,"TMPDIR=%s",dir);
   snprintf(ld,sizeof ld,"LD_LIBRARY_PATH=%s",libs?libs:"");
   char cache_dir[PATH_MAX+20];
   if (persist) snprintf(cache_dir,sizeof cache_dir,"NEO_CACHE_DIR=%s",cache);
   char *argv[]={(char *)compiler,"compile","-file",input,"-device",(char *)target,"-64",
                 "-options",flags,"-output","gpu","-output_no_suffix","-out_dir",dir,
                 persist?"-allow_caching":NULL,NULL};
   char *env[]={"PATH=/usr/bin:/bin","LC_ALL=C",temp,ld,persist?cache_dir:NULL,
                "NEO_CACHE_PERSISTENT=1","NEO_CACHE_MAX_SIZE=67108864",NULL};
   pid_t pid;
   int rc=posix_spawn_file_actions_addopen(&actions,STDOUT_FILENO,errors,O_WRONLY|O_CREAT|O_EXCL,0600);
   if (!rc) rc=posix_spawn_file_actions_adddup2(&actions,STDOUT_FILENO,STDERR_FILENO);
   if (!rc) rc=posix_spawn(&pid,compiler,&actions,NULL,argv,env);
   posix_spawn_file_actions_destroy(&actions);
   if (rc) {
      jit_error(log,"Could not start ocloc: %s",strerror(rc));
      goto done;
   }
   int status;
   pid_t waited;
   do waited=waitpid(pid,&status,0); while (waited<0 && errno==EINTR);
   if (waited==pid && WIFEXITED(status) && WEXITSTATUS(status)==0)
      ok=jit_load(m,ver,output,log);
   else if ((f=fopen(errors,"re"))) {
      size_t len=fread(log,1,JIT_LOG-1,f);
      log[len]=0;
      fclose(f);
   }
done:
   unlink(input); unlink(output); unlink(errors); unlink(spv); rmdir(dir);
   if (!ok && !log[0]) jit_error(log,"Intel ocloc failed");
   return ok;
}
