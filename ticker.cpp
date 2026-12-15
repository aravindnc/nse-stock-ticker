#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <winhttp.h>
#include <vector>
#include <string>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cmath>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "winhttp.lib")

#define IDI_APP_ICON    101
#define WM_DATA_UPDATED (WM_USER + 1)

struct Stock {
    std::wstring displayName; // e.g., RELIANCE
    std::wstring apiSymbol;   // e.g., RELIANCE.NS
    double price = 0.0;
    double prevClose = 0.0;
    bool hasData = false;
};

struct AppConfig {
    int refreshSeconds = 1;
    int width = 300;
    int rowHeight = 24;
    BYTE opacity = 235;
    std::vector<std::wstring> symbols;
};

SRWLOCK g_lock = SRWLOCK_INIT;
AppConfig g_cfg;
std::vector<Stock> g_stocks;
std::atomic<bool> g_running{ true };
HWND g_hwnd = nullptr;
HFONT g_font = nullptr;
HICON g_appIcon = nullptr;

static std::wstring Trim(const std::wstring& s) {
    size_t start = s.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos) return L"";
    size_t end = s.find_last_not_of(L" \t\r\n");
    return s.substr(start, end - start + 1);
}

static std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH] = { 0 };
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring full(path);
    size_t pos = full.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : full.substr(0, pos);
}

static std::wstring ToUpperAndNse(const std::wstring& raw) {
    std::wstring sym = Trim(raw);
    for (wchar_t& ch : sym) {
        if (ch >= L'a' && ch <= L'z') ch = (wchar_t)(ch - L'a' + L'A');
    }
    if (sym.empty()) return L"";
    if (sym.find(L'.') == std::wstring::npos && sym.front() != L'^') {
        sym += L".NS";
    }
    return sym;
}

static std::wstring ToDisplaySymbol(const std::wstring& raw) {
    std::wstring sym = Trim(raw);
    for (wchar_t& ch : sym) {
        if (ch >= L'a' && ch <= L'z') ch = (wchar_t)(ch - L'a' + L'A');
    }
    size_t dot = sym.find(L'.');
    if (dot != std::wstring::npos) {
        sym = sym.substr(0, dot);
    }
    return sym;
}

static UINT GetCurrentWindowDpi(HWND hwnd) {
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        auto fn = reinterpret_cast<PFN_GetDpiForWindow>(GetProcAddress(hUser, "GetDpiForWindow"));
        if (fn && hwnd) return fn(hwnd);
    }
    return GetDpiForSystem();
}

static HFONT CreateScaledFont(UINT dpi) {
    int fontHeight = -MulDiv(10, (int)dpi, 72);
    return CreateFontW(
        fontHeight, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas"
    );
}

static int ComputeWindowHeight(int rowCount, int baseRowHeight, double scale) {
    int scaledRowH = (int)lround(baseRowHeight * scale);
    if (scaledRowH < 18) scaledRowH = 18;
    int padTop = (int)lround(4.0 * scale);
    return (padTop * 2) + (rowCount * scaledRowH);
}

static AppConfig LoadConfig() {
    AppConfig cfg;
    std::wstring iniPath = GetExeDirectory() + L"\\config.ini";

    DWORD attr = GetFileAttributesW(iniPath.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        cfg.refreshSeconds = GetPrivateProfileIntW(L"Settings", L"refresh_seconds", 1, iniPath.c_str());
        if (cfg.refreshSeconds < 1) cfg.refreshSeconds = 1;

        cfg.width = GetPrivateProfileIntW(L"Settings", L"width", 300, iniPath.c_str());
        if (cfg.width < 180) cfg.width = 180;

        cfg.rowHeight = GetPrivateProfileIntW(L"Settings", L"row_height", 24, iniPath.c_str());
        if (cfg.rowHeight < 18) cfg.rowHeight = 18;

        int op = GetPrivateProfileIntW(L"Settings", L"opacity", 235, iniPath.c_str());
        if (op < 40) op = 40;
        if (op > 255) op = 255;
        cfg.opacity = (BYTE)op;

        FILE* fp = nullptr;
        _wfopen_s(&fp, iniPath.c_str(), L"rt, ccs=UTF-8");
        if (!fp) _wfopen_s(&fp, iniPath.c_str(), L"rt");

        if (fp) {
            bool inStocks = false;
            wchar_t line[512];
            while (fgetws(line, 512, fp)) {
                std::wstring s = Trim(line);
                if (s.empty() || s[0] == L';' || s[0] == L'#') continue;
                if (s.front() == L'[' && s.back() == L']') {
                    std::wstring sec = Trim(s.substr(1, s.size() - 2));
                    inStocks = (_wcsicmp(sec.c_str(), L"Stocks") == 0);
                    continue;
                }
                if (inStocks) {
                    size_t cpos = s.find_first_of(L";#");
                    if (cpos != std::wstring::npos) s = Trim(s.substr(0, cpos));
                    if (!s.empty()) cfg.symbols.push_back(s);
                }
            }
            fclose(fp);
        }
    }

    if (cfg.symbols.empty()) {
        cfg.symbols = { L"RELIANCE", L"TCS", L"INFY", L"HDFCBANK", L"ICICIBANK" };
    }
    return cfg;
}

static double ExtractJsonNumber(const std::string& json, const char* key) {
    size_t pos = json.find(key);
    if (pos == std::string::npos) return 0.0;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return 0.0;
    return strtod(json.c_str() + pos + 1, nullptr);
}

// Background worker: fetches NSE quotes without touching or blocking the UI thread
DWORD WINAPI FetchPricesThread(LPVOID) {
    HINTERNET hSession = WinHttpOpen(
        L"NseTopWidget/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    );
    if (!hSession) return 0;

    WinHttpSetTimeouts(hSession, 1500, 1500, 2000, 2000);

    while (g_running) {
        ULONGLONG cycleStart = GetTickCount64();

        AcquireSRWLockShared(&g_lock);
        int refreshSec = g_cfg.refreshSeconds;
        std::vector<std::wstring> apiSyms;
        apiSyms.reserve(g_stocks.size());
        for (const auto& s : g_stocks) apiSyms.push_back(s.apiSymbol);
        ReleaseSRWLockShared(&g_lock);

        HINTERNET hConnect = WinHttpConnect(
            hSession,
            L"query1.finance.yahoo.com",
            INTERNET_DEFAULT_HTTPS_PORT,
            0
        );

        bool anyUpdated = false;
        if (hConnect) {
            for (size_t i = 0; i < apiSyms.size() && g_running; ++i) {
                std::wstring path = L"/v8/finance/chart/" + apiSyms[i] + L"?interval=1m&range=1d";
                HINTERNET hReq = WinHttpOpenRequest(
                    hConnect,
                    L"GET",
                    path.c_str(),
                    nullptr,
                    WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES,
                    WINHTTP_FLAG_SECURE
                );

                if (hReq) {
                    if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
                        WinHttpReceiveResponse(hReq, nullptr)) {
                        std::string body;
                        DWORD avail = 0;
                        while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                            std::string chunk(avail, '\0');
                            DWORD read = 0;
                            if (WinHttpReadData(hReq, &chunk[0], avail, &read)) {
                                body.append(chunk.data(), read);
                            }
                        }

                        double price = ExtractJsonNumber(body, "\"regularMarketPrice\"");
                        double prev  = ExtractJsonNumber(body, "\"chartPreviousClose\"");
                        if (price > 0.0) {
                            AcquireSRWLockExclusive(&g_lock);
                            if (i < g_stocks.size()) {
                                g_stocks[i].price = price;
                                if (prev > 0.0) g_stocks[i].prevClose = prev;
                                g_stocks[i].hasData = true;
                                anyUpdated = true;
                            }
                            ReleaseSRWLockExclusive(&g_lock);
                        }
                    }
                    WinHttpCloseHandle(hReq);
                }
            }
            WinHttpCloseHandle(hConnect);
        }

        if (anyUpdated && g_hwnd) {
            PostMessage(g_hwnd, WM_DATA_UPDATED, 0, 0);
        }

        ULONGLONG targetMs = (ULONGLONG)refreshSec * 1000ULL;
        while (g_running) {
            ULONGLONG elapsed = GetTickCount64() - cycleStart;
            if (elapsed >= targetMs) break;
            DWORD remaining = (DWORD)(targetMs - elapsed);
            Sleep(remaining > 50 ? 50 : remaining);
        }
    }

    WinHttpCloseHandle(hSession);
    return 0;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_DATA_UPDATED:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_DPICHANGED: {
            UINT newDpi = HIWORD(wParam);
            if (g_font) DeleteObject(g_font);
            g_font = CreateScaledFont(newDpi);

            double scale = (double)newDpi / 96.0;
            AcquireSRWLockShared(&g_lock);
            int baseW = g_cfg.width;
            int baseRowH = g_cfg.rowHeight;
            int count = (int)g_stocks.size();
            ReleaseSRWLockShared(&g_lock);

            int scaledW = (int)lround(baseW * scale);
            int totalH = ComputeWindowHeight(count, baseRowH, scale);

            const RECT* prc = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(
                hwnd,
                nullptr,
                prc ? prc->left : 0,
                prc ? prc->top : 0,
                scaledW,
                totalH,
                SWP_NOZORDER | SWP_NOACTIVATE
            );

            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);

            RECT rc;
            GetClientRect(hwnd, &rc);
            if (rc.right <= 0 || rc.bottom <= 0) {
                EndPaint(hwnd, &ps);
                return 0;
            }

            UINT dpi = GetCurrentWindowDpi(hwnd);
            double scale = (double)dpi / 96.0;

            HDC memDC = CreateCompatibleDC(hdc);
            HBITMAP memBmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
            HGDIOBJ oldBmp = SelectObject(memDC, memBmp);
            HGDIOBJ oldFont = SelectObject(memDC, g_font);

            HBRUSH bgBrush = CreateSolidBrush(RGB(16, 16, 18));
            FillRect(memDC, &rc, bgBrush);
            DeleteObject(bgBrush);

            HBRUSH borderBrush = CreateSolidBrush(RGB(48, 48, 54));
            FrameRect(memDC, &rc, borderBrush);
            DeleteObject(borderBrush);

            SetBkMode(memDC, TRANSPARENT);

            AcquireSRWLockShared(&g_lock);
            std::vector<Stock> snapshot = g_stocks;
            int baseRowH = g_cfg.rowHeight;
            ReleaseSRWLockShared(&g_lock);

            int rowH = (int)lround(baseRowH * scale);
            if (rowH < 18) rowH = 18;
            const int padTop = (int)lround(4.0 * scale);
            const int padX = (int)lround(10.0 * scale);
            const int gapX = (int)lround(8.0 * scale);

            for (size_t i = 0; i < snapshot.size(); ++i) {
                const Stock& s = snapshot[i];
                int topY = padTop + (int)i * rowH;

                if (i > 0) {
                    HPEN pen = CreatePen(PS_SOLID, 1, RGB(32, 32, 36));
                    HGDIOBJ oldPen = SelectObject(memDC, pen);
                    MoveToEx(memDC, padX, topY - 1, nullptr);
                    LineTo(memDC, rc.right - padX, topY - 1);
                    SelectObject(memDC, oldPen);
                    DeleteObject(pen);
                }

                wchar_t rightBuf[96];
                if (!s.hasData) {
                    wcscpy_s(rightBuf, L"--");
                } else {
                    double diff = s.price - s.prevClose;
                    double pct  = (s.prevClose > 0.0) ? (diff / s.prevClose) * 100.0 : 0.0;
                    bool up     = diff >= 0.0;
                    swprintf_s(
                        rightBuf,
                        L"%.2f  %s%.2f (%.2f%%)",
                        s.price,
                        up ? L"▲+" : L"▼-",
                        fabs(diff),
                        fabs(pct)
                    );
                }

                SIZE szRight{};
                GetTextExtentPoint32W(memDC, rightBuf, (int)wcslen(rightBuf), &szRight);

                int rightLeft = rc.right - padX - szRight.cx;
                int leftRight = rightLeft - gapX;
                if (leftRight < padX + 20) leftRight = padX + 20;

                RECT leftRect  = { padX, topY, leftRight, topY + rowH };
                RECT rightRect = { rightLeft, topY, rc.right - padX, topY + rowH };

                SetTextColor(memDC, RGB(240, 240, 242));
                DrawTextW(memDC, s.displayName.c_str(), -1, &leftRect,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

                if (!s.hasData) {
                    SetTextColor(memDC, RGB(140, 140, 148));
                } else {
                    double diff = s.price - s.prevClose;
                    SetTextColor(memDC, (diff >= 0.0) ? RGB(0, 230, 118) : RGB(255, 82, 82));
                }
                DrawTextW(memDC, rightBuf, -1, &rightRect,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }

            BitBlt(hdc, 0, 0, rc.right, rc.bottom, memDC, 0, 0, SRCCOPY);

            SelectObject(memDC, oldFont);
            SelectObject(memDC, oldBmp);
            DeleteObject(memBmp);
            DeleteDC(memDC);

            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_LBUTTONDOWN:
            // Drag the widget freely anywhere across monitors
            ReleaseCapture();
            SendMessage(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;

        case WM_RBUTTONUP:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            g_running = false;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    AppConfig cfg = LoadConfig();

    AcquireSRWLockExclusive(&g_lock);
    g_cfg = cfg;
    g_stocks.clear();
    g_stocks.reserve(cfg.symbols.size());
    for (const auto& raw : cfg.symbols) {
        Stock s;
        s.displayName = ToDisplaySymbol(raw);
        s.apiSymbol   = ToUpperAndNse(raw);
        g_stocks.push_back(s);
    }
    ReleaseSRWLockExclusive(&g_lock);

    UINT sysDpi = GetDpiForSystem();
    double initScale = (double)sysDpi / 96.0;
    g_font = CreateScaledFont(sysDpi);

    g_appIcon = static_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE
    ));
    if (!g_appIcon) {
        g_appIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hIcon         = g_appIcon;
    wc.hIconSm       = g_appIcon;
    wc.hCursor       = LoadCursorW(nullptr, IDC_SIZEALL);
    wc.lpszClassName = L"NseVerticalTopWidget";
    RegisterClassExW(&wc);

    int initW = (int)lround(cfg.width * initScale);
    int totalHeight = ComputeWindowHeight((int)cfg.symbols.size(), cfg.rowHeight, initScale);
    int startX = (GetSystemMetrics(SM_CXSCREEN) - initW) / 2;
    int startY = 4;

    // Shown in Taskbar (no WS_EX_TOOLWINDOW) so it can be closed from the taskbar or via right-click
    g_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_LAYERED,
        L"NseVerticalTopWidget",
        L"NSE Stock Widget",
        WS_POPUP | WS_VISIBLE,
        startX, startY, initW, totalHeight,
        nullptr, nullptr, hInst, nullptr
    );

    SetLayeredWindowAttributes(g_hwnd, 0, cfg.opacity, LWA_ALPHA);

    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    HANDLE hThread = CreateThread(nullptr, 0, FetchPricesThread, nullptr, 0, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hThread) {
        WaitForSingleObject(hThread, 1500);
        CloseHandle(hThread);
    }
    if (g_font) DeleteObject(g_font);
    if (g_appIcon && g_appIcon != LoadIconW(nullptr, IDI_APPLICATION)) {
        DestroyIcon(g_appIcon);
    }
    return 0;
}
