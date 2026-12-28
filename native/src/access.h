// Names the controls the window draws itself, for Narrator and other screen readers (MSAA, IAccessible). The window is
// one object and each control is a child of it. Nothing is made before a screen reader asks. UI thread only.
#pragma once
#include <windows.h>
#include <string>

using Str = std::wstring;

struct AccessItem { Str name, value, keys; RECT area{}; long role = 0, state = 0; };  // area in window pixels

// What the window has. Items are numbered from 0 here (a screen reader sees them from 1); -1 is none, or the window.
// count and item may be asked at any time and often.
struct AccessHost {
    virtual int count() = 0;
    virtual bool item(int, AccessItem&) = 0;  // false: there is no such item. The AccessItem comes in empty
    virtual int at(POINT) = 0;                // the item at this place in the window, or -1
    virtual int focus() = 0;                  // the item the keys act on (the selected row), or -1. Only it can be
                                              // reported as the selection
    virtual void press(int) = 0;              // only posts a message: a screen reader is waiting for the call to end
};

LRESULT access_answer(HWND, WPARAM, LPARAM, AccessHost*);  // for WM_GETOBJECT; 0: not ours, so go on as usual
void access_news(HWND, unsigned event, int item);          // EVENT_OBJECT_...; item -1: the window itself
void access_name(HWND edit, const wchar_t* name);          // names a real edit box; COM must be started. Null: no name
// Before the host goes; later calls fail safely. A late WM_GETOBJECT would make a new object: so the app first sets
// its closing flag, then calls access_close, and from then on passes a null host to access_answer (which gives 0).
void access_close();
