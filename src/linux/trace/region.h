// Physical-pixel trace scissor. Projection, Sobol keys and reservoir seeds stay
// addressed by the full frame, so a cropped pixel has the bits of a whole one.
#pragma once
#include <stdbool.h>

typedef struct { unsigned x,y,w,h; } Region;
static inline Region pt_grow(Region r,unsigned pad,unsigned w,unsigned h) {
  unsigned x=r.x>pad ? r.x-pad : 0,y=r.y>pad ? r.y-pad : 0;
  unsigned right=r.x+r.w+pad,bottom=r.y+r.h+pad;
  return (Region){x,y,(right<w ? right : w)-x,(bottom<h ? bottom : h)-y};
}
static inline bool pt_covers(Region r,unsigned w,unsigned h) { return r.w==w && r.h==h; }
static inline bool pt_has_row(Region r,unsigned y) { return y>=r.y && y-r.y<r.h; }
#pragma GCC visibility push(hidden)
// The requested rectangle clipped to a w by h plate, or the whole plate.
Region pt_region(unsigned w,unsigned h);
// Pixels the spatial denoiser reads beyond the rectangle it has to finish.
unsigned pt_filter_reach(const float *camera);
#pragma GCC visibility pop
