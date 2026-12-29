// Private frame-dispatch and plate-render entry points (pt_raw, pt_render) for
// integrate.c. Included solely by src/linux/trace/integrate.c after pixels().
#pragma once

const char *pt_raw(Scene *s,Exposure *e) {
  bool dispatched=false;
  e->has_glossy=false;
  e->has_matte=false;
  e->has_groups=false;
  const char *err=pt_gpu(s,e,&dispatched);
  if (!err && !dispatched) {
    if (!(e->control&Generic)) pt_specialize(e->world);
    err=pt_bake(e);
    if (!err) err=pt_seed_di(e);
    const World *w=e->world;
    bool simple=!err && !(e->control&Generic) && w->c[BS_CAM_BOUNCES]==1 && !w->glass && !w->fire &&
                !e->di && !e->grid && !w->panes && !w->mediums && !w->stellar && !haze(w->c);
    if (!err) {
      bs_rows(e->height,simple ? direct_row : row,e);
      if (e->glossy) e->has_glossy=true;
      if (e->matte) e->has_matte=true;
      if (e->groups) e->has_groups=true;
    }
    free(e->di); e->di=NULL;
    free(e->grid); e->grid=NULL;
  }
  return err;
}
const char *pt_render(Scene *s,unsigned w,unsigned h,const float *backdrop,float *out) {
  if (!w || !h || (uint64_t)w*h>33554432 || !out) return "invalid Scene3D dimensions";
  // Match macOS bs_trace_oidn_enabled(): only literal "oidn" selects OIDN, and
  // it applies at denoise_passes == 0 as well as > 0.
  const char *denoise=getenv("BLOODSHOT_DENOISE");
  if (denoise && strcmp(denoise,"oidn")==0)
    return "BLOODSHOT_DENOISE=oidn is not supported on this platform (requires the Metal backend)";
  const float *c=s->packet;
  if (s->fire) {
    bool active=false;
    for (unsigned k=CameraWords;k<s->stride;k+=DrawWords)
      active|=c[k+BS_DRAW_KIND_SLOT]==BS_DRAW_PLUME;
    if (!active) pt_quench(s);
  }
  if (c[BS_CAM_HISTORY_COUNT] && backdrop) return "temporal exposures need the environment for background";
  World world;
  const char *error=pt_world(&world,s,c);
  size_t n=(size_t)w*h;
  Exposure e={.world=&world,.width=w,.height=h,.control=s->control,.backdrop=backdrop};
  V4 *tmp=NULL;
  PlateScratch *ps=NULL;
  bool owned=true;
  PtAov aov={0};
  if (!error) error=pt_aov_begin(&aov,(unsigned)c[BS_CAM_DENOISE_PASSES],w,h);
  if (error) goto done;
  bool need_denoise=c[BS_CAM_DENOISE_PASSES]!=0;
  bool filter_here=need_denoise && !c[BS_CAM_HISTORY_COUNT];
  bool need_guide=filter_here || s->reveal.mode || (aov.mask&PtAovGuides)!=0 || (c[BS_CAM_AIR_SIGMA_S]>0 && c[BS_CAM_AIR_BILATERAL]>0);
  bool need_media=(aov.mask&PtAovMedia)!=0;
  bool need_matte=(aov.mask&PtAovMatte)!=0;
  bool need_groups=(aov.mask&PtAovLightGroups)!=0;
  // Reprojection and diagnostic plates need every pixel.
  Region core=s->reveal.mode || c[BS_CAM_HISTORY_COUNT] || aov.mask ? (Region){0,0,w,h} : pt_region(w,h);
  e.roi=pt_grow(core,filter_here ? pt_filter_reach(c) : 0,w,h);
  if ((ps=plate_acquire(n))) {
    owned=false;
    void *po=plate_grow(ps->output,&ps->out_cap,sizeof(V4)*n);
    if (po) ps->output=po;
    e.output=po;
    if (need_guide) {
      void *pg=plate_grow(ps->guide,&ps->guide_cap,sizeof(Guide)*n);
      if (pg) ps->guide=pg;
      e.guide=pg;
    }
    if (need_denoise) {
      void *pg=plate_grow(ps->glossy,&ps->glossy_cap,sizeof(V4)*n);
      if (pg) ps->glossy=pg;
      e.glossy=pg;
      void *pt=plate_grow(ps->tmp,&ps->tmp_cap,sizeof(V4)*2*n);
      if (pt) ps->tmp=pt;
      tmp=pt;
    }
  } else {
    e.output=malloc(sizeof(V4)*n);
    if (need_guide) e.guide=malloc(sizeof(Guide)*n);
    if (need_denoise) { e.glossy=malloc(sizeof(V4)*n); tmp=malloc(sizeof(V4)*2*n); }
  }
  if (need_media) e.media=malloc(sizeof(PtMedia)*n);
  if (need_matte) e.matte=malloc(sizeof(V)*n);
  if (need_groups) e.groups=malloc(sizeof(PtLightGroups)*n);
  if (!e.output || (need_guide && !e.guide) || (need_media && !e.media) || (need_matte && !e.matte) || (need_groups && !e.groups) || (need_denoise && (!e.glossy || !tmp))) {
    error="Scene3D plate allocation failed"; goto done;
  }
  for (unsigned j=0;j<world.count+world.sphere_clouds;j++) {
    const Material *m=&world.objects[j].m;
    const BsMatExt *me=world.objects[j].ext;
    if (!m->finish.w && (m->film.w!=1 || m->emit.w || m->finish.x || m->base.w>0 || m->pbr.z!=0 ||
                         (me && me->present_bits))) { pt_init_ggx(); break; }
  }
  pt_init_samples();
  s->stellar=world.stellar && !c[BS_CAM_DENOISE_PASSES];
  e.lens=pt_lens(c,0);
  error=c[BS_CAM_HISTORY_COUNT] ? pt_temporal(s,&e,tmp) : pt_raw(s,&e);
  if (error) goto done;
  uint32_t tick=(uint32_t)c[BS_CAM_SAMPLE_TICK];
  if ((aov.mask&PtAovDefault) && (error=pt_aov_write(&aov,PtAovDefault,&e,tick))) goto done;
  if (filter_here) pt_filter(&e,tmp);
  if ((error=pt_photons(&e))) goto done;
  if ((error=pt_shafts(&e))) goto done;
  if ((aov.mask&(PtAovMedia|PtAovMatte|PtAovLightGroups)) && (error=pt_aov_write(&aov,PtAovMedia|PtAovMatte|PtAovLightGroups,&e,tick))) goto done;
  if (s->reveal.mode) pt_reveal_apply(&e,&s->reveal);
  if (!pt_covers(core,w,h)) memset(out,0,n*sizeof(V4));
  for (unsigned y=core.y;y<core.y+core.h;y++) for (unsigned x=core.x;x<core.x+core.w;x++) {
    size_t j=(size_t)y*w+x;
    V4 v=e.output[j];
    if (!finite3(v.xyz) || !isfinite(v.w)) { error="non-finite Scene3D sample"; goto done; }
    for (int k=0;k<4;k++)
      out[4*j+k]=bound(v[k],0,65000);
  }
done:
  free(e.media);
  free(e.matte);
  free(e.groups);
  if (ps) ps->busy=false;
  else if (owned) {
    free(e.output);
    free(e.glossy);
    free(e.guide);
    free(tmp);
  }
  pt_release(&world);
  return error;
}
