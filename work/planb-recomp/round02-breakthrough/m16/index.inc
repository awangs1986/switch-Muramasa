/* Saved directory-name hashes only. Real offsets, types, duplicate order,
 * collision handling and final name equality all remain in npa_archive_index.
 * The reader never takes a guest address or file offset from the sidecar. */
static const uint8_t *m16_hashes(uint32_t key,uint32_t count,const uint8_t *dir,unsigned len) {
    if (!m16.index || M16_GET(bad)) return NULL;
    unsigned fingerprint=m16_crc(dir,len), left=m16.index_len;
    const uint8_t *p=m16.index;
    while (left>=16) {
        unsigned n=m16_u32(p+4);
        if (!n || n>(left-16)/4) return NULL;
        if (n==count && key==m16_u32(p) && len==m16_u32(p+8) && fingerprint==m16_u32(p+12))
            return p+16;
        p+=16+n*4; left-=16+n*4;
    }
    return NULL;
}

static void m16_index_mount(void) {
    char path[800];
    int n=snprintf(path,sizeof path,"%s/cache/m16/index.m16",guest_game_root());
    if (n<0 || (size_t)n>=sizeof path) return;
    FILE *f=fopen(path,"rb");
    if (!f) return;
    uint8_t head[16];
    if (fread(head,1,16,f)==16 && !memcmp(head,"M16IDX01",8)) {
        unsigned len=m16_u32(head+8);
        if (len && len<=4u*1024*1024) {
            uint8_t *p=malloc(len);
            if (p && fread(p,1,len,f)==len && fgetc(f)==EOF &&
                m16_crc(p,len)==m16_u32(head+12)) {
                m16.index=p;
                m16.index_len=len;
            } else free(p);
        }
    }
    fclose(f);
}
#ifndef __SWITCH__
static void m16_save_hashes(uint32_t key,uint32_t count,const uint8_t *dir,
                            unsigned len,const uint32_t *hashes) {
    char path[1024];
    uint32_t meta[]={key,count,len,m16_crc(dir,len)};
    unsigned id=M16_ADD(idx_files,1);
    if (id>=32) return;
    int n=snprintf(path,sizeof path,"%s/index-%04u.bin",m16.capture_dir,id);
    if (n<0 || (size_t)n>=sizeof path) return;
    FILE *f=fopen(path,"wbx");
    if (!f) { M16_ADD(bad,1); return; }
    int ok=fwrite(meta,1,16,f)==16 && fwrite(hashes,4,count,f)==count;
    if (fclose(f) || !ok) M16_ADD(bad,1);
}
#endif
