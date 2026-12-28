// run.ps1: fast links access
// The screen-reader object, asked through Windows' own interface: from this thread, and from a second copy of this
// program, as a screen reader is another program. The windows are message-only or hidden and are never shown, and both
// programs run on a desktop of their own: while the screen is locked, a window on HH's desktop cannot have the keyboard.
#define _WIN32_WINNT 0x0A00  // for the DPI setting
#include <windows.h>
#include <oleacc.h>
#include <vector>
#include "../src/access.h"
#include "check.h"

namespace {

constexpr UINT WM_PRESSED = WM_APP + 1, WM_CLOSE_ACCESS = WM_APP + 2;
ULONG left_after_close = 99;  // holds on the object once it is closed while another program has it

struct Fake : AccessHost {
    HWND window{};
    int focused = 3, asked = 0, built = 0;  // built: items asked for
    std::vector<int> posted_ran;  // presses that were handled later, by the window
    std::vector<AccessItem> items{
        {L"Play (X)", L"", L"X", {10, 10, 40, 30}, ROLE_SYSTEM_PUSHBUTTON, 0},
        {L"Volume", L"70 percent", L"", {50, 10, 150, 30}, ROLE_SYSTEM_SLIDER, 0},
        {L"Shuffle", L"", L"", {10, 40, 40, 60}, ROLE_SYSTEM_CHECKBUTTON, STATE_SYSTEM_CHECKED},
        {L"Second song", L"3:20", L"", {10, 70, 190, 90}, ROLE_SYSTEM_LISTITEM, STATE_SYSTEM_SELECTED},
        {L"Stop (V)", L"", L"", {50, 40, 80, 60}, ROLE_SYSTEM_PUSHBUTTON, STATE_SYSTEM_UNAVAILABLE},
        {L"Recording", L"", L"", {0, 0, 0, 0}, ROLE_SYSTEM_STATICTEXT, 0},
        {L"Far row", L"", L"", {10, 900, 190, 920}, ROLE_SYSTEM_LISTITEM, 0},
    };
    int count() override { asked++; return int(items.size()); }
    bool item(int i, AccessItem& out) override {
        built++;
        if (i < 0 || i >= int(items.size())) return false;
        out = items[i];
        return true;
    }
    int at(POINT p) override {
        for (int i = 0; i < int(items.size()); i++)
            if (PtInRect(&items[i].area, p)) return i;
        return -1;
    }
    int focus() override { return focused; }
    void press(int i) override { PostMessageW(window, WM_PRESSED, WPARAM(i), 0); }
} fake;

bool closing_down;  // as the app has it: set before access_close, and from then on there is no host

LRESULT CALLBACK proc(HWND window, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_GETOBJECT)
        if (LRESULT answer = access_answer(window, w, l, closing_down ? nullptr : &fake)) return answer;
    if (m == WM_PRESSED) return fake.posted_ran.push_back(int(w)), 0;
    if (m == WM_CLOSE_ACCESS) {
        IAccessible* mine = nullptr;  // in this thread this is the object itself, so its count can be read
        LRESULT answer = SendMessageW(window, WM_GETOBJECT, 0, OBJID_CLIENT);
        if (answer) ObjectFromLresult(answer, IID_IAccessible, 0, reinterpret_cast<void**>(&mine));
        access_close();
        if (mine) left_after_close = mine->Release();
        return 1;
    }
    return DefWindowProcW(window, m, w, l);
}

void pump() {
    for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
}

HWND make_window(bool message_only, DWORD more = 0) {
    static bool made = false;
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"WasabiAccessTest";
    if (!made) made = RegisterClassW(&c);
    // Never WS_VISIBLE and never ShowWindow
    return CreateWindowExW(message_only ? 0 : WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, c.lpszClassName, L"Test window", WS_POPUP | more, 100, 120, 200, 100,
        message_only ? HWND_MESSAGE : nullptr, nullptr, c.hInstance, nullptr);
}

VARIANT id(long n) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4, v.lVal = n;
    return v;
}
Str take(HRESULT hr, BSTR b) {
    Str text = SUCCEEDED(hr) && b ? Str(b, SysStringLen(b)) : L"";
    SysFreeString(b);
    return text;
}
using TextCall = HRESULT (STDMETHODCALLTYPE IAccessible::*)(VARIANT, BSTR*);
Str ask(IAccessible* a, TextCall call, long child) {
    BSTR b = nullptr;
    HRESULT hr = (a->*call)(id(child), &b);
    return take(hr, b);
}
long role(IAccessible* a, long child) {
    VARIANT v;
    VariantInit(&v);
    return a->get_accRole(id(child), &v) == S_OK && v.vt == VT_I4 ? v.lVal : -1;
}
long state(IAccessible* a, long child) {
    VARIANT v;
    VariantInit(&v);
    return a->get_accState(id(child), &v) == S_OK && v.vt == VT_I4 ? v.lVal : -1;
}
// A child id answer; -1: nothing
long answered(HRESULT hr, const VARIANT& v) { return hr == S_OK && v.vt == VT_I4 ? v.lVal : -1; }
long hit(IAccessible* a, HWND window, int x, int y) {
    POINT p{x, y};
    ClientToScreen(window, &p);
    VARIANT v;
    VariantInit(&v);
    HRESULT hr = a->accHitTest(p.x, p.y, &v);
    return answered(hr, v);
}
long go(IAccessible* a, long way, long from) {
    VARIANT v;
    VariantInit(&v);
    HRESULT hr = a->accNavigate(way, id(from), &v);
    return answered(hr, v);
}
long focus_of(IAccessible* a) {
    VARIANT v;
    VariantInit(&v);
    HRESULT hr = a->get_accFocus(&v);
    return answered(hr, v);
}
long selection(IAccessible* a) {
    VARIANT v;
    VariantInit(&v);
    HRESULT hr = a->get_accSelection(&v);
    return answered(hr, v);
}
bool place_is(IAccessible* a, HWND window, long child, RECT area) {
    POINT p{area.left, area.top};
    ClientToScreen(window, &p);
    long x = 0, y = 0, w = 0, h = 0;
    return a->accLocation(&x, &y, &w, &h, id(child)) == S_OK && x == p.x && y == p.y && w == area.right - area.left && h == area.bottom - area.top;
}

IAccessible* from_window(HWND window) {
    IAccessible* a = nullptr;
    AccessibleObjectFromWindow(window, DWORD(OBJID_CLIENT), IID_IAccessible, reinterpret_cast<void**>(&a));
    return a;
}
IAccessible* from_message(HWND window) {
    IAccessible* a = nullptr;
    LRESULT answer = SendMessageW(window, WM_GETOBJECT, 0, OBJID_CLIENT);
    if (answer) ObjectFromLresult(answer, IID_IAccessible, 0, reinterpret_cast<void**>(&a));
    return a;
}

// What a screen reader does, run in the second process against the first one's hidden window
void reader(HWND window) {
    IAccessible* a = from_window(window);
    CHECK(a, "another program to get the object");
    if (!a) return;
    long n = 0;
    CHECK(a->get_accChildCount(&n) == S_OK && n == 7, "7 children");
    VARIANT kids[10];
    long got = 0;
    CHECK(AccessibleChildren(a, 0, 7, kids, &got) == S_OK && got == 7 && kids[0].vt == VT_I4 && kids[0].lVal == 1 && kids[6].lVal == 7,
          "Windows to list them as ids 1 to 7");
    CHECK(ask(a, &IAccessible::get_accName, 0) == L"Test window", "the window's name");
    CHECK(ask(a, &IAccessible::get_accName, 1) == L"Play (X)", "a button's name");
    CHECK(ask(a, &IAccessible::get_accKeyboardShortcut, 1) == L"X", "its key");
    CHECK(ask(a, &IAccessible::get_accName, 4) == L"Second song", "a row's name");
    CHECK(ask(a, &IAccessible::get_accValue, 2) == L"70 percent", "the slider's value");
    CHECK(role(a, 0) == ROLE_SYSTEM_CLIENT && role(a, 1) == ROLE_SYSTEM_PUSHBUTTON && role(a, 2) == ROLE_SYSTEM_SLIDER, "roles");
    CHECK(state(a, 3) & STATE_SYSTEM_CHECKED, "the checked state");
    CHECK(place_is(a, window, 2, {50, 10, 150, 30}), "the slider's place in screen pixels");
    CHECK(hit(a, window, 60, 20) == 2, "the slider under that point");
    CHECK(ask(a, &IAccessible::get_accDefaultAction, 1) == L"Press", "what pressing is called");
    CHECK(a->accDoDefaultAction(id(1)) == S_OK, "a press to be taken");
    IDispatch* up = nullptr;
    CHECK(a->get_accParent(&up) == S_OK && up, "the window above the object");
    if (up) up->Release();

    CHECK(SendMessageW(window, WM_CLOSE_ACCESS, 0, 0) == 1, "the first program to close the object");
    BSTR b = nullptr;
    CHECK(FAILED(a->get_accName(id(1), &b)) && !b, "no name after closing");
    CHECK(FAILED(a->get_accChildCount(&n)), "no count after closing");
    a->accDoDefaultAction(id(1));  // Windows' stand-in may report success; the first program counts what arrives
    a->Release();
}

constexpr wchar_t DESKTOP[] = L"WasabiAccess-";  // and the first program's number

Str desktop_of_this_thread() {
    wchar_t name[128] = {};
    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof name - sizeof *name, nullptr);
    return name;
}

// Before this thread has anything to do with a window. Never switched to, and gone when the programs have ended
bool own_desktop() {
    Str name = DESKTOP + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (desktop && SetThreadDesktop(desktop)) return true;
    printf("access_test: could not make a desktop of its own to run on (error %lu), so nothing was tested\n", GetLastError());
    return false;
}

void in_another_program(HWND window, const Str& folder, const wchar_t* samples) {
    wchar_t exe[1024] = {};
    GetModuleFileNameW(nullptr, exe, 1024);
    Str line = L"\"" + Str(exe) + L"\" \"" + folder + L"\" \"" + samples + L"\" " + std::to_wstring(uintptr_t(window));
    STARTUPINFOW s{};
    s.cb = sizeof s;
    Str desktop = desktop_of_this_thread();  // or it would start on HH's, where this window is not
    s.lpDesktop = desktop.data();
    PROCESS_INFORMATION p{};
    bool started = CreateProcessW(exe, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &s, &p);
    CHECK(started, "the second copy to start");
    if (!started) return;
    ULONGLONG end = GetTickCount64() + 60000;  // only so that a hang ends; no verdict on speed
    DWORD woke = WAIT_OBJECT_0 + 1;
    while (woke == WAIT_OBJECT_0 + 1 && GetTickCount64() < end) {
        woke = MsgWaitForMultipleObjects(1, &p.hProcess, FALSE, 1000, QS_ALLINPUT);
        if (woke == WAIT_TIMEOUT) woke = WAIT_OBJECT_0 + 1;
        pump();
    }
    DWORD code = 99;
    if (woke != WAIT_OBJECT_0) TerminateProcess(p.hProcess, 99);  // the copy this test started
    else GetExitCodeProcess(p.hProcess, &code);
    CHECK(code == 0, "every check in the second program to pass");
    CloseHandle(p.hProcess);
    CloseHandle(p.hThread);
}

void answers(HWND window) {
    CHECK(SendMessageW(window, WM_GETOBJECT, 0, OBJID_WINDOW) == 0, "the window object to be left to Windows");
    CHECK(access_answer(window, 0, OBJID_CARET, &fake) == 0, "other objects not to be ours");
    CHECK(access_answer(window, 0, OBJID_CLIENT, nullptr) == 0, "no answer without a host");
    IAccessible* a = from_message(window);
    CHECK(a, "WM_GETOBJECT and ObjectFromLresult to give the object");
    if (!a) return;
    IAccessible* b = from_window(window);
    CHECK(b && ask(b, &IAccessible::get_accName, 1) == L"Play (X)", "AccessibleObjectFromWindow to give it too");
    if (b) b->Release();

    IDispatch* self = nullptr;
    CHECK(a->get_accChild(id(0), &self) == S_OK && self, "child 0 to be the window itself");
    if (self) self->Release();
    self = nullptr;
    CHECK(a->get_accChild(id(1), &self) == S_FALSE && !self, "a control to be a plain child");
    BSTR text = nullptr;
    CHECK(a->get_accName(id(8), &text) == E_INVALIDARG && !text, "id 8 of 7 to be refused");
    CHECK(a->get_accName(id(-1), &text) == E_INVALIDARG, "id -1 to be refused");
    VARIANT wrong;
    VariantInit(&wrong);
    CHECK(a->get_accName(wrong, &text) == E_INVALIDARG, "an empty id to be refused");
    CHECK(a->get_accValue(id(1), &text) == S_FALSE && !text, "no value on a button");
    CHECK(a->get_accDescription(id(1), &text) == S_FALSE && !text, "no description");

    CHECK(ask(a, &IAccessible::get_accDefaultAction, 3) == L"Uncheck", "a checked box to be unchecked by pressing");
    fake.items[2].state = 0;
    CHECK(ask(a, &IAccessible::get_accDefaultAction, 3) == L"Check", "and an unchecked one checked");
    CHECK(ask(a, &IAccessible::get_accDefaultAction, 4) == L"Play", "a row to be played by pressing");
    CHECK(ask(a, &IAccessible::get_accDefaultAction, 2).empty() && ask(a, &IAccessible::get_accDefaultAction, 6).empty()
          && ask(a, &IAccessible::get_accDefaultAction, 5).empty(), "no press on a slider, a text or a greyed button");
    pump();
    fake.posted_ran.clear();
    CHECK(a->accDoDefaultAction(id(1)) == S_OK, "a press to be taken");
    CHECK(fake.posted_ran.empty(), "the work not to run inside the call");
    pump();
    CHECK(fake.posted_ran == std::vector<int>{0}, "the first control to be pressed once, after the call");
    fake.posted_ran.clear();
    for (long n : {0L, 2L, 5L, 6L}) CHECK(FAILED(a->accDoDefaultAction(id(n))), "what cannot be pressed to refuse");
    pump();
    CHECK(fake.posted_ran.empty(), "and nothing to be pressed by it");

    CHECK(go(a, NAVDIR_FIRSTCHILD, 0) == 1 && go(a, NAVDIR_LASTCHILD, 0) == 7, "first and last child");
    CHECK(go(a, NAVDIR_NEXT, 1) == 2 && go(a, NAVDIR_PREVIOUS, 2) == 1, "next and previous");
    CHECK(go(a, NAVDIR_NEXT, 7) == -1 && go(a, NAVDIR_PREVIOUS, 1) == -1 && go(a, NAVDIR_NEXT, 0) == -1, "nothing past the ends");
    CHECK(go(a, NAVDIR_UP, 1) == -1, "no answer for up");
    CHECK(selection(a) == 4, "the selected row");
    CHECK(a->accSelect(SELFLAG_TAKESELECTION, id(1)) == DISP_E_MEMBERNOTFOUND, "selecting not to be offered");
    BSTR put = SysAllocString(L"x");
    CHECK(a->put_accValue(id(2), put) == DISP_E_MEMBERNOTFOUND && a->put_accName(id(1), put) == DISP_E_MEMBERNOTFOUND, "nothing to be written");
    SysFreeString(put);

    // The keyboard is given to this window of this thread only; it is message-only, so nothing on screen changes
    CHECK(focus_of(a) == -1 && !(state(a, 4) & STATE_SYSTEM_FOCUSED), "no focus while the window has none");
    CHECK(state(a, 4) & STATE_SYSTEM_FOCUSABLE, "the selected row to be focusable");
    SetFocus(window);
    CHECK(GetFocus() == window, "the test to be able to focus its window");
    CHECK(focus_of(a) == 4, "the focus to be the selected row");
    CHECK(state(a, 4) & STATE_SYSTEM_FOCUSED && !(state(a, 1) & STATE_SYSTEM_FOCUSED) && !(state(a, 0) & STATE_SYSTEM_FOCUSED),
          "only that row to be focused");
    fake.focused = -1;
    CHECK(focus_of(a) == 0 && state(a, 0) & STATE_SYSTEM_FOCUSED, "without a row, the window itself");
    fake.focused = 3;
    SetFocus(nullptr);

    // A dialog over the window disables it: nothing may be pressed behind the dialog's back
    pump();
    fake.posted_ran.clear();
    EnableWindow(window, FALSE);
    CHECK(state(a, 1) & STATE_SYSTEM_UNAVAILABLE && state(a, 0) & STATE_SYSTEM_UNAVAILABLE, "a disabled window and its controls to say so");
    CHECK(FAILED(a->accDoDefaultAction(id(1))) && ask(a, &IAccessible::get_accDefaultAction, 1).empty(), "no press while disabled");
    pump();
    CHECK(fake.posted_ran.empty(), "and nothing to arrive");
    EnableWindow(window, TRUE);
    CHECK(!(state(a, 1) & STATE_SYSTEM_UNAVAILABLE) && a->accDoDefaultAction(id(1)) == S_OK, "pressing again once enabled");
    pump();
    fake.posted_ran.clear();

    // An edit box inside the window has the keyboard: the answer is that box
    HWND box = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 20, window, nullptr, GetModuleHandleW(nullptr), nullptr);
    access_name(box, L"Find");
    SetFocus(box);
    CHECK(box && GetFocus() == box, "the test to be able to focus its edit box");
    VARIANT in;
    VariantInit(&in);
    CHECK(a->get_accFocus(&in) == S_OK && in.vt == VT_DISPATCH && in.pdispVal, "the focus to be the edit box's object");
    IAccessible* edit = nullptr;
    if (in.vt == VT_DISPATCH && in.pdispVal) in.pdispVal->QueryInterface(IID_IAccessible, reinterpret_cast<void**>(&edit));
    CHECK(edit && ask(edit, &IAccessible::get_accName, 0) == L"Find", "with its name");
    if (edit) edit->Release();
    VariantClear(&in);
    DestroyWindow(box);
    SetFocus(nullptr);

    // A long list with nothing selected is not walked through to find that out
    fake.items.resize(5000, fake.items[0]);
    for (int at : {-1, 0}) {
        fake.focused = at, fake.built = 0;
        CHECK(selection(a) == -1 && fake.built <= 1, "at most one item to be built for the selection");
    }
    fake.items = std::vector<AccessItem>(fake.items.begin(), fake.items.begin() + 7);
    fake.focused = 3;

    // The list can change between two calls
    auto kept = fake.items;
    fake.items.resize(2);
    long n = 0;
    CHECK(a->get_accChildCount(&n) == S_OK && n == 2 && a->get_accName(id(4), &text) == E_INVALIDARG && selection(a) == -1,
          "a shorter list to be followed");
    fake.items = kept;
    a->Release();
}

void places(HWND window) {
    IAccessible* a = from_window(window);
    CHECK(a, "the object of the hidden window");
    if (!a) return;
    CHECK(place_is(a, window, 1, {10, 10, 40, 30}), "a button's place in screen pixels");
    CHECK(place_is(a, window, 0, {0, 0, 200, 100}), "the window's own place");
    SetWindowPos(window, nullptr, 340, 260, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(place_is(a, window, 1, {10, 10, 40, 30}), "the place to follow the window");
    CHECK(hit(a, window, 10, 10) == 1 && hit(a, window, 39, 29) == 1, "the button from its corners");
    CHECK(hit(a, window, 45, 20) == 0, "the window between controls");
    CHECK(hit(a, window, -5, 20) == -1 && hit(a, window, 300, 20) == -1, "nothing outside the window");
    long x, y, w, h;
    CHECK(a->accLocation(&x, &y, &w, &h, id(6)) == S_FALSE && state(a, 6) & STATE_SYSTEM_INVISIBLE, "no place for what is not drawn");
    CHECK(state(a, 7) & STATE_SYSTEM_OFFSCREEN && !(state(a, 1) & (STATE_SYSTEM_OFFSCREEN | STATE_SYSTEM_INVISIBLE)), "a row below the window to be off screen");
    CHECK(state(a, 0) & STATE_SYSTEM_INVISIBLE, "a hidden window to say so");
    a->Release();
}

// Made minimized and not visible: it is nowhere, and nothing shows
void minimized() {
    HWND window = make_window(false, WS_MINIMIZE);
    CHECK(window && IsIconic(window) && !IsWindowVisible(window), "a minimized window that is not shown");
    IAccessible* a = from_message(window);
    CHECK(a, "its object");
    if (a) {
        long x = 1, y = 1, w = 1, h = 1;
        CHECK(a->accLocation(&x, &y, &w, &h, id(1)) == S_FALSE && !x && !y && !w && !h, "no place while minimized");
        CHECK(hit(a, window, 20, 20) == -1 && state(a, 1) & STATE_SYSTEM_INVISIBLE, "nothing to be hit, and the button unseen");
        access_close();
        a->Release();
    }
    DestroyWindow(window);
}

std::vector<std::pair<DWORD, LONG>> heard;
void CALLBACK listen(HWINEVENTHOOK, DWORD event, HWND, LONG object, LONG child, DWORD, DWORD) {
    if (object == OBJID_CLIENT) heard.push_back({event, child});
}
void news(HWND window) {
    HWINEVENTHOOK hook = SetWinEventHook(EVENT_OBJECT_FOCUS, EVENT_OBJECT_VALUECHANGE, nullptr, listen, GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
    CHECK(hook, "to be able to listen");
    access_news(window, EVENT_OBJECT_FOCUS, 3);
    access_news(window, EVENT_OBJECT_VALUECHANGE, -1);
    access_news(window, EVENT_OBJECT_FOCUS, -2);
    for (int i = 0; i < 100 && heard.size() < 2; i++) MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT), pump();
    pump();
    CHECK(heard == (std::vector<std::pair<DWORD, LONG>>{{EVENT_OBJECT_FOCUS, 4}, {EVENT_OBJECT_VALUECHANGE, 0}}), "the events with 1-based ids");
    if (hook) UnhookWinEvent(hook);
}

void closing(HWND window) {
    IAccessible* a = from_message(window);
    CHECK(a, "the object");
    if (!a) return;
    closing_down = true;
    access_close();
    access_close();  // twice is fine
    CHECK(SendMessageW(window, WM_GETOBJECT, 0, OBJID_CLIENT) == 0 && !from_message(window), "no new object for a late request");
    CHECK(access_answer(window, 0, OBJID_CLIENT, nullptr) == 0, "nor without a host");
    fake.asked = 0;
    BSTR b = nullptr;
    VARIANT v;
    IDispatch* d = nullptr;
    long n = 5, x, y, w, h;
    VariantInit(&v);
    HRESULT gone = CO_E_OBJNOTCONNECTED;
    CHECK(a->get_accName(id(1), &b) == gone && !b && a->get_accValue(id(2), &b) == gone, "no texts after closing");
    CHECK(a->get_accChildCount(&n) == gone && n == 0 && a->get_accChild(id(0), &d) == gone && a->get_accParent(&d) == gone, "no children or parent");
    CHECK(a->get_accRole(id(1), &v) == gone && a->get_accState(id(1), &v) == gone, "no role or state");
    CHECK(a->get_accFocus(&v) == gone && a->get_accSelection(&v) == gone && a->accNavigate(NAVDIR_NEXT, id(1), &v) == gone, "no focus or moving");
    CHECK(a->accLocation(&x, &y, &w, &h, id(1)) == gone && a->accHitTest(0, 0, &v) == gone, "no places");
    CHECK(a->accDoDefaultAction(id(1)) == gone && a->accSelect(SELFLAG_TAKEFOCUS, id(1)) == gone, "no actions");
    CHECK(a->get_accDefaultAction(id(1), &b) == gone && a->get_accHelp(id(1), &b) == gone && a->put_accValue(id(1), nullptr) == gone, "nor the rest");
    CHECK(fake.asked == 0, "the host not to be asked again");
    CHECK(a->Release() == 0, "the last holder to free the object");

    closing_down = false;

    // The window goes without access_close
    HWND other = make_window(true);
    IAccessible* c = from_message(other);
    CHECK(c, "a new object for another window");
    DestroyWindow(other);
    if (c) {
        CHECK(c->get_accName(id(1), &b) == gone, "calls to fail once the window is gone");
        access_close();
        c->Release();
    }

    // Reference counting: what was handed out and given back leaves only the module's own hold
    IAccessible* e = from_message(window);
    CHECK(e, "an object again after closing");
    if (e) {
        for (int i = 0; i < 20; i++)
            if (IAccessible* again = from_message(window)) again->Release();
        e->AddRef();
        CHECK(e->Release() == 2, "two holders: this test and the module");
        access_close();
        CHECK(e->Release() == 0, "then none");
    }
}

SIZE_T private_bytes() {
    // Committed private memory of this process, by walking it: no more libraries to link
    SIZE_T total = 0;
    MEMORY_BASIC_INFORMATION m;
    for (char* at = nullptr; VirtualQuery(at, &m, sizeof m); at += m.RegionSize)
        if (m.State == MEM_COMMIT && m.Type == MEM_PRIVATE) total += m.RegionSize;
    return total;
}

void edits(HWND parent) {
    SIZE_T before = private_bytes();
    HWND box = CreateWindowExW(0, L"EDIT", L"typed", WS_CHILD, 0, 0, 100, 20, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(box, "an edit box");
    SIZE_T made = private_bytes();
    access_name(box, L"Find in the playlist");
    printf("info: naming the first edit box took %zu KB (making the box: %zu KB)\n", (private_bytes() - made) / 1024, (made - before) / 1024);
    auto name = [&] {
        IAccessible* a = from_window(box);
        Str text = a ? ask(a, &IAccessible::get_accName, 0) : L"<no object>";
        if (a) a->Release();
        return text;
    };
    CHECK(name() == L"Find in the playlist", "Windows to give the edit box that name");
    access_name(box, L"New name");
    CHECK(name() == L"New name", "a second name to replace it");
    wchar_t typed[32] = {};
    GetWindowTextW(box, typed, 32);
    CHECK(Str(typed) == L"typed", "the box to work as before");
    access_name(box, nullptr);
    CHECK(name() != L"New name", "no name to clear it");
    access_name(box, L"Track name");
    CHECK(DestroyWindow(box), "a named box to be destroyed");
    access_name(box, L"gone");  // a dead handle is ignored
    access_name(nullptr, L"none");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Str folder = check::start(argc, argv);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // as Wasabi.exe is
    if (argc <= 3 && !own_desktop()) {
        CHECK(false, "a desktop of its own");
        return check::finish("access_test");
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(desktop_of_this_thread().starts_with(DESKTOP), "to run on the test's own desktop");
    if (argc > 3) {
        reader(HWND(uintptr_t(_wcstoui64(argv[3], nullptr, 10))));
        CoUninitialize();
        return check::finish("access_test (as a screen reader)");
    }
    HWND window = make_window(true), hidden = make_window(false);
    CHECK(window && hidden, "the test windows");

    fake.window = hidden;
    edits(hidden);
    places(hidden);
    fake.posted_ran.clear();
    in_another_program(hidden, folder, argc > 2 ? argv[2] : L".");
    pump();
    CHECK(fake.posted_ran == std::vector<int>{0}, "the other program's press to reach the window once");
    CHECK(left_after_close == 0, "closing to take back what the other program holds, and free the object");
    access_close();

    fake.window = window;
    answers(window);
    news(hidden);
    closing(window);
    minimized();

    CHECK(!IsWindowVisible(hidden), "no window to have been shown");
    DestroyWindow(hidden);
    DestroyWindow(window);
    CoUninitialize();
    return check::finish("access_test");
}
