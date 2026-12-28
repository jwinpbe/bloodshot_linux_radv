// Which light made this pixel? One central ray at mid-shutter, split by source.
// Smooth glass passes attribution through: each interface forks into its mirror and
// transmitted ray, and a lamp or sky found along that chain is a specular share of
// that source. The first opaque surface is lit by every lamp, the dome and BSDF
// rays (MIS); its diffuse, gloss and coat shares go to the source that sent them.
// Emissive meshes and one further bounce are `indirect`. MIS and the rule for lamps seen
// through glass are path()'s in integrate.c, so shares sum to its pixel. Each lamp is weighed
// at its own power pmf, with or without the light tree, which moves noise and not the mean.
//
// Not attributed: flame, fog, mist or air in-scatter, caustic photons,
// probe grid, contact shadows, subsurface blur, pane dust glow and ripple. A pinhole stands for
// the pupil; lamps past the 64th are only counted. Air and soot do attenuate every
// ray here. Dispersive glass bends at its d-line index. Woven yarn and crevice AO are
// drawn at random per path, so the camera's surface averages many draws of them.
// Nested dielectrics and rough glass are refused: these interfaces are smooth and unordered.
#include "pick.h"
#include "air.h"
#include "mat_ext.h"
#include "print.h"
#include "reservoir.h"
#include "stellar.h"

enum { LampSamples=64, DomeSamples=256, LobeSamples=1024, Variants=1024, Thin=256, Crossings=96 };
typedef struct {
  V part[3]; // diffuse, gloss and coat radiance
  float open,seen;
  unsigned tested,clear;
  bool reached;
} Share;
typedef struct {
  const World *w;
  World solo,dome,air; // one lamp, the image dome, or the constant sky alone
  Share lamps[PickLights],sky;
  V indirect;
  uint32_t ids[PickLights];
  unsigned slots,limit,seed,tick;
  float time;
  Axes film;
} Pick;
// Camera beams carry their weight in part[1]. A scattered beam keeps the lobe that
// sent it, and its density until a smooth interface makes the path a delta one.
typedef struct {
  Ray r;
  V part[3];
  const Material *inside;
  float start,pdf,width,spread,walked,last_dist; // walked: straight path through panes; last_dist: clear-shadow MIS
  uint32_t mask;
  unsigned depth;
  bool camera,mirror,receiver,caustic;
} Beam;

static float roll(Pick *p) { return uniform(p->seed+0x9e3779b9u*++p->tick); }
static V whole(const Beam *b) { return b->part[0]+b->part[1]+b->part[2]; }
static void scale(Beam *b,V k) { for (int j=0;j<3;j++) b->part[j]*=k; }
static void deposit(V part[3],const Beam *b,V light,const Material *m) {
  float gloss=m ? pt_lamp_specular_scale(m) : 1,matte=m ? pt_lamp_diffuse_scale(m) : 1;
  float first=b->mirror ? gloss : matte;
  part[0]+=b->part[0]*light*first;
  part[1]+=b->part[1]*light*(b->camera ? first : gloss);
  part[2]+=b->part[2]*light*gloss;
}
static void glow(Pick *p,const Beam *b,V light,const Material *m) {
  V part[3]={rgb(0),rgb(0),rgb(0)};
  deposit(part,b,light,m);
  p->indirect+=part[0]+part[1]+part[2];
}
static Share *share(Pick *p,uint32_t id) {
  for (unsigned j=0;j<p->slots;j++) if (p->ids[j]==id) return p->lamps+j;
  return NULL;
}
// The coat is the only term that boost scales, so its absence isolates the lobe.
static float split(const Lobes *l,V d,float gloss,V out[3]) {
  Response r=pt_eval(l,d);
  Lobes bare=*l;
  bare.coat_boost=rgb(0);
  V base=l->coat>0 ? pt_eval(&bare,d).spec : r.spec;
  out[0]=r.diffuse; out[1]=base*gloss; out[2]=(r.spec-base)*gloss;
  return r.pdf;
}
// A beam that ends on a lamp or leaves the scene.
static void arrive(Pick *p,const Beam *b,Hit h) {
  const World *w=p->w;
  V d=b->r.d;
  if (!found(h)) {
    if (b->depth<p->limit) deposit(p->sky.part,b,pt_escaped(&p->air,d,0,NULL,NULL,rgb(0)),NULL);
    if (w->dome) deposit(p->sky.part,b,pt_escaped_direct(&p->dome,d,b->pdf,NULL,rgb(0)),NULL);
    for (unsigned j=0;j<p->slots;j++) {
      const Object *o=w->objects+p->ids[j];
      if (o->m.finish.w!=BS_DRAW_DIRECTIONAL || !o->pmf) continue;
      p->solo.lights=p->ids+j;
      V light=pt_escaped_direct(&p->solo,d,b->pdf,NULL,rgb(0));
      if (peak(light)>0) { deposit(p->lamps[j].part,b,light,NULL); p->lamps[j].reached=true; }
    }
    return;
  }
  const Object *o=w->objects+h.id;
  const Material *m=&o->m;
  Share *to=share(p,h.id);
  if (!to || !o->pmf) return;
  // Shadow rays or photons already own what this lamp sends through the glass.
  if (b->receiver && b->caustic && !b->inside &&
      ((m->finish.w==BS_DRAW_SPOT && m->lamp.z && w->c[BS_CAM_PHOTONS]) || pt_clear_shadow(w))) return;
  V light=pt_emitted(w,o,b->r.o+h.t*d,-d);
  Ray lr=b->last_dist>0 ? (Ray){b->r.o-b->r.d*b->last_dist,b->r.d} : b->r;
  float density=pt_light_pdf(&p->solo,o,lr,b->last_dist>0 ? h.t+b->last_dist : h.t,rgb(0),rgb(0));
  if (m->finish.w==BS_DRAW_STAR) {
    density=(1-w->env_p)*o->pmf/hi(1.e-20f,TAU*cap_height(m,m->origin.xyz-b->r.o));
    light*=pt_coronal_T(m,b->r,h.t,p->seed)*(b->depth ? 1 : m->base.x);
  }
  if (b->pdf>0) light*=mis(b->pdf,density);
  if (peak(light)>0) { deposit(to->part,b,light,m); to->reached=true; }
}
// Next-event estimation of one source at the surface the camera sees.
static void illuminate(Pick *p,const Beam *b,const Surface *s,const Lobes *l,const World *w,Share *to,
                       unsigned count,bool last) {
  float select=w->light_count ? 1 : 0; // above or below env_p: the lamp or the dome
  float pick=select ? (1-w->env_p)*w->objects[*w->lights].pmf : w->env_p;
  Net n={hash32(p->seed+0x9e3779b9u*++p->tick),0,false};
  for (;n.sample<count;n.sample++) {
    float a=draw(n,0),c=draw(n,1);
    V at=l->fiber ? s->p : offset(s->p,s->geometric);
    Source light=pt_propose(w,at,a,c,select,last);
    if (l->through && dot(l->frame.z,light.direction)<0) {
      at=offset(s->p,-s->geometric);
      light=pt_propose(w,at,a,c,select,last);
    }
    float density=light.pdf/pick;
    if (!(density>0) || peak(light.radiance)<=0) continue;
    if (l->fiber) at=pt_fiber_origin(s,light.direction);
    V f[3];
    float pdf=split(l,light.direction,light.specular_scale,f);
    V raw=b->part[1]*light.radiance/(density*count);
    float open=lum(raw*(f[0]+f[1]+f[2]));
    if (!(open>0)) continue;
    // Past an ignored shadow_group, pt_connect lifts the MIS weight k in flux-diff to one.
    // diff keeps k, so it still measures the transmittance.
    float k=last || light.delta ? 1 : hi(2.e-12f,mis(light.pdf,pdf));
    V plain,sum=pt_connect(p->w,(Candidate){.origin=at,.dir=light.direction,.flux=rgb(2*k),.diff=rgb(k),
                                            .distance=light.length,.star=light.star,.ignore=light.ignore,.mis_w=k},
                           1,p->time,n.seed+n.sample*53,s,l,&plain);
    float seen=sat(lum(plain)/k);
    to->open+=open; to->seen+=seen; to->tested++;
    to->clear+=seen>1.e-4f;
    raw*=sum-plain;
    for (int j=0;j<3;j++) to->part[j]+=raw*f[j];
  }
}
static void walk(Pick *p,Beam b);
static void scatter(Pick *p,const Beam *b,const Surface *s,const Lobes *l,unsigned count) {
  const World *w=p->w;
  Net n={hash32(p->seed+0x9e3779b9u*++p->tick),0,false};
  for (;n.sample<count;n.sample++) {
    float z=draw(n,2);
    V d=pt_scatter(l,draw(n,0),draw(n,1),z);
    V normal=l->coat>0 && z<l->pc ? s->coat_frame.z : s->frame.z;
    bool back=dot(d,normal)<0 || (!l->fiber && !l->through && dot(d,s->geometric)<=0);
    if (back && !l->fiber && (!l->through || z<l->ps+l->pc)) continue;
    V f[3];
    Beam c={.mask=reflection_mask(l->m),.depth=b->depth+1,.receiver=!b->depth,.width=b->width};
    c.pdf=split(l,d,1,f);
    if (!(c.pdf>1.e-9f)) continue;
    for (int j=0;j<3;j++) c.part[j]=b->part[1]*f[j]/(c.pdf*count);
    c.spread=hi(b->spread,.32f*(z<l->pc ? l->gloss : z<l->ps+l->pc ? sq(s->rough) : 1));
    if (l->fiber) {
      c.r=(Ray){pt_fiber_origin(s,d),d};
      c.start=pt_fiber_exit(w,s,l->m,c.r,p->time,FLT_MAX,c.mask);
    } else c.r=(Ray){offset(s->p,back ? -s->geometric : s->geometric),d};
    walk(p,c);
  }
}
// `thin` divides the sample counts of a surface that is drawn many times.
static void shade(Pick *p,const Beam *b,const Surface *s,const Material *m,unsigned thin) {
  const World *w=p->w;
  Lobes l=pt_finish(m,s,-b->r.d);
  if (!b->camera) {
    Net n={hash32(p->seed+0x9e3779b9u*++p->tick),0,true};
    p->indirect+=whole(b)*pt_direct(w,s,&l,p->time,n,b->depth,true,NULL,NULL);
    return;
  }
  bool last=b->depth+1==p->limit && !(b->depth && l.ps+l.pc>0);
  for (unsigned j=0;j<p->slots;j++) {
    const Material *lamp=&w->objects[p->ids[j]].m;
    if (!w->objects[p->ids[j]].pmf) continue;
    bool point=(lamp->finish.w==BS_DRAW_POINT_LIGHT && !(lamp->lamp.z>0)) ||
               (lamp->finish.w==BS_DRAW_DIRECTIONAL && lamp->cone.x>=1);
    p->solo.lights=p->ids+j;
    // A casing the lamp ignores hides it from scatter(), which leaves this estimate all of the noise.
    unsigned count=point ? 1 : pt_lamp_ignore(lamp) ? LobeSamples : LampSamples;
    illuminate(p,b,s,&l,&p->solo,p->lamps+j,count>thin ? count/thin : 1,last);
  }
  if (w->dome) illuminate(p,b,s,&l,&p->dome,&p->sky,DomeSamples/thin,last);
  if (!last) scatter(p,b,s,&l,LobeSamples/thin);
}
// path() draws these per vertex, so one Surface cannot stand for the pixel.
static bool woven(const Object *o) { return o->ext && o->ext->weave_warp; }
static bool creviced(const Object *o,const Beam *b,const Surface *s) {
  return o->ext && (o->ext->weather_flags&BS_WEATHER_AO) && b->depth<2 && o->m.medium.w<=1 && s->strand.y==0;
}
static Surface draw_surface(Pick *p,const Beam *b,Hit h,const Surface *mean,Axes frame,bool first,float yarn) {
  const World *w=p->w;
  const Object *o=w->objects+h.id;
  Surface s=*mean;
  if (woven(o)) {
    s=pt_surface_yarn(w,h,b->r,p->time,b->width,frame,first,b->depth<2,yarn);
    pt_face_view(&o->m,&s,-b->r.d);
  }
  if (creviced(o,b,&s))
    pt_weather_ao(w,o->ext,&s,p->time,(Net){hash32(p->seed+0x9e3779b9u*++p->tick),0,false},0,b->depth);
  return s;
}
// Cross both broad faces of a pane at once, as pt_panes does: light that passes keeps its
// direction and so its density. Returns false at a cut edge or from inside the glass.
static bool cross_plate(Pick *p,Beam *b,Hit h) {
  const Object *o=p->w->objects+h.id;
  const Material *m=&o->m;
  V d=b->r.d,at=b->r.o+h.t*d,normal=m->z.xyz;
  if (dot(d,normal)>=0 || m->cone.y<=0) return false;
  float inv=1/m->medium.w,ci=sat(-dot(normal,d)),ct;
  V rho=rgb(fresnel(ci,inv,&ct));
  if (m->film.x && ct>0) rho=pt_film(m,ci);
  V mirror=reflect(d,normal),through=inv*d+(inv*ci-ct)*normal;
  float leg=m->cone.x/hi(1.e-6f,ct);
  V rear=at+leg*through,back=rear+leg*reflect(through,normal);
  if (!pt_on_face(o,rear) || !pt_on_face(o,back)) return false;
  if (m->lamp.x>0) scale(b,rgb(pt_clean(p->w,o,at,ci,b->width)));
  V beer=exp3(-m->medium.xyz*leg),pass=(1-rho)*(1-rho)*beer;
  // The front mirror, the rear face's ghost, the pass, and the tail still inside the glass.
  V part[4]={rho,pass*rho*beer,pass,(1-rho)*rho*rho*beer*beer};
  Ray ray[4]={{offset(at,normal),mirror},{offset(back,normal),mirror},{offset(rear,-normal),d},
              {offset(back,-normal),through}};
  static const float legs[4]={0,2,1,2};
  Beam way[4];
  float total=0;
  for (int j=0;j<4;j++) {
    way[j]=*b;
    way[j].r=ray[j];
    way[j].start=0;
    way[j].walked=b->walked+legs[j]*leg*inv;
    if (j<2) { way[j].mask=Indirect; way[j].mirror=true; way[j].pdf=0; }
    total+=peak(part[j]);
  }
  if (b->camera && peak(b->part[1])>=1.f/64) {
    for (int j=0;j<4;j++) if (j!=2 && peak(part[j])>0) { scale(way+j,part[j]); walk(p,way[j]); }
    *b=way[2];
    scale(b,part[2]);
    return true;
  }
  float point=roll(p)*total;
  int j=0;
  while (j<3 && point>=peak(part[j])) point-=peak(part[j++]);
  if (!(peak(part[j])>0)) j=2;
  *b=way[j];
  scale(b,part[j]*(total/hi(1.e-20f,peak(part[j]))));
  return true;
}
// Fork a smooth interface. Returns false when the beam has no energy left.
static bool cross_glass(Pick *p,Beam *b,Hit h,const Surface *s,float ior,float specular) {
  const Object *o=p->w->objects+h.id;
  const Material *m=&o->m;
  V d=b->r.d,at=s->p,normal=s->geometric,mirror,through=d,R,T;
  Beam turn=*b;
  if (m->finish.w==BS_DRAW_INSTANCE && m->media.w>0) {
    float ci=sat(fabsf(dot(d,s->frame.z))),ct;
    float bare=fresnel(ci,1/ior,&ct);
    R=(m->film.x>0 ? pt_film(m,ci) : rgb(bare))*sat(specular);
    V beer=exp3(-m->medium.xyz*(m->media.w/hi(ct,.1f)));
    V omR=rgb(1)-R;
    V tail=vmax(rgb(1)-(R*R)*(beer*beer),rgb(1.e-6f));
    R=R+(omR*omR*R)*(beer*beer)/tail;
    T=(omR*omR)*beer/tail;
    mirror=reflect(d,s->frame.z);
  } else {
    bool pane=m->finish.w==BS_DRAW_PANE,entry=pane ? dot(d,m->z.xyz)<0 : s->front;
    V axis=pane ? (entry ? m->z.xyz : -m->z.xyz) : s->frame.z;
    if (pane) normal=axis;
    float eta=entry ? 1/ior : ior,ci=sat(-dot(axis,d)),ct;
    float f=fresnel(ci,eta,&ct);
    R=ct>0 && m->film.x>0 ? pt_film(m,entry ? ci : ct) : rgb(f);
    if (pane && entry && m->lamp.x>0) scale(b,rgb(pt_clean(p->w,o,at,ci,b->width)));
    if (pane && !entry) scale(b,exp3(-m->medium.xyz*h.t));
    turn=*b;
    mirror=reflect(d,axis);
    T=ct>0 ? 1-R : rgb(0);
    if (ct>0) through=unit(eta*d+(eta*ci-ct)*axis);
    if (!pane) b->inside=entry ? m : NULL;
  }
  bool plate=m->finish.w==BS_DRAW_PANE;
  bool thin_wall=m->finish.w==BS_DRAW_INSTANCE && m->media.w>0;
  bool cs=thin_wall && ((((uint32_t)m->origin.w&BS_DRAW_TRANSPARENT_SHADOWS_BIT)!=0u) ||
                        (pt_clear_shadow(p->w) && m->optic.z==0));
  turn.r=(Ray){offset(at,normal),mirror};
  turn.mask=plate ? Indirect : reflection_mask(m);
  turn.mirror=true;
  b->r=(Ray){offset(at,-normal),through};
  turn.pdf=0;
  turn.last_dist=0;
  if (cs && b->pdf>0) b->last_dist+=h.t;
  else { b->pdf=0; b->last_dist=0; }
  b->start=turn.start=0;
  if (!plate) { turn.depth=++b->depth; turn.receiver=false; if (!cs) b->caustic=true; }
  float r=peak(R),t=peak(T);
  // Follow both while they matter, then let one stand for the pair without bias.
  if (b->camera && r>0 && t>0 && peak(b->part[1])>=1.f/64) {
    scale(&turn,R); scale(b,T);
    walk(p,turn);
    return true;
  }
  if (!(r+t>0)) return false;
  float chance=r/(r+t);
  if (roll(p)<chance) { *b=turn; scale(b,R/chance); }
  else scale(b,T/(1-chance));
  return true;
}
static float masked(const World *w,const Object *o,const Surface *s,unsigned slot,float v) {
  return o->ext->present_bits&(1u<<slot) ? pt_mask_apply1(w->maps,o->ext->slots[slot],v,s->mask) : v;
}
static void walk(Pick *p,Beam b) {
  const World *w=p->w;
  const float *c=w->c;
  for (unsigned step=0;step<Crossings && b.depth<=p->limit && peak(whole(&b))>0;step++) {
    Hit h=pt_hit(w,b.r,p->time,b.mask,b.start,FLT_MAX);
    if (b.inside) {
      const Material *in=b.inside;
      V sigma=in->medium.xyz+in->scatter.xyz+in->optic.w,beer=exp3(-sigma*h.t);
      if (found(h) && peak(in->emit.xyz)>0 && !in->pbr.y)
        glow(p,&b,in->emit.xyz*((sigma>1.e-6f) ? (1-beer)/vmax(sigma,rgb(1.e-6f)) : rgb(h.t)),NULL);
      scale(&b,beer);
    } else if (haze(c)) scale(&b,rgb(pt_air(c,b.r.o,b.r.d,h.t,p->seed+ ++p->tick)));
    if (!found(h) || w->objects[h.id].m.finish.w!=BS_DRAW_PANE) { // densities span the whole way
      b.r.o-=b.walked*b.r.d;
      h.t+=b.walked;
      b.width-=b.spread*b.walked;
      b.walked=0;
    }
    if (!found(h) || w->objects[h.id].m.finish.w>0) { arrive(p,&b,h); return; }
    const Object *o=w->objects+h.id;
    const Material *m=&o->m;
    bool terminal=b.depth==p->limit;
    if (!terminal && m->medium.w<=1 && !m->pbr.y && peak(m->emit.xyz)>0) {
      glow(p,&b,pt_emitted(w,o,b.r.o+h.t*b.r.d,-b.r.d),m);
      return;
    }
    if (terminal) return;
    b.width+=b.spread*h.t;
    bool first=!step && b.camera && !b.mirror;
    Axes frame=first ? p->film : basis(b.r.d);
    Surface s=pt_surface(w,h,b.r,p->time,b.width,frame,first,b.depth<2);
    pt_face_view(m,&s,-b.r.d);
    if (m->pbr.y || o->canopy) {
      if (m->finish.w!=BS_DRAW_BOUNCE_CARD || !pt_studio_backface(m,-b.r.d)) glow(p,&b,s.emission,m);
      if (m->finish.w==BS_DRAW_BOUNCE_CARD) return;
    }
    if (m->finish.w==BS_DRAW_PANE) {
      b.walked+=h.t;
      if (!cross_plate(p,&b,h) && !cross_glass(p,&b,h,&s,m->medium.w,0)) return;
      continue;
    }
    b.walked=0;
    unsigned draws=!woven(o) && !creviced(o,&b,&s) ? 1 : b.camera ? Variants : 1;
    if (!b.depth && m->finish.w==BS_DRAW_INSTANCE && m->lamp.x>0) {
      for (unsigned j=0;j<draws;j++) {
        Surface t=draw_surface(p,&b,h,&s,frame,first,(j+roll(p))/draws);
        V ink=m->cone.xyz;
        if (m->maps.x) ink*=t.base/vmax(m->base.xyz,rgb(1.e-5f));
        glow(p,&b,negative(ink)*(m->lamp.x/(draws*hi(1.e-5f,c[BS_CAM_EXPOSURE]))),NULL);
      }
      if (m->lamp.x>=1) return;
      scale(&b,rgb(1-m->lamp.x));
    }
    float clear=0,ior=m->medium.w,specular=m->surface.z;
    if (ior>1) {
      clear=m->lamp.w;
      if (m->finish.w==BS_DRAW_INSTANCE && o->ext) {
        clear=masked(w,o,&s,BS_MAT_EXT_TRANSMISSION,clear);
        ior=hi(1.0001f,masked(w,o,&s,BS_MAT_EXT_IOR,ior));
        specular=masked(w,o,&s,BS_MAT_EXT_SPECULAR_WEIGHT,specular);
      }
      clear=b.inside ? 1 : sat(clear);
    }
    if (clear>0) {
      if (clear<1) {
        Beam body=b;
        scale(&body,rgb((1-clear)/draws));
        for (unsigned j=0;j<draws;j++) {
          Surface t=draw_surface(p,&b,h,&s,frame,first,(j+roll(p))/draws);
          shade(p,&body,&t,m,draws>1 ? Thin : 1);
        }
        scale(&b,rgb(clear));
      }
      if (!cross_glass(p,&b,h,&s,ior,specular)) return;
      continue;
    }
    if (s.water>0) {
      V film=m->scatter.w ? s.coat_frame.z : s.geometric;
      float ct,wet=s.water*fresnel(-dot(b.r.d,film),1/1.333f,&ct);
      if (b.camera) {
        Beam pool=b;
        scale(&pool,rgb(wet));
        pool.r=(Ray){offset(s.p,s.geometric),reflect(b.r.d,film)};
        pool.mask=reflection_mask(m); pool.start=0; pool.mirror=true; pool.depth++;
        walk(p,pool);
      }
      scale(&b,rgb(1-wet));
    }
    Beam body=b;
    scale(&body,rgb(1.f/draws));
    for (unsigned j=0;j<draws;j++) {
      Surface t=draw_surface(p,&b,h,&s,frame,first,(j+roll(p))/draws);
      shade(p,&body,&t,m,draws>1 ? Thin : 1);
    }
    return;
  }
}
static float bits(uint32_t x) { float f; memcpy(&f,&x,4); return f; }
static void put(float *out,V v) { out[0]=v.x; out[1]=v.y; out[2]=v.z; }
// Motion changes the pose but not the identity: bs_material_id in pathtrace_material_mac.m.
static uint32_t material_id(const Material *m) {
  uint32_t key=2166136261u;
  for (unsigned i=0;i<DrawWords;i++) {
    if (i<16 && i%4!=3) continue;
    if (i>=BS_DRAW_CLOSE_OFFSET && i<BS_DRAW_CLOSE_OFFSET+16 && i!=BS_DRAW_CLOSE_OFFSET+7 &&
        !(i==BS_DRAW_CLOSE_OFFSET+11 && m->values[i]>0)) continue;
    uint32_t word;
    memcpy(&word,m->values+i,4);
    key=(key^word)*16777619u;
  }
  return key;
}
static void describe(const Pick *p,Ray r,Hit h,const Surface *s,float *out) {
  const World *w=p->w;
  const Object *o=w->objects+h.id;
  const Material *m=&o->m;
  V d=r.d,turned=unit(reflect(d,s->frame.z));
  Lobes l=pt_finish(m,s,-d);
  Ray up={l.fiber ? s->p : offset(s->p,s->geometric),turned};
  Hit q=pt_hit(w,up,p->time,reflection_mask(m),0,FLT_MAX);
  out[0]=1;
  put(out+1,s->p); put(out+4,s->frame.z); put(out+7,s->geometric);
  out[10]=h.t; out[11]=bits(h.id); out[12]=bits(o->mesh); out[13]=bits(material_id(m));
  const Mesh *mesh=o->canopy ? o->canopy : w->bank->meshes+o->mesh;
  const uint32_t *index=w->bank->indices+mesh->span.index+3*h.tri;
  const float *v=mesh->posed ? mesh->posed : w->bank->vertices+8*mesh->span.start;
  for (int k=0;k<2;k++) {
    float a=v[8*index[0]+6+k],b=v[8*index[1]+6+k],c=v[8*index[2]+6+k];
    out[14+k]=a+h.u*(b-a)+h.v*(c-a);
  }
  put(out+16,s->base);
  out[19]=s->rough; out[20]=s->metal; out[21]=l.coat; out[22]=s->coat_rough;
  put(out+26,turned);
  if (found(q)) {
    const Material *z=&w->objects[q.id].m;
    bool lamp=z->finish.w>0;
    out[34]=bits(q.id);
    out[35]=bits(1u|(lamp ? 2u : 0)|(lamp || (z->medium.w<=1 && peak(z->emit.xyz)>0) ? 4u : 0));
    out[36]=q.t;
  }
  out[46]=!found(q);
  for (unsigned j=0;j<p->slots;j++) {
    const Material *lamp=&w->objects[p->ids[j]].m;
    float *slot=out+PickHeader+j*PickLight;
    bool sun=lamp->finish.w==BS_DRAW_DIRECTIONAL;
    V to=sun ? -lamp->z.xyz : lamp->origin.xyz-s->p;
    bool mirrored=sun ? !found(q) && lamp->cone.x<1 && dot(turned,to)>=lamp->cone.x : q.id==p->ids[j];
    slot[0]=bits(j); slot[1]=bits(p->ids[j]); slot[2]=bits((uint32_t)lamp->finish.w); slot[3]=bits(mirrored);
    slot[4]=dot(to,to)>1.e-16f ? acosf(bound(dot(turned,unit(to)),-1,1))/RAD : 180;
  }
}
static const char *report(const Pick *p,float gain,float *out) {
  for (unsigned j=0;j<p->slots;j++) {
    const Share *q=p->lamps+j;
    float *slot=out+PickHeader+j*PickLight;
    uint32_t flags;
    memcpy(&flags,slot+3,4);
    bool lit=q->clear || q->reached;
    if (q->tested && !lit) flags|=2;
    if (lit && q->tested>q->clear) flags|=4;
    slot[3]=bits(flags);
    for (int k=0;k<3;k++) put(slot+5+3*k,q->part[k]*gain);
    slot[14]=q->open*gain;
    slot[15]=q->tested ? q->seen/q->tested : 0;
    for (int k=4;k<PickLight;k++) if (!isfinite(slot[k])) return "non-finite Scene3D pick";
  }
  put(out+37,p->sky.part[0]*gain);
  put(out+40,(p->sky.part[1]+p->sky.part[2])*gain);
  put(out+43,p->indirect*gain);
  for (int k=37;k<46;k++) if (!isfinite(out[k])) return "non-finite Scene3D pick";
  return NULL;
}
// Interfaces here fork into one mirror and one transmitted ray, without a priority stack.
static const char *refusal(const World *w) {
  if (w->mediums) return "--pick cannot attribute Medium3D volumes";
  if (w->alpha) return "--pick cannot attribute Material3D.alpha_map";
  if (w->holdout) return "--pick cannot attribute Material3D.holdout";
  if (w->nested_prio) return "--pick cannot attribute light through nested Material3D.dielectric_priority";
  for (uint32_t j=0;j<w->count;j++) {
    const Material *m=&w->objects[j].m;
    if (m->finish.w!=BS_DRAW_INSTANCE || m->medium.w<=1 || m->media.w>0) continue;
    const BsMatExt *x=w->objects[j].ext;
    bool clear=m->lamp.w>0 || (x && x->slots[BS_MAT_EXT_TRANSMISSION]&BS_MASK_REPLACE_BIT);
    bool rough=m->lamp.y>.01f || (x && x->slots[BS_MAT_EXT_TRANSMISSION_ROUGHNESS]&BS_MASK_REPLACE_BIT);
    if (clear && rough) return "--pick cannot attribute light through Material3D.transmission_roughness glass";
  }
  return NULL;
}
const char *pt_pick(Scene *scene,unsigned w,unsigned h,unsigned x,unsigned y,float *out,uint64_t len) {
  if (!out || len<PickWords || !w || !h || x>=w || y>=h) return "invalid Scene3D pick bounds or output buffer";
  memset(out,0,PickWords*sizeof(float));
  const float *c=scene->packet;
  World world;
  const char *err=pt_world(&world,scene,c);
  if (!err) err=refusal(&world);
  if (err) { pt_release(&world); return err; }
  pt_init_ggx();
  pt_init_samples();
  Pick p={.w=&world,.solo=world,.dome=world,.air=world,.limit=(unsigned)c[BS_CAM_BOUNCES],
          .seed=hash32(y*w+x)^0x51a7e1du,.time=.5f};
  p.solo.dome=NULL; p.solo.light_count=1;
  p.dome.light_count=0;
  p.air.dome=NULL; p.air.light_count=0;
  // One lamp at a time needs no selection tree: both strategies use its power pmf.
  p.solo.light_tree=p.dome.light_tree=p.air.light_tree=NULL;
  // World lists only emitting lamps. Report a dark one too: it may be the reason this pixel is black.
  unsigned lamps=0;
  for (uint32_t j=0;j<world.count;j++) {
    if (!(world.objects[j].m.finish.w>0)) continue;
    if (lamps++<PickLights) p.ids[p.slots++]=j;
  }
  Lens lens=pt_lens(c,p.time);
  p.film=(Axes){lens.right,lens.up,lens.fwd};
  Beam b={.r={lens.eye,unit(axis_ray(lens,x+.5f,y+.5f,w,h))},.part={rgb(0),rgb(1),rgb(0)},
          .mask=Primary,.spread=2*lens.slope/h,.camera=true};
  put(out+23,-b.r.d); put(out+29,lens.eye);
  out[34]=bits(UINT32_MAX);
  out[47]=c[BS_CAM_EXPOSURE];
  Hit hit=pt_hit(&world,b.r,p.time,Primary,0,FLT_MAX);
  if (found(hit)) {
    out[32]=bits(lamps); out[33]=bits(p.slots);
    Surface s=pt_surface(&world,hit,b.r,p.time,b.spread*hit.t,p.film,true,true);
    pt_face_view(&world.objects[hit.id].m,&s,-b.r.d);
    describe(&p,b.r,hit,&s,out);
    walk(&p,b);
    err=report(&p,out[47]>0 ? out[47] : 1,out);
  }
  pt_release(&world);
  return err;
}
