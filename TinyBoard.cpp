#define UNICODE
#define _UNICODE
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#include "miniaudio.h"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <math.h>
#include <string>
#include <vector>

struct Clip { std::wstring path; std::vector<float> pcm; size_t pos[2]; };
static std::vector<Clip*> clips;
static CRITICAL_SECTION lock;
static volatile float volMic = 1, volApp = .6f, volClip = .8f;
static ma_context ctx;
static ma_device devMic, devApp, devOut, devMon;
static bool onMic, onApp, onOut, onMon;
static ma_pcm_rb rbMic, rbApp;
static ma_device_info *outs, *ins; static ma_uint32 nOut, nIn;
static std::vector<DWORD> pids;
static HWND win, cbMic, cbOut, cbMon, lbApp, list, status, sl[3];

static void capture(ma_device* d, void*, const void* in, ma_uint32 n) {
    ma_pcm_rb* rb = (ma_pcm_rb*)d->pUserData; const float* src = (const float*)in;
    while (n) {
        ma_uint32 c = n; void* p;
        if (ma_pcm_rb_acquire_write(rb, &c, &p) != MA_SUCCESS || !c) break;
        memcpy(p, src, c * 8); ma_pcm_rb_commit_write(rb, c); src += c * 2; n -= c;
    }
}
static void pull(ma_pcm_rb* rb, float* out, ma_uint32 n, float vol) {
    ma_uint32 have = ma_pcm_rb_available_read(rb);
    if (have > n + 4800) ma_pcm_rb_seek_read(rb, have - n - 960);   // stop delay building up
    while (n) {
        ma_uint32 c = n; void* p;
        if (ma_pcm_rb_acquire_read(rb, &c, &p) != MA_SUCCESS || !c) break;
        for (ma_uint32 i = 0; i < c * 2; i++) *out++ += ((float*)p)[i] * vol;
        ma_pcm_rb_commit_read(rb, c); n -= c;
    }
}
// ---- single-app capture (Windows process loopback), one thread per ticked app ----
static const GUID G_Client = {0x1CB9AD4C,0xDBFA,0x4c32,{0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
static const GUID G_Capture = {0xC8ADBD64,0xE71E,0x48a0,{0xA4,0xDE,0x18,0x5C,0x39,0x5C,0xD3,0x17}};
static const GUID G_Handler = {0x41D949AB,0x9862,0x444A,{0x80,0xF6,0xC2,0x61,0x33,0x4D,0xA5,0xEB}};
static const GUID G_Agile = {0x94EA2B94,0xE9CC,0x49E0,{0xC0,0xFF,0xEE,0x64,0xCA,0x8F,0x5B,0x90}};
struct Done : IActivateAudioInterfaceCompletionHandler {
    HANDLE ev = CreateEvent(0, TRUE, FALSE, 0);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void** p) override {
        if (IsEqualGUID(r, IID_IUnknown) || IsEqualGUID(r, G_Handler) || IsEqualGUID(r, G_Agile)) { *p = this; return S_OK; }
        *p = 0; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override { SetEvent(ev); return S_OK; }
};
struct App { DWORD pid; HANDLE thread, ready; volatile bool stop; ma_pcm_rb rb; HRESULT hr; };
static std::vector<App*> apps;
typedef HRESULT (WINAPI *ActivateFn)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);
static DWORD WINAPI appThread(void* arg) {
    App* a = (App*)arg; CoInitializeEx(0, COINIT_MULTITHREADED);
    struct { int type; DWORD pid; int mode; } params = {1, a->pid, 0};   // process loopback, include child processes
    PROPVARIANT pv = {}; pv.vt = VT_BLOB; pv.blob.cbSize = sizeof params; pv.blob.pBlobData = (BYTE*)&params;
    ActivateFn activate = (ActivateFn)(void*)GetProcAddress(LoadLibrary(L"mmdevapi.dll"), "ActivateAudioInterfaceAsync");
    Done* done = new Done; IActivateAudioInterfaceAsyncOperation* op = 0; IUnknown* unk = 0;
    IAudioClient* client = 0; IAudioCaptureClient* cap = 0; HANDLE ev = CreateEvent(0, FALSE, FALSE, 0);
    a->hr = activate ? activate(L"VAD\\Process_Loopback", G_Client, &pv, done, &op) : E_NOTIMPL;
    if (SUCCEEDED(a->hr)) {
        HRESULT result = E_FAIL;
        if (WaitForSingleObject(done->ev, 5000) != WAIT_OBJECT_0) a->hr = E_ABORT;
        else { a->hr = op->GetActivateResult(&result, &unk); if (SUCCEEDED(a->hr)) a->hr = result; }
    }
    if (SUCCEEDED(a->hr)) a->hr = unk->QueryInterface(G_Client, (void**)&client);
    WAVEFORMATEX f = {3 /*float*/, 2, 48000, 48000 * 8, 8, 32, 0};
    if (SUCCEEDED(a->hr)) a->hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | 0x80000000 /*auto convert*/, 2000000, 0, &f, 0);
    if (SUCCEEDED(a->hr)) a->hr = client->SetEventHandle(ev);
    if (SUCCEEDED(a->hr)) a->hr = client->GetService(G_Capture, (void**)&cap);
    if (SUCCEEDED(a->hr)) a->hr = client->Start();
    SetEvent(a->ready);
    static const float zero[960] = {};
    while (SUCCEEDED(a->hr) && !a->stop) {
        WaitForSingleObject(ev, 50);
        UINT32 n = 0;
        while (SUCCEEDED(cap->GetNextPacketSize(&n)) && n) {
            BYTE* data; DWORD flags;
            if (FAILED(cap->GetBuffer(&data, &n, &flags, 0, 0))) break;
            const float* src = (const float*)data;
            for (UINT32 left = n; left;) {
                ma_uint32 c = left; void* p;
                if (ma_pcm_rb_acquire_write(&a->rb, &c, &p) != MA_SUCCESS || !c) break;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) { if (c > 480) c = 480; memcpy(p, zero, c * 8); }
                else { memcpy(p, src, c * 8); src += c * 2; }
                ma_pcm_rb_commit_write(&a->rb, c); left -= c;
            }
            cap->ReleaseBuffer(n);
        }
    }
    if (client) client->Stop();
    if (cap) cap->Release(); if (client) client->Release(); if (unk) unk->Release(); if (op) op->Release();
    CloseHandle(ev); CoUninitialize(); return 0;
}
static void stopApps() {
    for (App* a : apps) {
        a->stop = true; WaitForSingleObject(a->thread, INFINITE);
        CloseHandle(a->thread); CloseHandle(a->ready); ma_pcm_rb_uninit(&a->rb); delete a;
    }
    apps.clear();
}
static HRESULT startApp(DWORD pid) {
    App* a = new App(); a->pid = pid; a->ready = CreateEvent(0, TRUE, FALSE, 0);
    ma_pcm_rb_init(ma_format_f32, 2, 24000, 0, 0, &a->rb);
    a->thread = CreateThread(0, 0, appThread, a, 0, 0); WaitForSingleObject(a->ready, INFINITE);
    apps.push_back(a); return a->hr;
}

static void mixClips(float* out, ma_uint32 n, int which) {
    EnterCriticalSection(&lock);
    for (Clip* c : clips) {
        size_t& p = c->pos[which];
        for (size_t i = 0; i < n * 2 && p < c->pcm.size(); i++) out[i] += c->pcm[p++] * volClip;
    }
    LeaveCriticalSection(&lock);
}
static void limit(float* o, ma_uint32 n) {
    for (ma_uint32 i = 0; i < n * 2; i++) {
        float a = fabsf(o[i]);
        if (a > .8f) o[i] = copysignf(.8f + .2f * tanhf((a - .8f) / .2f), o[i]);
    }
}
static void playOut(ma_device*, void* out, const void*, ma_uint32 n) {
    float* o = (float*)out;
    pull(&rbMic, o, n, volMic); pull(&rbApp, o, n, volApp); for (App* a : apps) pull(&a->rb, o, n, volApp); mixClips(o, n, 0); limit(o, n);
}
static void playMon(ma_device*, void* out, const void*, ma_uint32 n) {
    mixClips((float*)out, n, 1); limit((float*)out, n);
}

static bool start(ma_device& d, ma_device_type type, ma_device_id* id, ma_device_data_proc cb, void* user) {
    ma_device_config c = ma_device_config_init(type);
    c.sampleRate = 48000; c.dataCallback = cb; c.pUserData = user; c.periodSizeInMilliseconds = 10;
    c.capture.format = c.playback.format = ma_format_f32;
    c.capture.channels = c.playback.channels = 2;
    if (type == ma_device_type_playback) c.playback.pDeviceID = id; else c.capture.pDeviceID = id;
    if (ma_device_init(&ctx, &c, &d) != MA_SUCCESS) return false;
    if (ma_device_start(&d) != MA_SUCCESS) { ma_device_uninit(&d); return false; }
    return true;
}
static int sel(HWND h) { return (int)SendMessage(h, CB_GETCURSEL, 0, 0); }
static void restart() {
    if (onMic) ma_device_uninit(&devMic); if (onApp) ma_device_uninit(&devApp);
    if (onOut) ma_device_uninit(&devOut); if (onMon) ma_device_uninit(&devMon);
    stopApps(); ma_pcm_rb_reset(&rbMic); ma_pcm_rb_reset(&rbApp);
    int m = sel(cbMic), o = sel(cbOut), h = sel(cbMon);
    onMic = m >= 0 && start(devMic, ma_device_type_capture, &ins[m].id, capture, &rbMic);
    onMon = h > 0 && h - 1 != o && start(devMon, ma_device_type_playback, &outs[h - 1].id, playMon, 0);
    onApp = false; HRESULT bad = S_OK;
    bool all = SendMessage(lbApp, LB_GETSEL, 0, 0) > 0;
    if (all) { onApp = start(devApp, ma_device_type_loopback, 0, capture, &rbApp); if (!onApp) bad = E_FAIL; }
    else for (size_t i = 0; i < pids.size(); i++)
        if (SendMessage(lbApp, LB_GETSEL, i + 1, 0) > 0) { HRESULT hr = startApp(pids[i]); if (FAILED(hr)) bad = hr; }
    onOut = o >= 0 && start(devOut, ma_device_type_playback, &outs[o].id, playOut, 0);
    wchar_t err[100]; swprintf(err, 100, L"App sound failed, error code %08X.", (unsigned)bad);
    std::wstring s = !onMic ? L"Microphone failed. Check Windows microphone privacy settings." :
        !onOut ? L"Output failed. Pick another 'Send to' device." :
        FAILED(bad) ? err :
        L"Running. Hotkeys: Ctrl+Alt+1..9 play, Ctrl+Alt+0 stop.";
    SetWindowText(status, s.c_str());
}

static BOOL CALLBACK childPid(HWND h, LPARAM out) {   // Store apps sit inside a host window
    DWORD p; GetWindowThreadProcessId(h, &p);
    if (p != *(DWORD*)out) { *(DWORD*)out = p; return FALSE; }
    return TRUE;
}
static BOOL CALLBACK addApp(HWND h, LPARAM) {
    wchar_t t[80], cls[40]; DWORD pid; GetWindowThreadProcessId(h, &pid);
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || pid == GetCurrentProcessId() || !GetWindowText(h, t, 80)) return TRUE;
    GetClassName(h, cls, 40);
    if (!wcscmp(cls, L"ApplicationFrameWindow")) EnumChildWindows(h, childPid, (LPARAM)&pid);
    for (DWORD p : pids) if (p == pid) return TRUE;
    pids.push_back(pid); SendMessage(lbApp, LB_ADDSTRING, 0, (LPARAM)t);
    return TRUE;
}
static void fillApps() {
    SendMessage(lbApp, LB_RESETCONTENT, 0, 0); pids.clear();
    SendMessage(lbApp, LB_ADDSTRING, 0, (LPARAM)L"All PC sound");
    EnumWindows(addApp, 0);
}

static std::wstring listFile() {
    wchar_t p[MAX_PATH]; GetModuleFileName(0, p, MAX_PATH);
    return std::wstring(p) + L".clips.txt";
}
static void refresh() {
    SendMessage(list, LB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < clips.size(); i++) {
        std::wstring n = clips[i]->path.substr(clips[i]->path.find_last_of(L"\\/") + 1);
        if (i < 9) n = L"Ctrl+Alt+" + std::to_wstring(i + 1) + L"    " + n;
        SendMessage(list, LB_ADDSTRING, 0, (LPARAM)n.c_str());
    }
}
static void save() {
    FILE* f = _wfopen(listFile().c_str(), L"wb"); if (!f) return;
    for (Clip* c : clips) { std::wstring s = c->path + L"\n"; fwrite(s.data(), sizeof(wchar_t), s.size(), f); }
    fclose(f);
}
static bool addClip(const std::wstring& path) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, 48000); ma_decoder d;
    if (ma_decoder_init_file_w(path.c_str(), &cfg, &d) != MA_SUCCESS) return false;
    Clip* c = new Clip{path, {}, {0, 0}}; float buf[8192]; ma_uint64 got;
    while (ma_decoder_read_pcm_frames(&d, buf, 4096, &got), got && c->pcm.size() < 48000u * 2 * 600)
        c->pcm.insert(c->pcm.end(), buf, buf + got * 2);
    ma_decoder_uninit(&d); c->pos[0] = c->pos[1] = c->pcm.size();
    EnterCriticalSection(&lock); clips.push_back(c); LeaveCriticalSection(&lock);
    return true;
}
static void load() {
    FILE* f = _wfopen(listFile().c_str(), L"rb"); if (!f) return;
    std::wstring line; wchar_t ch;
    while (fread(&ch, sizeof(wchar_t), 1, f) == 1) {
        if (ch == L'\n') { addClip(line); line.clear(); } else line += (wchar_t)ch;
    }
    fclose(f);
}
static void play(int i) {
    EnterCriticalSection(&lock);
    if (i >= 0 && i < (int)clips.size()) clips[i]->pos[0] = clips[i]->pos[1] = 0;
    LeaveCriticalSection(&lock);
}
static void stopAll() {
    EnterCriticalSection(&lock);
    for (Clip* c : clips) c->pos[0] = c->pos[1] = c->pcm.size();
    LeaveCriticalSection(&lock);
}

static HWND make(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0) {
    HWND c = CreateWindow(cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, win, (HMENU)(INT_PTR)id, 0, 0);
    SendMessage(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 1);
    return c;
}
static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    int id = LOWORD(w);
    switch (msg) {
    case WM_COMMAND:
        if ((id >= 1 && id <= 3 && HIWORD(w) == CBN_SELCHANGE) || (id == 4 && HIWORD(w) == LBN_SELCHANGE)) restart();
        if (id == 10) {
            static wchar_t buf[32768]; buf[0] = 0;
            OPENFILENAME o = {sizeof o}; o.hwndOwner = h; o.lpstrFile = buf; o.nMaxFile = 32768;
            o.lpstrFilter = L"Audio (mp3, wav, flac)\0*.mp3;*.wav;*.flac\0";
            o.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileName(&o)) {
                wchar_t* p = buf + wcslen(buf) + 1;
                if (!*p) addClip(buf);
                else for (; *p; p += wcslen(p) + 1) addClip(std::wstring(buf) + L"\\" + p);
                refresh(); save();
            }
        }
        if (id == 11 || (id == 20 && HIWORD(w) == LBN_DBLCLK)) play((int)SendMessage(list, LB_GETCURSEL, 0, 0));
        if (id == 12) stopAll();
        if (id == 13) {
            int i = (int)SendMessage(list, LB_GETCURSEL, 0, 0);
            if (i >= 0) {
                EnterCriticalSection(&lock); delete clips[i]; clips.erase(clips.begin() + i); LeaveCriticalSection(&lock);
                refresh(); save();
            }
        }
        if (id == 14) { fillApps(); restart(); }
        return 0;
    case WM_HSCROLL:
        volMic = SendMessage(sl[0], TBM_GETPOS, 0, 0) / 100.f;
        volApp = SendMessage(sl[1], TBM_GETPOS, 0, 0) / 100.f;
        volClip = SendMessage(sl[2], TBM_GETPOS, 0, 0) / 100.f;
        return 0;
    case WM_HOTKEY: if (w == 0) stopAll(); else play((int)w - 1); return 0;
    case WM_DROPFILES: {
        wchar_t p[MAX_PATH]; UINT n = DragQueryFile((HDROP)w, 0xFFFFFFFF, 0, 0);
        for (UINT i = 0; i < n; i++) if (DragQueryFile((HDROP)w, i, p, MAX_PATH)) addClip(p);
        DragFinish((HDROP)w); refresh(); save(); return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProc(h, msg, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    InitializeCriticalSection(&lock); InitCommonControls();
    ma_backend be = ma_backend_wasapi;
    if (ma_context_init(&be, 1, 0, &ctx) != MA_SUCCESS || ma_context_get_devices(&ctx, &outs, &nOut, &ins, &nIn) != MA_SUCCESS) {
        MessageBox(0, L"Windows audio could not start.", L"TinyBoard", 0); return 1;
    }
    ma_pcm_rb_init(ma_format_f32, 2, 24000, 0, 0, &rbMic); ma_pcm_rb_init(ma_format_f32, 2, 24000, 0, 0, &rbApp);
    WNDCLASS wc = {}; wc.lpfnWndProc = proc; wc.hInstance = inst; wc.lpszClassName = L"TinyBoard";
    wc.hCursor = LoadCursor(0, IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); RegisterClass(&wc);
    win = CreateWindow(L"TinyBoard", L"TinyBoard", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 476, 610, 0, 0, inst, 0);
    const wchar_t* lab[] = {L"My microphone", L"Send to (virtual cable)", L"I hear clips on", L"App sound (click to tick)"};
    HWND* cb[] = {&cbMic, &cbOut, &cbMon};
    make(L"STATIC", lab[3], 0, 12, 105, 130, 20);
    lbApp = make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_MULTIPLESEL, 145, 102, 230, 82, 4);
    for (int i = 0; i < 3; i++) {
        make(L"STATIC", lab[i], 0, 12, 15 + i * 30, 130, 20);
        *cb[i] = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 145, 12 + i * 30, 305, 250, i + 1);
    }
    make(L"BUTTON", L"Refresh", 0, 380, 101, 70, 24, 14);
    const wchar_t* vl[] = {L"Mic volume", L"App volume", L"Clip volume"}; int def[] = {100, 60, 80};
    for (int i = 0; i < 3; i++) {
        make(L"STATIC", vl[i], 0, 12, 200 + i * 30, 130, 20);
        sl[i] = make(TRACKBAR_CLASS, L"", TBS_NOTICKS, 140, 197 + i * 30, 310, 25);
        SendMessage(sl[i], TBM_SETRANGE, 1, MAKELONG(0, 150)); SendMessage(sl[i], TBM_SETPOS, 1, def[i]);
    }
    list = make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_USETABSTOPS, 12, 292, 438, 200, 20);
    const wchar_t* bt[] = {L"Add files", L"Play", L"Stop all", L"Remove"};
    for (int i = 0; i < 4; i++) make(L"BUTTON", bt[i], 0, 12 + i * 111, 500, 105, 30, 10 + i);
    status = make(L"STATIC", L"", 0, 12, 540, 438, 30);
    for (ma_uint32 i = 0; i < nIn; i++) {
        wchar_t n[256]; MultiByteToWideChar(CP_UTF8, 0, ins[i].name, -1, n, 256);
        SendMessage(cbMic, CB_ADDSTRING, 0, (LPARAM)n);
        if (ins[i].isDefault) SendMessage(cbMic, CB_SETCURSEL, i, 0);
    }
    SendMessage(cbMon, CB_ADDSTRING, 0, (LPARAM)L"Nothing");
    for (ma_uint32 i = 0; i < nOut; i++) {
        wchar_t n[256]; MultiByteToWideChar(CP_UTF8, 0, outs[i].name, -1, n, 256);
        SendMessage(cbOut, CB_ADDSTRING, 0, (LPARAM)n); SendMessage(cbMon, CB_ADDSTRING, 0, (LPARAM)n);
        if (wcsstr(n, L"CABLE Input")) SendMessage(cbOut, CB_SETCURSEL, i, 0);
        if (outs[i].isDefault) SendMessage(cbMon, CB_SETCURSEL, i + 1, 0);
    }
    fillApps(); load(); refresh(); restart();
    if (sel(cbOut) < 0) SetWindowText(status, L"Install VB-CABLE, then reopen. Or pick a 'Send to' device.");
    for (int i = 0; i <= 9; i++) RegisterHotKey(win, i, MOD_CONTROL | MOD_ALT, '0' + i);
    DragAcceptFiles(win, TRUE); ShowWindow(win, show);
    MSG m; while (GetMessage(&m, 0, 0, 0) > 0) { TranslateMessage(&m); DispatchMessage(&m); }
    return 0;
}
