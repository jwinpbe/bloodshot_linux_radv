// No adapter or shader entry depends on film identity. The packet selects
// work; explicit requests always return failures rather than CPU stand-ins.
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "packet.h"
#include "tile_policy.h"
#include <stdatomic.h>
#include <stdio.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "../../../win/compat.h"
#else
#include <pthread.h>
#include <time.h>
#endif

static const char tables[]={
#embed "tables.wgsl.inc"
,0};
static const char pages[]={
#embed "pages.wgsl.inc"
,0};
static const char hearth[]={
#embed "plume.wgsl.inc"
,0};
static const char spheres[]={
#embed "spheres.wgsl.inc"
,0};
static const char kernels[]={
#embed "film.wgsl.inc"
,
#embed "hit.wgsl.inc"
,
#embed "detail.wgsl.inc"
,
#embed "texture.wgsl.inc"
,
#embed "air.wgsl.inc"
,
#embed "coat.wgsl.inc"
,
#embed "fiber.wgsl.inc"
,
#embed "fuzz.wgsl.inc"
,
#embed "closure.wgsl.inc"
,
#embed "corona.wgsl.inc"
,
#embed "stellar.wgsl.inc"
,
#embed "aperture.wgsl.inc"
,
#embed "light.wgsl.inc"
,
#embed "thermal.wgsl.inc"
,
#embed "pane.wgsl.inc"
,
#embed "reuse.wgsl.inc"
,
#embed "probes.wgsl.inc"
,
#embed "path.wgsl.inc"
,0};

enum : uint64_t {
  MapsOn=1u<<0, GlossOn=1u<<1, GlassOn=1u<<2, DetailOn=1u<<3, CoatOn=1u<<4, AirOn=1u<<5, DiOn=1u<<6, GridOn=1u<<7,
  PaneOn=1u<<8, StarOn=1u<<9, PaintOn=1u<<10, FogOn=1u<<11, SkinOn=1u<<12, FiberOn=1u<<13, FuzzOn=1u<<14, PomOn=1u<<15,
  TransShadowOn=1u<<16, SolidGlassOn=1u<<17, FullMapsOn=1u<<18, MotionOn=1u<<19, SrtOn=1u<<20, ThinFilmOn=1u<<21,
  EnvOn=1u<<22, AnisoOn=1u<<23, DiffuseRoughOn=1u<<24, CoatTintOn=1u<<25, BackTransOn=1u<<26, MistOn=1u<<27,
  ContactOn=1u<<28, Paged=1u<<29, FireOn=1u<<30, MediaOn=1u<<31, SphereOn=1ull<<32
};
enum { Cache=12, Widest=64 };
typedef struct {
  uint64_t used;
  uint64_t key;
  WGPUComputePipeline path,seed,bake;
} Kernels;
typedef struct {
  uint64_t epoch,stamp;
  Kernels cache[Cache];
  Storage tables;
} SharedCache;
static pthread_once_t cache_once=PTHREAD_ONCE_INIT;
static pthread_key_t cache_key;
static bool cache_key_ok;
static void cache_clear(SharedCache *sc) {
  for (unsigned i=0;i<Cache;i++) {
    if (sc->cache[i].path) wgpuComputePipelineRelease(sc->cache[i].path);
    if (sc->cache[i].seed) wgpuComputePipelineRelease(sc->cache[i].seed);
    if (sc->cache[i].bake) wgpuComputePipelineRelease(sc->cache[i].bake);
    sc->cache[i]=(Kernels){0};
  }
  bs_release(&sc->tables);
  sc->epoch=0;
  sc->stamp=0;
}
static void cache_drop(void *ptr) {
  SharedCache *sc=ptr;
  if (!sc) return;
  cache_clear(sc);
  free(sc);
}
static void cache_init_key(void) { cache_key_ok=pthread_key_create(&cache_key,cache_drop)==0; }
// Mirrors bs_compute()'s per-thread device lifetime while releasing cached
// pipelines and LUT storage on thread exit or when the device changes.
static SharedCache *cache_get(uint64_t epoch) {
  pthread_once(&cache_once,cache_init_key);
  if (!cache_key_ok) return NULL;
  SharedCache *sc=pthread_getspecific(cache_key);
  if (!sc) {
    sc=calloc(1,sizeof *sc);
    if (!sc) return NULL;
    if (pthread_setspecific(cache_key,sc)!=0) { free(sc); return NULL; }
  }
  if (sc->epoch!=epoch) { cache_clear(sc); sc->epoch=epoch; }
  return sc;
}

static uint64_t capability(const Exposure *e) {
  const World *w=e->world;
  const float *c=w->c;
  uint64_t key=0;
  if (c[BS_CAM_DI_CANDIDATES]) key|=DiOn;
  if (c[BS_CAM_PROBE_ITERS]) key|=GridOn;
  if (w->fog0.x>0.f) key|=FogOn;
  if (w->mists) key|=MistOn;
  if (w->contact_range) key|=ContactOn;
  if (w->env_p>0.f) key|=EnvOn;
  if (c[BS_CAM_AIR_SIGMA_S] || c[BS_CAM_AIR_SIGMA_A]) key|=AirOn;
  if (c[BS_CAM_CLOSE_TAN_HALF_FOV] || w->bank->deform) key|=MotionOn;
  if (w->spheres) key|=SphereOn;
  for (unsigned j=0;j<w->count+w->sphere_clouds;j++) {
    const Object *o=w->objects+j;
    const Material *m=&o->m;
    if (j<w->count && o->moves) {
      key|=MotionOn;
      if (m->close_origin.w==BS_MOTION_SRT) key|=SrtOn;
    }
    if (j<w->count && (w->bank->meshes[o->mesh].span.count&PaintBit)) key|=PaintOn;
    if (m->finish.w==BS_DRAW_FOG) continue;
    if (m->finish.w==BS_DRAW_PLUME) { key|=FireOn; continue; }
    if (m->finish.w==BS_DRAW_STAR) key|=StarOn;
    if (m->finish.w==BS_DRAW_OPTICAL_SHELL) { key|=PaneOn; if (m->film.x>0) key|=ThinFilmOn; }
    if (m->finish.w==BS_DRAW_INSTANCE && ((uint32_t)m->origin.w&BS_DRAW_TRANSPARENT_SHADOWS_BIT)) key|=TransShadowOn;
    if (m->finish.w==BS_DRAW_PANE) {
      key|=PaneOn;
      if (m->film.x>0) key|=ThinFilmOn;
      if (m->maps.z) key|=MapsOn|FullMapsOn;
      continue;
    }
    if ((m->finish.w==BS_DRAW_SPOT || m->finish.w==BS_DRAW_POINT_LIGHT) && m->lamp.y) key|=MapsOn|FullMapsOn;
    if (m->finish.w>0) continue;
    if (m->finish.y || m->detail.w || m->x.w || m->z.w || (!m->finish.w && m->lamp.x)) key|=DetailOn;
    if (!m->finish.w && m->finish.x) {
      key|=GlossOn|CoatOn;
      if (m->coat.x!=1.f || m->coat.y!=1.f || m->coat.z!=1.f) key|=CoatTintOn;
    }
    if (m->close_z.w>0 || peak(m->media.xyz)>0) key|=SkinOn;
    if (!m->finish.w && m->cone.w==6) key|=FiberOn;
    if (!m->finish.w && m->fuzz.w>0) key|=FuzzOn;
    if (!m->finish.w && m->aux_maps.z>0 && m->aux_maps.w>0) key|=PomOn;
    if (!m->finish.w && (m->film.w!=1 || m->emit.w || m->base.w>0 || m->pbr.z!=0)) key|=GlossOn;
    if (m->optic.x!=0.f) key|=AnisoOn;
    if (!m->finish.w && m->surface.y>0.f) key|=DiffuseRoughOn;
    if (!m->finish.w && m->lamp.z>0.f) key|=BackTransOn;
    if (m->film.x>0) key|=ThinFilmOn;
    if (m->medium.w>1) {
      key|=GlassOn;
      if (!(m->finish.w==0 && m->media.w>0)) key|=SolidGlassOn;
    }
    if (m->maps.x) key|=MapsOn;
    if (m->maps.y || m->maps.z || m->pbr.x || m->pbr.y || m->pbr.z ||
        m->y.w || m->scatter.w ||
        (m->finish.w==BS_DRAW_INSTANCE && (m->aux_maps.x || m->aux_maps.y || m->aux_maps.z)) ||
        (m->finish.w==BS_DRAW_REGOLITH && m->lamp.y)) key|=MapsOn|FullMapsOn;
  }
  if (e->control&Generic) key|=Paged-1;
  if (e->media) key|=MediaOn;
  return key;
}
// A bounded LRU of entry points. A generic spatial PSO may include grid
// and DI code but must never issue or compile these passes on an empty grid.
static Kernels *compile(Compute *g,SharedCache *sc,uint64_t key,bool seed,bool bake) {
  Kernels *p=sc->cache;
  for (unsigned i=0;i<Cache;i++) {
    Kernels *k=sc->cache+i;
    if (k->key==key && k->used) { p=k; break; }
    if (k->used<p->used) p=k;
  }
  if (p->key!=key) {
    if (p->path) wgpuComputePipelineRelease(p->path);
    if (p->seed) wgpuComputePipelineRelease(p->seed);
    if (p->bake) wgpuComputePipelineRelease(p->bake);
    *p=(Kernels){.key=key};
  }
  p->used=++sc->stamp;
  if (!p->path || (seed && !p->seed) || (bake && !p->bake)) {
    static const char *const flags[]={"Maps","Gloss","Glass","Detail","Coat","Air","DI","Grid","Pane","Star","Paint","Fog",
        "Skin","Fiber","Fuzz","Pom","TransShadow","SolidGlass","FullMaps","Motion","Srt","ThinFilm",
        "Env","Aniso","DiffuseRough","CoatTint","BackTrans","Mist","Contact"};
    const char *thermal=key&FireOn ? hearth : "const hasFire=false;fn sampleVolume(p:vec3f)->vec4f {return vec4f(0); }\n";
    const char *media_hdr=key&MediaOn ? "const hasMedia=true;\n" : "const hasMedia=false;\n";
    const char *balls=key&SphereOn ? spheres : "const hasSphere=false;\n"
        "fn sphereTrace(r:Ray,t:f32,mask:u32,start:f32,near:Hit)->Hit {return near;}\n"
        "fn sphereOccluded(r:Ray,t:f32,start:f32,end:f32,skip:u32,own:bool)->bool {return false;}\n"
        "fn sphereFrame(ix:u32,p:vec3f,fallback:vec3f,t:f32)->Sphere {return Sphere();}\n";
    const char *header=key&Paged ? pages : tables;
    size_t tlen=strlen(thermal),mlen=strlen(media_hdr),blen=strlen(balls),hlen=strlen(header);
    char *source=malloc(1024+tlen+mlen+blen+hlen+sizeof kernels);
    if (!source) return NULL;
    int n=0;
    for (unsigned i=0;i<sizeof flags/sizeof flags[0];i++) {
      int written=snprintf(source+n,1024-n,"const has%s=%s;\n",flags[i],(key&(1u<<i)) ? "true" : "false");
      if (written<0 || n+written>=1024) { free(source); return NULL; }
      n+=written;
    }
    size_t pos=(size_t)n;
    memcpy(source+pos,thermal,tlen);
    pos+=tlen;
    memcpy(source+pos,media_hdr,mlen);
    pos+=mlen;
    memcpy(source+pos,balls,blen);
    pos+=blen;
    memcpy(source+pos,header,hlen);
    memcpy(source+pos+hlen,kernels,sizeof kernels);
    const char *names[3]={"trace",seed ? "seed" : NULL,bake ? "bake" : NULL};
    WGPUComputePipeline pipes[3]={p->path,p->seed,p->bake};
    bool ok=bs_wgsl_batch(g,source,names,pipes,3);
    p->path=pipes[0]; p->seed=pipes[1]; p->bake=pipes[2];
    free(source);
    if (!ok) return NULL;
  }
  if (!sc->tables.size) {
    size_t bytes;
    const void *lut=pt_energy(&bytes);
    unsigned char *tables=malloc(sizeof pt_sobol+bytes);
    if (!tables) return NULL;
    memcpy(tables,pt_sobol,sizeof pt_sobol);
    memcpy(tables+sizeof pt_sobol,lut,bytes);
    bool ok=bs_upload(g,&sc->tables,tables,sizeof pt_sobol+bytes);
    free(tables);
    if (!ok) return NULL;
  }
  return p;
}
// Monotonic wall clock used solely to size the next GPU submission under the
// OS watchdog. Never feeds sample indices, RNG, or pixel values.
static double now_ms(void) {
#ifdef _WIN32
  LARGE_INTEGER freq,counter;
  if (!QueryPerformanceFrequency(&freq) || freq.QuadPart<=0 || !QueryPerformanceCounter(&counter))
    return NAN;
  return ((double)counter.QuadPart/(double)freq.QuadPart)*1000.0;
#else
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC,&ts)!=0) return NAN;
  return (double)ts.tv_sec*1000.0+(double)ts.tv_nsec*1e-6;
#endif
}
// Unique across threads, since freed device memory can come back with the
// stamps of whoever used it last. Shaders compare it as a float: 1..2^24-1.
static uint32_t next_generation(void) {
  static atomic_uint count;
  return atomic_fetch_add_explicit(&count,1,memory_order_relaxed)%0xffffffu+1;
}
static bool setting(const char *name,unsigned most,unsigned *value) {
  const char *text=getenv(name);
  if (!text || !*text) return true;
  char *end;
  unsigned long v=strtoul(text,&end,10);
  if (*end || !v || v>most) return false;
  *value=(unsigned)v;
  return true;
}
// Record one dispatch that reads the Batch slot args[0] points at. Queue
// writes precede the next submission, so submit it before reusing the slot.
// A non-zero `wipe` first clears that many bytes of path output.
static WGPUCommandEncoder record(Compute *g,TraceBuffers *b,WGPUComputePipeline pipe,const Batch *packet,
                                 Binding *args,size_t slot,size_t wipe,unsigned mask,const Extras *extra,
                                 unsigned nx,unsigned ny,unsigned nz) {
  args[0].offset=slot;
  args[0].storage.size=slot+sizeof *packet;
  wgpuQueueWriteBuffer(g->queue,b->batch.handle,slot,packet,sizeof *packet);
  WGPUCommandEncoder enc=wgpuDeviceCreateCommandEncoder(g->device,NULL);
  if (enc && wipe) wgpuCommandEncoderClearBuffer(enc,b->result.handle,0,wipe);
  if (enc && !bs_dispatch_inputs(g,enc,pipe,args,mask,extra,nx,ny,nz)) {
    wgpuCommandEncoderRelease(enc);
    enc=NULL;
  }
  return enc;
}
static bool run(Compute *g,WGPUCommandEncoder enc) {
  bool ok=enc && bs_submit(g,enc);
  if (enc) wgpuCommandEncoderRelease(enc);
  return ok;
}
static const char *trace(Compute *g,TraceBuffers *b,uint64_t key,Exposure *e,const Layout *layout,
                         unsigned strip,unsigned fixed) {
  const float *c=e->world->c;
  unsigned passes=(unsigned)c[BS_CAM_PROBE_ITERS];
  SharedCache *sc=cache_get(g->epoch);
  Kernels *psos=sc ? compile(g,sc,key,c[BS_CAM_DI_CANDIDATES] && (e->world->light_count || e->world->dome),passes>0) : NULL;
  if (!psos) return "cannot initialize wgpu tracer";
  Region roi=e->roi;
  Batch packet={.width=e->width,.height=e->height,.mode=e->control,.panes=e->world->panes,
                .baked=next_generation(),.left=roi.x,.columns=roi.w};
  bs_push(g);
  const char *err=pt_pack(g,b,e->world,layout,&packet);
  if (!bs_pop(g)) {
    b->bank_version=b->maps_version=b->spheres_version=0;
    return "cannot upload wgpu trace tables";
  }
  if (err) return err;
  unsigned count=(unsigned)e->world->c[BS_CAM_SPP];
  const World *w=e->world;
  if (c[BS_CAM_HISTORY_COUNT] || w->stellar) count=hi(count,c[BS_CAM_EDGE_BUDGET]);
  if (w->orbit) count=hi(count,64);
  packet.orbit=w->orbit ? (uint32_t)(w->orbit-w->objects) : UINT32_MAX;
  packet.draws=w->count;
  packet.stellar=w->stellar;
  packet.count=count;
  // Bound the command workload as well as storage. A chunk resumes the
  // exact previous sums in increasing Sobol order, independent of tiling.
  // BLOODSHOT_STRIP_PIXELS pins row count; BLOODSHOT_BATCH_SPP pins batch spp.
  bool integrated=pt_adapter_is_integrated(g->adapter);
  unsigned max_rows=0,max_group=0;
  pt_tile_budget(e->width,layout->rows,integrated,&max_rows,&max_group);
  if (strip) max_rows=layout->rows;
  // A small crop holds fewer pixels than an integrated 64k-pixel tile; scale
  // max_group proportionally up to Widest while leaving full-frame caps intact.
  if (integrated && max_rows && roi.w && (size_t)roi.w*max_rows<65536) {
    size_t scaled=(size_t)max_group*(65536/((size_t)roi.w*max_rows));
    max_group=scaled>Widest ? Widest : (unsigned)scaled;
  }
  PtBatchPacer pacer;
  pt_pacer_init(&pacer,roi.w,max_rows,count && count<max_group ? count : max_group,g->software);
  if (strip) { pacer.rows=max_rows; pacer.min_rows=max_rows; pacer.max_rows=max_rows; }
  if (fixed) { pacer.rows=max_rows; pacer.adaptive=false; }
  // Reserve a full interior tile including both halos before writing the
  // probe lattice: a later reallocation would discard the first tile's bake.
  packet.rows=max_rows;
  packet.origin=lo(6,e->height-max_rows);
  size_t full=pt_tile(e,&packet);
  if (!bs_reserve(g,&b->aux,full,WGPUBufferUsage_Storage|WGPUBufferUsage_CopyDst))
    return "cannot allocate wgpu path fields";
  Extras extra={0};
  err=pt_volume(g,b,w,&packet,&extra);
  if (err) return err;
  // Keep Pixel compact: store the optional glossy lobe plane right after
  // the diffuse strip, and the optional eye-media AOV plane right after that.
  bool split=c[BS_CAM_DENOISE_PASSES]!=0;
  bool media=e->media!=NULL;
  size_t media_plane=split ? 2 : 1;
  size_t planes=media_plane+(media ? 1 : 0);
  size_t n=(size_t)max_rows*e->width*planes*sizeof(Pixel);
  if (!bs_reserve(g,&b->result,n,WGPUBufferUsage_Storage|WGPUBufferUsage_CopySrc|WGPUBufferUsage_CopyDst) ||
      !bs_reserve(g,&b->read,n,WGPUBufferUsage_MapRead|WGPUBufferUsage_CopyDst))
    return "cannot allocate wgpu path pixels";
  WGPULimits limits=WGPU_LIMITS_INIT;
  uint32_t ubo_align=wgpuDeviceGetLimits(g->device,&limits)==WGPUStatus_Success
                     ? limits.minUniformBufferOffsetAlignment : 0u;
  size_t batch_stride=pt_batch_stride(sizeof(Batch),ubo_align);
  // Seeds and paths share slot 0. Each probe bake has its own after it.
  size_t slots=(size_t)passes+1;
  if (!batch_stride || slots>SIZE_MAX/batch_stride) return "cannot allocate wgpu batch uniforms";
  Pixel *out=malloc(n);
  if (!out) return "cannot allocate wgpu readback";
  if (!bs_reserve(g,&b->batch,slots*batch_stride,WGPUBufferUsage_Uniform|WGPUBufferUsage_CopyDst)) {
    free(out); return "cannot allocate wgpu batch uniforms";
  }
  unsigned mask=0x1ff;
  if (layout->paged) {
    WGPUTextureView views[]={b->nodes.view,b->indices.view,b->vertices.view,b->atlas.view};
    for (unsigned j=0;j<4;j++) {
      WGPUBindGroupEntry entry=WGPU_BIND_GROUP_ENTRY_INIT;
      entry.binding=2+j;
      entry.textureView=views[j];
      mask&=~(1u<<entry.binding);
      extra.entries[extra.count++]=entry;
    }
  }
  // Neither the driver nor the kernel splits a submission, and both reset
  // the GPU about 2 s into one (amdgpu rings, Windows TDR). Submit a batch of
  // samples at a time and size it from the measured cost. A batch resumes the
  // exact previous sums in Sobol order, so its size can't change the image.
  unsigned strips=0,submits=0;
  unsigned seen_min_rows=0,seen_max_rows=0,seen_min_spp=0,seen_max_spp=0;
  double peak_ms=0.0;
  Binding args[]={{b->batch,0},{b->objects,0},{b->nodes.buffer,0},{b->indices.buffer,0},
                  {b->vertices.buffer,0},{b->atlas.buffer,0},{sc->tables,0},{b->result,0},{b->aux,0}};
  // Prepasses don't bind the path output (binding 7).
  unsigned input_mask=mask&~(1u<<7);
  for (unsigned y=roi.y;y<roi.y+roi.h;) {
    packet.generation=next_generation();
    packet.rows=pt_pacer_begin_strip(&pacer,roi.y+roi.h-y);
    packet.origin=y;
    if (pt_tile(e,&packet)>full) { err="invalid wgpu reservoir halo"; break; }
    size_t size=(size_t)roi.w*packet.rows;
    size_t offset=(size_t)y*e->width;
    bs_push(g);
    if (e->backdrop) {
      wgpuQueueWriteBuffer(g->queue,b->aux.handle,(size_t)packet.backdrop*sizeof(V4),e->backdrop+4ull*offset,
                           (size_t)packet.rows*e->width*sizeof(V4));
    }
    if (e->budget) {
      memset(out,0,size*sizeof(Pixel));
      for (size_t i=0;i<size;i++) {
        size_t at=(y+i/roi.w)*e->width+roi.x+i%roi.w;
        out[i].samples=e->budget[at];
        out[i].stamp=packet.generation;
      }
      wgpuQueueWriteBuffer(g->queue,b->result.handle,0,out,size*sizeof(Pixel));
    }
    bool ok=true;
    if (y==roi.y) for (unsigned j=0;ok && j<passes;j++,submits++) {
      packet.iteration=j;
      ok=run(g,record(g,b,psos->bake,&packet,args,(1+(size_t)j)*batch_stride,0,input_mask,&extra,((unsigned)c[BS_CAM_PROBE_W]+3)/4,
                      ((unsigned)c[BS_CAM_PROBE_H]+3)/4,((unsigned)c[BS_CAM_PROBE_D]+3)/4));
    }
    if (ok && packet.di_fields) {
      ok=run(g,record(g,b,psos->seed,&packet,args,0,0,input_mask,&extra,
                      (pt_grow(roi,6,e->width,e->height).w+7)/8,(packet.di_rows+7)/8,1));
      submits++;
    }
    for (packet.first=0;ok && packet.first<count;packet.first=packet.end,submits++) {
      unsigned step=fixed ? lo(fixed,count-packet.first) : pt_pacer_next_spp(&pacer,count-packet.first);
      packet.end=packet.first+step;
      double start=pacer.adaptive ? now_ms() : 0.0;
      // Without this, a pass that never ran reads back the last strip's
      // sample counts. The stamps catch that too, but name it less plainly.
      size_t wipe=packet.first || e->budget ? 0 : size*sizeof(Pixel);
      WGPUCommandEncoder enc=record(g,b,psos->path,&packet,args,0,wipe,mask,&extra,(roi.w+7)/8,(packet.rows+7)/8,1);
      if (packet.end<count) ok=run(g,enc);
      else {
        ok=enc && bs_read(g,enc,b->result,b->read,out,size*planes*sizeof(Pixel));
        if (enc) wgpuCommandEncoderRelease(enc);
      }
      if (ok && pacer.adaptive) {
        double dt=now_ms()-start;
        if (isfinite(dt) && dt>peak_ms) peak_ms=dt;
        pt_pacer_record(&pacer,packet.rows,step,dt);
      }
      if (!seen_min_spp || step<seen_min_spp) seen_min_spp=step;
      if (step>seen_max_spp) seen_max_spp=step;
    }
    if (!bs_pop(g) || !ok) { err=PT_WGPU_DISPATCH_FAILED; break; }
    for (size_t j=0;j<size;j++) {
      size_t at=(y+j/roi.w)*e->width+roi.x+j%roi.w;
      const Pixel *p=out+j;
      bool stale=p->stamp!=packet.generation || p->done!=count;
      if (stale || !p->samples || p->samples>count) {
        // Let a loss or a late driver error arrive before blaming the tile.
        wgpuDevicePoll(g->device,true,NULL);
        bs_push(g);
        if (!bs_pop(g) || g->error[0]) {
          err=PT_WGPU_DISPATCH_FAILED;
        } else {
          static _Thread_local char tile_err[256];
          size_t full_j=(j/roi.w)*e->width+roi.x+j%roi.w;
          if (!stale || !p->samples)
            pt_format_incomplete_tile(tile_err,sizeof tile_err,y,e->width,full_j,p->samples,count);
          else
            pt_format_stale_tile(tile_err,sizeof tile_err,y,e->width,full_j,p->stamp==packet.generation ? p->done : 0,count);
          err=tile_err;
        }
        break;
      }
      if (split) {
        if (e->glossy) { e->output[at]=p->total; e->glossy[at]=out[size+j].total; }
        else e->output[at]=p->total+out[size+j].total;
      } else e->output[at]=p->total;
      if (media) {
        const Pixel *mp=out+media_plane*size+j;
        e->media[at]=(PtMedia){mp->total.xyz,mp->normal_z.xyz,mp->tint_rough.xyz};
      }
      if (e->budget) {
        Guide *guide=e->guide+at;
        if (guide->id!=p->id) { guide->id=UINT32_MAX-1; guide->tint=rgb(1); }
      } else if (e->guide) e->guide[at]=(Guide){.normal=p->normal_z.xyz,.tint=p->tint_rough.xyz,
                   .local=rgb(0),.z=p->normal_z.w,.rough=p->tint_rough.w,.id=p->id,.second=p->second};
    }
    if (err) break;
    if (!seen_min_rows || packet.rows<seen_min_rows) seen_min_rows=packet.rows;
    if (packet.rows>seen_max_rows) seen_max_rows=packet.rows;
    strips++;
    y+=packet.rows;
  }
  if (!err && split && e->glossy) e->has_glossy=true;
  if (!err && getenv("BLOODSHOT_GPU_INFO")) {
    size_t table=b->nodes.capacity+b->indices.capacity+b->vertices.capacity+b->atlas.capacity;
    size_t allocated=sc->tables.size+b->batch.size+b->objects.size+b->result.size+b->read.size+b->aux.size;
    const Volume *v=&b->volume;
    size_t volume=8ull*v->width*v->height*v->depth;
    fprintf(stderr,"trace: wgpu %ux%u, %u spp, %u strips, %u submits (rows %u..%u, spp %u..%u, peak %.1f ms), "
            "variant=%#llx, DI=%u grids=%u, buffers=%zu B, pages=%zu B, volume=%zu B, "
            "geometry write=%zu B, atlas write=%zu B\n",
            e->width,e->height,count,strips,submits,seen_min_rows,seen_max_rows,seen_min_spp,seen_max_spp,peak_ms,
            (unsigned long long)key,packet.di_fields,passes,allocated+(layout->paged ? 0 : table),layout->paged ? table : 0,volume,
            b->vertices.written+b->nodes.written+b->indices.written,b->atlas.written);
  }
  free(out);
  return err;
}
static atomic_flag fallback_noted=ATOMIC_FLAG_INIT;
static void note_cpu_fallback(const char *reason,const char *detail) {
  if (getenv("BLOODSHOT_GPU_INFO")) {
    if (detail && detail[0]) fprintf(stderr,"trace: CPU (%s: %s)\n",reason,detail);
    else fprintf(stderr,"trace: CPU (%s)\n",reason);
    return;
  }
  if (atomic_flag_test_and_set_explicit(&fallback_noted,memory_order_relaxed)) return;
  if (detail && detail[0])
    fprintf(stderr,"trace: falling back to CPU (%s: %s); set BLOODSHOT_TRACE=cpu to silence or BLOODSHOT_GPU_INFO=1 for details\n",
            reason,detail);
  else
    fprintf(stderr,"trace: falling back to CPU (%s); set BLOODSHOT_TRACE=cpu to silence or BLOODSHOT_GPU_INFO=1 for details\n",
            reason);
}
const char *pt_gpu(Scene *s,Exposure *e,bool *active) {
  const char *mode=getenv("BLOODSHOT_TRACE");
  *active=false;
  if (mode && !strcmp(mode,"cpu")) return NULL;
  bool force=mode && !strcmp(mode,"wgpu");
  if (mode && !force && strcmp(mode,"auto")) return "BLOODSHOT_TRACE must be auto, cpu or wgpu";
  unsigned strip=0,fixed=0;
  if (!setting("BLOODSHOT_STRIP_PIXELS",262144,&strip)) return "BLOODSHOT_STRIP_PIXELS must be 1 to 262144";
  if (!setting("BLOODSHOT_BATCH_SPP",1024,&fixed)) return "BLOODSHOT_BATCH_SPP must be 1 to 1024";
  Layout layout;
  const char *err=pt_layout(e,strip ? strip : 131072,&layout);
  if (err) {
    if (force) {
      if (getenv("BLOODSHOT_GPU_INFO")) fprintf(stderr,"trace: failed (%s)\n",err);
      return err;
    }
    note_cpu_fallback(err,NULL);
    return NULL;
  }
  Compute *g=bs_compute();
  if (!g->device || g->software) {
    if (!force) {
      if (!g->device) note_cpu_fallback("no hardware GPU adapter",g->error);
      else note_cpu_fallback("software adapter",g->adapter);
      return NULL;
    }
    if (!g->device) return g->error;
  }
  uint64_t key=capability(e);
  if (!s->device) s->device=calloc(1,sizeof(TraceBuffers));
  if (!s->device) return "cannot allocate wgpu path state";
  if (s->device->epoch!=g->epoch) pt_drop(s->device);
  s->device->epoch=g->epoch;
  if (layout.paged) key|=Paged;
  err=trace(g,s->device,key,e,&layout,strip,fixed);
  *active=!err;
  if (err) {
    // The failed work may have carried uploads that later frames would
    // take for resident. Pipelines are safe to keep.
    pt_drop(s->device);
    SharedCache *sc=cache_get(g->epoch);
    if (sc) bs_release(&sc->tables);
  }
  if (err && g->error[0]) {
    fprintf(stderr,"%s: %s\n",err,g->error);
    return g->error;
  }
  return err;
}
