// SPDX-License-Identifier: MIT
// Intel GPU subset of the ELF64 and .ze_info ABI emitted by Intel ocloc.
// Only the driver's own compilation result reaches this reader. No binary API.
#pragma once
#include <elf.h>
#include <limits.h>
#include <stdarg.h>

enum { JIT_KERNELS=16, JIT_ARGS=24, JIT_FIELDS=32, JIT_PAYLOAD=512, JIT_CODE=4*UNIT, JIT_LOG=4096 };
enum jit_kind { JIT_OFFSET, JIT_LOCAL, JIT_GLOBAL, JIT_GROUPS, JIT_DIM, JIT_INDIRECT, JIT_SCRATCH, JIT_CONST,
                JIT_POINTER, JIT_VALUE, JIT_SAMPLER, JIT_INPUT, JIT_OUTPUT };
struct jit_field {
   enum jit_kind kind;
   unsigned offset, size, index;
   bool bindless, stateful;
};
struct jit_kernel {
   char name[128];
   const uint8_t *isa;
   unsigned grfs, id_bytes;
   unsigned length, skip, simd, slm, barriers, required[3], payload, count, nargs;
   unsigned inline_bytes, binding_count;
   uint8_t bti[JIT_ARGS]; // one-based table slot for stateful images
   bool local_ids, sampler;
   struct jit_field field[JIT_FIELDS];
};
struct jit_module {
   uint8_t *elf;
   const uint8_t *constants;
   unsigned const_size;
   unsigned count;
   struct jit_kernel kernels[JIT_KERNELS];
};
static void free_module(struct jit_module *m) {
   if (m) { free(m->elf); free(m); }
}
static bool jit_error(char *log, const char *fmt, ...) {
   va_list a;
   va_start(a,fmt);
   vsnprintf(log,JIT_LOG,fmt,a);
   va_end(a);
   return false;
}

struct ze_file {
   const uint8_t *base;
   const Elf64_Shdr *s;
   const char *names;
   unsigned n;
};
static bool ze_open(struct ze_file *e,const uint8_t *p,size_t n) {
   if (n<sizeof(Elf64_Ehdr)) return false;
   const Elf64_Ehdr *hdr=(const void *)p;
   if (memcmp(p,ELFMAG,SELFMAG) || p[EI_CLASS]!=ELFCLASS64 || p[EI_DATA]!=ELFDATA2LSB ||
       hdr->e_machine!=205 || hdr->e_type!=ET_REL || hdr->e_shentsize!=sizeof(Elf64_Shdr) ||
       hdr->e_shstrndx>=hdr->e_shnum || hdr->e_shoff%8 || hdr->e_shoff>n ||
       hdr->e_shnum>(n-hdr->e_shoff)/sizeof(Elf64_Shdr)) return false;
   *e=(struct ze_file){.base=p,.s=(const void *)(p+hdr->e_shoff),.n=hdr->e_shnum};
   const Elf64_Shdr *strings=e->s+hdr->e_shstrndx;
   for (unsigned i=0;i<e->n;i++) {
      const Elf64_Shdr *s=e->s+i;
      if (s->sh_offset>n || s->sh_size>n-s->sh_offset || s->sh_name>=strings->sh_size ||
          s->sh_type==SHT_RELA || s->sh_type==SHT_NOBITS || (s->sh_flags & SHF_WRITE)) return false;
   }
   e->names=(const char *)(p+strings->sh_offset);
   return strings->sh_type==SHT_STRTAB && !e->names[strings->sh_size-1];
}
static const Elf64_Shdr *ze_find(const struct ze_file *e,const char *name) {
   for (unsigned i=1;i<e->n;i++)
      if (!strcmp(e->names+e->s[i].sh_name,name)) return e->s+i;
   return NULL;
}
static bool ze_code(const struct ze_file *e,struct jit_kernel *k) {
   char name[160];
   snprintf(name,sizeof name,".text.%s",k->name);
   const Elf64_Shdr *s=ze_find(e,name);
   if (!s || s->sh_type!=SHT_PROGBITS || !(s->sh_flags & SHF_EXECINSTR) ||
       s->sh_size<=k->skip || s->sh_size>JIT_CODE-4096 || s->sh_size%8) return false;
   k->isa=e->base+s->sh_offset+k->skip;
   k->length=s->sh_size-k->skip;
   // The inline payload starts at offset zero. The sole allowed relocation
   // patches that offset; it must already be zero in the compiler output.
   for (unsigned i=0;i<e->n;i++) {
      const Elf64_Shdr *r=e->s+i;
      if (r->sh_type!=SHT_REL || r->sh_info!=(unsigned)(s-e->s)) continue;
      if (r->sh_link>=e->n || r->sh_size%sizeof(Elf64_Rel) || r->sh_offset%8) return false;
      const Elf64_Shdr *syms=e->s+r->sh_link;
      if (syms->sh_type!=SHT_SYMTAB || syms->sh_link>=e->n || syms->sh_offset%8) return false;
      const Elf64_Shdr *str=e->s+syms->sh_link;
      if (str->sh_type!=SHT_STRTAB || !str->sh_size ||
          e->base[str->sh_offset+str->sh_size-1]) return false;
      const Elf64_Sym *symbols=(const void *)(e->base+syms->sh_offset);
      const Elf64_Rel *rels=(const void *)(e->base+r->sh_offset);
      for (size_t j=0;j<r->sh_size/sizeof(*rels);j++) {
         size_t a=ELF64_R_SYM(rels[j].r_info), off=rels[j].r_offset;
         if (a>=syms->sh_size/sizeof(*symbols) || symbols[a].st_name>=str->sh_size ||
             off>s->sh_size-4) return false;
         const char *sym=(const char *)e->base+str->sh_offset+symbols[a].st_name;
         unsigned type=ELF64_R_TYPE(rels[j].r_info);
         // Xe3P patches the software local-ID prologue. The walker generates
         // local IDs, so that prologue is omitted from the executable copy.
         if (k->inline_bytes==64 && type==7 && off+4<=k->skip &&
             !strcmp(sym,"__INTEL_PER_THREAD_OFF")) continue;
         if (type!=2 || memcmp(e->base+s->sh_offset+off,"\0\0\0\0",4) ||
             strcmp(sym,"__INTEL_PATCH_CROSS_THREAD_OFFSET_OFF_R0")) return false;
      }
   }
   return true;
}
static bool ze_uint(const char *s,unsigned *out) {
   char *end;
   unsigned long v=strtoul(s,&end,10);
   if (s==end || *end || v>UINT_MAX) return false;
   *out=v;
   return true;
}
// Reject unsupported execution state, including dynamic SLM, spills, implicit
// argument pointers, additional workgroup walks and device-side calls.
static bool ze_exec(struct jit_kernel *k,const char *key,const char *val) {
   if (!strcmp(key,"inline_data_payload_size")) return ze_uint(val,&k->inline_bytes) &&
      (k->inline_bytes==32 || k->inline_bytes==64);
   if (!strcmp(key,"offset_to_skip_per_thread_data_load")) return ze_uint(val,&k->skip) && (k->skip==192 || k->skip==128);
   if (!strcmp(key,"simd_size")) return ze_uint(val,&k->simd) && (k->simd==32 || k->simd==16 || k->simd==8);
   if (!strcmp(key,"barrier_count")) return ze_uint(val,&k->barriers) && k->barriers<=1;
   if (!strcmp(key,"slm_size")) return ze_uint(val,&k->slm) && k->slm<=65536;
   if (!strcmp(key,"grf_count")) return ze_uint(val,&k->grfs);
   if (!strcmp(key,"required_work_group_size"))
      return sscanf(val,"[ %u, %u, %u ]",k->required,k->required+1,k->required+2)==3;
   return !strcmp(key,"has_4gb_buffers") || !strcmp(key,"has_no_stateless_write") ||
          !strcmp(key,"has_global_atomics") || !strcmp(key,"indirect_stateless_count") ||
          !strcmp(key,"disable_mid_thread_preemption") || !strcmp(key,"has_sample") ||
          !strcmp(key,"subgroup_independent_forward_progress") || !strcmp(key,"eu_thread_count");
}
static bool ze_type(struct jit_field *f,const char *type) {
   static const char *const names[]={"global_id_offset","enqueued_local_size","global_size",
      "group_count","work_dimensions","indirect_data_pointer","scratch_pointer","const_base","arg_bypointer","arg_byvalue","inline_sampler"};
   f->index=f->offset=UINT_MAX;
   if (!strcmp(type,"local_size")) { f->kind=JIT_LOCAL; return true; }
   for (unsigned i=0;i<sizeof names/sizeof names[0];i++) {
      if (!strcmp(type,names[i])) { f->kind=i; return true; }
   }
   return false;
}
static bool ze_field(struct jit_field *f,const char *key,const char *v) {
   if (!strcmp(key,"size")) return ze_uint(v,&f->size);
   if (!strcmp(key,"offset")) return ze_uint(v,&f->offset);
   if (!strcmp(key,"arg_index")) return ze_uint(v,&f->index);
   if (!strcmp(key,"is_ptr")) return f->kind==JIT_VALUE && !strcmp(v,"true");
   if (!strcmp(key,"source_offset")) return !strcmp(v,"0");
   if (!strcmp(key,"addrmode")) {
      f->bindless=!strcmp(v,"bindless");
      f->stateful=!strcmp(v,"stateful");
      return f->bindless || f->stateful || !strcmp(v,"stateless");
   }
   if (!strcmp(key,"addrspace")) {
      if (!strcmp(v,"image") && f->kind==JIT_POINTER) { f->kind=JIT_INPUT; return true; }
      return (!strcmp(v,"global") && f->kind==JIT_POINTER) ||
             (!strcmp(v,"sampler") && f->kind==JIT_SAMPLER);
   }
   if (!strcmp(key,"image_type")) return !strcmp(v,"image_2d");
   if (!strcmp(key,"access_type")) {
      if (f->kind==JIT_POINTER) return true;
      if (f->kind!=JIT_INPUT) return false;
      if (!strcmp(v,"writeonly")) { f->kind=JIT_OUTPUT; return true; }
      return !strcmp(v,"readonly");
   }
   return !strcmp(key,"sampler_index") && !strcmp(v,"0");
}
static bool ze_finish(struct jit_kernel *k,const struct ze_file *e,unsigned ver,char *log) {
   // ocloc emits a longer software prologue for three local axes on
   // Xe2/Xe3. Hardware ID generation skips the whole prologue.
   unsigned skip=(!k->local_ids || ver==120)?0:
      (ver==125 || (ver<350 && k->id_bytes==192))?192:128;
   if ((ver!=120 && ver!=125 && ver!=200 && ver!=300 && ver!=350) ||
       !k->simd || (ver>=200 && k->simd<16) || k->inline_bytes!=(ver==120?0u:ver==350?64u:32u) ||
       k->skip!=skip || k->local_ids!=!!k->id_bytes ||
       (k->grfs!=128 && !(ver>=300 && (k->grfs==32 || k->grfs==64 || k->grfs==96))) ||
       (k->local_ids && (ver<200 ? k->id_bytes!=(k->simd==32?192u:96u) :
                         (k->id_bytes%64 || k->id_bytes>192))) ||
       !ze_code(e,k))
      return jit_error(log,"Unsupported Gen%u code layout or relocation for %s",ver,k->name);
   unsigned args=0, table=0;
   bool used[JIT_PAYLOAD]={0};
   for (unsigned i=0;i<k->count;i++) {
      struct jit_field *f=k->field+i;
      if (f->stateful) {
         if (ver!=120 || f->offset || f->size || f->kind<JIT_INPUT ||
             f->index>=JIT_ARGS || !k->bti[f->index])
            return jit_error(log,"Unsupported stateful image binding");
         unsigned slot=k->bti[f->index]-1;
         if (table & (1u<<slot)) return jit_error(log,"Duplicate image binding");
         table|=1u<<slot;
         if (slot>=k->binding_count) k->binding_count=slot+1;
         // A cl_mem still needs host storage even when the compiler
         // reserves no cross-thread bytes. Never copy it into the batch.
         f->size=8;
         f->offset=JIT_PAYLOAD+8*f->index;
      }
      unsigned sz=f->size;
      if (!sz || sz>16 || (!f->stateful && f->offset>JIT_PAYLOAD-sz) ||
          (f->kind<=JIT_GROUPS && sz!=12) || (f->kind==JIT_DIM && sz!=4) ||
          (f->kind==JIT_INDIRECT && (ver!=350 || f->offset!=0)) ||
          (f->kind==JIT_SCRATCH && (ver!=350 || f->offset!=8)) ||
          (ver==350 && f->offset<8 && f->kind!=JIT_INDIRECT) ||
          (f->kind>=JIT_INDIRECT && f->kind!=JIT_VALUE && sz!=8) ||
          (f->kind>=JIT_SAMPLER)!=(f->bindless || f->stateful) || (f->kind==JIT_SAMPLER && !k->sampler))
         return jit_error(log,"Unsupported payload field in %s",k->name);
      if (f->kind>=JIT_POINTER && f->kind!=JIT_SAMPLER) {
         if (f->index>=JIT_ARGS || (args & (1u<<f->index))) return jit_error(log,"Unsupported argument layout");
         args|=1u<<f->index;
         if (k->nargs<=f->index) k->nargs=f->index+1;
      }
      if (f->stateful) continue;
      for (unsigned j=0;j<sz;j++) {
         if (used[f->offset+j]) return jit_error(log,"Overlapping payload arguments");
         used[f->offset+j]=true;
      }
      if (k->payload<f->offset+sz) k->payload=f->offset+sz;
   }
   for (unsigned i=0;i<JIT_ARGS;i++)
      if (k->bti[i] && !(table & (1u<<(k->bti[i]-1))))
         return jit_error(log,"Unbound stateful argument");
   return args==(1u<<k->nargs)-1 || jit_error(log,"Non-contiguous kernel arguments");
}
static bool ze_read(struct jit_module *m,size_t size,unsigned ver,char *log) {
   struct ze_file elf;
   if (!ze_open(&elf,m->elf,size)) return jit_error(log,"Unsupported Intel GPU ELF");
   const Elf64_Shdr *constants=ze_find(&elf,".data.const");
   if (constants) {
      if (constants->sh_size>UNIT || ze_find(&elf,".rel.data.const"))
         return jit_error(log,"Unsupported global constants");
      m->constants=elf.base+constants->sh_offset;
      m->const_size=constants->sh_size;
   }
   const Elf64_Shdr *meta=ze_find(&elf,".ze_info");
   if (!meta || !meta->sh_size || meta->sh_size>262144) return jit_error(log,"Missing .ze_info");
   char *lines=strndup((const char *)elf.base+meta->sh_offset,meta->sh_size);
   if (!lines) return jit_error(log,"Out of memory");
   struct jit_kernel *k=NULL;
   struct jit_field *f=NULL;
   enum { NONE, ATTR, EXEC, ARGS, THREAD, SAMPLER, BINDINGS } section=NONE;
   unsigned bti=UINT_MAX;
   char *cursor=lines,*key;
   bool ok=true,version=false,synthetic=false;
   while ((key=strsep(&cursor,"\n"))) {
      while (*key==' ') key++;
      if (!*key || !strcmp(key,"---") || !strcmp(key,"kernels:")) continue;
      if (!strcmp(key,"kernels_misc_info:") || !strcmp(key,"...")) break;
      if (!strncmp(key,"- ",2)) key+=2;
      char *val=strchr(key,':');
      if (!val) { ok=false;break; }
      *val++=0;
      while (*val==' ') val++;
      if (!strcmp(key,"name")) synthetic=!strcmp(val,"Intel_Symbol_Table_Void_Program");
      if (synthetic) continue;
      if (!strcmp(key,"version")) version=!strcmp(val,"'1.74'");
      else if (!strcmp(key,"name")) {
         if (m->count==JIT_KERNELS || !*val || strlen(val)>=sizeof k->name) {ok=false;break;}
         k=&m->kernels[m->count++];
         strcpy(k->name,val);
         section=NONE; f=NULL;
      } else if (!k) ok=false;
      else if (!*val) {
         if (!strcmp(key,"user_attributes")) section=ATTR;
         else if (!strcmp(key,"execution_env")) section=EXEC;
         else if (!strcmp(key,"payload_arguments")) section=ARGS;
         else if (!strcmp(key,"per_thread_payload_arguments")) section=THREAD;
         else if (!strcmp(key,"inline_samplers")) section=SAMPLER;
         else if (ver==120 && !strcmp(key,"binding_table_indices")) section=BINDINGS;
         else ok=false;
      } else if (section==ATTR) {
         if (!strcmp(key,"intel_reqd_workgroup_walk_order")) ok=!strcmp(val,"[ 0, 1, 2 ]");
      } else if (section==EXEC) ok=ze_exec(k,key,val);
      else if (section==ARGS) {
         if (!strcmp(key,"arg_type")) {
            if (k->count==JIT_FIELDS) {ok=false;break;}
            f=&k->field[k->count++];
            ok=ze_type(f,val);
         } else ok=f && ze_field(f,key,val);
      } else if (section==THREAD) {
         if (!strcmp(key,"arg_type")) ok=(k->local_ids=!strcmp(val,"local_id"));
         else if (!strcmp(key,"offset")) ok=!strcmp(val,"0");
         else ok=!strcmp(key,"size") && ze_uint(val,&k->id_bytes);
      } else if (section==BINDINGS) {
         unsigned index;
         if (!strcmp(key,"bti_value")) ok=bti==UINT_MAX && ze_uint(val,&bti) && bti<JIT_ARGS;
         else if (!strcmp(key,"arg_index") && bti<JIT_ARGS && ze_uint(val,&index) &&
                  index<JIT_ARGS && !k->bti[index]) {
            k->bti[index]=bti+1;
            bti=UINT_MAX;
         } else ok=false;
      } else if (section==SAMPLER) {
         if (!strcmp(key,"sampler_index")) ok=!strcmp(val,"0");
         else if (!strcmp(key,"addrmode")) ok=!strcmp(val,"clamp_edge");
         else if (!strcmp(key,"filtermode")) ok=(k->sampler=!strcmp(val,"nearest"));
         else ok=false;
      } else ok=false;
      if (!ok) break;
   }
   if (!ok) jit_error(log,"Unsupported .ze_info field: %.96s",key);
   free(lines);
   if (!ok) return false;
   if (bti!=UINT_MAX) return jit_error(log,"Incomplete binding table");
   if (!version || !m->count) return jit_error(log,"Expected .ze_info 1.74 with kernels");
   for (unsigned i=0;i<m->count;i++) if (!ze_finish(&m->kernels[i],&elf,ver,log)) return false;
   return true;
}
