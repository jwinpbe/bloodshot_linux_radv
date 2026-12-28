// Single-pixel light attribution for `--pick x,y` on the CPU reference tracer.
#pragma once
#include "world.h"

// Output layout, shared with src/mac/shaders/pathtrace_pick.metal.inc.
enum { PickHeader=48, PickLight=16, PickLights=64, PickWords=PickHeader+PickLights*PickLight };
#pragma GCC visibility push(hidden)
// Explain pixel x, y of a w by h plate for the packet that pt_prepare last accepted.
const char *pt_pick(Scene *s,unsigned w,unsigned h,unsigned x,unsigned y,float *out,uint64_t len);
#pragma GCC visibility pop
