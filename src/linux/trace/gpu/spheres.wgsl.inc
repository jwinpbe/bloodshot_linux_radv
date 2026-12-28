// Analytic sphere and spheroid clouds. The root solver, the squash along the
// axis and the exact surface frame are the ones in ../spheres.c. Compiled in
// only when the exposure holds a cloud.
const hasSphere=true;
fn sphereRoots(f:vec3f,d:vec3f,radius:f32,start:f32,end:f32)->f32 {
    let a=dot(d,d);
    if(!(a>0.)) {return -1.;}
    let b=-dot(f,d);
    let l=f+(b/a)*d;
    let r2=radius*radius;
    let disc=r2-dot(l,l);
    if(!(disc>=0.)) {return -1.;}
    let c=dot(f,f)-r2;
    let k=sqrt(a*disc);
    let q=b+select(-k,k,b>=0.);
    let u=select(0.,c/q,q!=0.);
    let v=q/a;
    let low=min(u,v);
    let high=max(u,v);
    if(low>start && low<=end) {return low;}
    return select(-1.,high,high>start && high<=end);
}
fn sphereTrace(r:Ray,t:f32,mask:u32,start:f32,near:Hit)->Hit {
    var h=near;
    let inv=inverseDirection(r.d);
    let onlyTrans=(mask&transShadowBit)!=0u;
    let skipGrp=(mask>>16u)&255u;
    let rayMask=mask&255u;
    let anyHit=mask==2u;
    // A flag, not a nested return: llvmpipe drops the value of one from these loops.
    var stop=false;
    var sp=0u;
    var i=cam.spheres;
    var a=nodeAt(i);
    if(!overlaps(a,r.o,inv,h.t)) {return h;}
    loop {
        if(a.list==none) {
            let l=i+1u;
            let rr=a.next;
            let nl=nodeAt(l);
            let nr=nodeAt(rr);
            let tl=slabEntry(nl,r.o,inv,h.t);
            let tr=slabEntry(nr,r.o,inv,h.t);
            if(tl<far && tr<far) {
                if(tl<=tr) {
                    bvhStack[(sp<<6u)|wgLane]=rr; sp++;
                    i=l; a=nl;
                } else {
                    bvhStack[(sp<<6u)|wgLane]=l; sp++;
                    i=rr; a=nr;
                }
                continue;
            } else if(tl<far) {
                i=l; a=nl;
                continue;
            } else if(tr<far) {
                i=rr; a=nr;
                continue;
            }
        } else {
            let count=indexAt(a.list);
            for(var j=1u;j<=count && !stop;j++) {
                let ix=indexAt(a.list+j);
                let q=vertexAt(ix);
                if(!(q.a.w>0.)) {continue;}
                var f=r.o-q.a.xyz;
                var d=r.d;
                var id=0u;
                if(q.b.w<0.) {id=u32(-1.-q.b.w);}
                else {
                    let e=vertexAt(ix+1u);
                    id=u32(e.b.w);
                    f-=q.b.xyz*(t-.5);
                    if(q.b.w!=1.) {
                        let squash=1./q.b.w-1.;
                        f+=(squash*dot(f,e.a.xyz))*e.a.xyz;
                        d+=(squash*dot(d,e.a.xyz))*e.a.xyz;
                    }
                }
                id+=cam.draws;
                let om=objects[id].mask;
                if((om&rayMask)==0u) {continue;}
                if(onlyTrans && (om&transShadowBit)==0u) {continue;}
                if(skipGrp!=0u && ((om>>16u)&255u)==skipGrp) {continue;}
                let dist=sphereRoots(f,d,q.a.w,start,h.t);
                if(!(dist>start) || (dist==h.t && h.id!=none && h.id>=cam.draws && ix>=h.index)) {continue;}
                h=Hit(dist,vec2f(0),id,ix);
                if(anyHit) {stop=true; break;}
            }
        }
        if(stop) {break;}
        var pop=false;
        while(sp>0u) {
            sp--;
            i=bvhStack[(sp<<6u)|wgLane];
            a=nodeAt(i);
            if(overlaps(a,r.o,inv,h.t)) {pop=true; break;}
        }
        if(!pop) {break;}
    }
    return h;
}
fn sphereOccluded(r:Ray,t:f32,start:f32,end:f32,skip:u32,own:bool)->bool {
    // A flag, not a nested return: llvmpipe drops the value of one from these loops.
    var found=false;
    let inv=inverseDirection(r.d);
    var sp=0u;
    var i=cam.spheres;
    var a=nodeAt(i);
    if(!overlaps(a,r.o,inv,end)) {return false;}
    loop {
        if(a.list==none) {
            let l=i+1u;
            let rr=a.next;
            let nl=nodeAt(l);
            let nr=nodeAt(rr);
            let tl=slabEntry(nl,r.o,inv,end);
            let tr=slabEntry(nr,r.o,inv,end);
            if(tl<far && tr<far) {
                if(tl<=tr) {
                    bvhStack[(sp<<6u)|wgLane]=rr; sp++;
                    i=l; a=nl;
                } else {
                    bvhStack[(sp<<6u)|wgLane]=l; sp++;
                    i=rr; a=nr;
                }
                continue;
            } else if(tl<far) {
                i=l; a=nl;
                continue;
            } else if(tr<far) {
                i=rr; a=nr;
                continue;
            }
        } else {
            let count=indexAt(a.list);
            for(var j=1u;j<=count && !found;j++) {
                let ix=indexAt(a.list+j);
                let q=vertexAt(ix);
                if(!(q.a.w>0.)) {continue;}
                var f=r.o-q.a.xyz;
                var d=r.d;
                var id=0u;
                if(q.b.w<0.) {id=u32(-1.-q.b.w);}
                else {
                    let e=vertexAt(ix+1u);
                    id=u32(e.b.w);
                    f-=q.b.xyz*(t-.5);
                    if(q.b.w!=1.) {
                        let squash=1./q.b.w-1.;
                        f+=(squash*dot(f,e.a.xyz))*e.a.xyz;
                        d+=(squash*dot(d,e.a.xyz))*e.a.xyz;
                    }
                }
                id+=cam.draws;
                let om=objects[id].mask;
                if((om&2u)==0u || (!own && (om&transShadowBit)!=0u)) {continue;}
                if((skip!=0u && ((om>>16u)&255u)==skip)!=own) {continue;}
                let dist=sphereRoots(f,d,q.a.w,start,end);
                if(dist>start && dist<=end) {found=true; break;}
            }
        }
        if(found || sp==0u) {break;}
        sp--;
        i=bvhStack[(sp<<6u)|wgLane];
        a=nodeAt(i);
    }
    return found;
}
fn sphereFrame(ix:u32,p:vec3f,fallback:vec3f,t:f32)->Sphere {
    let s=vertexAt(ix);
    var c=s.a.xyz;
    var u=vec3f(0);
    var k=1.;
    var tint=vec3f(1);
    if(s.b.w>0.) {
        let e=vertexAt(ix+1u);
        c+=s.b.xyz*(t-.5);
        k=s.b.w;
        u=e.a.xyz;
        tint=e.b.xyz;
    }
    var q=p-c;
    q+=((1./k-1.)*dot(q,u))*u;
    let l=dot(q,q);
    q=select(fallback,q*inverseSqrt(l),l>0.);
    let z=dot(q,u);
    return Sphere(c+s.a.w*(q+((k-1.)*z)*u),unit(q+((1./k-1.)*z)*u),tint);
}
