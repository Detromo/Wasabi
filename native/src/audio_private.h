// Shared by audio.cpp and aac.cpp only.
#pragma once
#include <stdio.h>
#include <memory>
#include "audio.h"

struct Raw {  // one open file, in its own sample rate and channels
    int rate = 0, channels = 0;
    bool broken = false;  // part of the file could not be read: the end that read() found is not the real one
    virtual ~Raw() = default;
    virtual int read(float* out, int frames) = 0;  // may give fewer than asked; 0: end
    virtual bool seek(long long frame) = 0;        // past the end is fine: read() then gives 0
    virtual long long length() = 0;                // frames, -1 if unknown
};

FILE* open_file(const Str& path);
std::unique_ptr<Raw> open_aac(const Str& path);
double aac_seconds(const Str& path);  // from the headers, without Media Foundation; -1 if unreadable
std::unique_ptr<Raw> open_wma(const Str& path);
double wma_seconds(const Str& path);
bool aac_missing();                   // true if the last failure was Windows lacking Media Foundation
bool is_opus(FILE*);                  // Ogg with Opus inside
std::unique_ptr<Raw> open_opus(FILE*);
double opus_seconds(FILE*);

extern "C" {  // miniaudio.c
void* wav_open(void* file, int* rate, int* channels, int* floats, long long* length);
int wav_read(void*, float* out, int frames);
int wav_seek(void*, long long frame);
void wav_close(void*);
void* flac_open(void* file, int* rate, int* channels, long long* length);  // length -1: unknown
int flac_read(void*, float* out, int frames);
int flac_seek(void*, long long frame);
void flac_close(void*);
void* mp3_new();  // free() it
void mp3_reset(void*);
int mp3_decode(void*, const unsigned char* bytes, int size, float* pcm, int* channels);
}
