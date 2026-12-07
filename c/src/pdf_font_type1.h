/* The Type 1 font program reader needed for PDF text: PFA/PFB containers,
 * eexec/charstring decryption, names/encodings and unhinted outlines. It does
 * not execute arbitrary PostScript or rasterize pages. */
typedef struct { Str name,program;int decoded; } FontType1Glyph;
typedef struct { Str program;int decoded; } FontType1Subr;
typedef struct {
    Arena *arena;Str data,name,full_name,family_name;FontTransform matrix;
    FontType1Glyph *glyphs;Map subr_index;
    size_t count,nsubrs,nweights,buildchar_count;int len_iv,encoding_type;Str encoding[256];double weights[16],*buildchar;
    double bbox[4];int has_bbox;
} FontType1;
typedef struct { Str bytes;size_t pos; } FontPS;
static int font_ps_space(unsigned c) { return c==0 || c==9 || c==10 || c==12 || c==13 || c==32; }
static int font_ps_delim(unsigned c) { return font_ps_space(c) || c=='/' || c=='%' || c=='(' || c==')' || c=='[' || c==']' || c=='{' || c=='}' || c=='<' || c=='>'; }
static Str font_ps_token(FontPS *p) {
    size_t first;unsigned c;
    for(;;) {
        while(p->pos<p->bytes.n && font_ps_space((unsigned char)p->bytes.p[p->pos]))p->pos++;
        if(p->pos==p->bytes.n)return (Str){0};
        if(p->bytes.p[p->pos]!='%')break;
        while(p->pos<p->bytes.n && p->bytes.p[p->pos]!='\r' && p->bytes.p[p->pos]!='\n')p->pos++;
    }
    first=p->pos;c=(unsigned char)p->bytes.p[p->pos++];
    if(c=='(') {
        unsigned depth=1;
        while(p->pos<p->bytes.n && depth) {
            c=(unsigned char)p->bytes.p[p->pos++];
            if(c=='\\' && p->pos<p->bytes.n)p->pos++;
            else if(c=='(') { if(++depth>64)return (Str){0}; }else if(c==')')depth--;
        }
    } else if(c=='/' || !font_ps_delim(c)) {
        while(p->pos<p->bytes.n && !font_ps_delim((unsigned char)p->bytes.p[p->pos]))p->pos++;
    }
    return (Str){p->bytes.p+first,p->pos-first};
}
static int font_ps_number(Str token,double *number) {
    size_t i=0;double value=0,scale=1;int sign=1,decimal=0,digit=0;
    if(!token.n)return 0;
    if(token.p[i]=='-' || token.p[i]=='+') { sign=token.p[i]=='-'?-1:1;i++; }
    for(;i<token.n;i++) {
        unsigned c=(unsigned char)token.p[i];if(c=='.' && !decimal) { decimal=1;continue; }
        if((c=='e' || c=='E') && digit) {
            int exponent=0,negative=0;size_t first;
            if(++i<token.n && (token.p[i]=='+' || token.p[i]=='-'))negative=token.p[i++]=='-';first=i;
            for(;i<token.n;i++) { unsigned d=(unsigned char)token.p[i];if(d<'0' || d>'9' || exponent>308)return 0;exponent=exponent*10+d-'0'; }
            if(i==first || exponent>308)return 0;*number=sign*(value/scale)*pow(10,negative?-exponent:exponent);return isfinite(*number);
        }
        if(c=='#' && digit && !decimal && value>=2 && value<=36) {
            unsigned radix=(unsigned)value;size_t first=++i;value=0;
            for(;i<token.n;i++) {
                unsigned d=(unsigned char)token.p[i],v=d>='0'&&d<='9'?d-'0':d>='A'&&d<='Z'?d-'A'+10:d>='a'&&d<='z'?d-'a'+10:36;
                if(v>=radix)return 0;value=value*radix+v;if(!isfinite(value))return 0;
            }
            *number=sign*value;return i>first;
        }
        if(c<'0' || c>'9')return 0;digit=1;value=value*10+c-'0';if(decimal)scale*=10;
        if(value>1e15)return 0;
    }
    *number=sign*value/scale;return digit;
}
static Str font_type1_name_value(FontType1 *font,FontPS *ps) {
    Str token=font_ps_token(ps);char *out;size_t i,used=0;
    if(token.n>1 && token.p[0]=='/')return (Str){token.p+1,token.n-1};
    if(token.n<2 || token.p[0]!='(' || token.p[token.n-1]!=')')return (Str){0};
    out=ds_alloc_uninit(font->arena,token.n);if(!out)return (Str){0};
    for(i=1;i+1<token.n;i++) {
        unsigned c=(unsigned char)token.p[i];
        if(c=='\\' && i+2<token.n) {
            c=(unsigned char)token.p[++i];
            if(c=='n')c='\n';else if(c=='r')c='\r';else if(c=='t')c='\t';else if(c=='b')c='\b';else if(c=='f')c='\f';
            else if(c>='0' && c<='7') {
                unsigned k;c-='0';for(k=0;k<2 && i+2<token.n && token.p[i+1]>='0' && token.p[i+1]<='7';k++)c=c*8+(unsigned char)token.p[++i]-'0';
            } else if(c=='\n')continue;else if(c=='\r') { if(i+2<token.n && token.p[i+1]=='\n')i++;continue; }
        }
        out[used++]=(char)c;
    }
    return (Str){out,used};
}
static void font_type1_buildchar(FontType1 *font,FontPS *ps) {
    Str token=font_ps_token(ps);size_t count=0;double number;
    if(!ds_is(token,"["))return;
    while((token=font_ps_token(ps)).p && !ds_is(token,"]")) {
        if(count==65536 || !font_ps_number(token,&number))return;count++;
    }
    if(ds_is(token,"]"))font->buildchar_count=count;
}
static void font_type1_weights(FontType1 *font,FontPS *ps) {
    Str token=font_ps_token(ps);size_t n=0;double values[16],value;
    if(!ds_is(token,"["))return;
    while((token=font_ps_token(ps)).p && n<16) {
        if(ds_is(token,"]")) { if(n) { memcpy(font->weights,values,n*sizeof(double));font->nweights=n; }return; }
        if(!font_ps_number(token,&value) || value<0 || value>1)return;values[n++]=value;
    }
}
static Str font_type1_decrypt(Arena *arena,Str data,unsigned seed,int skip) {
    char *out;size_t i;
    if(skip<0)return data;if((size_t)skip>data.n)return (Str){0};
    out=ds_alloc_uninit(arena,data.n-(size_t)skip+1);if(!out)return (Str){0};
    for(i=0;i<data.n;i++) {
        unsigned c=(unsigned char)data.p[i],plain=c^(seed>>8);
        seed=((c+seed)*52845u+22719u)&65535;
        if(i>=(size_t)skip)out[i-(size_t)skip]=(char)plain;
    }
    return (Str){out,data.n-(size_t)skip};
}
static void font_type1_encoding(FontType1 *font,FontPS *ps) {
    Str token;size_t budget=1048576;int braces=0,literal=0;double code=-1;
    memset(font->encoding,0,sizeof(font->encoding));font->encoding_type=0;
    while((token=font_ps_token(ps)).p && budget--) {
        if(!braces && ds_is(token,"def"))break;
        if(!braces && (ds_is(token,"/Subrs") || ds_is(token,"/CharStrings"))) { ps->pos=(size_t)(token.p-ps->bytes.p);break; }
        if(ds_is(token,"[") && !braces) { literal=1;code=0; }
        else if(ds_is(token,"]") && literal)break;
        else if(literal && token.n>1 && token.p[0]=='/' && code<256)font->encoding[(unsigned)code++]=(Str){token.p+1,token.n-1};
        else if(ds_is(token,"{"))braces++;
        else if(ds_is(token,"}")) { if(braces)braces--; }
        else if(!braces && (ds_is(token,"StandardEncoding") || ds_is(token,"ExpertEncoding"))) {
            size_t i;const uint16_t *table=ds_is(token,"ExpertEncoding")?font_cff_expert_encoding:font_cff_standard_encoding;
            font->encoding_type=ds_is(token,"ExpertEncoding")?2:1;
            for(i=0;i<256;i++) { const char *name=font_cff_names[table[i]];font->encoding[i]=(Str){name,strlen(name)}; }
        } else if(!braces && ds_is(token,"ISOLatin1Encoding"))font->encoding_type=3;
        else if(!braces && font_ps_number(token,&code)) { if(code<0 || code>255 || floor(code)!=code)code=-1; }
        else if(!braces && token.n>1 && token.p[0]=='/' && code>=0) { font->encoding[(unsigned)code]=(Str){token.p+1,token.n-1};code=-1; }
    }
}
static int font_type1_field(FontType1 *font,FontPS *ps,Str token) {
    if(ds_is(token,"/FontName"))font->name=font_type1_name_value(font,ps);
    else if(ds_is(token,"/FullName"))font->full_name=font_type1_name_value(font,ps);
    else if(ds_is(token,"/FamilyName"))font->family_name=font_type1_name_value(font,ps);
    else if(ds_is(token,"/WeightVector"))font_type1_weights(font,ps);
    else if(ds_is(token,"/BuildCharArray"))font_type1_buildchar(font,ps);
    else if(ds_is(token,"/Encoding"))font_type1_encoding(font,ps);
    else if(ds_is(token,"/lenIV")) {
        double value;if(font_ps_number(font_ps_token(ps),&value) && floor(value)==value && value<=ps->bytes.n)font->len_iv=value<0?-1:(int)value;
    } else if(ds_is(token,"/FontMatrix") || ds_is(token,"/FontBBox")) {
        double values[6];size_t i,n=ds_is(token,"/FontMatrix")?6:4;Str next=font_ps_token(ps);
        if(!ds_is(next,"[") && !ds_is(next,"{"))return 1;
        for(i=0;i<n;i++)if(!font_ps_number(font_ps_token(ps),values+i))break;
        next=font_ps_token(ps);if(i!=n || (!ds_is(next,"]") && !ds_is(next,"}")))return 1;
        if(n==6)font->matrix=(FontTransform){values[0],values[1],values[2],values[3],values[4],values[5]};
        else { memcpy(font->bbox,values,4*sizeof(double));font->has_bbox=1; }
    } else return 0;
    return 1;
}
static int font_type1_header(FontType1 *font,Str data) {
    FontPS ps={data,0};Str token;size_t budget=1048576;
    while((token=font_ps_token(&ps)).p && budget--) {
        if(ds_is(token,"eexec"))return (int)ps.pos;
        if(ds_is(token,"/Subrs") || ds_is(token,"/CharStrings"))return 0;
        font_type1_field(font,&ps,token);
    }
    return 0;
}
static int font_type1_binary(FontType1 *font,FontPS *ps,double length,Str *program) {
    Str reader=font_ps_token(ps);
    /* FreeType accepts a producer's readstring procedure name here. It is
     * syntax at a known CharStrings/Subrs entry, not a hard-coded RD alias. */
    if(!reader.p || !(length>=0 && floor(length)==length) || ps->pos==font->data.n ||
       !font_ps_space((unsigned char)font->data.p[ps->pos]))return 0;
    ps->pos++;if(length>font->data.n-ps->pos)return 0;
    *program=(Str){font->data.p+ps->pos,(size_t)length};ps->pos+=(size_t)length;return 1;
}
static int font_type1_open(Arena *arena,Str input,FontType1 *font) {
    FontPS ps;Str token;size_t offset=0,budget=1048576,declared=0,found=0,binary=0;int chars=0,subrs=0;
    memset(font,0,sizeof(*font));font->arena=arena;font->len_iv=4;font->matrix=(FontTransform){.001,0,0,.001,0,0};
    if(input.n>=6 && (unsigned char)input.p[0]==128) {
        char *joined=ds_alloc_uninit(arena,input.n);size_t used=0;if(!joined)return 0;
        while(offset<input.n) {
            unsigned type;size_t size;const unsigned char *p=(const unsigned char *)input.p+offset;
            if(input.n-offset<2 || p[0]!=128)return 0;type=p[1];if(type==3)break;
            if((type!=1 && type!=2) || input.n-offset<6)return 0;
            size=(size_t)p[2]|((size_t)p[3]<<8)|((size_t)p[4]<<16)|((size_t)p[5]<<24);offset+=6;
            if(size>input.n-offset)return 0;if(type==2 && !binary)binary=used;memcpy(joined+used,input.p+offset,size);used+=size;offset+=size;
        }
        input=(Str){joined,used};
    }
    if(input.n<2 || input.p[0]!='%' || input.p[1]!='!')return 0;
    offset=(size_t)font_type1_header(font,input);
    if(offset) {
        size_t i=offset,hex=0;unsigned char first[4];
        while(i<input.n && hex<4) { unsigned c=(unsigned char)input.p[i++];if(!font_ps_space(c))first[hex++]=(unsigned char)c; }
        if(binary)offset=binary;
        else if(offset<input.n && input.p[offset]=='\r' && offset+1<input.n && input.p[offset+1]=='\n')offset+=2;
        else if(offset<input.n && font_ps_space((unsigned char)input.p[offset]))offset++;
        if(!binary && hex==4 && ((first[0]>='0'&&first[0]<='9')||(first[0]>='a'&&first[0]<='f')||(first[0]>='A'&&first[0]<='F')) &&
           ((first[1]>='0'&&first[1]<='9')||(first[1]>='a'&&first[1]<='f')||(first[1]>='A'&&first[1]<='F')) &&
           ((first[2]>='0'&&first[2]<='9')||(first[2]>='a'&&first[2]<='f')||(first[2]>='A'&&first[2]<='F')) &&
           ((first[3]>='0'&&first[3]<='9')||(first[3]>='a'&&first[3]<='f')||(first[3]>='A'&&first[3]<='F'))) {
            char *bytes=ds_alloc_uninit(arena,(input.n-offset)/2+1);size_t count=0;int high=-1;if(!bytes)return 0;
            for(i=offset;i<input.n;i++) {
                unsigned c=(unsigned char)input.p[i],v;if(font_ps_space(c))continue;
                v=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:16;
                if(v==16)break;if(high<0)high=(int)v;else { bytes[count++]=(char)(high*16+v);high=-1; }
            }
            font->data=font_type1_decrypt(arena,(Str){bytes,count},55665,4);
        } else font->data=font_type1_decrypt(arena,(Str){input.p+offset,input.n-offset},55665,4);
        if(!font->data.p)return 0;
    } else font->data=input;
    ps=(FontPS){font->data,0};
    while((token=font_ps_token(&ps)).p && budget--) {
        double value;
        if(chars && ds_is(token,"end"))break;
        if(chars && token.n>1 && token.p[0]=='/') {
            Str program,name={token.p+1,token.n-1};
            if(!font_ps_number(font_ps_token(&ps),&value) || !font_type1_binary(font,&ps,value,&program))return 0;
            if(found==declared) {
                size_t capacity=declared<32768?declared*2:65536;FontType1Glyph *next;
                if(capacity<=found)return 0;next=ds_alloc(arena,capacity*sizeof(*next));if(!next)return 0;
                memcpy(next,font->glyphs,found*sizeof(*next));font->glyphs=next;declared=capacity;
            }
            font->glyphs[found++]=(FontType1Glyph){name,program,0};continue;
        }
        if(subrs && ds_is(token,"dup")) {
            double index;Str program,key;uint32_t address;FontType1Subr *entry;
            if(!font_ps_number(font_ps_token(&ps),&index) || !font_ps_number(font_ps_token(&ps),&value) ||
               !font_type1_binary(font,&ps,value,&program))return 0;
            if(!(index>=0 && index<=2147483647 && index==floor(index)))return 0;
            address=(uint32_t)index;key=(Str){(const char *)&address,sizeof(address)};
            entry=ds_map_get(&font->subr_index,key);
            if(!entry) {
                if(font->subr_index.n>=1048576)return 0;key=ds_copy(arena,key);entry=ds_alloc(arena,sizeof(*entry));
                if(!key.p || !entry || !ds_map_put(arena,&font->subr_index,key,entry))return 0;
            }
            entry->program=program;entry->decoded=0;if(index>=font->nsubrs)font->nsubrs=(size_t)index+1;
            continue;
        }
        if(token.n && token.p[0]=='/' && !ds_is(token,"/Subrs"))subrs=0;
        if(font_type1_field(font,&ps,token))continue;
        if(ds_is(token,"/Subrs")) {
            Str count=font_ps_token(&ps);
            if(ds_is(count,"[")) { if(!ds_is(font_ps_token(&ps),"]"))return 0;font->nsubrs=0;subrs=0;continue; }
            if(!font_ps_number(count,&value) || value<0 || value>2147483647 || value!=floor(value))return 0;
            /* Sparse retained subroutine addresses do not require a dense
             * allocation up to the highest original index. FreeType uses the
             * same indirection for subsetted Type1 Subrs dictionaries. */
            font->nsubrs=(size_t)value;chars=0;subrs=1;
        } else if(ds_is(token,"/CharStrings")) {
            if(!font_ps_number(font_ps_token(&ps),&value) || value<1 || value>65535)return 0;
            declared=(size_t)value;font->glyphs=ds_alloc(arena,declared*sizeof(*font->glyphs));if(!font->glyphs)return 0;chars=1;
        }
    }
    font->count=found;
    if(!found)return 0;
    if(font->buildchar_count) { font->buildchar=ds_alloc(arena,font->buildchar_count*sizeof(double));if(!font->buildchar)return 0; }
    /* GID zero is .notdef in the face interface, independently of dictionary order. */
    for(offset=0;offset<found;offset++)if(ds_is(font->glyphs[offset].name,".notdef")) {
        FontType1Glyph first=font->glyphs[0];font->glyphs[0]=font->glyphs[offset];font->glyphs[offset]=first;break;
    }
    if(offset==found) {
        FontType1Glyph *glyphs=ds_alloc(arena,(found+1)*sizeof(*glyphs));if(!glyphs)return 0;
        memcpy(glyphs+1,font->glyphs,found*sizeof(*glyphs));font->glyphs=glyphs;font->count=found+1;
    }
    return 1;
}
static Str font_type1_program(FontType1 *font,size_t gid,int subroutine) {
    if(subroutine) {
        uint32_t address=(uint32_t)gid;FontType1Subr *entry;
        if(gid>=font->nsubrs || gid>UINT32_MAX)return (Str){0};
        entry=ds_map_get(&font->subr_index,(Str){(const char *)&address,sizeof(address)});if(!entry)return (Str){0};
        if(!entry->decoded) { entry->program=font_type1_decrypt(font->arena,entry->program,4330,font->len_iv);entry->decoded=1; }
        return entry->program;
    }
    if(gid>=font->count)return (Str){0};
    if(!font->glyphs[gid].decoded) { font->glyphs[gid].program=font_type1_decrypt(font->arena,font->glyphs[gid].program,4330,font->len_iv);font->glyphs[gid].decoded=1; }
    return font->glyphs[gid].program;
}
typedef struct {
    FontType1 *font;FontGeometry *geometry;size_t *budget;
    double values[48],x,y,sbx,sby,width,tx,ty,other[48],flex_points[8][2];
    size_t count,nother,other_pos,nflex;int flex,ended,accent,metrics_only;double seac[5];uint32_t random;
} FontT1State;
static int font_t1_move(FontT1State *s,double dx,double dy) {
    FontTransform m=s->font->matrix;s->x+=dx;s->y+=dy;
    if(s->flex) {
        if(s->nflex==8)return 0;s->flex_points[s->nflex][0]=s->x;s->flex_points[s->nflex++][1]=s->y;return 1;
    }
    return font_geometry_move(s->geometry,m.a*s->x+m.c*s->y+m.e+s->tx,m.b*s->x+m.d*s->y+m.f+s->ty);
}
static int font_t1_line(FontT1State *s,double dx,double dy) {
    FontTransform m=s->font->matrix;
    if(!s->geometry->open && !font_geometry_move(s->geometry,m.a*s->x+m.c*s->y+m.e+s->tx,m.b*s->x+m.d*s->y+m.f+s->ty))return 0;
    s->x+=dx;s->y+=dy;
    return font_geometry_line(s->geometry,m.a*s->x+m.c*s->y+m.e+s->tx,m.b*s->x+m.d*s->y+m.f+s->ty);
}
static int font_t1_curve_absolute(FontT1State *s,double ax,double ay,double bx,double by,double x,double y) {
    FontTransform m=s->font->matrix;
    if(!s->geometry->open && !font_geometry_move(s->geometry,m.a*s->x+m.c*s->y+m.e+s->tx,m.b*s->x+m.d*s->y+m.f+s->ty))return 0;
    s->x=x;s->y=y;
    return font_geometry_curve(s->geometry,m.a*ax+m.c*ay+m.e+s->tx,m.b*ax+m.d*ay+m.f+s->ty,
        m.a*bx+m.c*by+m.e+s->tx,m.b*bx+m.d*by+m.f+s->ty,m.a*x+m.c*y+m.e+s->tx,m.b*x+m.d*y+m.f+s->ty);
}
static int font_t1_curve(FontT1State *s,double ax,double ay,double bx,double by,double dx,double dy) {
    double x=s->x+ax,y=s->y+ay;return font_t1_curve_absolute(s,x,y,x+bx,y+by,x+bx+dx,y+by+dy);
}
static int font_type1_execute(FontT1State *s,Str bytes,unsigned depth) {
    size_t pos=0;if(depth>16 || !bytes.p)return 0;
    while(pos<bytes.n && !s->ended) {
        unsigned op=(unsigned char)bytes.p[pos++];double *a=s->values;size_t n=s->count,i;
        if(!*s->budget)return 0;--*s->budget;
        if(op>=32) {
            double value;
            if(op<=246)value=(int)op-139;
            else if(op<=250) { if(pos==bytes.n)return 0;value=(op-247)*256+(unsigned char)bytes.p[pos++]+108; }
            else if(op<=254) { if(pos==bytes.n)return 0;value=-((int)op-251)*256-(unsigned char)bytes.p[pos++]-108; }
            else { if(bytes.n-pos<4)return 0;value=(int32_t)font_u32((const unsigned char *)bytes.p+pos);pos+=4; }
            if(n==48)return 0;a[s->count++]=value;continue;
        }
        if(op==10) {
            double sub;if(!n)return 0;sub=a[--s->count];if(!(sub>=0 && sub<s->font->nsubrs && floor(sub)==sub))return 0;
            if(!font_type1_execute(s,font_type1_program(s->font,(size_t)sub,1),depth+1))return 0;continue;
        }
        if(op==11)return depth!=0;
        if(op==1 || op==3) { if(n%2)return 0; }
        else if(op==4 || op==21 || op==22) {
            if(n!=(op==21?2u:1u) || !font_t1_move(s,op==4?0:a[0],op==22?0:a[n-1]))return 0;
        } else if(op==5) { if(n!=2 || !font_t1_line(s,a[0],a[1]))return 0; }
        else if(op==6 || op==7) { if(n!=1 || !font_t1_line(s,op==6?a[0]:0,op==7?a[0]:0))return 0; }
        else if(op==8) { if(n!=6 || !font_t1_curve(s,a[0],a[1],a[2],a[3],a[4],a[5]))return 0; }
        else if(op==9) { if(n || !font_geometry_close(s->geometry))return 0; }
        else if(op==13) { if(n!=2)return 0;s->x=s->sbx=a[0];s->y=s->sby=0;s->width=a[1];if(s->metrics_only) { s->ended=1;return 1; } }
        else if(op==14) { if(n || !font_geometry_close(s->geometry))return 0;s->ended=1; }
        else if(op==30 || op==31) {
            if(n!=4 || !(op==30?font_t1_curve(s,0,a[0],a[1],a[2],a[3],0):font_t1_curve(s,a[0],0,a[1],a[2],0,a[3])))return 0;
        } else if(op==12) {
            if(pos==bytes.n)return 0;op=(unsigned char)bytes.p[pos++];
            if(op==0) { /* dotsection has no effect on an unhinted outline. */ }
            else if(op==1 || op==2) { if(n!=6)return 0; }
            else if(op==6) { if(n!=5)return 0;memcpy(s->seac,a,5*sizeof(double));s->accent=s->ended=1; }
            else if(op==7) { if(n!=4)return 0;s->x=s->sbx=a[0];s->y=s->sby=a[1];s->width=a[2];if(s->metrics_only) { s->ended=1;return 1; } }
            else if(op==12) { if(n<2 || !a[n-1])return 0;a[n-2]/=a[n-1];if(!isfinite(a[n-2]))return 0;s->count--;continue; }
            else if(op==16) {
                double count,sub;size_t first;
                if(n<2)return 0;count=a[n-2];sub=a[n-1];
                if(!(count>=0 && count<=n-2 && floor(count)==count && sub>=0 && sub<=65535 && floor(sub)==sub))return 0;
                first=n-2-(size_t)count;s->other_pos=s->nother=0;
                if(sub==1) { s->flex=1;s->nflex=0; }
                else if(sub==2) { if(!s->flex)return 0; }
                else if(sub==0) {
                    double (*p)[2]=s->flex_points;
                    if(!s->flex || s->nflex!=7)return 0;s->flex=0;
                    if(!font_t1_curve_absolute(s,p[1][0],p[1][1],p[2][0],p[2][1],p[3][0],p[3][1]) ||
                       !font_t1_curve_absolute(s,p[4][0],p[4][1],p[5][0],p[5][1],p[6][0],p[6][1]))return 0;
                    s->other[0]=s->x;s->other[1]=s->y;s->nother=2;
                } else if(sub==3 && count==1) { s->other[0]=a[first];s->nother=1; }
                else if(sub>=14 && sub<=18) {
                    size_t points=(size_t)sub-13+(sub==18),masters=s->font->nweights,j,k,delta=first+points;
                    if(!masters || count!=points*masters)return 0;
                    for(j=0;j<points;j++) {
                        double value=a[first+j];for(k=1;k<masters;k++)value+=a[delta++]*s->font->weights[k];
                        if(!isfinite(value))return 0;s->other[j]=value;
                    }
                    s->nother=points;
                } else if(sub==19 && count==1 && s->font->nweights) {
                    double index=a[first];size_t k;
                    if(!(index>=0 && floor(index)==index && index<=s->font->buildchar_count && s->font->nweights<=s->font->buildchar_count-(size_t)index))return 0;
                    for(k=0;k<s->font->nweights;k++)s->font->buildchar[(size_t)index+k]=s->font->weights[k];
                } else if(sub>=20 && sub<=23 && count==2) {
                    double x=a[first],y=a[first+1];if(sub==23 && !y)return 0;
                    s->other[0]=sub==20?x+y:sub==21?x-y:sub==22?x*y:x/y;if(!isfinite(s->other[0]))return 0;s->nother=1;
                } else if((sub==24 && count==2) || (sub==25 && count==1)) {
                    double index=a[first+(sub==24)];
                    if(!(index>=0 && floor(index)==index && index<s->font->buildchar_count))return 0;
                    if(sub==24)s->font->buildchar[(size_t)index]=a[first];else { s->other[0]=s->font->buildchar[(size_t)index];s->nother=1; }
                } else if(sub==27 && count==4) { s->other[0]=a[first+2]<=a[first+3]?a[first]:a[first+1];s->nother=1; }
                else if(sub==28 && count==0) { s->other[0]=font_program_random(&s->random)/4294967296.0;s->nother=1; }
                else if(sub==12 || sub==13)first=0;
                else { memcpy(s->other,a+first,(size_t)count*sizeof(double));s->nother=(size_t)count; }
                s->count=first;continue;
            } else if(op==17) { if(n==48 || s->other_pos>=s->nother)return 0;a[s->count++]=s->other[s->other_pos++];continue; }
            else if(op==33) { if(n!=2)return 0;s->x=a[0];s->y=a[1]; }
            else return 0;
        } else return 0;
        for(i=0;i<s->count;i++)if(!isfinite(a[i]))return 0;s->count=0;
    }
    return 1;
}
static size_t font_type1_named_gid(const FontType1 *font,Str name) {
    size_t i;for(i=0;i<font->count;i++)if(ds_eq(font->glyphs[i].name,name))return i;return 0;
}
static int font_type1_outline_at(FontType1 *font,size_t gid,FontGeometry *geometry,double dx,double dy,double *advance,size_t *budget,unsigned depth) {
    FontT1State state={0};FontTransform matrix=font->matrix;
    if(depth>8)return 0;if(font->buildchar_count)memset(font->buildchar,0,font->buildchar_count*sizeof(double));state.font=font;state.geometry=geometry;state.tx=dx;state.ty=dy;state.budget=budget;state.random=(uint32_t)gid+1;
    if(!font_type1_execute(&state,font_type1_program(font,gid,0),0) || !state.ended || !font_geometry_close(geometry))return 0;
    if(advance)*advance=state.width*hypot(matrix.a,matrix.b);
    if(state.accent) {
        unsigned b,a;size_t bg,ag;double x,y;
        if(!(state.seac[3]>=0 && state.seac[3]<256 && floor(state.seac[3])==state.seac[3] && state.seac[4]>=0 && state.seac[4]<256 && floor(state.seac[4])==state.seac[4]))return 0;
        b=font_cff_standard_encoding[(unsigned)state.seac[3]];a=font_cff_standard_encoding[(unsigned)state.seac[4]];
        bg=font_type1_named_gid(font,(Str){font_cff_names[b],strlen(font_cff_names[b])});ag=font_type1_named_gid(font,(Str){font_cff_names[a],strlen(font_cff_names[a])});
        if(!bg || !ag)return 0;x=state.sbx+state.seac[1]-state.seac[0];y=state.sby+state.seac[2];
        if(!font_type1_outline_at(font,bg,geometry,dx,dy,NULL,budget,depth+1) ||
           !font_type1_outline_at(font,ag,geometry,dx+matrix.a*x+matrix.c*y,dy+matrix.b*x+matrix.d*y,NULL,budget,depth+1))return 0;
    }
    return 1;
}
static int font_type1_outline(FontType1 *font,size_t gid,FontGeometry *geometry,double *advance) {
    size_t budget=65536;return font_type1_outline_at(font,gid,geometry,0,0,advance,&budget,0);
}
static int font_type1_advance(FontType1 *font,size_t gid,double *advance) {
    FontT1State state={0};FontGeometry geometry={0};size_t budget=65536;
    if(font->buildchar_count)memset(font->buildchar,0,font->buildchar_count*sizeof(double));geometry.budget=32768;state.geometry=&geometry;state.font=font;state.budget=&budget;state.metrics_only=1;state.random=(uint32_t)gid+1;
    if(!font_type1_execute(&state,font_type1_program(font,gid,0),0) || !state.ended)return 0;
    *advance=state.width*hypot(font->matrix.a,font->matrix.b);return isfinite(*advance);
}
