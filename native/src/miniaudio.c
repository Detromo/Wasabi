// The WAV, MP3 and FLAC readers of miniaudio, and stb_vorbis for OGG. No devices, engine or encoders.
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DEVICE_IO
#define MA_NO_THREADING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_VORBIS
#define MA_DR_MP3_FLOAT_OUTPUT
#include "miniaudio.h"
#include <io.h>
#include <stdio.h>
#include <stdlib.h>

// miniaudio shows these readers only to its own source, so here are the few functions that audio.cpp needs.
static size_t file_read(void* f, void* to, size_t n) { return _fread_nolock(to, 1, n, (FILE*)f); }
static ma_bool32 file_seek(void* f, int by, int from) { return !_fseeki64_nolock((FILE*)f, by, from == 0 ? SEEK_SET : from == 1 ? SEEK_CUR : SEEK_END); }
static ma_bool32 wav_seek_file(void* f, int by, ma_dr_wav_seek_origin from) { return file_seek(f, by, (int)from); }
static ma_bool32 flac_seek_file(void* f, int by, ma_dr_flac_seek_origin from) { return file_seek(f, by, (int)from); }
static ma_bool32 file_tell(void* f, ma_int64* at) { return (*at = _ftelli64_nolock((FILE*)f)) >= 0; }

void* wav_open(void* file, int* rate, int* channels, int* floats, long long* length) {
    ma_dr_wav* w = malloc(sizeof *w);
    if (!w || !ma_dr_wav_init(w, file_read, wav_seek_file, file_tell, file, NULL)) return free(w), NULL;
    *rate = (int)w->sampleRate, *channels = w->channels, *length = (long long)w->totalPCMFrameCount;
    *floats = w->translatedFormatTag == MA_DR_WAVE_FORMAT_IEEE_FLOAT;
    return w;
}
int wav_read(void* w, float* out, int frames) { return (int)ma_dr_wav_read_pcm_frames_f32(w, (ma_uint64)frames, out); }
int wav_seek(void* w, long long frame) { return ma_dr_wav_seek_to_pcm_frame(w, (ma_uint64)frame); }
void wav_close(void* w) { ma_dr_wav_uninit(w), free(w); }

void* flac_open(void* file, int* rate, int* channels, long long* length) {
    ma_dr_flac* f = ma_dr_flac_open(file_read, flac_seek_file, file_tell, file, NULL);
    if (f) *rate = (int)f->sampleRate, *channels = f->channels, *length = f->totalPCMFrameCount ? (long long)f->totalPCMFrameCount : -1;
    return f;
}
int flac_read(void* f, float* out, int frames) { return (int)ma_dr_flac_read_pcm_frames_f32(f, (ma_uint64)frames, out); }
int flac_seek(void* f, long long frame) { return ma_dr_flac_seek_to_pcm_frame(f, (ma_uint64)frame); }
void flac_close(void* f) { ma_dr_flac_close(f); }

void* mp3_new(void) { return malloc(sizeof(ma_dr_mp3dec)); }
void mp3_reset(void* d) { ma_dr_mp3dec_init(d); }
int mp3_decode(void* d, const unsigned char* bytes, int size, float* pcm, int* channels) {  // one whole frame
    ma_dr_mp3dec_frame_info info;
    int n = ma_dr_mp3dec_decode_frame(d, bytes, size, pcm, &info);
    *channels = info.channels;
    return n;
}

#include <assert.h>
#undef assert
#define assert(x) ((void)0)  // a damaged file must not stop the program
static void* zeroed(size_t n) { return n < ((size_t)1 << 28) ? calloc(1, n) : NULL; }
#define malloc zeroed  // it frees what it never set when a file is damaged
#define fgetc _fgetc_nolock
#define fread _fread_nolock
#define fseek _fseek_nolock
#define ftell _ftell_nolock
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#include "stb_vorbis.c"
