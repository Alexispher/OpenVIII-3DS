#include <3ds.h>
/* Format adapted from OpenVIII FieldCharaOne and Debug_MCH (MIT). */
#include "field_model.h"
#include <string.h>
#include <citro2d.h>
#include <stdlib.h>
#include <math.h>
typedef struct { float x,y,z; } PreviewVertex;
typedef struct { unsigned a,b,c; float z; } PreviewFace;
static PreviewVertex pv[4096];
static PreviewFace pf[8192];
static unsigned pn;
static int coord(const uint8_t *p) { unsigned v=fs_u16(p); return v<32768?(int)v:(int)v-65536; }
static int depth_order(const void *a,const void *b) {
    float x=((const PreviewFace*)a)->z, y=((const PreviewFace*)b)->z;
    return (x>y)-(x<y);
}
typedef struct {
    float r[3][3], t[3];
} BonePose;

static BonePose pose[256];
static unsigned owner[4096];

static bool build_pose(const uint8_t *p, size_t n,
                       unsigned v) {
    unsigned b=fs_u32(p), k=fs_u32(p+20);
    size_t ao=fs_u32(p+56);
    if(!b || b>256 || v>4096) return false;
    if(ao<64 || ao>n || n-ao<12+4*b) return false;

    const uint8_t *anim=p+ao;
    if(!fs_u16(anim) || !fs_u16(anim+2) ||
       fs_u16(anim+4)!=b) return false;

    const uint8_t *bones=p+fs_u32(p+32);
    const uint8_t *skins=p+fs_u32(p+52);

    for(unsigned i=0;i<v;i++) owner[i]=UINT32_MAX;

    for(unsigned i=0;i<k;i++) {
        const uint8_t *s=skins+8*i;
        unsigned start=fs_u16(s);
        unsigned count=fs_u16(s+2);
        unsigned id=fs_u16(s+4);
        if(!id || id>b || start>v || count>v-start)
            return false;
        for(unsigned j=start;j<start+count;j++)
            owner[j]=id-1;
    }

    for(unsigned i=0;i<b;i++) {
        const uint8_t *q=anim+12+4*i;
        unsigned rx=(q[0]<<2)|((q[3]&3)<<10);
        unsigned ry=(q[1]<<2)|(((q[3]>>2)&3)<<10);
        unsigned rz=(q[2]<<2)|(((q[3]>>4)&3)<<10);

        float x=ry*0.0015339808f;
        float y=rx*0.0015339808f;
        float z=rz*0.0015339808f;

        float cx=cosf(x), sx=sinf(x);
        float cy=cosf(y), sy=sinf(y);
        float cz=cosf(z), sz=sinf(z);

        BonePose local={
            {{cz*cy,cz*sy*sx-sz*cx,cz*sy*cx+sz*sx},
             {sz*cy,sz*sy*sx+cz*cx,sz*sy*cx-cz*sx},
             {-sy,cy*sx,cy*cx}},
            {0,0,0}
        };

        unsigned parent=fs_u16(bones+64*i);
        if(!parent) {
            pose[i]=local;
        } else {
            if(parent>i) return false;
            BonePose *a=&pose[parent-1];
            float length=coord(bones+64*(parent-1)+8);

            for(unsigned r=0;r<3;r++) {
                pose[i].t[r]=a->t[r]+a->r[r][2]*length;
                for(unsigned c=0;c<3;c++) {
                    pose[i].r[r][c]=0;
                    for(unsigned j=0;j<3;j++)
                        pose[i].r[r][c]+=a->r[r][j]*local.r[j][c];
                }
            }
        }
    }
    for(unsigned i=0;i<v;i++)
        if(owner[i]==UINT32_MAX) return false;

    return true;
}

static void preview_capture(const uint8_t *p,size_t n,unsigned v,unsigned f) {
    if(pn || v>4096 || f>4096) return;
    if(!build_pose(p,n,v)) return;
    const uint8_t *verts=p+fs_u32(p+36), *faces=p+fs_u32(p+44);
    float minx=1e9f,miny=1e9f,maxx=-1e9f,maxy=-1e9f;
    for(unsigned i=0;i<v;i++) {
        const uint8_t *q=verts+8*i;
        float x=coord(q), y=coord(q+2), z=coord(q+4);
                BonePose *m=&pose[owner[i]];
        float tmp=y; y=-z; z=-tmp; x=-x; float a=m->r[0][0]*x+m->r[0][1]*y+m->r[0][2]*z+m->t[0];
        float b=m->r[1][0]*x+m->r[1][1]*y+m->r[1][2]*z+m->t[1];
        float c=m->r[2][0]*x+m->r[2][1]*y+m->r[2][2]*z+m->t[2];
        x=a; y=-c; z=b;
        pv[i]=(PreviewVertex){x*.866f+z*.5f,y,-x*.5f+z*.866f};
        minx=fminf(minx,pv[i].x); maxx=fmaxf(maxx,pv[i].x);
        miny=fminf(miny,y); maxy=fmaxf(maxy,y);
    }
    float scale=100/fmaxf(1,fmaxf(maxx-minx,maxy-miny));
    for(unsigned i=0;i<v;i++) { pv[i].x=200+(pv[i].x-(minx+maxx)*.5f)*scale; pv[i].y=120+(pv[i].y-(miny+maxy)*.5f)*scale; }
    for(unsigned i=0;i<f;i++) {
        const uint8_t *q=faces+64*i;
        unsigned a=fs_u16(q+12),b=fs_u16(q+14),c=fs_u16(q+16),d=fs_u16(q+18);
        bool quad=fs_u32(q)==0x2d010709;
        if(a>=v||b>=v||c>=v||(quad&&d>=v)) continue;
        unsigned e=quad?d:c;
        pf[pn++]=(PreviewFace){a,b,e,(pv[a].z+pv[b].z+pv[e].z)/3};
        if(quad) pf[pn++]=(PreviewFace){a,c,d,(pv[a].z+pv[c].z+pv[d].z)/3};
    }
    qsort(pf,pn,sizeof(*pf),depth_order);
}
void field_model_preview(void) {
    unsigned limit=pn;
    for(unsigned i=0;i<limit;i++) {
        PreviewFace f=pf[i]; PreviewVertex a=pv[f.a],b=pv[f.b],c=pv[f.c];
        float area=(b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
        unsigned shade=area>0?190:110;
        u32 color=C2D_Color32(shade,shade,shade,255);
        C2D_DrawTriangle(a.x,a.y,color,b.x,b.y,color,c.x,c.y,color,0.5f);
    }
}
static bool span(size_t size, size_t off, size_t count, size_t stride) {
    return off <= size && count <= (size-off)/stride;
}
static bool mesh(const uint8_t *p, size_t n, FieldModelStats *s) {
    if(n<64 || fs_u32(p+24)) return false;
    unsigned b=fs_u32(p), v=fs_u32(p+4), f=fs_u32(p+12), k=fs_u32(p+20);
    if(!v || !f || !span(n,fs_u32(p+32),b,64) ||
       !span(n,fs_u32(p+36),v,8) || !span(n,fs_u32(p+44),f,64) ||
       !span(n,fs_u32(p+52),k,8)) return false;
    preview_capture(p,n,v,f); s->meshes++; s->vertices+=v; s->faces+=f; s->bones+=b;
    return true;
}
static bool main_mesh(const FsArchive *a, const char *name, FieldModelStats *s) {
    const uint8_t *p=a->names.data; size_t left=a->names.size;
    while(left) {
        const uint8_t *nl=memchr(p,'\n',left);
        size_t len=nl?(size_t)(nl-p):left, end=len;
        if(end && p[end-1]=='\r') end--;
        size_t start=end; while(start && p[start-1]!='/' && p[start-1]!='\\') start--;
        if(end-start==8 && !memcmp(p+start+1,name+1,3) && !memcmp(p+end-4,".mch",4)) {
            char member[9]; memcpy(member,p+start,8); member[8]=0;
            FsBuffer buf={0}; bool ok=false;
            if(fs_read(a,member,&buf)) {
                size_t i=0;
                while(span(buf.size,i,1,4) && fs_u32(buf.data+i)!=UINT32_MAX) i+=4;
                if(span(buf.size,i,2,4)) {
                    size_t off=fs_u32(buf.data+i+4);
                    if(off<=buf.size) ok=mesh(buf.data+off,buf.size-off,s);
                }
            }
            fs_buffer_free(&buf); if(ok) return true;
        }
        size_t used=len+(nl!=NULL); p+=used; left-=used;
    }
    return false;
}
static bool read_one(const FsArchive *a, FsBuffer *out) {
    const uint8_t *p=a->names.data; size_t left=a->names.size;
    char member[128]={0}; unsigned count=0;
    while(left) {
        const uint8_t *nl=memchr(p,'\n',left);
        size_t len=nl?(size_t)(nl-p):left, end=len;
        if(end && p[end-1]=='\r') end--;
        size_t start=end; while(start && p[start-1]!='/' && p[start-1]!='\\') start--;
        if(end-start>=4 && end-start<sizeof(member) && !memcmp(p+end-4,".one",4)) {
            memcpy(member,p+start,end-start); member[end-start]=0; count++;
        }
        size_t used=len+(nl!=NULL); p+=used; left-=used;
    }
    return count==1 && fs_read(a,member,out);
}
bool field_model_load(const Game *game, FieldModelStats *s) {
    pn=0; *s=(FieldModelStats){0};
    FsArchive field={0}, main={0}; FsBuffer one={0}; char member[40];
    snprintf(member,sizeof(member),"%s.one",game->field_name);
    bool ok=fs_open_nested(&field,&game->fields,game->field_name) && (fs_read(&field,member,&one) || read_one(&field,&one));
    if(!ok || one.size<4) { s->missing=901; ok=false; goto done; }
    fs_open_nested(&main,&game->fields,"main_chr");
    unsigned count=fs_u32(one.data); size_t pos=4;
    if(count>256) {s->models=count; s->missing=902; ok=false; goto done;}
    s->models=count;
    for(unsigned i=0;i<count;i++) {
        if(!span(one.size,pos,1,16)) {s->missing=1000+i; ok=false;break;}
        size_t off=(size_t)fs_u32(one.data+pos); unsigned flag=fs_u32(one.data+pos+12)>>24;
        pos+=16; size_t model=0;
        if(flag==0xd0 || flag==0xa0) {
            size_t skip=flag==0xd0?4:8;
            if(!span(one.size,pos,1,skip)) {s->missing=1000+i; ok=false;break;} pos+=skip;
        } else {
            while(span(one.size,pos,1,4) && fs_u32(one.data+pos)!=UINT32_MAX) pos+=4;
            if(!span(one.size,pos,2,4)) {s->missing=1000+i; ok=false;break;}
            model=fs_u32(one.data+pos+4);pos+=8;
        }
        if(!span(one.size,pos,1,12)) {s->missing=1000+i; ok=false;break;}
        if(flag==0xd0) {
            if(!main_mesh(&main,(const char*)one.data+pos,s)) s->missing++;
        } else if(flag!=0xa0) {
            if(off>one.size || one.size-off<4 || model>one.size-off-4 ||
               !mesh(one.data+off+4+model,one.size-off-4-model,s)) s->missing++;
        }
        pos+=12;
    }
done:
    fs_buffer_free(&one); fs_close(&main); fs_close(&field); return ok;
}
