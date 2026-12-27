// The song and its controls in Windows' own places: volume flyout, lock screen, headset buttons.
// combase.dll is asked for by name, so nothing of this is loaded before something plays.
#define _WIN32_WINNT 0x0A00
#include "shell.h"
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.media.h>
#include <systemmediatransportcontrolsinterop.h>

namespace media = ABI::Windows::Media;
using Handler = __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs;

namespace {

decltype(&WindowsCreateString) make_text;
decltype(&WindowsDeleteString) drop_text;

struct Text {
    HSTRING text = nullptr;
    explicit Text(const Str& s) { make_text(s.c_str(), UINT32(s.size()), &text); }
    ~Text() { drop_text(text); }
};

struct Pressed final : Handler {  // called on a thread of Windows'
    LONG refs = 1;
    HWND window;
    explicit Pressed(HWND w) : window(w) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG left = InterlockedDecrement(&refs);
        if (!left) delete this;
        return ULONG(left);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** to) override {
        bool ok = id == IID_IUnknown || id == IID_IAgileObject || id == __uuidof(Handler);
        *to = ok ? this : nullptr;
        if (ok) AddRef();
        return ok ? S_OK : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(media::ISystemMediaTransportControls*, media::ISystemMediaTransportControlsButtonPressedEventArgs* what) override {
        media::SystemMediaTransportControlsButton button;
        if (!what || FAILED(what->get_Button(&button))) return S_OK;
        int key = button == media::SystemMediaTransportControlsButton_Play || button == media::SystemMediaTransportControlsButton_Pause ? HOTKEY_PLAY
            : button == media::SystemMediaTransportControlsButton_Stop ? HOTKEY_STOP : button == media::SystemMediaTransportControlsButton_Next ? HOTKEY_NEXT
            : button == media::SystemMediaTransportControlsButton_Previous ? HOTKEY_PREV : 0;
        if (key) PostMessageW(window, WM_MEDIA, WPARAM(key), button == media::SystemMediaTransportControlsButton_Play ? 1 : button == media::SystemMediaTransportControlsButton_Pause ? 2 : 0);
        return S_OK;
    }
};

media::ISystemMediaTransportControls* controls;
bool tried;

bool connect(HWND window) {
    if (controls || tried) return controls;
    tried = true;
    HMODULE base = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!base) return false;
    auto find = [&](const char* name, auto& to) {
        to = reinterpret_cast<std::remove_reference_t<decltype(to)>>(reinterpret_cast<void*>(GetProcAddress(base, name)));
        return to != nullptr;
    };
    decltype(&RoGetActivationFactory) factory;
    if (!find("WindowsCreateString", make_text) || !find("WindowsDeleteString", drop_text) || !find("RoGetActivationFactory", factory)) return false;
    ISystemMediaTransportControlsInterop* way = nullptr;
    Text name(L"Windows.Media.SystemMediaTransportControls");
    if (FAILED(factory(name.text, __uuidof(ISystemMediaTransportControlsInterop), reinterpret_cast<void**>(&way)))) return false;
    HRESULT got = way->GetForWindow(window, __uuidof(media::ISystemMediaTransportControls), reinterpret_cast<void**>(&controls));
    way->Release();
    if (FAILED(got)) return controls = nullptr, false;
    EventRegistrationToken token;
    auto* pressed = new Pressed(window);
    controls->add_ButtonPressed(pressed, &token);
    pressed->Release();
    controls->put_IsPlayEnabled(true);
    controls->put_IsPauseEnabled(true);
    controls->put_IsStopEnabled(true);
    controls->put_IsNextEnabled(true);
    controls->put_IsPreviousEnabled(true);
    return true;
}

}  // namespace

void media_state(void* window, MediaState state, const Str& title, const Str& artist, const Str& album) {
    static Str shown;
    static MediaState last = MediaState::Off;
    Str now = title + L'\n' + artist + L'\n' + album;
    if (state == last && (now == shown || state == MediaState::Off)) return;
    if ((state == MediaState::Off && !controls) || !connect(static_cast<HWND>(window))) return;
    last = state;
    controls->put_PlaybackStatus(state == MediaState::Playing ? media::MediaPlaybackStatus_Playing : state == MediaState::Paused ? media::MediaPlaybackStatus_Paused
                                 : state == MediaState::Stopped ? media::MediaPlaybackStatus_Stopped : media::MediaPlaybackStatus_Closed);
    controls->put_IsEnabled(state != MediaState::Off);
    if (now == shown) return;
    media::ISystemMediaTransportControlsDisplayUpdater* view = nullptr;
    media::IMusicDisplayProperties* music = nullptr;
    if (FAILED(controls->get_DisplayUpdater(&view))) return;
    view->put_Type(media::MediaPlaybackType_Music);
    if (SUCCEEDED(view->get_MusicProperties(&music))) {
        music->put_Title(Text(title).text);
        music->put_Artist(Text(artist).text);
        media::IMusicDisplayProperties2* more = nullptr;
        if (SUCCEEDED(music->QueryInterface(__uuidof(media::IMusicDisplayProperties2), reinterpret_cast<void**>(&more)))) {
            more->put_AlbumTitle(Text(album).text);
            more->Release();
        }
        music->Release();
        if (SUCCEEDED(view->Update())) shown = std::move(now);
    }
    view->Release();
}
