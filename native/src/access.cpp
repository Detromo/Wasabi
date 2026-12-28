#include "access.h"
#include <oleacc.h>

namespace {

HRESULT give(const Str& text, BSTR* out) {
    if (text.empty()) return S_FALSE;
    *out = SysAllocString(text.c_str());
    return *out ? S_OK : E_OUTOFMEMORY;
}
void number(VARIANT* v, long n) { v->vt = VT_I4, v->lVal = n; }

// A screen reader may keep this for longer than the window lives. Then window and host are null and every call fails.
class Access final : public IAccessible {
public:
    HWND window;
    AccessHost* host;
    Access(HWND w, AccessHost* h) : window(w), host(h) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != IID_IDispatch && id != IID_IAccessible) return E_NOINTERFACE;
        *out = static_cast<IAccessible*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG left = InterlockedDecrement(&refs);
        if (!left) delete this;
        return left;
    }

    // Windows lets a server leave these out: screen readers call the methods directly
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* n) override { if (n) *n = 0; return n ? S_OK : E_POINTER; }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!alive()) return CO_E_OBJNOTCONNECTED;
        return AccessibleObjectFromWindow(window, DWORD(OBJID_WINDOW), IID_IDispatch, reinterpret_cast<void**>(out));
    }
    HRESULT STDMETHODCALLTYPE get_accChildCount(long* out) override {
        if (!out) return E_POINTER;
        *out = 0;
        if (!alive()) return CO_E_OBJNOTCONNECTED;
        *out = count();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT child, IDispatch** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        int i;
        if (HRESULT bad = which(child, i); FAILED(bad)) return bad;
        if (i >= 0) return S_FALSE;  // a plain part of the window, without an object of its own
        *out = this;
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accName(VARIANT child, BSTR* out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        int i;
        AccessItem item;
        if (HRESULT bad = which(child, i, &item); FAILED(bad)) return bad;
        if (i < 0) {
            wchar_t title[256] = {};
            GetWindowTextW(window, title, 256);
            item.name = title;
        }
        return give(item.name, out);
    }
    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT child, BSTR* out) override { return text(child, out, &AccessItem::value); }
    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT child, BSTR* out) override { return text(child, out, &AccessItem::keys); }
    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT child, BSTR* out) override { return nothing(child, out); }
    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT child, BSTR* out) override { return nothing(child, out); }
    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR* file, VARIANT child, long* topic) override {
        if (!file || !topic) return E_POINTER;
        *topic = 0;
        return nothing(child, file);
    }
    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT child, BSTR* out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        int i;
        AccessItem item;
        if (HRESULT bad = which(child, i, &item); FAILED(bad)) return bad;
        const wchar_t* does = i < 0 ? nullptr : action(item);
        return does ? give(does, out) : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT child) override {
        int i;
        AccessItem item;
        if (HRESULT bad = which(child, i, &item); FAILED(bad)) return bad;
        if (i < 0 || !action(item)) return DISP_E_MEMBERNOTFOUND;
        host->press(i);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT child, VARIANT* out) override {
        if (!out) return E_POINTER;
        VariantInit(out);
        int i;
        AccessItem item;
        if (HRESULT bad = which(child, i, &item); FAILED(bad)) return bad;
        number(out, i < 0 ? ROLE_SYSTEM_CLIENT : item.role);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accState(VARIANT child, VARIANT* out) override {
        if (!out) return E_POINTER;
        VariantInit(out);
        int i;
        AccessItem item;
        if (HRESULT bad = which(child, i, &item); FAILED(bad)) return bad;
        long state = item.state;
        int at = host->focus();
        if (i < 0) state = STATE_SYSTEM_FOCUSABLE | (IsWindowEnabled(window) ? 0 : STATE_SYSTEM_UNAVAILABLE);
        if (i < 0 ? at < 0 || at >= count() : i == at) {
            state |= STATE_SYSTEM_FOCUSABLE;
            if (GetFocus() == window) state |= STATE_SYSTEM_FOCUSED;
        }
        if (IsIconic(window) || (i < 0 ? !IsWindowVisible(window) : IsRectEmpty(&item.area))) state |= STATE_SYSTEM_INVISIBLE;
        else if (i >= 0) {
            RECT whole, seen;
            GetClientRect(window, &whole);
            if (!IntersectRect(&seen, &whole, &item.area)) state |= STATE_SYSTEM_OFFSCREEN;
        }
        number(out, state);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* out) override {
        if (!out) return E_POINTER;
        VariantInit(out);
        if (!alive()) return CO_E_OBJNOTCONNECTED;
        HWND keys = GetFocus();
        if (keys != window) {  // a box inside the window, such as an edit box, speaks for itself
            if (!keys || !IsChild(window, keys)) return S_FALSE;
            HRESULT hr = AccessibleObjectFromWindow(keys, DWORD(OBJID_CLIENT), IID_IDispatch, reinterpret_cast<void**>(&out->pdispVal));
            if (SUCCEEDED(hr)) out->vt = VT_DISPATCH;
            return hr;
        }
        int at = host->focus();
        number(out, at >= 0 && at < count() ? at + 1 : CHILDID_SELF);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* out) override {
        if (!out) return E_POINTER;
        VariantInit(out);
        if (!alive()) return CO_E_OBJNOTCONNECTED;
        // Only the focused row is looked at: a list can have thousands, and each one asked for is built
        int at = host->focus();
        AccessItem item;
        if (at < 0 || at >= count() || !host->item(at, item) || !(item.state & STATE_SYSTEM_SELECTED)) return S_FALSE;
        number(out, at + 1);
        return S_OK;
    }
    // Selecting and focusing are the keyboard's and the mouse's: the host has no way to be asked
    HRESULT STDMETHODCALLTYPE accSelect(long, VARIANT child) override {
        int i;
        if (HRESULT bad = which(child, i); FAILED(bad)) return bad;
        return DISP_E_MEMBERNOTFOUND;
    }
    HRESULT STDMETHODCALLTYPE accLocation(long* x, long* y, long* w, long* h, VARIANT child) override {
        if (!x || !y || !w || !h) return E_POINTER;
        *x = *y = *w = *h = 0;
        int i;
        AccessItem item;
        if (HRESULT bad = which(child, i, &item); FAILED(bad)) return bad;
        if (IsIconic(window)) return S_FALSE;  // it is nowhere on the screen
        if (i < 0) GetClientRect(window, &item.area);
        else if (IsRectEmpty(&item.area)) return S_FALSE;
        POINT corner{item.area.left, item.area.top};
        ClientToScreen(window, &corner);
        *x = corner.x, *y = corner.y;
        *w = item.area.right - item.area.left, *h = item.area.bottom - item.area.top;
        return S_OK;
    }
    // Order is the host's numbering. Up, down, left and right are not answered
    HRESULT STDMETHODCALLTYPE accNavigate(long way, VARIANT from, VARIANT* out) override {
        if (!out) return E_POINTER;
        VariantInit(out);
        int i;
        if (HRESULT bad = which(from, i); FAILED(bad)) return bad;
        int n = count(), to;
        if (way == NAVDIR_FIRSTCHILD || way == NAVDIR_LASTCHILD) {
            if (i >= 0) return E_INVALIDARG;
            to = way == NAVDIR_FIRSTCHILD ? 0 : n - 1;
        } else if (way == NAVDIR_NEXT || way == NAVDIR_PREVIOUS) {
            if (i < 0) return S_FALSE;  // the window's neighbours are the window object's business
            to = way == NAVDIR_NEXT ? i + 1 : i - 1;
        } else return DISP_E_MEMBERNOTFOUND;
        if (to < 0 || to >= n) return S_FALSE;
        number(out, to + 1);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE accHitTest(long x, long y, VARIANT* out) override {
        if (!out) return E_POINTER;
        VariantInit(out);
        if (!alive()) return CO_E_OBJNOTCONNECTED;
        POINT p{x, y};
        RECT whole;
        if (IsIconic(window) || !ScreenToClient(window, &p) || !GetClientRect(window, &whole) || !PtInRect(&whole, p)) return S_FALSE;
        int i = host->at(p);
        number(out, i >= 0 && i < count() ? i + 1 : CHILDID_SELF);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override { return alive() ? DISP_E_MEMBERNOTFOUND : CO_E_OBJNOTCONNECTED; }
    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override { return alive() ? DISP_E_MEMBERNOTFOUND : CO_E_OBJNOTCONNECTED; }

private:
    long refs = 1;
    bool alive() const { return host && IsWindow(window); }
    int count() { int n = host->count(); return n > 0 ? n : 0; }

    // The host's number for a child id (-1: the window), and the item if asked for
    HRESULT which(const VARIANT& child, int& i, AccessItem* item = nullptr) {
        if (!alive()) return CO_E_OBJNOTCONNECTED;
        if (child.vt != VT_I4 || child.lVal < 0 || child.lVal > count()) return E_INVALIDARG;
        i = child.lVal - 1;
        if (i >= 0 && item) {
            if (!host->item(i, *item)) return E_INVALIDARG;
            // Behind a dialog the window is disabled, and pressing through would act behind the dialog's back
            if (!IsWindowEnabled(window)) item->state |= STATE_SYSTEM_UNAVAILABLE;
        }
        return S_OK;
    }
    HRESULT text(VARIANT child, BSTR* out, Str AccessItem::*part) {
        if (!out) return E_POINTER;
        *out = nullptr;
        int i;
        AccessItem item;
        if (HRESULT bad = which(child, i, &item); FAILED(bad)) return bad;
        return give(item.*part, out);
    }
    HRESULT nothing(VARIANT child, BSTR* out) {
        if (!out) return E_POINTER;
        *out = nullptr;
        int i;
        if (HRESULT bad = which(child, i); FAILED(bad)) return bad;
        return S_FALSE;
    }
    // What pressing it is called; null: it cannot be pressed
    static const wchar_t* action(const AccessItem& item) {
        if (item.state & STATE_SYSTEM_UNAVAILABLE || item.role == ROLE_SYSTEM_STATICTEXT || item.role == ROLE_SYSTEM_SLIDER) return nullptr;
        if (item.role == ROLE_SYSTEM_CHECKBUTTON) return item.state & STATE_SYSTEM_CHECKED ? L"Uncheck" : L"Check";
        return item.role == ROLE_SYSTEM_LISTITEM ? L"Play" : L"Press";
    }
};

Access* object;  // the one for the window; made when a screen reader first asks

// A named edit box takes its name back when it goes, so that a later window with the same handle does not inherit it
constexpr wchar_t OLD_PROC[] = L"WasabiNamed";
void annotate(HWND edit, const wchar_t* name) {
    IAccPropServices* services;
    if (FAILED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER, IID_IAccPropServices, reinterpret_cast<void**>(&services)))) return;
    if (name) services->SetHwndPropStr(edit, DWORD(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, name);
    else services->ClearHwndProps(edit, DWORD(OBJID_CLIENT), CHILDID_SELF, &PROPID_ACC_NAME, 1);
    services->Release();
}
LRESULT CALLBACK named_proc(HWND edit, UINT m, WPARAM w, LPARAM l) {
    WNDPROC old = reinterpret_cast<WNDPROC>(GetPropW(edit, OLD_PROC));
    if (m == WM_NCDESTROY) {
        annotate(edit, nullptr);
        SetWindowLongPtrW(edit, GWLP_WNDPROC, LONG_PTR(old));
        RemovePropW(edit, OLD_PROC);
    }
    return CallWindowProcW(old, edit, m, w, l);
}

}  // namespace

LRESULT access_answer(HWND window, WPARAM w, LPARAM l, AccessHost* host) {
    if (DWORD(l) != DWORD(OBJID_CLIENT) || !host || !IsWindow(window)) return 0;
    if (object && (object->window != window || object->host != host)) access_close();
    if (!object) object = new Access(window, host);
    LRESULT answer = LresultFromObject(IID_IAccessible, w, static_cast<IAccessible*>(object));
    return answer > 0 ? answer : 0;
}

void access_news(HWND window, unsigned event, int item) {
    if (item >= -1) NotifyWinEvent(event, window, OBJID_CLIENT, item + 1);  // costs next to nothing when nobody listens
}

void access_name(HWND edit, const wchar_t* name) {
    if (!IsWindow(edit)) return;
    annotate(edit, name);
    if (name && !GetPropW(edit, OLD_PROC)) {
        SetPropW(edit, OLD_PROC, reinterpret_cast<HANDLE>(GetWindowLongPtrW(edit, GWLP_WNDPROC)));
        SetWindowLongPtrW(edit, GWLP_WNDPROC, LONG_PTR(named_proc));
    }
}

void access_close() {
    if (!object) return;
    Access* old = object;
    object = nullptr;
    old->window = nullptr, old->host = nullptr;
    CoDisconnectObject(static_cast<IAccessible*>(old), 0);  // lets go of what screen readers in other programs hold
    old->Release();
}
