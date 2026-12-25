#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <shellapi.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <objbase.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#endif

namespace {

// Standard Windows Core Audio COM GUIDs (defined explicitly for MSVC + MinGW/Zig portability)
const CLSID kCLSID_MMDeviceEnumerator = {
    0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}
};
const IID kIID_IMMDeviceEnumerator = {
    0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}
};
const IID kIID_IAudioEndpointVolume = {
    0x5CDF2C82, 0x841E, 0x4546, {0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A}
};
const IID kIID_IMMNotificationClient = {
    0x7991EEC9, 0x7E89, 0x4D85, {0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0}
};
const IID kIID_IAudioEndpointVolumeCallback = {
    0x657804FA, 0xD6AD, 0x4496, {0x8A, 0x60, 0x35, 0x27, 0x52, 0xAF, 0x4F, 0x89}
};
const GUID kShutupEventContext = {
    0x8F1D4C3A, 0x2B9E, 0x4A71, {0x9C, 0x05, 0x7E, 0x6D, 0x5B, 0x4A, 0x3C, 0x21}
};

constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT WM_AUDIO_DEVICES_CHANGED = WM_APP + 2;
constexpr UINT WM_AUDIO_EXTERNAL_MUTE = WM_APP + 3;

constexpr int HOTKEY_TOGGLE_ID = 1;
constexpr UINT TRAY_ICON_ID = 1;
constexpr UINT_PTR TIMER_WAKE_REAPPLY = 101;

constexpr UINT IDM_TOGGLE = 1001;
constexpr UINT IDM_LOGIN = 1002;
constexpr UINT IDM_QUIT = 1003;

constexpr wchar_t kRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValueName[] = L"Shutup";
constexpr wchar_t kWindowClass[] = L"ShutupTrayWindowClass";

struct Strings {
    const wchar_t* muteMic;
    const wchar_t* unmuteMic;
    const wchar_t* launchAtLogin;
    const wchar_t* quit;
    const wchar_t* tooltipMuted;
    const wchar_t* tooltipLive;
    const wchar_t* hotkeyBusy;
};

const Strings& getStrings() {
    static const Strings kEn = {
        L"Mute Microphone\tCtrl+Shift+M",
        L"Unmute Microphone\tCtrl+Shift+M",
        L"Launch at Login",
        L"Quit",
        L"Shutup — Microphone muted (Ctrl+Shift+M)",
        L"Shutup — Microphone live (Ctrl+Shift+M)",
        L"Ctrl+Shift+M is used by another app"
    };
    static const Strings kRu = {
        L"\u0412\u044b\u043a\u043b\u044e\u0447\u0438\u0442\u044c \u043c\u0438\u043a\u0440\u043e\u0444\u043e\u043d\tCtrl+Shift+M",
        L"\u0412\u043a\u043b\u044e\u0447\u0438\u0442\u044c \u043c\u0438\u043a\u0440\u043e\u0444\u043e\u043d\tCtrl+Shift+M",
        L"\u0417\u0430\u043f\u0443\u0441\u043a\u0430\u0442\u044c \u043f\u0440\u0438 \u0432\u0445\u043e\u0434\u0435",
        L"\u0412\u044b\u0439\u0442\u0438",
        L"Shutup \u2014 \u041c\u0438\u043a\u0440\u043e\u0444\u043e\u043d \u0432\u044b\u043a\u043b\u044e\u0447\u0435\u043d (Ctrl+Shift+M)",
        L"Shutup \u2014 \u041c\u0438\u043a\u0440\u043e\u0444\u043e\u043d \u0432\u043a\u043b\u044e\u0447\u0451\u043d (Ctrl+Shift+M)",
        L"\u0421\u043e\u0447\u0435\u0442\u0430\u043d\u0438\u0435 Ctrl+Shift+M \u0437\u0430\u043d\u044f\u0442\u043e"
    };
    LANGID lang = GetUserDefaultUILanguage();
    return (PRIMARYLANGID(lang) == LANG_RUSSIAN) ? kRu : kEn;
}

bool isSystemTaskbarLight() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"SystemUsesLightTheme",
            RRF_RT_REG_DWORD,
            nullptr,
            &value,
            &size) == ERROR_SUCCESS) {
        return value != 0;
    }
    return false;
}

bool isLoginItemEnabled() {
    DWORD type = 0;
    DWORD size = 0;
    return RegGetValueW(
               HKEY_CURRENT_USER,
               kRunKeyPath,
               kRunValueName,
               RRF_RT_REG_SZ,
               &type,
               nullptr,
               &size) == ERROR_SUCCESS;
}

void setLoginItemEnabled(bool enabled) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return;
    }
    if (enabled) {
        wchar_t exePath[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            std::wstring quoted = L"\"";
            quoted += exePath;
            quoted += L"\"";
            RegSetValueExW(
                key,
                kRunValueName,
                0,
                REG_SZ,
                reinterpret_cast<const BYTE*>(quoted.c_str()),
                static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(key, kRunValueName);
    }
    RegCloseKey(key);
}

// Signed-distance-field crisp antialiased 32x32 tray icon (no external assets needed)
float sdSegment(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay;
    float bax = bx - ax, bay = by - ay;
    float denom = bax * bax + bay * bay;
    float h = denom > 0.0f ? (pax * bax + pay * bay) / denom : 0.0f;
    if (h < 0.0f) h = 0.0f;
    if (h > 1.0f) h = 1.0f;
    float dx = pax - bax * h;
    float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

float sdCapsule(float px, float py, float ax, float ay, float bx, float by, float r) {
    return sdSegment(px, py, ax, ay, bx, by) - r;
}

float sdMicArc(float px, float py, float cx, float cy, float radius, float halfThickness) {
    // Lower semicircle U-cradle (py >= cy)
    float dx = px - cx;
    float dy = py - cy;
    float dist = 1e9f;
    if (dy >= 0.0f) {
        dist = std::fabs(std::sqrt(dx * dx + dy * dy) - radius);
    } else {
        float dl = std::sqrt((dx + radius) * (dx + radius) + dy * dy);
        float dr = std::sqrt((dx - radius) * (dx - radius) + dy * dy);
        dist = dl < dr ? dl : dr;
    }
    return dist - halfThickness;
}

HICON createMicTrayIcon(bool muted, bool darkInk) {
    constexpr int W = 32;
    constexpr int H = 32;

    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = W;
    bi.bV5Height = -H; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!colorBmp || !bits) return nullptr;

    uint32_t* pixels = static_cast<uint32_t*>(bits);
    const uint8_t inkR = darkInk ? 24 : 245;
    const uint8_t inkG = darkInk ? 24 : 245;
    const uint8_t inkB = darkInk ? 24 : 245;

    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            float px = static_cast<float>(x) + 0.5f;
            float py = static_cast<float>(y) + 0.5f;

            // Mic capsule centered at x=16, y=8..17, r=4.2
            float dCap = sdCapsule(px, py, 16.0f, 8.2f, 16.0f, 16.5f, 4.2f);
            float dMic = muted ? (std::fabs(dCap) - 1.15f) : dCap;

            // U-cradle arc around bottom of capsule
            float dArc = sdMicArc(px, py, 16.0f, 15.8f, 7.6f, 1.15f);
            // Vertical stem
            float dStem = sdSegment(px, py, 16.0f, 23.4f, 16.0f, 27.6f) - 1.15f;
            // Base bar
            float dBase = sdSegment(px, py, 11.2f, 27.6f, 20.8f, 27.6f) - 1.15f;

            float dShape = dMic;
            if (dArc < dShape) dShape = dArc;
            if (dStem < dShape) dShape = dStem;
            if (dBase < dShape) dShape = dBase;

            float alpha = 0.0f;
            if (muted) {
                float dSlash = sdSegment(px, py, 5.2f, 5.2f, 26.8f, 26.8f) - 1.35f;
                float dClear = sdSegment(px, py, 5.2f, 5.2f, 26.8f, 26.8f) - 3.0f;
                // Carve gap along slash so slash reads sharply across mic
                float carved = (dShape > -dClear) ? dShape : -dClear;
                float dFinal = (dSlash < carved) ? dSlash : carved;
                alpha = 0.5f - dFinal;
            } else {
                alpha = 0.5f - dShape;
            }

            if (alpha < 0.0f) alpha = 0.0f;
            if (alpha > 1.0f) alpha = 1.0f;

            uint8_t a = static_cast<uint8_t>(std::round(alpha * 255.0f));
            uint8_t r = static_cast<uint8_t>((inkR * a) / 255);
            uint8_t g = static_cast<uint8_t>((inkG * a) / 255);
            uint8_t b = static_cast<uint8_t>((inkB * a) / 255);
            pixels[y * W + x] = (static_cast<uint32_t>(a) << 24) |
                                (static_cast<uint32_t>(r) << 16) |
                                (static_cast<uint32_t>(g) << 8) |
                                static_cast<uint32_t>(b);
        }
    }

    HBITMAP maskBmp = CreateBitmap(W, H, 1, 1, nullptr);
    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmMask = maskBmp;
    ii.hbmColor = colorBmp;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(colorBmp);
    DeleteObject(maskBmp);
    return icon;
}

class EndpointVolumeCallback final : public IAudioEndpointVolumeCallback {
public:
    explicit EndpointVolumeCallback(HWND hwnd) : refCount_(1), hwnd_(hwnd) {}

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&refCount_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG count = static_cast<ULONG>(InterlockedDecrement(&refCount_));
        if (count == 0) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kIID_IAudioEndpointVolumeCallback)) {
            *ppv = static_cast<IAudioEndpointVolumeCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) override {
        if (!pNotify || !hwnd_) return S_OK;
        if (IsEqualGUID(pNotify->guidEventContext, kShutupEventContext)) {
            return S_OK;
        }
        PostMessageW(hwnd_, WM_AUDIO_EXTERNAL_MUTE, pNotify->bMuted ? 1 : 0, 0);
        return S_OK;
    }

private:
    LONG refCount_;
    HWND hwnd_;
};

class DeviceNotificationClient final : public IMMNotificationClient {
public:
    explicit DeviceNotificationClient(HWND hwnd) : refCount_(1), hwnd_(hwnd) {}

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&refCount_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG count = static_cast<ULONG>(InterlockedDecrement(&refCount_));
        if (count == 0) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kIID_IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
        if (hwnd_) PostMessageW(hwnd_, WM_AUDIO_DEVICES_CHANGED, 0, 0);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
        if (hwnd_) PostMessageW(hwnd_, WM_AUDIO_DEVICES_CHANGED, 0, 0);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
        if (hwnd_) PostMessageW(hwnd_, WM_AUDIO_DEVICES_CHANGED, 0, 0);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole, LPCWSTR) override {
        if (flow == eCapture && hwnd_) {
            PostMessageW(hwnd_, WM_AUDIO_DEVICES_CHANGED, 0, 0);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
        return S_OK;
    }

private:
    LONG refCount_;
    HWND hwnd_;
};

struct AppState {
    HWND hwnd = nullptr;
    UINT taskbarCreatedMsg = 0;

    IMMDeviceEnumerator* enumerator = nullptr;
    DeviceNotificationClient* deviceClient = nullptr;
    IAudioEndpointVolume* watchedVolume = nullptr;
    EndpointVolumeCallback* volumeCallback = nullptr;

    HICON iconMuted = nullptr;
    HICON iconLive = nullptr;
    bool isMuted = false;
    bool hotKeyRegistered = false;
    bool trayAdded = false;

    void releaseWatchedVolume() {
        if (watchedVolume && volumeCallback) {
            watchedVolume->UnregisterControlChangeNotify(volumeCallback);
        }
        if (watchedVolume) {
            watchedVolume->Release();
            watchedVolume = nullptr;
        }
    }

    void bindDefaultCaptureWatcher() {
        releaseWatchedVolume();
        if (!enumerator || !volumeCallback) return;

        IMMDevice* device = nullptr;
        HRESULT hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
        if (FAILED(hr) || !device) {
            hr = enumerator->GetDefaultAudioEndpoint(eCapture, eCommunications, &device);
        }
        if (FAILED(hr) || !device) return;

        IAudioEndpointVolume* vol = nullptr;
        if (SUCCEEDED(device->Activate(kIID_IAudioEndpointVolume, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&vol))) && vol) {
            if (SUCCEEDED(vol->RegisterControlChangeNotify(volumeCallback))) {
                watchedVolume = vol;
            } else {
                vol->Release();
            }
        }
        device->Release();
    }

    bool readSystemMuted() {
        if (!enumerator) return isMuted;

        IMMDevice* defDev = nullptr;
        HRESULT hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &defDev);
        if (FAILED(hr) || !defDev) {
            hr = enumerator->GetDefaultAudioEndpoint(eCapture, eCommunications, &defDev);
        }
        if (SUCCEEDED(hr) && defDev) {
            IAudioEndpointVolume* vol = nullptr;
            BOOL muted = FALSE;
            bool got = false;
            if (SUCCEEDED(defDev->Activate(kIID_IAudioEndpointVolume, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&vol))) && vol) {
                if (SUCCEEDED(vol->GetMute(&muted))) {
                    got = true;
                }
                vol->Release();
            }
            defDev->Release();
            if (got) return muted != FALSE;
        }
        return false;
    }

    void applyMuteAll(bool muted) {
        if (!enumerator) return;
        IMMDeviceCollection* collection = nullptr;
        if (FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &collection)) || !collection) {
            return;
        }

        UINT count = 0;
        if (SUCCEEDED(collection->GetCount(&count))) {
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (SUCCEEDED(collection->Item(i, &dev)) && dev) {
                    IAudioEndpointVolume* vol = nullptr;
                    if (SUCCEEDED(dev->Activate(kIID_IAudioEndpointVolume, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&vol))) && vol) {
                        vol->SetMute(muted ? TRUE : FALSE, &kShutupEventContext);
                        vol->Release();
                    }
                    dev->Release();
                }
            }
        }
        collection->Release();
    }

    void rebuildIcons() {
        if (iconMuted) DestroyIcon(iconMuted);
        if (iconLive) DestroyIcon(iconLive);
        bool lightTaskbar = isSystemTaskbarLight();
        iconMuted = createMicTrayIcon(true, lightTaskbar);
        iconLive = createMicTrayIcon(false, lightTaskbar);
    }

    void updateTrayIcon(bool addIfNeeded = false) {
        NOTIFYICONDATAW nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = TRAY_ICON_ID;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = isMuted ? iconMuted : iconLive;
        const Strings& s = getStrings();
        const wchar_t* tip = isMuted ? s.tooltipMuted : s.tooltipLive;
        wcsncpy(nid.szTip, tip, (sizeof(nid.szTip) / sizeof(wchar_t)) - 1);

        if (addIfNeeded || !trayAdded) {
            if (Shell_NotifyIconW(NIM_ADD, &nid)) {
                trayAdded = true;
            }
        } else {
            Shell_NotifyIconW(NIM_MODIFY, &nid);
        }
    }

    void toggleMute() {
        isMuted = !isMuted;
        applyMuteAll(isMuted);
        updateTrayIcon();
    }

    void showContextMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;

        const Strings& s = getStrings();
        AppendMenuW(menu, MF_STRING, IDM_TOGGLE, isMuted ? s.unmuteMic : s.muteMic);
        if (!hotKeyRegistered) {
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, s.hotkeyBusy);
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        UINT loginFlags = MF_STRING | (isLoginItemEnabled() ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(menu, loginFlags, IDM_LOGIN, s.launchAtLogin);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_QUIT, s.quit);

        POINT pt = {};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void shutdown() {
        if (hotKeyRegistered && hwnd) {
            UnregisterHotKey(hwnd, HOTKEY_TOGGLE_ID);
            hotKeyRegistered = false;
        }
        if (trayAdded && hwnd) {
            NOTIFYICONDATAW nid = {};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd;
            nid.uID = TRAY_ICON_ID;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            trayAdded = false;
        }
        releaseWatchedVolume();
        if (enumerator && deviceClient) {
            enumerator->UnregisterEndpointNotificationCallback(deviceClient);
        }
        if (deviceClient) {
            deviceClient->Release();
            deviceClient = nullptr;
        }
        if (volumeCallback) {
            volumeCallback->Release();
            volumeCallback = nullptr;
        }
        if (enumerator) {
            enumerator->Release();
            enumerator = nullptr;
        }
        if (iconMuted) {
            DestroyIcon(iconMuted);
            iconMuted = nullptr;
        }
        if (iconLive) {
            DestroyIcon(iconLive);
            iconLive = nullptr;
        }
    }
};

AppState* gApp = nullptr;

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (gApp && gApp->taskbarCreatedMsg != 0 && msg == gApp->taskbarCreatedMsg) {
        gApp->trayAdded = false;
        gApp->updateTrayIcon(true);
        return 0;
    }

    switch (msg) {
    case WM_HOTKEY:
        if (wParam == HOTKEY_TOGGLE_ID && gApp) {
            gApp->toggleMute();
        }
        return 0;

    case WM_TRAYICON:
        if (gApp) {
            if (lParam == WM_LBUTTONUP) {
                gApp->toggleMute();
            } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                gApp->showContextMenu();
            }
        }
        return 0;

    case WM_COMMAND:
        if (gApp) {
            switch (LOWORD(wParam)) {
            case IDM_TOGGLE:
                gApp->toggleMute();
                break;
            case IDM_LOGIN:
                setLoginItemEnabled(!isLoginItemEnabled());
                break;
            case IDM_QUIT:
                DestroyWindow(hwnd);
                break;
            }
        }
        return 0;

    case WM_AUDIO_DEVICES_CHANGED:
        if (gApp) {
            gApp->bindDefaultCaptureWatcher();
            if (gApp->isMuted) {
                gApp->applyMuteAll(true);
            } else {
                bool actual = gApp->readSystemMuted();
                if (actual != gApp->isMuted) {
                    gApp->isMuted = actual;
                    gApp->updateTrayIcon();
                }
            }
        }
        return 0;

    case WM_AUDIO_EXTERNAL_MUTE:
        if (gApp) {
            bool externalMuted = (wParam != 0);
            if (externalMuted != gApp->isMuted) {
                gApp->isMuted = externalMuted;
                gApp->updateTrayIcon();
            }
        }
        return 0;

    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
            SetTimer(hwnd, TIMER_WAKE_REAPPLY, 500, nullptr);
        }
        return TRUE;

    case WM_TIMER:
        if (wParam == TIMER_WAKE_REAPPLY && gApp) {
            KillTimer(hwnd, TIMER_WAKE_REAPPLY);
            gApp->bindDefaultCaptureWatcher();
            if (gApp->isMuted) {
                gApp->applyMuteAll(true);
            } else {
                gApp->isMuted = gApp->readSystemMuted();
                gApp->updateTrayIcon();
            }
        }
        return 0;

    case WM_SETTINGCHANGE:
        if (gApp) {
            gApp->rebuildIcons();
            gApp->updateTrayIcon();
        }
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\ShutupSingleInstanceMutex");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        CloseHandle(mutex);
        return 1;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = windowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, kWindowClass, L"Shutup", 0,
        0, 0, 0, 0,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) {
        CoUninitialize();
        CloseHandle(mutex);
        return 1;
    }

    AppState app;
    app.hwnd = hwnd;
    app.taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    gApp = &app;

    if (SUCCEEDED(CoCreateInstance(
            kCLSID_MMDeviceEnumerator,
            nullptr,
            CLSCTX_ALL,
            kIID_IMMDeviceEnumerator,
            reinterpret_cast<void**>(&app.enumerator))) && app.enumerator) {
        app.deviceClient = new DeviceNotificationClient(hwnd);
        app.volumeCallback = new EndpointVolumeCallback(hwnd);
        app.enumerator->RegisterEndpointNotificationCallback(app.deviceClient);
        app.isMuted = app.readSystemMuted();
        if (app.isMuted) {
            app.applyMuteAll(true);
        }
        app.bindDefaultCaptureWatcher();
    }

    app.hotKeyRegistered = RegisterHotKey(
        hwnd,
        HOTKEY_TOGGLE_ID,
        MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT,
        0x4D // VK_M (physical M key, layout-independent)
    ) != FALSE;

    app.rebuildIcons();
    app.updateTrayIcon(true);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    app.shutdown();
    gApp = nullptr;
    CoUninitialize();
    CloseHandle(mutex);
    return 0;
}
