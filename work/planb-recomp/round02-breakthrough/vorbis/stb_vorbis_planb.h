/*
 * Minimal declarations for the vendored stb_vorbis.c (v1.22, public
 * domain / MIT dual licence; full text at the end of stb_vorbis.c).
 *
 * The B04 host shim only needs the in-memory pull API: open an Ogg Vorbis
 * stream that already sits in guest memory, decode interleaved 16-bit
 * stereo, seek, and close.  Keeping the declarations local means the
 * translation unit that uses them stays C99 and Win32-header free, so the
 * exact same decoder feeds both the Windows x64 waveOut host and the
 * Switch ARM64 libnx audout host.
 */
#ifndef B04_STB_VORBIS_PLANB_H
#define B04_STB_VORBIS_PLANB_H

typedef struct {
    char *alloc_buffer;
    int alloc_buffer_length_in_bytes;
} stb_vorbis_alloc;

typedef struct stb_vorbis stb_vorbis;

typedef struct {
    unsigned int sample_rate;
    int channels;

    unsigned int setup_memory_required;
    unsigned int setup_temp_memory_required;
    unsigned int temp_memory_required;

    int max_frame_size;
} stb_vorbis_info;

stb_vorbis *stb_vorbis_open_memory(const unsigned char *data, int len,
                                   int *error,
                                   const stb_vorbis_alloc *alloc_buffer);
stb_vorbis_info stb_vorbis_get_info(stb_vorbis *f);
unsigned int stb_vorbis_stream_length_in_samples(stb_vorbis *f);
int stb_vorbis_get_samples_short_interleaved(stb_vorbis *f, int channels,
                                             short *buffer, int num_shorts);
int stb_vorbis_seek(stb_vorbis *f, unsigned int sample_number);
void stb_vorbis_close(stb_vorbis *f);

/* STBVorbisError values this shim reports. */
#define B04_VORBIS__no_error 0
#define B04_VORBIS_outofmem 3
#define B04_VORBIS_need_more_data 1

#endif /* B04_STB_VORBIS_PLANB_H */
