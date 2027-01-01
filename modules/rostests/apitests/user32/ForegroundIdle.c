/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A foreground idle hook runs when PeekMessage finds nothing, not when it finds a message
 * COPYRIGHT:   Copyright 2027 LiberNT
 */

#include "precomp.h"

static UINT IdleCalls, Paints;
static BOOL PostFromHook;

static
LRESULT
CALLBACK
IdleProc(
    INT Code,
    WPARAM wParam,
    LPARAM lParam)
{
    if (Code == HC_ACTION)
    {
        IdleCalls++;
        if (PostFromHook)
            PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
    }
    return CallNextHookEx(NULL, Code, wParam, lParam);
}

static
LRESULT
CALLBACK
WindowProc(
    HWND Window,
    UINT Message,
    WPARAM wParam,
    LPARAM lParam)
{
    if (Message == WM_PAINT)
    {
        Paints++;
        ValidateRect(Window, NULL);
        return 0;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static
void
Drain(void)
{
    MSG Message;

    while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&Message);
}

START_TEST(ForegroundIdle)
{
    WNDCLASSW Class = { 0 };
    HWND Window;
    HHOOK Hook;
    MSG Message;
    UINT i;

    Class.lpfnWndProc = WindowProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.lpszClassName = L"ForegroundIdle";
    RegisterClassW(&Class);
    Window = CreateWindowExW(WS_EX_TOPMOST, Class.lpszClassName, NULL, WS_POPUP | WS_VISIBLE, 50, 50, 100, 100,
                             NULL, NULL, Class.hInstance, NULL);
    ok(Window != NULL, "CreateWindowExW failed, error %lu\n", GetLastError());
    SetForegroundWindow(Window);
    Drain();
    ok(GetForegroundWindow() == Window, "The window is not in the foreground\n");

    Hook = SetWindowsHookExW(WH_FOREGROUNDIDLE, IdleProc, NULL, GetCurrentThreadId());
    ok(Hook != NULL, "SetWindowsHookExW failed, error %lu\n", GetLastError());

    IdleCalls = 0;
    PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0, 0);
    ok(PeekMessageW(&Message, NULL, WM_APP, WM_APP, PM_NOREMOVE), "No message to look at\n");
    ok(IdleCalls == 0, "%u calls when PeekMessage looks at a message\n", IdleCalls);
    ok(PeekMessageW(&Message, NULL, WM_APP, WM_APP, PM_REMOVE), "No message to take\n");
    ok(IdleCalls == 0, "%u calls when PeekMessage takes a message\n", IdleCalls);

    Drain();
    ok(IdleCalls != 0, "No call when there is no message\n");

    PostFromHook = TRUE;
    Paints = 0;
    InvalidateRect(Window, NULL, FALSE);
    for (i = 0; i < 100 && !Paints; i++)
    {
        if (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Message);
    }
    ok(Paints != 0, "No WM_PAINT after %u calls of PeekMessage\n", i);
    PostFromHook = FALSE;

    UnhookWindowsHookEx(Hook);
    DestroyWindow(Window);
    Drain();
}
