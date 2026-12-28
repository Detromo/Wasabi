// run.ps1: fast alone links aac level miniaudio opus
// Files made by Windows' own encoders, and damage to them. Usage: media_test.exe <temp folder>
// It runs alone: the program under test gives up on Windows after 3 or 10 s without an answer, so a busy laptop could
// make it fail for no fault of its own.
#include "../src/audio.cpp"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <string>
#include <thread>
#include <vector>
#include "audio_check.h"

// Damage that once made Media Foundation wait for ever while opening: the version of the index at the end of a file in
// fragments.
static void damaged_index(const Str& good) {
    std::string bad = get(good);
    size_t at = bad.rfind("tfra");
    CHECK(at != std::string::npos && at + 4 < bad.size(), "the fragmented MP4 to end with an index");
    if (at == std::string::npos || at + 4 >= bad.size()) return;
    bad[at + 4] = char(178);
    Str path = dir + L"\\damaged index.mp4";
    put(path, bad);
    Watch watch("fragmented MP4 with a damaged index");
    auto file = Decoder::open(path, 2);
    CHECK(file && decode_all(*file).size() / 2 >= size_t(TONE), "a file with a damaged index to play all the same");
}

// Everything after the index used to be cut off, although sound can follow it: the index moved to the middle.
static void moved_index(const Str& good) {
    std::string whole = get(good);
    size_t at = whole.rfind("mfra"), middle = 0;
    for (int i = 0; i < 3 && middle != std::string::npos; i++) middle = whole.find("moof", middle + 1);
    CHECK(at != std::string::npos && at > 4 && middle != std::string::npos && middle < at, "the fragmented MP4 to have fragments and an index");
    if (at == std::string::npos || middle == std::string::npos || middle >= at) return;
    const std::string index = whole.substr(at - 4);
    whole.resize(at - 4);
    whole.insert(middle - 4, index);
    Str path = dir + L"\\moved index.mp4";
    put(path, whole);
    Watch watch("fragmented MP4 with the index in the middle");
    auto file = Decoder::open(path, 2);
    CHECK(file && decode_all(*file).size() / 2 >= size_t(TONE), "a file with its index in the middle to play fully");
}

static int files_like(const Str& pattern) {
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n++; while (FindNextFileW(search, &found));
    FindClose(search);
    return n;
}

// A clip of a file that can only partly be read must not pass for saved.
struct Cut { double start, end; bool remove, boost; const char* what; };

static void broken_clips(const Str& path, const char* damage, std::initializer_list<Cut> cuts) {
    const std::string original = get(path);
    const int before = files_like(dir + L"\\*");
    char text[200];
    for (const Cut& c : cuts) {
        Watch watch(std::string(damage) + ": " + c.what);
        Str error, saved = save_clip(path, c.start, c.end, c.remove, c.boost, error);
        snprintf(text, sizeof text, "%s, %s: an error that part of the file cannot be read", damage, c.what);
        that(saved.empty() && error == L"part of the file cannot be read", text, __FILE__, __LINE__);
        if (!saved.empty()) DeleteFileW(saved.c_str());
    }
    snprintf(text, sizeof text, "%s: no clip and no unfinished file to be left behind", damage);
    that(files_like(dir + L"\\*") == before, text, __FILE__, __LINE__);
    snprintf(text, sizeof text, "%s: the damaged original to stay byte for byte the same", damage);
    that(get(path) == original, text, __FILE__, __LINE__);
}

// A header that states less than there is: the file plays to the end, but a jump past the stated end is refused.
static void short_header(const Str& good) {
    std::string bad = get(good);
    const size_t at = bad.find("mvhd");  // the length of the whole movie; version 1 has 64-bit times
    const bool known = at != std::string::npos && at + 36 <= bad.size() && bad[at + 4] == 1;
    CHECK(known, "the fragmented MP4 to state its length as Windows writes it");
    if (!known) return;
    bad.replace(at + 28, 8, be(0, 4) + bad.substr(at + 24, 4));  // as many units as one second has
    Str path = dir + L"\\short header.mp4";
    put(path, bad);
    {
        Watch watch("fragmented MP4 whose header states too little");
        auto file = Decoder::open(path, 2);
        CHECK(file && decode_all(*file).size() / 2 >= size_t(TONE), "a file whose header states too little to play fully");
    }
    broken_clips(path, "header states too little",
                 {{1.5, 2, true, false, "cutting a part out"}, {1.5, 2, true, true, "cutting a part out, boosted"},
                  {2.5, 2.9, false, false, "a clip past the stated end"}});
}

// A file that has lost its end: a jump into what is missing is refused, and so is sound that just stops short.
static void lost_end(const Str& good) {
    const std::string whole = get(good);
    Str path = dir + L"\\lost end.wma";
    put(path, whole.substr(0, whole.size() * 2 / 5));
    broken_clips(path, "WMA without its end",
                 {{2.5, 2.9, true, false, "cutting a part out"}, {2.5, 2.9, true, true, "cutting a part out, boosted"}});

    put(path, whole.substr(0, whole.size() * 3 / 5));  // played from the start, without a jump that could fail
    broken_clips(path, "WMA cut short",
                 {{0, -1, false, false, "a clip of the whole file"}, {0.5, 2.9, false, false, "a clip over the loss"},
                  {0, 2.9, false, true, "a boosted clip over the loss"}});
    {
        Watch cut_short("WMA cut short");
        auto file = Decoder::open(path, 2);
        CHECK(bool(file), "a WMA cut short to open");
        if (file) {
            const size_t count = decode_all(*file).size() / 2;
            CHECK(count > 0 && count < size_t(TONE - RATE / 2) && file->broken(), "a WMA that stops short of its length to count as damaged");
        }
    }

    put(path, whole);
    Watch watch("WMA that loses its end while open");
    auto file = Decoder::open(path, 2);
    CHECK(bool(file), "the whole WMA to open");
    if (!file) return;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER to{};
    to.QuadPart = static_cast<long long>(whole.size() / 2);
    const bool cut = h != INVALID_HANDLE_VALUE && SetFilePointerEx(h, to, nullptr, FILE_BEGIN) && SetEndOfFile(h);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(cut, "the test to be able to cut the open file short");
    float piece[2048];
    file->seek(120000);
    CHECK(file->read(piece, 1024) == 0 && file->broken(), "a refused jump before the end to count as damage");
}

// Playing must not go on into the next file as if this one had ended: the player then says that it cannot be read.
static void broken_play(const Str& bad, const Str& good) {
    Watch watch("playing a file with a damaged frame length");
    auto engine = std::make_unique<Engine>();
    engine->now.source.token = 1, engine->next.source.token = 2;
    engine->now.file = Decoder::open(bad, 2), engine->next.file = Decoder::open(good, 2);
    CHECK(engine->now.file && engine->next.file, "both files to open");
    if (!engine->now.file || !engine->next.file) return;
    engine->jump(0);
    std::vector<float> block(2048);
    for (int i = 0; i < 1000 && engine->join_at < 0 && engine->render(block.data(), 1024) > 0; i++) {}
    CHECK(engine->join_at < 0 && engine->now.source.token == 1 && engine->now.file->broken(), "a broken file not to be joined to the next");
}

static void broken_clips_locked(const Str& path) {  // broken_clips() reads the whole file, which is locked here
    Str error, saved = save_clip(path, 0, -1, false, false, error);
    CHECK(saved.empty() && error == L"part of the file cannot be read", "raw AAC: a clip over the unreadable part to be refused");
    if (!saved.empty()) DeleteFileW(saved.c_str());
}

// A disk that cannot be read, in bare AAC: a part of the file is locked by another handle.
static void unreadable_part(const Str& good) {
    const DWORD half = DWORD(get(good).size() / 2);
    HANDLE other = CreateFileW(good.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    Watch watch("raw AAC with a part that cannot be read");
    auto open = Decoder::open(good, 2);  // before the lock: all frames are found, and one then cannot be read
    const bool locked = other != INVALID_HANDLE_VALUE && LockFile(other, half, 0, 2000, 0);
    CHECK(open && locked, "raw AAC: the test to be able to open the file and lock a part of it");
    if (open && locked) {
        decode_all(*open);
        CHECK(open->broken(), "raw AAC: a frame that cannot be read while playing to count as damage");
        open = Decoder::open(good, 2);  // after it: the frames can only be counted up to the lock
        CHECK(open && decode_all(*open).size() / 2 < size_t(TONE * 3 / 4) && open->broken(),
              "raw AAC: frames that cannot be counted to count as damage");
        open.reset();
        broken_clips_locked(good);
    }
    if (locked) UnlockFile(other, half, 0, 2000, 0);
    if (other != INVALID_HANDLE_VALUE) CloseHandle(other);
}

// Damage that once made Media Foundation wait for ever after a jump: how long one sound frame in the fourth fragment
// lasts. The program has to give up on it, and open other files as before.
static void damaged_length(const Str& good) {
    std::string bad = get(good);
    size_t at = 0;
    for (int i = 0; i < 4 && at != std::string::npos; i++) at = bad.find("moof", at + 1);
    if (at != std::string::npos) at = bad.find(std::string("\0\0\4\0", 4), at + 200);  // 1024, as written for every frame
    CHECK(at != std::string::npos, "the fragmented MP4 to have a fourth fragment with frame lengths");
    if (at == std::string::npos) return;
    bad[at] = char(195);
    Str path = dir + L"\\damaged length.mp4";
    put(path, bad);
    // Above normal, as the player is: a call is then given up sooner, so that this does not take long
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    broken_clips(path, "damaged frame length",
                 {{1.5, 2, true, false, "cutting a part out"}, {1.5, 2, true, true, "cutting a part out, boosted"},
                  {0.5, 2.9, false, false, "a clip"}, {2.5, 2.9, false, true, "a boosted clip past the damage"}});
    broken_play(path, good);
    Watch watch("fragmented MP4 with a damaged frame length");
    auto file = Decoder::open(path, 2);
    CHECK(bool(file), "a file with a damaged frame length to open");
    if (!file) return;
    size_t count = decode_all(*file).size() / 2;
    CHECK(count > 0 && count < size_t(TONE), "what comes before the damaged frame to play");
    float piece[2048];
    CHECK(file->seek(0) && file->read(piece, 1024) >= 0, "a jump in a file that was given up to be survived");
    HANDLE alone = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);  // shared with nobody
    CHECK(alone != INVALID_HANDLE_VALUE, "a file that was given up to be let go of");
    if (alone != INVALID_HANDLE_VALUE) CloseHandle(alone);
    file.reset();
    auto next = Decoder::open(good, 2);
    CHECK(next && decode_all(*next).size() / 2 >= size_t(TONE) && !next->broken(), "the next file to play as before");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
}

// ---------------------------------------------------------------- files made by Windows' own encoders

// Missing from this compiler's headers
static const GUID ALAC = {0x00006c61, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID FRAGMENTED_MP4 = {0x9ba876f1, 0x419f, 0x4b77, {0xa1, 0xe0, 0x35, 0x95, 0x9d, 0x9d, 0x40, 0x04}};

enum class Made { yes, no_encoder, failed };

// Writes the test tone in stereo with Media Foundation's writer. container: needed where the name does not say it.
static Made encode(const Str& path, const GUID& codec, const GUID* container) {
    HMODULE plat = system_library(L"mfplat.dll"), rw = system_library(L"mfreadwrite.dll"), mf = system_library(L"mf.dll");
#define GET(from, name) auto p##name = from ? reinterpret_cast<decltype(&name)>(reinterpret_cast<void*>(GetProcAddress(from, #name))) : nullptr
    GET(plat, MFStartup); GET(plat, MFShutdown); GET(plat, MFTEnumEx); GET(plat, MFCreateMediaType); GET(plat, MFCreateAttributes);
    GET(plat, MFCreateSample); GET(plat, MFCreateMemoryBuffer); GET(rw, MFCreateSinkWriterFromURL);
    GET(mf, MFTranscodeGetAudioOutputAvailableTypes);
#undef GET
    if (!pMFStartup || !pMFShutdown || !pMFTEnumEx || !pMFCreateMediaType || !pMFCreateAttributes || !pMFCreateSample ||
        !pMFCreateMemoryBuffer || !pMFCreateSinkWriterFromURL || FAILED(pMFStartup(MF_VERSION, MFSTARTUP_LITE))) return Made::failed;
    auto run = [&] {
        MFT_REGISTER_TYPE_INFO out{MFMediaType_Audio, codec};
        IMFActivate** found = nullptr;
        UINT32 encoders = 0;
        if (FAILED(pMFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_ALL, nullptr, &out, &found, &encoders))) return Made::failed;
        for (UINT32 i = 0; i < encoders; i++) found[i]->Release();
        CoTaskMemFree(found);
        if (!encoders) return Made::no_encoder;

        auto pcm_or_codec = [&](const GUID& kind, UINT32 bytes_per_second) {
            IMFMediaType* type = nullptr;
            if (FAILED(pMFCreateMediaType(&type))) return type;
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            type->SetGUID(MF_MT_SUBTYPE, kind);
            type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE);
            type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            if (bytes_per_second) type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bytes_per_second);
            return type;
        };
        Com<IMFMediaType> to, from;
        if (codec == MFAudioFormat_WMAudioV8) {  // WMA's headers carry settings that only the encoder knows
            Com<IMFCollection> types;
            DWORD n = 0;
            if (!pMFTranscodeGetAudioOutputAvailableTypes || FAILED(pMFTranscodeGetAudioOutputAvailableTypes(codec, MFT_ENUM_FLAG_ALL, nullptr, &types.p)) ||
                FAILED(types->GetElementCount(&n))) return Made::failed;
            for (DWORD i = 0; i < n && !to.p; i++) {
                Com<IUnknown> one;
                Com<IMFMediaType> type;
                if (FAILED(types->GetElement(i, &one.p)) || FAILED(one->QueryInterface(__uuidof(IMFMediaType), reinterpret_cast<void**>(&type.p)))) continue;
                UINT32 r = 0, c = 0, b = 0;
                type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &r), type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &c);
                type->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &b);
                if (r == RATE && c == 2 && b >= 15000 && b <= 25000) to.p = type.p, type.p->AddRef();
            }
        } else {
            to.p = pcm_or_codec(codec, codec == MFAudioFormat_AAC ? 24000 : 0);
        }
        from.p = pcm_or_codec(MFAudioFormat_PCM, RATE * 4);
        if (!to.p || !from.p) return Made::failed;
        from->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);

        Com<IMFAttributes> about;
        if (FAILED(pMFCreateAttributes(&about.p, 1)) || (container && FAILED(about->SetGUID(MF_TRANSCODE_CONTAINERTYPE, *container)))) return Made::failed;
        Com<IMFSinkWriter> writer;
        DWORD stream = 0;
        if (FAILED(pMFCreateSinkWriterFromURL(path.c_str(), nullptr, about.p, &writer.p)) || FAILED(writer->AddStream(to.p, &stream)) ||
            FAILED(writer->SetInputMediaType(stream, from.p, nullptr)) || FAILED(writer->BeginWriting())) return Made::failed;
        for (int at = 0; at < TONE; at += 4410) {
            const int n = std::min(4410, TONE - at);
            Com<IMFMediaBuffer> memory;
            Com<IMFSample> sample;
            BYTE* bytes_to = nullptr;
            if (FAILED(pMFCreateMemoryBuffer(DWORD(n) * 4, &memory.p)) || FAILED(memory->Lock(&bytes_to, nullptr, nullptr))) return Made::failed;
            for (int i = 0; i < n; i++) reinterpret_cast<short*>(bytes_to)[i * 2] = reinterpret_cast<short*>(bytes_to)[i * 2 + 1] = tone16(at + i);
            memory->Unlock();
            memory->SetCurrentLength(DWORD(n) * 4);
            if (FAILED(pMFCreateSample(&sample.p)) || FAILED(sample->AddBuffer(memory.p))) return Made::failed;
            sample->SetSampleTime(at * 10000000ll / RATE);
            sample->SetSampleDuration(n * 10000000ll / RATE);
            if (FAILED(writer->WriteSample(stream, sample.p))) return Made::failed;
        }
        return SUCCEEDED(writer->Finalize()) ? Made::yes : Made::failed;
    };
    Made made = run();
    pMFShutdown();
    return made;
}

// The end of a healthy file, and a jump past it, are not damage; and it is let go of as soon as it is closed.
static void healthy(const Str& path, const char* what) {
    Watch watch(std::string(what) + ": healthy");
    Str error;
    auto file = Decoder::open(path, 2);
    if (!file) return;
    const long long count = static_cast<long long>(decode_all(*file).size() / 2);
    float piece[2048];
    for (long long at : {count - 1, count, count + 1, count + 100, count + 9000, count + 100000, 1000000000ll})
        file->seek(at), file->read(piece, 1024);
    char text[200];
    snprintf(text, sizeof text, "%s: the end of the file, or a jump past it, not to count as damage", what);
    that(!file->broken(), text, __FILE__, __LINE__);
    snprintf(text, sizeof text, "%s: a part past the end to leave nothing", what);
    that(save_clip(path, 10, 11, false, true, error).empty() && error == L"nothing would be left", text, __FILE__, __LINE__);
    int held = 0;
    for (int i = 0; i < 30; i++) {
        file = Decoder::open(path, 2);
        if (file) file->read(piece, 1024);
        file.reset();
        HANDLE alone = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);  // shared with nobody
        if (alone == INVALID_HANDLE_VALUE) held++;
        else CloseHandle(alone);
    }
    snprintf(text, sizeof text, "%s: the file to be let go of when it is closed (held %d of 30 times)", what, held);
    that(!held, text, __FILE__, __LINE__);
}

// A file opened on one thread may be read and let go of on another, also after the first has ended (a scan that is given
// up, a player that goes away). Nothing else in the process may hold COM meanwhile, or this shows nothing: making the
// files does, so this runs in a process of its own
static void released_elsewhere(const Str& path) {
    const bool wma = path.size() > 4 && !path.compare(path.size() - 4, 4, L".wma");
    const std::string name(path.begin() + path.find_last_of(L'\\') + 1, path.end());
    for (int how = 0; how < 2; how++) {
        printf("     %s, let go on another thread after %s\n", name.c_str(), how ? "a thread that had COM" : "a plain thread");
        fflush(stdout);
        std::unique_ptr<Raw> raw;
        float some[1024 * 8];
        std::thread([&] {
            const bool com = how && SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
            raw = wma ? open_wma(path) : open_aac(path);
            if (raw) raw->read(some, 512);
            if (com) CoUninitialize();
        }).join();
        char text[200];
        snprintf(text, sizeof text, "%s: sound after the thread that opened it has ended", name.c_str());
        that(raw && raw->read(some, 512) > 0 && raw->seek(0) && raw->read(some, 512) > 0, text, __FILE__, __LINE__);
        raw.reset();
    }
}

// Not tested here: HE-AAC, and M4A tags for gapless length other than the committed sample's.
static void made_formats(const Str& folder) {
    struct Want { const wchar_t* name; const char* what; GUID codec; const GUID* container; double allowed; bool any_start; };
    const Want wanted[] = {
        {L"made.wma", "WMA", MFAudioFormat_WMAudioV8, nullptr, 0.03, true},
        {L"made.aac", "raw AAC", MFAudioFormat_AAC, &MFTranscodeContainerType_ADTS, 0.02, true},
        {L"alac.m4a", "ALAC", ALAC, &MFTranscodeContainerType_MPEG4, 0.001, true},
        {L"fragments.mp4", "fragmented MP4", MFAudioFormat_AAC, &FRAGMENTED_MP4, 0.02, true},
    };
    const bool present = media_foundation();
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    for (const Want& w : wanted) {
        Str path = folder + L"\\" + w.name;
        Made made = present ? encode(path, w.codec, w.container) : Made::no_encoder;
        if (made == Made::no_encoder) {
            not_checked(w.what);
            continue;
        }
        char text[200];
        snprintf(text, sizeof text, "%s: the test to be able to make the file with Windows' encoder", w.what);
        that(made == Made::yes, text, __FILE__, __LINE__);
        if (made != Made::yes) continue;
        format(path, w.what, TONE, w.allowed, 2, w.any_start);
        healthy(path, w.what);
        if (w.codec == MFAudioFormat_WMAudioV8) lost_end(path);
        if (w.container == &MFTranscodeContainerType_ADTS) unreadable_part(path);
        damaged(path, w.what);
        if (w.container == &FRAGMENTED_MP4) moved_index(path), damaged_index(path), damaged_length(path), short_header(path);
    }
    if (com) CoUninitialize();
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && !wcscmp(argv[1], L"--released")) {
        released_elsewhere(argv[2]);
        return failed ? 1 : 0;
    }
    dir = start(argc, argv);
    Str folder = dir + L"\\decode";
    CreateDirectoryW(folder.c_str(), nullptr);
    made_formats(folder);
    for (const wchar_t* name : {L"made.aac", L"alac.m4a", L"made.wma", L"fragments.mp4"}) {
        const Str path = folder + L"\\" + name;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;  // Windows has no encoder for it
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        Str command = L"\"" + Str(self) + L"\" --released \"" + path + L"\"";
        STARTUPINFOW how{};
        how.cb = sizeof how;
        PROCESS_INFORMATION child{};
        DWORD code = 1;
        fflush(stdout);
        if (CreateProcessW(self, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &how, &child)) {
            if (WaitForSingleObject(child.hProcess, 120000) == WAIT_OBJECT_0) GetExitCodeProcess(child.hProcess, &code);
            else TerminateProcess(child.hProcess, 1);
            CloseHandle(child.hThread), CloseHandle(child.hProcess);
        }
        char text[200];
        snprintf(text, sizeof text, "%ls: to be let go of on another thread without a crash (exit code %lu)", name, code);
        that(!code, text, __FILE__, __LINE__);
    }
    return finish("media");
}
