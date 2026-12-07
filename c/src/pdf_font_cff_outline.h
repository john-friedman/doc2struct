/* Bounded Type 2 outline decoding, used only for missing glyph identities. */
typedef struct {
    Str data;size_t strings,charstrings,gsubrs,lsubrs,charset,glyphs,fdarray,fdselect,encoding;
    unsigned base_font_sid,full_name_sid,family_name_sid;
    FontTransform matrix;
    int matrix_present,cid;
    double bbox[4];int has_bbox;
    double default_width,nominal_width;
    const uint16_t *charset_ids;
} FontCff;
static uint32_t font_program_random(uint32_t *state) {
    uint32_t value=*state?*state:0x7384a91du;value^=value<<13;value^=value>>17;value^=value<<5;*state=value;return value;
}
static int font_cff_item(Str data,size_t offset,size_t index,Str *item,size_t *next,size_t *count) {
    const unsigned char *p=(const unsigned char *)data.p;size_t n,bytes,pos,a=0,b=0,end=0,i;
    if(offset>data.n || data.n-offset<2)return 0;n=font_u16(p+offset);pos=offset+2;if(count)*count=n;
    if(!n) { if(next)*next=pos;if(item)*item=(Str){0};return index==SIZE_MAX; }
    if(pos==data.n || !(bytes=p[pos++]) || bytes>4 || n+1>(data.n-pos)/bytes)return 0;
    for(i=0;i<bytes;i++)end=(end<<8)|p[pos+n*bytes+i];
    if(!end || end-1>data.n-pos-(n+1)*bytes)return 0;
    if(next)*next=pos+(n+1)*bytes+end-1;if(index==SIZE_MAX)return 1;if(index>=n)return 0;
    for(i=0;i<bytes;i++) { a=(a<<8)|p[pos+index*bytes+i];b=(b<<8)|p[pos+(index+1)*bytes+i]; }
    pos+=(n+1)*bytes;if(!a || b<a || b>end)return 0;*item=(Str){data.p+pos+a-1,b-a};return 1;
}
static int font_cff_number(Str data,size_t *pos,double *value) {
    const unsigned char *p=(const unsigned char *)data.p;unsigned b;
    if(*pos==data.n)return 0;b=p[(*pos)++];
    if(b>=32 && b<=246)*value=(int)b-139;
    else if(b>=247 && b<=250) { if(*pos==data.n)return 0;*value=(b-247)*256+p[(*pos)++]+108; }
    else if(b>=251 && b<=254) { if(*pos==data.n)return 0;*value=-((int)b-251)*256-p[(*pos)++]-108; }
    else if(b==28) { if(data.n-*pos<2)return 0;*value=(int16_t)font_u16(p+*pos);*pos+=2; }
    else if(b==29 || b==255) { if(data.n-*pos<4)return 0;*value=(int32_t)font_u32(p+*pos);*pos+=4;if(b==255)*value/=65536; }
    else if(b==30) {
        double mantissa=0;int sign=1,decimal=0,digits=0,exponent=0,exponent_sign=1,in_exponent=0;size_t budget=64;
        for(;;) {
            unsigned byte,k;if(*pos==data.n || !budget--)return 0;byte=p[(*pos)++];
            for(k=0;k<2;k++) {
                unsigned nibble=k?byte&15:byte>>4;
                if(nibble==15) { *value=sign*mantissa*pow(10,exponent_sign*exponent-digits);return isfinite(*value); }
                if(nibble<=9) { if(in_exponent) { if(exponent>300)return 0;exponent=exponent*10+nibble; }else { mantissa=mantissa*10+nibble;if(decimal)digits++; } }
                else if(nibble==10)decimal=1;
                else if(nibble==11 || nibble==12) { in_exponent=1;exponent_sign=nibble==12?-1:1; }
                else if(nibble==14) { if(in_exponent)exponent_sign=-1;else sign=-1; }
                else return 0;
            }
        }
    } else return 0;
    return 1;
}
static int font_cff_dict(Str dict,unsigned wanted,double *values,size_t *count) {
    double stack[48];size_t pos=0,n=0;
    while(pos<dict.n) {
        unsigned b=(unsigned char)dict.p[pos];
        if(b<=21) {
            unsigned op=b;pos++;if(op==12) { if(pos==dict.n)return 0;op=256+(unsigned char)dict.p[pos++]; }
            if(op==wanted) { memcpy(values,stack,n*sizeof(double));*count=n;return 1; }n=0;
        } else { if(n==48 || !font_cff_number(dict,&pos,stack+n))return 0;n++; }
    }
    return 0;
}
static int font_cff_open(Str data,FontCff *cff) {
    size_t pos,top_offset,n;Str dict;double v[48];
    memset(cff,0,sizeof(*cff));cff->matrix=(FontTransform){.001,0,0,.001,0,0};
    if(data.n>=12 && !memcmp(data.p,"OTTO",4)) {
        size_t length=0;const unsigned char *head=font_table((const unsigned char *)data.p,data.n,"head",&length),*p;
        if(head && length>=20 && font_u16(head+18)>=16)cff->matrix.a=cff->matrix.d=1.0/font_u16(head+18);
        p=font_table((const unsigned char *)data.p,data.n,"CFF ",&length);if(!p)return 0;data=(Str){(const char *)p,length};
    }
    if(data.n<4 || data.p[0]!=1 || (unsigned char)data.p[2]<4 || (unsigned char)data.p[2]>data.n)return 0;
    pos=(unsigned char)data.p[2];if(!font_cff_item(data,pos,SIZE_MAX,NULL,&pos,NULL))return 0;top_offset=pos;
    if(!font_cff_item(data,pos,SIZE_MAX,NULL,&pos,NULL) || !font_cff_item(data,top_offset,0,&dict,NULL,NULL))return 0;
    cff->strings=pos;if(!font_cff_item(data,pos,SIZE_MAX,NULL,&pos,NULL))return 0;cff->gsubrs=pos;
    if(!font_cff_dict(dict,17,v,&n) || n!=1 || !(v[0]>=0 && v[0]<data.n))return 0;cff->charstrings=(size_t)v[0];
    if(!font_cff_item(data,cff->charstrings,SIZE_MAX,NULL,NULL,&cff->glyphs) || !cff->glyphs)return 0;
    if(font_cff_dict(dict,15,v,&n) && n==1 && v[0]>=0 && v[0]<data.n)cff->charset=(size_t)v[0];
    if(font_cff_dict(dict,16,v,&n) && n==1 && v[0]>=0 && v[0]<data.n)cff->encoding=(size_t)v[0];
    cff->cid=font_cff_dict(dict,286,v,&n);
    if(font_cff_dict(dict,278,v,&n) && n==1 && v[0]>0 && v[0]<=65535 && v[0]==floor(v[0]))cff->base_font_sid=(unsigned)v[0];
    if(font_cff_dict(dict,2,v,&n) && n==1 && v[0]>0 && v[0]<=65535 && v[0]==floor(v[0]))cff->full_name_sid=(unsigned)v[0];
    if(font_cff_dict(dict,3,v,&n) && n==1 && v[0]>0 && v[0]<=65535 && v[0]==floor(v[0]))cff->family_name_sid=(unsigned)v[0];
    if(font_cff_dict(dict,5,v,&n) && n==4) { memcpy(cff->bbox,v,4*sizeof(double));cff->has_bbox=1; }
    if(font_cff_dict(dict,263,v,&n)) { if(n!=6)return 0;cff->matrix=(FontTransform){v[0],v[1],v[2],v[3],v[4],v[5]};cff->matrix_present=1; }
    if(font_cff_dict(dict,292,v,&n) && n==1 && v[0]>0 && v[0]<data.n)cff->fdarray=(size_t)v[0];
    if(font_cff_dict(dict,293,v,&n) && n==1 && v[0]>0 && v[0]<data.n)cff->fdselect=(size_t)v[0];
    if(font_cff_dict(dict,18,v,&n) && n==2 && v[0]>=0 && v[1]>=0 && v[1]<=data.n && v[0]<=data.n-v[1]) {
        size_t offset=(size_t)v[1];Str private_dict={data.p+offset,(size_t)v[0]};
        if(font_cff_dict(private_dict,19,v,&n) && n==1 && v[0]>=0 && v[0]<data.n-offset)cff->lsubrs=offset+(size_t)v[0];
        if(font_cff_dict(private_dict,20,v,&n) && n==1)cff->default_width=v[0];
        if(font_cff_dict(private_dict,21,v,&n) && n==1)cff->nominal_width=v[0];
    }
    cff->data=data;return 1;
}
/* CID-keyed CFF fonts select a Private DICT and local subroutine set per GID.
 * A top-level subroutine lookup cannot interpret these charstrings reliably. */
static int font_cff_glyph_font(const FontCff *font,size_t gid,FontCff *selected) {
    const unsigned char *p=(const unsigned char *)font->data.p;size_t pos=font->fdselect,fd=SIZE_MAX,n,i;Str dict;double v[48];
    *selected=*font;
    if(!font->fdarray && !pos)return 1;
    if(!font->fdarray || !pos || pos>=font->data.n)return 0;
    if(p[pos]==0) { if(gid>=font->data.n-pos-1)return 0;fd=p[pos+1+gid]; }
    else if(p[pos]==3) {
        if(font->data.n-pos<5)return 0;n=font_u16(p+pos+1);pos+=3;
        if(!n || n>(font->data.n-pos-2)/3)return 0;
        for(i=0;i<n;i++) {
            size_t first=font_u16(p+pos+3*i),end=font_u16(p+pos+3*(i+1));
            if(end<=first || end>font->glyphs)return 0;
            if(gid>=first && gid<end) { fd=p[pos+3*i+2];break; }
        }
    } else return 0;
    if(fd==SIZE_MAX || !font_cff_item(font->data,font->fdarray,fd,&dict,NULL,NULL))return 0;
    selected->lsubrs=0;
    selected->default_width=selected->nominal_width=0;
    if(font_cff_dict(dict,263,v,&n)) {
        FontTransform matrix;if(n!=6)return 0;matrix=(FontTransform){v[0],v[1],v[2],v[3],v[4],v[5]};selected->matrix=font->matrix_present?font_transform(font->matrix,matrix):matrix;
    }
    if(font_cff_dict(dict,18,v,&n)) {
        size_t offset;Str private_dict;
        if(n!=2 || !(v[0]>=0 && v[1]>=0 && v[1]<=font->data.n && v[0]<=font->data.n-v[1]))return 0;
        offset=(size_t)v[1];private_dict=(Str){font->data.p+offset,(size_t)v[0]};
        if(font_cff_dict(private_dict,19,v,&n)) {
            if(n!=1 || !(v[0]>=0 && v[0]<font->data.n-offset))return 0;selected->lsubrs=offset+(size_t)v[0];
        }
        if(font_cff_dict(private_dict,20,v,&n) && n==1)selected->default_width=v[0];
        if(font_cff_dict(private_dict,21,v,&n) && n==1)selected->nominal_width=v[0];
    }
    return 1;
}

static int font_cff_charset_id(const FontCff *font,size_t gid,unsigned *id) {
    const unsigned char *p=(const unsigned char *)font->data.p;size_t pos=font->charset,first=1;unsigned format;
    if(gid>=font->glyphs)return 0;if(font->charset_ids) { *id=font->charset_ids[gid];return 1; }if(!gid) { *id=0;return 1; }
    if(pos<=2) {
        if(font->cid)return 0;
        if(!pos) { if(gid>=229)return 0;*id=(unsigned)gid;return 1; }
        if(pos==1) { if(gid>=sizeof(font_cff_expert_charset)/sizeof(*font_cff_expert_charset))return 0;*id=font_cff_expert_charset[gid]; }
        else { if(gid>=sizeof(font_cff_expert_subset_charset)/sizeof(*font_cff_expert_subset_charset))return 0;*id=font_cff_expert_subset_charset[gid]; }
        return 1;
    }
    if(pos>=font->data.n)return 0;format=p[pos++];
    if(!format) { if(gid-1>(font->data.n-pos)/2 || font->data.n-pos-2*(gid-1)<2)return 0;*id=font_u16(p+pos+2*(gid-1));return 1; }
    if(format!=1 && format!=2)return 0;
    while(first<font->glyphs) {
        unsigned sid,extra;if(font->data.n-pos<(format==1?3u:4u))return 0;
        sid=font_u16(p+pos);pos+=2;extra=format==1?p[pos++]:font_u16(p+pos);if(format==2)pos+=2;
        if(extra>=font->glyphs-first || extra>65535-sid)return 0;
        if(gid-first<=extra) { *id=sid+(unsigned)(gid-first);return 1; }first+=extra+1;
    }
    return 0;
}
static int font_cff_read_charset(FontCff *font,uint16_t *ids) {
    const unsigned char *p=(const unsigned char *)font->data.p;size_t pos=font->charset,gid=1;unsigned format;
    ids[0]=0;
    if(pos<=2) {
        for(gid=1;gid<font->glyphs;gid++) { unsigned id;if(!font_cff_charset_id(font,gid,&id))return 0;ids[gid]=(uint16_t)id; }
    } else {
        if(pos>=font->data.n)return 0;format=p[pos++];if(format>2)return 0;
        while(gid<font->glyphs) {
            unsigned id,extra=0,j;if(font->data.n-pos<2)return 0;id=font_u16(p+pos);pos+=2;
            if(format==1) { if(pos==font->data.n)return 0;extra=p[pos++]; }
            else if(format==2) { if(font->data.n-pos<2)return 0;extra=font_u16(p+pos);pos+=2; }
            if(extra>=font->glyphs-gid || extra>65535-id)return 0;
            for(j=0;j<=extra;j++)ids[gid++]=(uint16_t)(id+j);
        }
    }
    font->charset_ids=ids;return 1;
}
static Str font_cff_string(const FontCff *font,unsigned sid) {
    Str name={0};
    if(sid<391)return (Str){font_cff_names[sid],strlen(font_cff_names[sid])};
    font_cff_item(font->data,font->strings,sid-391,&name,NULL,NULL);return name;
}
static Str font_cff_name(const FontCff *font,size_t gid) {
    unsigned sid;if(font->cid || !font_cff_charset_id(font,gid,&sid))return (Str){0};return font_cff_string(font,sid);
}
static size_t font_cff_sid_gid(const FontCff *font,unsigned sid) {
    size_t gid;for(gid=1;gid<font->glyphs;gid++) { unsigned id;if(!font_cff_charset_id(font,gid,&id))return 0;if(id==sid)return gid; }return 0;
}
typedef struct {
    const FontCff *font;FontGeometry geometry;
    double stack[96],transient[32],x,y,width,seac[4];size_t n,budget,hints;int width_seen,ended,accent,metrics_only;uint32_t random;
} FontCffState;
static int font_cff_move(FontCffState *s,double dx,double dy) {
    FontTransform m=s->font->matrix;s->x+=dx;s->y+=dy;return font_geometry_move(&s->geometry,m.a*s->x+m.c*s->y+m.e,m.b*s->x+m.d*s->y+m.f);
}
static int font_cff_line(FontCffState *s,double dx,double dy) {
    FontTransform m=s->font->matrix;s->x+=dx;s->y+=dy;return font_geometry_line(&s->geometry,m.a*s->x+m.c*s->y+m.e,m.b*s->x+m.d*s->y+m.f);
}
static int font_cff_curve(FontCffState *s,double ax,double ay,double bx,double by,double dx,double dy) {
    FontTransform m=s->font->matrix;double x1=s->x+ax,y1=s->y+ay,x2=x1+bx,y2=y1+by;s->x=x2+dx;s->y=y2+dy;
    return font_geometry_curve(&s->geometry,m.a*x1+m.c*y1+m.e,m.b*x1+m.d*y1+m.f,m.a*x2+m.c*y2+m.e,m.b*x2+m.d*y2+m.f,m.a*s->x+m.c*s->y+m.e,m.b*s->x+m.d*s->y+m.f);
}
static int font_cff_execute(FontCffState *s,Str bytes,unsigned depth) {
    size_t pos=0;
    if(depth>16)return 0;
    while(pos<bytes.n && !s->ended) {
        unsigned op=(unsigned char)bytes.p[pos];size_t i,n;double *a=s->stack;
        if(!s->budget--)return 0;
        if(op>=32 || op==28 || op==255) { if(s->n==96 || !font_cff_number(bytes,&pos,a+s->n))return 0;s->n++;continue; }
        pos++;n=s->n;
        if(op==10 || op==29) {
            size_t offset=op==10?s->font->lsubrs:s->font->gsubrs,count;double index;Str sub;
            if(!n || !offset || !font_cff_item(s->font->data,offset,SIZE_MAX,NULL,NULL,&count))return 0;
            index=a[--s->n]+(count<1240?107:count<33900?1131:32768);
            if(!(index>=0 && index<count) || !font_cff_item(s->font->data,offset,(size_t)index,&sub,NULL,NULL) || !font_cff_execute(s,sub,depth+1))return 0;continue;
        }
        if(op==11)return depth!=0;
        if(op==1 || op==3 || op==18 || op==23 || op==19 || op==20) {
            if(!s->width_seen && (n&1)) { s->width=s->font->nominal_width+a[0];memmove(a,a+1,--n*sizeof(double)); }s->width_seen=1;if(n&1)return 0;
            if(s->metrics_only) { s->ended=1;return 1; }
            s->hints+=n/2;if(s->hints>96)return 0;if(op==19 || op==20) { size_t mask=(s->hints+7)/8;if(mask>bytes.n-pos)return 0;pos+=mask; }s->n=0;continue;
        }
        if(op==4 || op==21 || op==22) {
            size_t needed=op==21?2:1;
            if(!s->width_seen && n==needed+1) { s->width=s->font->nominal_width+a[0];memmove(a,a+1,--n*sizeof(double)); }s->width_seen=1;
            if(s->metrics_only) { s->ended=1;return 1; }
            if(n!=needed || !font_cff_move(s,op==4?0:a[0],op==22?0:a[n-1]))return 0;s->n=0;continue;
        }
        if(op==14) {
            if(!s->width_seen && (n==1 || n==5)) { s->width=s->font->nominal_width+a[0];memmove(a,a+1,--n*sizeof(double)); }
            if(n==4 && !s->font->cid) { memcpy(s->seac,a,4*sizeof(double));s->accent=1; }
            else if(n)return 0;s->ended=1;s->n=0;break;
        }
        if(op==5) { if(!n || (n&1))return 0;for(i=0;i<n;i+=2)if(!font_cff_line(s,a[i],a[i+1]))return 0; }
        else if(op==6 || op==7) {
            int horizontal=op==6;if(!n)return 0;for(i=0;i<n;i++,horizontal=!horizontal)if(!font_cff_line(s,horizontal?a[i]:0,horizontal?0:a[i]))return 0;
        } else if(op==8) { if(!n || n%6)return 0;for(i=0;i<n;i+=6)if(!font_cff_curve(s,a[i],a[i+1],a[i+2],a[i+3],a[i+4],a[i+5]))return 0; }
        else if(op==24) {
            if(n<8 || (n-2)%6)return 0;for(i=0;i<n-2;i+=6)if(!font_cff_curve(s,a[i],a[i+1],a[i+2],a[i+3],a[i+4],a[i+5]))return 0;
            if(!font_cff_line(s,a[n-2],a[n-1]))return 0;
        } else if(op==25) {
            if(n<8 || (n-6)%2)return 0;for(i=0;i<n-6;i+=2)if(!font_cff_line(s,a[i],a[i+1]))return 0;
            if(!font_cff_curve(s,a[n-6],a[n-5],a[n-4],a[n-3],a[n-2],a[n-1]))return 0;
        } else if(op==26 || op==27) {
            double first=0;if(n<4 || n%4>1)return 0;i=0;if(n&1)first=a[i++];
            for(;i<n;i+=4) {
                int ok=op==26?font_cff_curve(s,first,a[i],a[i+1],a[i+2],0,a[i+3]):font_cff_curve(s,a[i],first,a[i+1],a[i+2],a[i+3],0);
                if(!ok)return 0;first=0;
            }
        } else if(op==30 || op==31) {
            int horizontal=op==31;if(n<4 || n%4>1)return 0;
            for(i=0;i<n;) {
                double extra=n-i==5?a[i+4]:0;int ok=horizontal?font_cff_curve(s,a[i],0,a[i+1],a[i+2],extra,a[i+3]):font_cff_curve(s,0,a[i],a[i+1],a[i+2],a[i+3],extra);
                if(!ok)return 0;i+=n-i==5?5:4;horizontal=!horizontal;
            }
        } else if(op==12) {
            if(pos==bytes.n)return 0;op=(unsigned char)bytes.p[pos++];
            if(op==0) { s->n=0;continue; }
            if(op==34 && n==7) { if(!font_cff_curve(s,a[0],0,a[1],a[2],a[3],0) || !font_cff_curve(s,a[4],0,a[5],-a[2],a[6],0))return 0; }
            else if(op==35 && n==13) { if(!font_cff_curve(s,a[0],a[1],a[2],a[3],a[4],a[5]) || !font_cff_curve(s,a[6],a[7],a[8],a[9],a[10],a[11]))return 0; }
            else if(op==36 && n==9) { if(!font_cff_curve(s,a[0],a[1],a[2],a[3],a[4],0) || !font_cff_curve(s,a[5],0,a[6],a[7],a[8],-a[1]-a[3]-a[7]))return 0; }
            else if(op==37 && n==11) {
                double dx=a[0]+a[2]+a[4]+a[6]+a[8],dy=a[1]+a[3]+a[5]+a[7]+a[9];
                if(!font_cff_curve(s,a[0],a[1],a[2],a[3],a[4],a[5]) || !font_cff_curve(s,a[6],a[7],a[8],a[9],fabs(dx)>fabs(dy)?a[10]:-dx,fabs(dx)>fabs(dy)?-dy:a[10]))return 0;
            } else if((op==10 || op==11 || op==12 || op==24) && n>=2) {
                double x=a[n-2],y=a[n-1];if(op==12 && !y)return 0;a[n-2]=op==10?x+y:op==11?x-y:op==12?x/y:x*y;s->n--;continue;
            } else if((op==9 || op==14 || op==26) && n) { if(op==26 && a[n-1]<0)return 0;a[n-1]=op==9?fabs(a[n-1]):op==14?-a[n-1]:sqrt(a[n-1]);continue; }
            else if(op==18 && n) { s->n--;continue; }
            else if(op==27 && n && n<96) { a[n]=a[n-1];s->n++;continue; }
            else if(op==28 && n>=2) { double t=a[n-2];a[n-2]=a[n-1];a[n-1]=t;continue; }
            else if((op==3 || op==4 || op==15) && n>=2) { a[n-2]=op==3?(a[n-2]!=0 && a[n-1]!=0):op==4?(a[n-2]!=0 || a[n-1]!=0):a[n-2]==a[n-1];s->n--;continue; }
            else if(op==5 && n) { a[n-1]=!a[n-1];continue; }
            else if(op==20 && n>=2) { double index=a[n-1];if(!(index>=0 && index<32 && floor(index)==index))return 0;s->transient[(size_t)index]=a[n-2];s->n-=2;continue; }
            else if(op==21 && n) { double index=a[n-1];if(!(index>=0 && index<32 && floor(index)==index))return 0;a[n-1]=s->transient[(size_t)index];continue; }
            else if(op==22 && n>=4) { a[n-4]=a[n-2]<=a[n-1]?a[n-4]:a[n-3];s->n-=3;continue; }
            else if(op==23 && n<96) { a[s->n++]=(font_program_random(&s->random)+1.0)/4294967296.0;continue; }
            else if(op==29 && n>=2) { double index=a[--s->n];if(!isfinite(index))return 0;if(index<0)index=0;if(index>=s->n)index=(double)(s->n-1);a[s->n]=a[s->n-1-(size_t)index];s->n++;continue; }
            else if(op==30 && n>=2) {
                double count=a[n-2],shift=a[n-1],temp[96];size_t k,total;int rotate;
                s->n-=2;if(!(count>=0 && count<=s->n && floor(count)==count && isfinite(shift)))return 0;total=(size_t)count;if(!total)continue;
                rotate=(int)fmod(shift,(double)total);if(rotate<0)rotate+=(int)total;
                memcpy(temp,a+s->n-total,total*sizeof(double));for(k=0;k<total;k++)a[s->n-total+(k+(size_t)rotate)%total]=temp[k];continue;
            }
            else return 0;
        } else return 0;
        s->n=0;
    }
    return 1;
}
static int font_cff_outline_at(const FontCff *font,size_t gid,FontGeometry *geometry,double dx,double dy,double *advance,size_t *budget,unsigned depth) {
    FontCffState state={0};FontCff selected;Str bytes;int ok;
    if(depth>8 || !font_cff_item(font->data,font->charstrings,gid,&bytes,NULL,NULL) || !font_cff_glyph_font(font,gid,&selected))return 0;
    selected.matrix.e+=dx;selected.matrix.f+=dy;state.font=&selected;state.width=selected.default_width;state.budget=*budget;state.geometry=*geometry;state.random=(uint32_t)gid+1;
    ok=font_cff_execute(&state,bytes,0);*budget=state.budget;*geometry=state.geometry;
    if(!ok || !state.ended || !font_geometry_close(geometry))return 0;
    if(advance)*advance=state.width*hypot(selected.matrix.a,selected.matrix.b);
    if(state.accent) {
        unsigned b,a;size_t bg,ag;double x,y;
        if(!(state.seac[2]>=0 && state.seac[2]<256 && floor(state.seac[2])==state.seac[2] && state.seac[3]>=0 && state.seac[3]<256 && floor(state.seac[3])==state.seac[3]))return 0;
        b=font_cff_standard_encoding[(unsigned)state.seac[2]];a=font_cff_standard_encoding[(unsigned)state.seac[3]];
        bg=font_cff_sid_gid(font,b);ag=font_cff_sid_gid(font,a);if(!bg || !ag)return 0;
        x=selected.matrix.a*state.seac[0]+selected.matrix.c*state.seac[1];y=selected.matrix.b*state.seac[0]+selected.matrix.d*state.seac[1];
        if(!font_cff_outline_at(font,bg,geometry,dx,dy,NULL,budget,depth+1) || !font_cff_outline_at(font,ag,geometry,dx+x,dy+y,NULL,budget,depth+1))return 0;
    }
    return 1;
}
static int font_cff_outline(const FontCff *font,size_t gid,FontGeometry *geometry,double *advance) {
    size_t budget=65536;return font_cff_outline_at(font,gid,geometry,0,0,advance,&budget,0);
}
static int font_cff_advance(const FontCff *font,size_t gid,double *advance) {
    FontCff selected;FontCffState state={0};Str bytes;
    if(!font_cff_glyph_font(font,gid,&selected) || !font_cff_item(font->data,font->charstrings,gid,&bytes,NULL,NULL))return 0;
    state.font=&selected;state.width=selected.default_width;state.budget=65536;state.metrics_only=1;state.random=(uint32_t)gid+1;
    if(!font_cff_execute(&state,bytes,0) || !state.ended)return 0;
    *advance=state.width*hypot(selected.matrix.a,selected.matrix.b);return isfinite(*advance);
}
