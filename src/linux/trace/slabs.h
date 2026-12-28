// Slab entry and ordered descent for the binary trees.
#pragma once
#include "world.h"

// Same scalar root entry and degeneracy guards for both walks.
typedef struct {
  V o,inv;
  float start;
} Slabs;
static inline Slabs slabs(Ray r,float start) {
  V inv=1.f/((vabs(r.d)>1.e-30f) ? r.d : rgb(1.e-30f));
  return (Slabs){r.o,inv,start};
}
// Conservative slab exit factor (1 + 2*gamma(3), Ize 2013) so rounding at
// large ray distances never drops a box containing a hit triangle.
static const float SlabGuard=1.0000004f;
static inline float entry(Slabs r,const Node *n,float end) {
  V a=(load3(n->x)-r.o)*r.inv, b=(load3(n->y)-r.o)*r.inv;
  float near=hi(r.start,peak(vmin(a,b)));
  float far=lo(end,-peak(-vmax(a,b)));
  return near<=far*SlabGuard ? near : INFINITY;
}
typedef struct {
  unsigned node;
  float t;
} Visit;
static inline void descend(const Tree *tree,Slabs r,unsigned i,float t,Visit *stack,unsigned *top) {
  float a=entry(r,tree->nodes+i,t),b=entry(r,tree->nodes+i+1,t);
  if (a<b) {
    float tmp=a;
    a=b;
    b=tmp;
    i++;
  }
  if (a<=t) stack[(*top)++]=(Visit){i,a};
  if (b<=t) stack[(*top)++]=(Visit){i+(i&1 ? 1 : -1),b};
}
