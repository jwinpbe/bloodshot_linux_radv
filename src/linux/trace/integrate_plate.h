// Private shading-normal, pixel-budget, and TLS plate-scratch helpers for
// integrate.c. Included solely by src/linux/trace/integrate.c.
#pragma once

static inline V valid_reflection(V ng,V v,V n) {
  V r=2*dot(v,n)*n-v;
  float rng=dot(r,ng),vng=hi(0,dot(v,ng)),thresh=lo(.08f,vng);
  if (rng>=thresh) return n;
  V proj=r-ng*rng;
  float plen=sqrtf(dot(proj,proj));
  V rn=plen>1.e-6f ? proj*(sqrtf(hi(0,1-thresh*thresh))/plen)+ng*thresh : ng;
  V h=v+rn;
  return dot(h,h)>1.e-8f ? unit(h) : ng;
}

// A lottery in sample zero cannot decide its own weight. Keep full
// paths for a vitreous first hit at either shoulder of a moving exposure
// (one central pinhole ray when static). Pilots never contribute colour.
static inline unsigned budget(const Exposure *e,unsigned x,unsigned y) {
  if (e->budget) return e->budget[y*e->width+x];
  const World *w=e->world;
  unsigned full=w->c[BS_CAM_SPP],cap=w->c[BS_CAM_OPAQUE_SPP];
  if (!cap || cap>=full) return full;
  if (w->alpha) pt_set_coverage_key(hash32(y*e->width+x+(uint32_t)w->c[BS_CAM_SAMPLE_TICK]*0x9e3779b9u));
  for (unsigned i=0;i<w->pilots;i++) {
    float t=w->pilots==1 ? .5f : .125f+i*.75f;
    Lens l=w->c[BS_CAM_CLOSE_TAN_HALF_FOV] ? pt_lens(w->c,t) : e->lens;
    Ray r={l.eye,unit(axis_ray(l,x+.5f,y+.5f,e->width,e->height))};
    Hit h=pt_hit(w,r,t,Primary,0,FLT_MAX);
    if (found(h) && w->objects[h.id].m.medium.w>1) return full;
  }
  return cap;
}

static inline V4 moment(V x) {
  V c=vmin(vmax(x,rgb(-1.e16f)),rgb(1.e16f));
  return (V4){x.x,x.y,x.z,dot(c,c)/3};
}

typedef struct {
  V4 *output,*glossy,*tmp;
  Guide *guide;
  size_t out_cap,glossy_cap,guide_cap,tmp_cap;
  bool busy;
} PlateScratch;
static pthread_key_t plate_key;
static pthread_once_t plate_once=PTHREAD_ONCE_INIT;
static bool plate_key_ok;
static void plate_drop(void *ptr) {
  PlateScratch *ps=ptr;
  if (!ps) return;
  free(ps->output);
  free(ps->glossy);
  free(ps->guide);
  free(ps->tmp);
  free(ps);
}
static void plate_init(void) { plate_key_ok=pthread_key_create(&plate_key,plate_drop)==0; }
static PlateScratch *plate_acquire(size_t n) {
  if (n>2097152) return NULL; // cap persistent TLS cache at ~2M pixels (1080p)
  pthread_once(&plate_once,plate_init);
  if (!plate_key_ok) return NULL;
  PlateScratch *ps=pthread_getspecific(plate_key);
  if (!ps) {
    ps=calloc(1,sizeof *ps);
    if (!ps || pthread_setspecific(plate_key,ps)!=0) { free(ps); return NULL; }
  }
  if (ps->busy) return NULL;
  ps->busy=true;
  return ps;
}
static void *plate_grow(void *cur,size_t *cap,size_t bytes) {
  if (*cap<bytes) {
    void *p=malloc(bytes);
    if (!p) return NULL;
    free(cur); *cap=bytes;
    return p;
  }
  return cur;
}

// Same thread as the canvas state: a crop cannot reach another thread's frame.
static _Thread_local Region requested;

void pt_set_region(uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
  requested=w && h ? (Region){x,y,w,h} : (Region){0};
}
static inline Region pt_region(unsigned w,unsigned h) {
  Region r=requested;
  if (!r.w || r.x>=w || r.y>=h) return (Region){0,0,w,h};
  if (r.w>w-r.x) r.w=w-r.x;
  if (r.h>h-r.y) r.h=h-r.y;
  return r;
}
static inline unsigned pt_filter_reach(const float *c) {
  unsigned passes=(unsigned)c[BS_CAM_DENOISE_PASSES];
  if (!passes) return 0;
  // Pass j taps two strides of 1<<j. The last pass can instead compare the 3x3
  // patches around taps two pixels away on a silhouette, reaching three pixels.
  unsigned last=2u<<(passes-1);
  return 2*((1u<<(passes-1))-1)+(last<3 ? 3 : last);
}
