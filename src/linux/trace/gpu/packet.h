#pragma once
#include "../../compute.h"
#include "../transport.h"
#include "../maps.h"

enum { PageWidth=8192, MaxPages=8192 };
typedef struct {
  Storage buffer;
  WGPUTexture texture;
  WGPUTextureView view;
  size_t capacity,written;
} Table;
typedef struct {
  WGPUTexture texture;
  WGPUTextureView view;
  WGPUSampler sampler;
  unsigned width,height,depth;
} Volume;
typedef struct TraceBuffers {
  Volume volume;
  Storage batch,objects,result,read,aux;
  Table nodes,indices,vertices,atlas;
  uint64_t epoch,bank_version,maps_version,spheres_version;
  int sky;
  uint32_t *roots;
  size_t node_count,index_count,pose_word;
} TraceBuffers;

// Exact counts include the cached prefix and each posed mesh instance.
// Keep the sizes on the host; no bounds decision depends on the driver.
typedef struct {
  size_t nodes,words,vertices,sky,texels;
  unsigned rows;
  bool paged;
} Layout;

// film.wgsl.inc. Every dispatch is its own submission, so all of them
// can use one uniform slot. generation names a strip and baked a probe
// bake; both are non-zero, exact in binary32 and new for every use.
typedef struct {
  float camera[CameraWords];
  uint32_t width,height,top,lights,origin,rows,first,end,sky,spheres,sw,sh,mode;
  float env_p;
  uint32_t backdrop,di_base,di_origin,di_rows,di_fields,cells,iteration,panes;
  uint32_t stellar,draws,orbit,count,coal,clusters;
  V4 domain;
  float map_pitch;
  uint32_t pilots,mists;
  float contact_range,contact_loss;
  float fog_sun_inscatter,fog_anisotropy;
  uint32_t generation;
  V4 fog0,fog1;
  uint32_t baked,left,columns,pad;
} Batch;
typedef struct {
  V4 nx,ny,nz;
  V4 tr_origin;
  uint32_t mesh,mask,span,light;
  Material m;
} DrawPacket;
typedef struct {
  V4 total,normal_z,tint_rough;
  uint32_t id,samples;
  float second,third;
  V4 worst,next;
  uint32_t stamp,done,pad[2];
} Pixel;
static_assert(sizeof(Batch)==528 && offsetof(Batch,sw)==360 && offsetof(Batch,backdrop)==376 && offsetof(Batch,domain)==432 && offsetof(Batch,generation)==476 && offsetof(Batch,fog0)==480 && offsetof(Batch,baked)==512 && offsetof(Batch,left)==516 && offsetof(Batch,columns)==520);
static_assert(sizeof(DrawPacket)==4*DrawWords+80 && sizeof(DrawPacket)==496 && sizeof(Pixel)==112 && offsetof(Pixel,stamp)==96);
#pragma GCC visibility push(hidden)
bool pt_reserve(Compute *g,Table *table,bool paged,size_t bytes);
void pt_write(Compute *g,Table *table,size_t offset,const void *data,size_t bytes);
size_t pt_clusters(const World *w,Batch *batch);
const char *pt_volume(Compute *g,TraceBuffers *b,const World *w,Batch *packet,Extras *extra);
size_t pt_tile(const Exposure *e,Batch *batch);
const char *pt_layout(const Exposure *e,unsigned pixels,Layout *plan);
void pt_drop(TraceBuffers *b);
const char *pt_pack(Compute *gpu,TraceBuffers *b,const World *w,const Layout *plan,Batch *batch);
#pragma GCC visibility pop
