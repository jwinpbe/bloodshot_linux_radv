// Multi-mesh DynamicMesh3D pose overlay (based on lolwierd/bloodshot@ea172a7, MIT).
// Stream layout mirrors patch_table in src/mac/pathtrace_dyn.h:
// [magic, records, flags, 0], then [mesh, vertices, poses, 0, payload] per record.
#pragma once

static const char *overlay_dynamic(Bank *b,Input in,const Patch *pose) {
  const float *d=pose->data;
  uint32_t head[4];
  if (!in.v || !in.i || !in.s || !in.nv || !in.ni || !in.ns || in.nv%8 || in.ns%4 || !d || pose->n<4)
    return "Scene3D dynamic meshes need a geometry bank and a pose packet";
  memcpy(head,d,sizeof head);
  if (head[0]!=PatchMultiMagic || !head[1] || head[1]>PatchMultiMax || head[3])
    return "invalid Scene3D dynamic mesh header";
  if (b->stream_cap<in.nv) {
    float *grown=realloc(b->stream,in.nv*sizeof(float));
    if (!grown) return "Scene3D pose allocation failed";
    b->stream=grown;
    b->stream_cap=in.nv;
  }
  memcpy(b->stream,in.v,in.nv*sizeof(float));
  uint32_t seen[PatchMultiMax];
  uint64_t at=4;
  for (uint32_t r=0;r<head[1];r++) {
    uint32_t rec[4];
    if (pose->n-at<4) return "truncated Scene3D dynamic mesh record";
    memcpy(rec,d+at,sizeof rec);
    at+=4;
    if (rec[0]>=in.ns/4 || rec[3]) return "invalid Scene3D dynamic mesh record";
    for (uint32_t q=0;q<r;q++) if (seen[q]==rec[0]) return "duplicate Scene3D dynamic mesh writer";
    seen[r]=rec[0];
    const uint32_t *s=in.s+4*rec[0];
    if ((s[1]&(PaintBit|GroomBit)) || !rec[1] || rec[1]!=(s[1]&CountMask) || rec[2]!=(s[1]&MotionBit ? 2u : 1u))
      return "Scene3D dynamic mesh does not match bank layout";
    uint64_t words=8ull*rec[1]*rec[2],to=8ull*s[0];
    if (words>pose->n-at || to>in.nv || words>in.nv-to) return "Scene3D dynamic mesh payload out of range";
    memcpy(b->stream+to,d+at,words*sizeof(float));
    at+=words;
  }
  if (at!=pose->n) return "trailing data in Scene3D dynamic mesh packet";
  in.v=b->stream;
  bool same=b->nv==in.nv && b->ni==in.ni && b->ns==in.ns && !b->grooms &&
            !memcmp(b->spans,in.s,4ull*in.ns) && !memcmp(b->indices,in.i,4ull*in.ni);
  if (!same) return geometry(b,in,NULL);
  if (!all_finite(in.v,in.nv)) return "non-finite Scene3D vertex";
  for (size_t k=0;k<in.ns;k+=4) {
    const uint32_t *s=in.s+k;
    size_t from=8ull*s[0],bytes=32ull*bank_vertices(s[1]);
    if (!memcmp(b->vertices+from,in.v+from,bytes)) continue;
    if ((s[1]&PaintBit) && !paint_valid(in.v+from+8*pose_vertices(s[1]),s[1]&CountMask))
      return "Scene3D paint outside [0,1]";
    Mesh m={.span=b->meshes[k/4].span};
    if (!pt_mesh(&m,in.v+from,in.i)) return "cannot rebuild Scene3D pose";
    pt_free_tree(&b->meshes[k/4].tree);
    b->meshes[k/4]=m;
    memcpy(b->vertices+from,in.v+from,bytes);
    b->prefix=++b->version;
  }
  return NULL;
}
