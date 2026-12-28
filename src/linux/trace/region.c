#include "region.h"
#include <stdint.h>
#include "../../gpu/pathtrace_camera_abi.h"

// Same thread as the canvas state: a crop cannot reach another thread's frame.
static _Thread_local Region requested;

void bloodshot_pathtrace_region(uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
  requested=w && h ? (Region){x,y,w,h} : (Region){0};
}
Region pt_region(unsigned w,unsigned h) {
  Region r=requested;
  if (!r.w || r.x>=w || r.y>=h) return (Region){0,0,w,h};
  if (r.w>w-r.x) r.w=w-r.x;
  if (r.h>h-r.y) r.h=h-r.y;
  return r;
}
unsigned pt_filter_reach(const float *c) {
  unsigned passes=(unsigned)c[BS_CAM_DENOISE_PASSES];
  if (!passes) return 0;
  // Pass j taps two strides of 1<<j. The last pass can instead compare the 3x3
  // patches around taps two pixels away on a silhouette, reaching three pixels.
  unsigned last=2u<<(passes-1);
  return 2*((1u<<(passes-1))-1)+(last<3 ? 3 : last);
}
