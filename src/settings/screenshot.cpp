// --screenshot <dir> (build.py test): a PNG of each tab of the settings window, in the theme the command line chose,
// shown off every screen without activation and painted through WM_PRINT as the self-test paints it: the client area.
#include "screenshot.h"
#include <commctrl.h>
#include <objidl.h>
#include <algorithm>
#include <string>
namespace Gdiplus {   // gdiplus.h wants the min and max macros, which NOMINMAX takes away
using std::max;
using std::min;
} // namespace Gdiplus
#include <gdiplus.h>
#include "main_dialog.h"
#include "paths.h"
#include "resource.h"

namespace kokoro_sapi::settings {

namespace {
// The PNG encoder's CLSID, from GDI+'s list of encoders.
bool png_encoder(CLSID& clsid) {
    UINT count = 0, bytes = 0;
    if (Gdiplus::GetImageEncodersSize(&count, &bytes) != Gdiplus::Ok || bytes == 0) return false;
    std::string buffer(bytes, '\0');
    auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
    if (Gdiplus::GetImageEncoders(count, bytes, codecs) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < count; ++i)
        if (std::wstring(codecs[i].MimeType) == L"image/png") {
            clsid = codecs[i].Clsid;
            return true;
        }
    return false;
}

// Lets the window paint what it was told to.
void pump(DWORD ms) {
    const ULONGLONG until = GetTickCount64() + ms;
    MSG msg;
    while (GetTickCount64() < until) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

// The window's client area with the controls on it, as WM_PRINT paints it (the self-test's pictures), into `path`. The
// title bar is the system's, and the desktop composes no frame off the screen.
bool save_client_png(HWND window, const std::wstring& path) {
    RECT frame{}, client{};
    GetWindowRect(window, &frame);
    GetClientRect(window, &client);
    POINT origin{0, 0};
    ClientToScreen(window, &origin);
    const int width = frame.right - frame.left, height = frame.bottom - frame.top;
    if (width <= 0 || height <= 0 || client.right <= 0 || client.bottom <= 0) return false;
    const HDC screen = GetDC(nullptr);
    const HDC dc = CreateCompatibleDC(screen), out_dc = CreateCompatibleDC(screen);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height), out = CreateCompatibleBitmap(screen, client.right, client.bottom);
    ReleaseDC(nullptr, screen);
    bool saved = false;
    if (dc && out_dc && bitmap && out) {
        const HGDIOBJ old = SelectObject(dc, bitmap), old_out = SelectObject(out_dc, out);
        // The dialog's own background under it all (WM_PRINT's erase leaves a strip at the bottom unpainted): the dark
        // theme's brush (WM_CTLCOLORDLG), else the system's.
        auto brush = reinterpret_cast<HBRUSH>(SendMessageW(window, WM_CTLCOLORDLG, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(window)));
        const RECT all{0, 0, width, height};
        FillRect(dc, &all, brush ? brush : GetSysColorBrush(COLOR_BTNFACE));
        SendMessageW(window, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);   // the client at its place in the frame
        BitBlt(out_dc, 0, 0, client.right, client.bottom, dc, origin.x - frame.left, origin.y - frame.top, SRCCOPY);
        GdiFlush();
        SelectObject(dc, old);
        SelectObject(out_dc, old_out);
        CLSID clsid{};
        if (png_encoder(clsid)) {
            Gdiplus::Bitmap image(out, nullptr);
            saved = image.Save(path.c_str(), &clsid, nullptr) == Gdiplus::Ok;
        }
    }
    for (const HBITMAP b : {bitmap, out})
        if (b) DeleteObject(b);
    for (const HDC d : {dc, out_dc})
        if (d) DeleteDC(d);
    return saved;
}
} // namespace

int save_screenshots(HINSTANCE instance, const DialogContext& ctx, const std::wstring& dir, const std::wstring& theme_name) {
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 1;
    int failures = 0;
    {
        CreateDirectoryW(dir.c_str(), nullptr);
        DialogContext window_ctx = ctx;
        window_ctx.check_voice = false;   // no host: the pictures are of the window
        const HWND dlg = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
        if (!dlg) {
            failures = 1;
        } else {
            // Shown without activation beyond the left edge of every monitor: nothing appears on the screen, and the
            // desktop composes the window as it would on it.
            RECT frame{};
            GetWindowRect(dlg, &frame);
            SetWindowPos(dlg, HWND_BOTTOM, GetSystemMetrics(SM_XVIRTUALSCREEN) - (frame.right - frame.left) - 200,
                         GetSystemMetrics(SM_YVIRTUALSCREEN), 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            const HWND tabs = GetDlgItem(dlg, IDC_TABS);
            const wchar_t* const names[] = {L"voice", L"speech-text"};
            for (int i = 0; i < 2; ++i) {
                TabCtrl_SetCurSel(tabs, i);
                NMHDR change{tabs, IDC_TABS, static_cast<UINT>(TCN_SELCHANGE)};
                SendMessageW(dlg, WM_NOTIFY, IDC_TABS, reinterpret_cast<LPARAM>(&change));
                const std::wstring path = join_path(dir, std::wstring(names[i]) + L"-" + theme_name + L".png");
                pump(300);
                if (!save_client_png(dlg, path)) ++failures;
            }
            DestroyWindow(dlg);
        }
    }
    Gdiplus::GdiplusShutdown(token);
    return failures ? 1 : 0;
}

} // namespace kokoro_sapi::settings
