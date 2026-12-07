/* Empty-password Standard security handler, revisions 2/3 and revision 4.
 * MD5 and RC4 here implement the legacy PDF file format, not a security API. */
#include "pdf_md5_constants.h"
static void p_md5(const unsigned char *input,size_t length,unsigned char digest[16]) {
    static const unsigned shifts[16]={7,12,17,22,5,9,14,20,4,11,16,23,6,10,15,21};
    uint32_t h[4]={0x67452301,0xefcdab89,0x98badcfe,0x10325476};size_t blocks=length/64+1+(length%64>=56),block,i;
    for(block=0;block<blocks;block++) {
        unsigned char bytes[64]={0};uint32_t words[16],a=h[0],b=h[1],c=h[2],d=h[3];
        size_t start=block*64;
        for(i=0;i<64;i++) {
            size_t at=start+i;
            if(at<length) bytes[i]=input[at];else if(at==length) bytes[i]=128;
        }
        if(block+1==blocks) { uint64_t bits=(uint64_t)length*8;for(i=0;i<8;i++) bytes[56+i]=(unsigned char)(bits>>(i*8)); }
        for(i=0;i<16;i++) words[i]=(uint32_t)bytes[i*4]|((uint32_t)bytes[i*4+1]<<8)|((uint32_t)bytes[i*4+2]<<16)|((uint32_t)bytes[i*4+3]<<24);
        for(i=0;i<64;i++) {
            uint32_t f,g,t=d,value;unsigned shift=shifts[(i/16)*4+i%4];
            if(i<16) { f=(b&c)|(~b&d);g=(uint32_t)i; }
            else if(i<32) { f=(d&b)|(~d&c);g=(uint32_t)(5*i+1)%16; }
            else if(i<48) { f=b^c^d;g=(uint32_t)(3*i+5)%16; }
            else { f=c^(b|~d);g=(uint32_t)(7*i)%16; }
            value=a+f+p_md5_k[i]+words[g];d=c;c=b;b+=(value<<shift)|(value>>(32-shift));a=t;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;
    }
    for(i=0;i<16;i++) digest[i]=(unsigned char)(h[i/4]>>(8*(i%4)));
}
static void p_rc4(unsigned char *data,size_t length,const unsigned char *key,size_t key_length) {
    unsigned char state[256],temp;unsigned i,j=0;size_t k;
    for(i=0;i<256;i++) state[i]=(unsigned char)i;
    for(i=0;i<256;i++) { j=(j+state[i]+key[i%key_length])&255;temp=state[i];state[i]=state[j];state[j]=temp; }
    i=j=0;
    for(k=0;k<length;k++) { i=(i+1)&255;j=(j+state[i])&255;temp=state[i];state[i]=state[j];state[j]=temp;data[k]^=state[(state[i]+state[j])&255]; }
}
static int p_crypt_open(PDoc *d) {
    static const unsigned char padding[32]={0x28,0xbf,0x4e,0x5e,0x4e,0x75,0x8a,0x41,0x64,0x00,0x4e,0x56,0xff,0xfa,0x01,0x08,0x2e,0x2e,0x00,0xb6,0xd0,0x68,0x3e,0x80,0x2f,0x0c,0xa9,0xfe,0x64,0x53,0x69,0x7a};
    PValue *e,*owner,*user,*meta;unsigned char buffer[128],hash[16],check[32],key[16];size_t n=0,i,j;int revision,version;uint32_t permissions;
    if(!d->encrypt || d->encrypt->kind==P_NULL) return 1;
    e=p_resolve(d,d->encrypt);if(!e) return 0;
    {
        size_t r=p_size(p_field(d,e,"R"),0),v=p_size(p_field(d,e,"V"),0);
        if(!p_named(p_field(d,e,"Filter"),"Standard") || r<2 || r>4 || v>4) return p_error(d,"unsupported PDF encryption (Standard revisions 2 through 4 are supported)");
        revision=(int)r;version=(int)v;
    }
    if(version==4) {
        PValue *stm=p_field(d,e,"StmF"),*str=p_field(d,e,"StrF"),*filters=p_field(d,e,"CF"),*cf=NULL;
        size_t k;
        if(!stm || !str || stm->kind!=P_NAME || str->kind!=P_NAME || !ds_eq(stm->str,str->str)) return p_error(d,"unsupported PDF crypt filter selection");
        if(filters && filters->kind==P_DICT) for(k=0;k<filters->count;k++) if(ds_eq(filters->pairs[k].key,stm->str)) cf=p_resolve(d,filters->pairs[k].value);
        d->crypt_aes=p_named(p_field(d,cf,"CFM"),"AESV2");
        if(!d->crypt_aes && !p_named(p_field(d,cf,"CFM"),"V2")) return p_error(d,"unsupported PDF crypt filter");
    }
    owner=p_field(d,e,"O");user=p_field(d,e,"U");
    if(!owner || !user || owner->kind!=P_STRING || user->kind!=P_STRING || owner->str.n!=32 || user->str.n<16 || d->file_id.n>32) return p_error(d,"invalid PDF security dictionary");
    d->key_length=revision==2?5:p_size(p_field(d,e,"Length"),40)/8;
    if(d->key_length<5 || d->key_length>16) return p_error(d,"invalid PDF encryption key length");
    if(d->crypt_aes && d->key_length!=16) return p_error(d,"invalid PDF AES key length");
    {
        double value=p_num(p_field(d,e,"P"),0);
        if(value<-2147483648.0 || value>4294967295.0) return p_error(d,"invalid PDF encryption permissions");
        permissions=(uint32_t)(int64_t)value;
    }
    meta=p_field(d,e,"EncryptMetadata");d->encrypt_metadata=!(meta && meta->kind==P_WORD && ds_is(meta->str,"false"));
    memcpy(buffer+n,padding,32);n+=32;memcpy(buffer+n,owner->str.p,32);n+=32;
    for(i=0;i<4;i++) buffer[n++]=(unsigned char)(permissions>>(8*i));
    if(d->file_id.n) memcpy(buffer+n,d->file_id.p,d->file_id.n);n+=d->file_id.n;
    if(revision>=4 && !d->encrypt_metadata) { memset(buffer+n,255,4);n+=4; }
    p_md5(buffer,n,hash);if(revision>=3) for(i=0;i<50;i++) p_md5(hash,d->key_length,hash);
    memcpy(d->file_key,hash,d->key_length);
    if(revision==2) { memcpy(check,padding,32);p_rc4(check,32,d->file_key,d->key_length);n=32; }
    else {
        memcpy(buffer,padding,32);if(d->file_id.n) memcpy(buffer+32,d->file_id.p,d->file_id.n);
        p_md5(buffer,32+d->file_id.n,check);p_rc4(check,16,d->file_key,d->key_length);
        for(i=1;i<=19;i++) { for(j=0;j<d->key_length;j++) key[j]=d->file_key[j]^(unsigned char)i;p_rc4(check,16,key,d->key_length); }n=16;
    }
    if(user->str.n<n || memcmp(check,user->str.p,n)) return p_error(d,"PDF requires a password; password-protected documents are unsupported");
    d->crypt_ready=1;return 1;
}
static int p_crypt_bytes(PDoc *d,Str *bytes,const unsigned char *key,size_t length) {
    if(d->crypt_aes) {
        struct AES_ctx aes;size_t n=bytes->n,padding,i;
        if(n<32 || n%16) return p_error(d,"invalid PDF AES ciphertext length");
        AES_init_ctx_iv(&aes,key,(const uint8_t *)bytes->p);
        n-=16;memmove((char *)bytes->p,bytes->p+16,n);
        AES_CBC_decrypt_buffer(&aes,(uint8_t *)bytes->p,(uint32_t)n);
        padding=(unsigned char)bytes->p[n-1];
        if(!padding || padding>16 || padding>n) return p_error(d,"invalid PDF AES padding");
        for(i=0;i<padding;i++) if((unsigned char)bytes->p[n-1-i]!=padding) return p_error(d,"invalid PDF AES padding");
        bytes->n=n-padding;
    } else p_rc4((unsigned char *)bytes->p,bytes->n,key,length);
    return 1;
}
static size_t p_object_key(PDoc *d,unsigned id,unsigned gen,unsigned char hash[16]) {
    unsigned char key[25];size_t n=d->key_length,i,length=n+5;
    memcpy(key,d->file_key,n);for(i=0;i<3;i++) key[n++]=(unsigned char)(id>>(8*i));for(i=0;i<2;i++) key[n++]=(unsigned char)(gen>>(8*i));
    if(d->crypt_aes) { memcpy(key+n,"sAlT",4);n+=4; }
    p_md5(key,n,hash);return length<16?length:16;
}
static int p_crypt_strings(PDoc *d,PValue *v,const unsigned char *key,size_t length) {
    size_t i;
    if(v->kind==P_STRING) return p_crypt_bytes(d,&v->str,key,length);
    else if(v->kind==P_ARRAY) { for(i=0;i<v->count;i++) if(!p_crypt_strings(d,v->items[i],key,length)) return 0; }
    else if(v->kind==P_DICT) { for(i=0;i<v->count;i++) if(!p_crypt_strings(d,v->pairs[i].value,key,length)) return 0; }
    return 1;
}
static int p_crypt_object(PDoc *d,PValue *v,unsigned id,unsigned gen) {
    unsigned char hash[16];size_t n=p_object_key(d,id,gen,hash);
    if(!p_crypt_strings(d,v,hash,n)) return 0;
    if(v->has_stream && (d->encrypt_metadata || !p_named(p_get(v,"Type"),"Metadata"))) { v->encrypted=1;v->crypt_id=id;v->crypt_gen=gen; }
    return 1;
}
static Str p_decrypt_stream(PDoc *d,PValue *v,Str raw) {
    unsigned char hash[16];size_t n=p_object_key(d,v->crypt_id,v->crypt_gen,hash);Str data;
    data=p_decode_keep(d,raw.p,raw.n);if(data.p && !p_crypt_bytes(d,&data,hash,n)) return (Str){0};return data;
}
