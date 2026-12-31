// Vox Studio - implémentation WASAPI
#include "win_audio.h"
#include <thread>
#include <avrt.h>
#include <propsys.h>
#include <algorithm>
#include <cwctype>
#include <map>

// ---- GUID déclarés localement (indépendants des en-têtes MinGW) ----
static const CLSID kCLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const IID kIID_IMMDeviceEnumerator   = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const IID kIID_IAudioClient          = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const IID kIID_IAudioCaptureClient   = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const IID kIID_IAudioRenderClient    = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
static const IID kIID_IAudioSessionManager2 = {0x77AA99A0, 0x1BD6, 0x484F, {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}};
static const IID kIID_IAudioSessionControl2 = {0xBFB7FF88, 0x7239, 0x4FC9, {0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D}};
static const IID kIID_ISimpleAudioVolume    = {0x87CE5498, 0x68D6, 0x44E5, {0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8}};
static const IID kIID_IAudioMeterInformation= {0xC02216F6, 0x8C67, 0x4B5B, {0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64}};
static const IID kIID_IAudioEndpointVolume  = {0x5CDF2C82, 0x841E, 0x4546, {0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A}};
static const GUID kSubtypeFloat             = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const PROPERTYKEY kPKEY_FriendlyName = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

// Interface non documentée utilisée par les outils de bascule audio (SoundSwitch, EarTrumpet)
static const CLSID kCLSID_PolicyConfig = {0x870AF99C, 0x171D, 0x4F9E, {0xAF, 0x0D, 0xE6, 0x3D, 0xF4, 0x0C, 0x2B, 0xC9}};
static const IID   kIID_IPolicyConfig  = {0xF8679F50, 0x850A, 0x41CF, {0x9C, 0x72, 0x43, 0x0F, 0x29, 0x02, 0x90, 0xC8}};
struct IPolicyConfig : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

// ---------------------------------------------------------------------------
std::string toUtf8(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}
std::wstring toWide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}

static Com<IMMDeviceEnumerator> enumerator() {
    Com<IMMDeviceEnumerator> e;
    CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, kIID_IMMDeviceEnumerator, e.putVoid());
    return e;
}

static std::string friendlyName(IMMDevice* d) {
    Com<IPropertyStore> ps;
    if (FAILED(d->OpenPropertyStore(STGM_READ, ps.put()))) return "?";
    PROPVARIANT v; PropVariantInit(&v);
    std::string name = "?";
    if (SUCCEEDED(ps->GetValue(kPKEY_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = toUtf8(v.pwszVal);
    PropVariantClear(&v);
    return name;
}

std::vector<DeviceInfo> listDevices(bool capture) {
    std::vector<DeviceInfo> out;
    auto e = enumerator(); if (!e) return out;
    Com<IMMDeviceCollection> col;
    if (FAILED(e->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, col.put()))) return out;
    UINT n = 0; col->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        Com<IMMDevice> d; if (FAILED(col->Item(i, d.put()))) continue;
        LPWSTR id = nullptr; if (FAILED(d->GetId(&id))) continue;
        out.push_back({toUtf8(id), friendlyName(d.get())});
        CoTaskMemFree(id);
    }
    std::sort(out.begin(), out.end(), [](const DeviceInfo& a, const DeviceInfo& b) { return a.name < b.name; });
    return out;
}

std::string defaultDeviceId(bool capture) {
    auto e = enumerator(); if (!e) return {};
    Com<IMMDevice> d;
    if (FAILED(e->GetDefaultAudioEndpoint(capture ? eCapture : eRender, eMultimedia, d.put()))) return {};
    LPWSTR id = nullptr; if (FAILED(d->GetId(&id))) return {};
    std::string s = toUtf8(id); CoTaskMemFree(id);
    return s;
}

bool setDefaultOutput(const std::string& idUtf8) {
    std::wstring id = toWide(idUtf8);
    Com<IPolicyConfig> pc;
    if (FAILED(CoCreateInstance(kCLSID_PolicyConfig, nullptr, CLSCTX_ALL, kIID_IPolicyConfig, pc.putVoid()))) return false;
    bool ok = SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eConsole));
    ok &= SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eMultimedia));
    ok &= SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eCommunications));
    return ok;
}

static WAVEFORMATEXTENSIBLE floatFormat(int channels) {
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = (WORD)channels;
    f.Format.nSamplesPerSec = 48000;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = (WORD)(channels * 4);
    f.Format.nAvgBytesPerSec = 48000 * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = channels == 1 ? SPEAKER_FRONT_CENTER : channels == 2 ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : 0;
    f.SubFormat = kSubtypeFloat;
    return f;
}

static Com<IAudioClient> openClient(const std::wstring& id, int channels, REFERENCE_TIME bufHns, HANDLE ev, int* chOut, std::string* err, bool loopback = false) {
    Com<IAudioClient> client;
    auto e = enumerator();
    Com<IMMDevice> dev;
    if (!e || FAILED(e->GetDevice(id.c_str(), dev.put()))) { *err = "périphérique introuvable"; return {}; }
    if (FAILED(dev->Activate(kIID_IAudioClient, CLSCTX_ALL, nullptr, client.putVoid()))) { *err = "activation impossible"; return {}; }
    if (channels <= 0) {
        WAVEFORMATEX* mix = nullptr;
        if (SUCCEEDED(client->GetMixFormat(&mix))) { channels = std::clamp<int>(mix->nChannels, 1, 8); CoTaskMemFree(mix); }
        else channels = 2;
    }
    auto fmt = floatFormat(channels);
    DWORD flags = 0x80000000 /*AUTOCONVERTPCM*/ | 0x08000000 /*SRC_DEFAULT_QUALITY*/;
    if (ev) flags |= AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (loopback) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufHns, 0, (WAVEFORMATEX*)&fmt, nullptr);
    if (FAILED(hr)) {
        char b[64]; snprintf(b, sizeof b, "initialisation refusée (0x%08lX)", (unsigned long)hr);
        *err = b; return {};
    }
    if (ev) client->SetEventHandle(ev);
    *chOut = channels;
    return client;
}

// ---------------------------------------------------------------------------
struct VoiceEngine::Plat { std::thread cap, out, mon; };

static void voiceCaptureThread(VoiceEngine* ve, std::wstring id, VoiceEngine::Channel ch);
static void voiceRenderThread(VoiceEngine* ve, std::wstring id, Ring* ring, bool isMonitor);

VoiceEngine::VoiceEngine() : plat_(new Plat) {}
VoiceEngine::~VoiceEngine() { stop(); }

bool VoiceEngine::platformStart(const std::string& inputId, Channel ch, const std::string& cableId, const std::string& monitorId) {
    plat_->cap = std::thread(voiceCaptureThread, this, toWide(inputId), ch);
    plat_->out = std::thread(voiceRenderThread, this, toWide(cableId), &ringOut_, false);
    if (!monitorId.empty()) plat_->mon = std::thread(voiceRenderThread, this, toWide(monitorId), &ringMon_, true);
    return true;
}

void VoiceEngine::platformStop() {
    if (plat_->cap.joinable()) plat_->cap.join();
    if (plat_->out.joinable()) plat_->out.join();
    if (plat_->mon.joinable()) plat_->mon.join();
}

static void voiceCaptureThread(VoiceEngine* ve, std::wstring id, VoiceEngine::Channel ch) {
    using C = VoiceEngine;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD ti = 0; HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &ti);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::string err; int chans = 0;
    auto client = openClient(id, 0, 100000, ev, &chans, &err);
    Com<IAudioCaptureClient> cap;
    if (!client || FAILED(client->GetService(kIID_IAudioCaptureClient, cap.putVoid()))) {
        if (err.find("0x8889000A") != std::string::npos) err = "bloqué par une autre appli (Voicemeeter ?)";
        ve->setStatus("Micro : " + (err.empty() ? std::string("service indisponible") : err), true);
    } else if (FAILED(client->Start())) {
        ve->setStatus("Micro : démarrage impossible", true);
    } else {
        ve->setStatus("En marche", false);
        std::vector<float> mono;
        while (!ve->stopFlag_) {
            if (WaitForSingleObject(ev, 200) != WAIT_OBJECT_0) continue;
            UINT32 pkt = 0;
            HRESULT hr;
            while (SUCCEEDED(hr = cap->GetNextPacketSize(&pkt)) && pkt > 0) {
                BYTE* data = nullptr; UINT32 frames = 0; DWORD flags = 0;
                hr = cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;
                mono.resize(frames);
                const float* f = reinterpret_cast<const float*>(data);
                bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                for (UINT32 i = 0; i < frames; ++i) {
                    if (silent) { mono[i] = 0; continue; }
                    const float* fr = f + (size_t)i * chans;
                    if (chans == 1) mono[i] = fr[0];
                    else if (ch == C::Ch1) mono[i] = fr[0];
                    else if (ch == C::Ch2) mono[i] = fr[1];
                    else mono[i] = 0.5f * (fr[0] + fr[1]);
                }
                cap->ReleaseBuffer(frames);
                ve->processCaptured(mono.data(), frames);
            }
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) { ve->setStatus("Micro débranché ou changé", true); break; }
        }
        client->Stop();
    }
    CloseHandle(ev);
    if (task) AvRevertMmThreadCharacteristics(task);
    CoUninitialize();
}

static void voiceRenderThread(VoiceEngine* ve, std::wstring id, Ring* ring, bool isMonitor) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD ti = 0; HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &ti);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::string err; int chans = 0;
    auto client = openClient(id, 2, isMonitor ? 100000 : 200000, ev, &chans, &err);   // retour casque : tampon 10 ms
    Com<IAudioRenderClient> rc;
    UINT32 bufFrames = 0;
    const char* what = isMonitor ? "Retour casque : " : "Micro virtuel : ";
    if (!client || FAILED(client->GetService(kIID_IAudioRenderClient, rc.putVoid())) || FAILED(client->GetBufferSize(&bufFrames))) {
        if (err.find("0x8889000A") != std::string::npos) err = "périphérique bloqué par une autre appli (Voicemeeter ?)";
        if (isMonitor) ve->setMonitorStatus(err.empty() ? "service indisponible" : err);
        else ve->setStatus(std::string(what) + (err.empty() ? "service indisponible" : err), true);
    } else {
        BYTE* d = nullptr;
        if (SUCCEEDED(rc->GetBuffer(bufFrames, &d))) rc->ReleaseBuffer(bufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
        client->Start();
        std::vector<float> tmp;
        float gCur = 0.0f;
        const size_t target = isMonitor ? 192 : 480;              // marge : 4 ms (casque) / 10 ms (micro virtuel)
        const size_t maxFill = target + (isMonitor ? 480 : 1920);  // au-delà, on rattrape le retard
        while (!ve->stopFlag_) {
            if (WaitForSingleObject(ev, 200) != WAIT_OBJECT_0) continue;
            UINT32 pad = 0;
            HRESULT hr = client->GetCurrentPadding(&pad);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                if (isMonitor) ve->setMonitorStatus("casque débranché ou changé");
                else ve->setStatus(std::string(what) + "périphérique débranché", true);
                break;
            }
            if (FAILED(hr)) continue;
            UINT32 avail = bufFrames - pad;
            if (!avail) continue;
            if (ring->size() > maxFill) ring->skip(ring->size() - target);
            tmp.assign(avail, 0.0f);
            size_t got = ring->pop(tmp.data(), avail);
            (void)got;
            float gTarget = isMonitor ? (ve->monitorOn ? ve->monitorVolume.load() : 0.0f) : 1.0f;
            if (!isMonitor) gCur = 1.0f;
            if (FAILED(rc->GetBuffer(avail, &d))) continue;
            float* out = reinterpret_cast<float*>(d);
            for (UINT32 i = 0; i < avail; ++i) {
                gCur += (gTarget - gCur) * 0.002f;   // fondu ~10 ms : pas de clic quand on coupe le retour
                for (int c = 0; c < chans; ++c) out[(size_t)i * chans + c] = (c < 2) ? tmp[i] * gCur : 0.0f;
            }
            rc->ReleaseBuffer(avail, 0);
            if (!isMonitor) ve->latencyMs_ = (float)(ring->size() + pad) / 48.0f + 10.0f;
        }
        client->Stop();
    }
    CloseHandle(ev);
    if (task) AvRevertMmThreadCharacteristics(task);
    CoUninitialize();
}

// ---------------------------------------------------------------------------
struct WinApp { std::vector<Com<ISimpleAudioVolume>> vols; std::vector<Com<IAudioMeterInformation>> meters; };
static WinApp* winApp(const std::shared_ptr<void>& h) { return static_cast<WinApp*>(h.get()); }

float AppGroup::peak() const {
    float p = 0; auto* w = winApp(h); if (!w) return 0;
    for (auto& m : w->meters) { float v = 0; if (m && SUCCEEDED(m->GetPeakValue(&v))) p = std::max(p, v); }
    return p;
}
void AppGroup::setVolume(float v) {
    volume = v; auto* w = winApp(h); if (!w) return;
    for (auto& s : w->vols) if (s) s->SetMasterVolume(v, nullptr);
}
void AppGroup::setMute(bool m) {
    mute = m; auto* w = winApp(h); if (!w) return;
    for (auto& s : w->vols) if (s) s->SetMute(m ? TRUE : FALSE, nullptr);
}

struct AppMixer::Plat {};
AppMixer::AppMixer() {}
AppMixer::~AppMixer() {}

static std::string exeName(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH]; DWORD n = MAX_PATH;
    std::string out;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) {
        std::wstring p(buf, n);
        size_t s = p.find_last_of(L"\\/");
        std::wstring f = s == std::wstring::npos ? p : p.substr(s + 1);
        if (f.size() > 4 && _wcsicmp(f.c_str() + f.size() - 4, L".exe") == 0) f.resize(f.size() - 4);
        for (auto& c : f) c = (wchar_t)std::towlower(c);
        out = toUtf8(f.c_str());
    }
    CloseHandle(h);
    return out;
}

void AppMixer::refresh() {
    std::vector<AppGroup> next;
    auto e = enumerator(); if (!e) return;
    Com<IMMDeviceCollection> col;
    if (FAILED(e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, col.put()))) return;
    UINT n = 0; col->GetCount(&n);
    DWORD self = GetCurrentProcessId();
    for (UINT i = 0; i < n; ++i) {
        Com<IMMDevice> d; if (FAILED(col->Item(i, d.put()))) continue;
        Com<IAudioSessionManager2> mgr;
        if (FAILED(d->Activate(kIID_IAudioSessionManager2, CLSCTX_ALL, nullptr, mgr.putVoid()))) continue;
        Com<IAudioSessionEnumerator> se;
        if (FAILED(mgr->GetSessionEnumerator(se.put()))) continue;
        int cnt = 0; se->GetCount(&cnt);
        for (int k = 0; k < cnt; ++k) {
            Com<IAudioSessionControl> sc; if (FAILED(se->GetSession(k, sc.put()))) continue;
            AudioSessionState st; if (SUCCEEDED(sc->GetState(&st)) && st == AudioSessionStateExpired) continue;
            Com<IAudioSessionControl2> sc2;
            if (FAILED(sc->QueryInterface(kIID_IAudioSessionControl2, sc2.putVoid()))) continue;
            DWORD pid = 0; sc2->GetProcessId(&pid);
            if (pid == self) continue;
            std::string key = sc2->IsSystemSoundsSession() == S_OK ? "__system" : exeName(pid);
            if (key.empty()) continue;
            Com<ISimpleAudioVolume> vol; sc->QueryInterface(kIID_ISimpleAudioVolume, vol.putVoid());
            Com<IAudioMeterInformation> met; sc->QueryInterface(kIID_IAudioMeterInformation, met.putVoid());
            auto it = std::find_if(next.begin(), next.end(), [&](const AppGroup& g) { return g.key == key; });
            if (it == next.end()) {
                AppGroup g; g.key = key; g.label = appLabelFor(key); g.h = std::make_shared<WinApp>();
                if (vol) { float v = 1; BOOL m = FALSE; vol->GetMasterVolume(&v); vol->GetMute(&m); g.volume = v; g.mute = m != FALSE; }
                next.push_back(g); it = next.end() - 1;
            }
            if (vol) winApp(it->h)->vols.push_back(vol);
            if (met) winApp(it->h)->meters.push_back(met);
        }
    }
    // Ordre stable : les applis connues d'abord, puis alphabétique, sons système en dernier
    auto rank = [](const std::string& k) {
        static const char* order[] = {"discord", "spotify", "chrome", "msedge", "arc", "firefox"};
        for (int i = 0; i < 6; ++i) if (k == order[i]) return i;
        return k == "__system" ? 100 : 50;
    };
    std::sort(next.begin(), next.end(), [&](const AppGroup& a, const AppGroup& b) {
        int ra = rank(a.key), rb = rank(b.key);
        return ra != rb ? ra < rb : a.label < b.label;
    });
    groups_ = std::move(next);
}

// ---------------------------------------------------------------------------
struct WinOut { Com<IAudioEndpointVolume> vol; Com<IAudioMeterInformation> meter; };
static WinOut* winOut(const std::shared_ptr<void>& h) { return static_cast<WinOut*>(h.get()); }
float OutputDevice::peak() const { float v = 0; auto* w = winOut(h); if (w && w->meter) w->meter->GetPeakValue(&v); return v; }
void OutputDevice::setVolume(float v) { volume = v; auto* w = winOut(h); if (w && w->vol) w->vol->SetMasterVolumeLevelScalar(v, nullptr); }
void OutputDevice::setMute(bool m) { mute = m; auto* w = winOut(h); if (w && w->vol) w->vol->SetMute(m ? TRUE : FALSE, nullptr); }

void OutputManager::refresh() {
    std::vector<OutputDevice> next;
    std::string def = defaultDeviceId(false);
    auto e = enumerator(); if (!e) return;
    Com<IMMDeviceCollection> col;
    if (FAILED(e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, col.put()))) return;
    UINT n = 0; col->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        Com<IMMDevice> d; if (FAILED(col->Item(i, d.put()))) continue;
        LPWSTR id = nullptr; if (FAILED(d->GetId(&id))) continue;
        OutputDevice o; o.id = toUtf8(id); CoTaskMemFree(id);
        o.name = friendlyName(d.get());
        o.isVirtual = isVirtualDeviceName(o.name);
        o.transport = deviceTransport(o.id, o.name);
        o.isDefault = (o.id == def);
        auto w = std::make_shared<WinOut>();
        d->Activate(kIID_IAudioEndpointVolume, CLSCTX_ALL, nullptr, w->vol.putVoid());
        d->Activate(kIID_IAudioMeterInformation, CLSCTX_ALL, nullptr, w->meter.putVoid());
        if (w->vol) { BOOL m = FALSE; w->vol->GetMasterVolumeLevelScalar(&o.volume); w->vol->GetMute(&m); o.mute = m != FALSE; }
        o.h = w;
        next.push_back(o);
    }
    std::sort(next.begin(), next.end(), [](const OutputDevice& a, const OutputDevice& b) {
        if (a.isVirtual != b.isVirtual) return !a.isVirtual;
        return a.name < b.name;
    });
    devs_ = std::move(next);
}

// ---------------------------------------------------------------------------
struct MirrorTarget { std::wstring id; std::unique_ptr<Ring> ring; std::thread th; };
struct MirrorEngine::Plat {
    std::wstring source;
    std::vector<std::unique_ptr<MirrorTarget>> targets;
    std::thread cap;
    std::atomic<bool> stop{false};
};
static void mirrorCaptureThread(MirrorEngine* me);
static void mirrorRenderThread(MirrorEngine* me, MirrorTarget* t);

MirrorEngine::MirrorEngine() : plat_(new Plat) {}
MirrorEngine::~MirrorEngine() { stop(); }

void MirrorEngine::start(const std::string& sourceId, const std::vector<std::string>& targets) {
    stop();
    auto& P = *plat_;
    P.source = toWide(sourceId);
    std::vector<std::wstring> ids;
    for (auto& t : targets) if (!t.empty() && t != sourceId) ids.push_back(toWide(t));
    if (P.source.empty() || ids.empty()) { setStatus(""); return; }
    P.stop = false; running_ = true;
    setStatus("Diffusion en cours");
    for (auto& id : ids) {
        auto t = std::make_unique<MirrorTarget>();
        t->id = id; t->ring = std::make_unique<Ring>(48000 * 2);
        P.targets.push_back(std::move(t));
    }
    P.cap = std::thread(mirrorCaptureThread, this);
    for (auto& t : P.targets) t->th = std::thread(mirrorRenderThread, this, t.get());
}

void MirrorEngine::stop() {
    auto& P = *plat_;
    P.stop = true;
    if (P.cap.joinable()) P.cap.join();
    for (auto& t : P.targets) if (t->th.joinable()) t->th.join();
    P.targets.clear();
    running_ = false;
}

static void mirrorCaptureThread(MirrorEngine* me) {
    auto& P = *me->plat_;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD ti = 0; HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &ti);
    std::string err; int chans = 0;
    // Capture "ce que tu entends" sur la sortie principale (mode loopback, interrogation toutes les 3 ms)
    auto client = openClient(P.source, 2, 200000, nullptr, &chans, &err, true);
    Com<IAudioCaptureClient> cap;
    if (!client || FAILED(client->GetService(kIID_IAudioCaptureClient, cap.putVoid())) || FAILED(client->Start())) {
        me->setStatus("Diffusion impossible : " + (err.empty() ? std::string("sortie principale indisponible") : err));
    } else {
        std::vector<float> st;
        while (!P.stop) {
            Sleep(3);
            UINT32 pkt = 0; HRESULT hr;
            while (SUCCEEDED(hr = cap->GetNextPacketSize(&pkt)) && pkt > 0) {
                BYTE* data = nullptr; UINT32 frames = 0; DWORD flags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                st.resize((size_t)frames * 2);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::fill(st.begin(), st.end(), 0.0f);
                else memcpy(st.data(), data, st.size() * sizeof(float));
                cap->ReleaseBuffer(frames);
                for (auto& t : P.targets) t->ring->push(st.data(), st.size());
            }
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) { me->setStatus("Sortie principale changée"); break; }
        }
        client->Stop();
    }
    if (task) AvRevertMmThreadCharacteristics(task);
    CoUninitialize();
}

static void mirrorRenderThread(MirrorEngine* me, MirrorTarget* t) {
    auto& P = *me->plat_;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD ti = 0; HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &ti);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::string err; int chans = 0;
    auto client = openClient(t->id, 2, 300000, ev, &chans, &err);
    Com<IAudioRenderClient> rc; UINT32 bufFrames = 0;
    if (!client || FAILED(client->GetService(kIID_IAudioRenderClient, rc.putVoid())) || FAILED(client->GetBufferSize(&bufFrames))) {
        if (err.find("0x8889000A") != std::string::npos) err = "bloquée par une autre appli";
        me->setStatus("Une sortie de diffusion est indisponible : " + err);
    } else {
        BYTE* d = nullptr;
        if (SUCCEEDED(rc->GetBuffer(bufFrames, &d))) rc->ReleaseBuffer(bufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
        client->Start();
        std::vector<float> tmp;
        const size_t target = 960 * 2, maxFill = target + 4800 * 2; // marge 20 ms, rattrapage au-delà de 120 ms
        while (!P.stop) {
            if (WaitForSingleObject(ev, 200) != WAIT_OBJECT_0) continue;
            UINT32 pad = 0;
            HRESULT hr = client->GetCurrentPadding(&pad);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) { me->setStatus("Une sortie de diffusion a été débranchée"); break; }
            if (FAILED(hr)) continue;
            UINT32 avail = bufFrames - pad; if (!avail) continue;
            size_t have = t->ring->size();
            if (have > maxFill) t->ring->skip((have - target) & ~size_t(1));
            tmp.assign((size_t)avail * 2, 0.0f);
            size_t got = t->ring->pop(tmp.data(), tmp.size() & ~size_t(1));
            (void)got;
            if (FAILED(rc->GetBuffer(avail, &d))) continue;
            float* out = reinterpret_cast<float*>(d);
            for (UINT32 i = 0; i < avail; ++i) {
                out[(size_t)i * chans] = tmp[(size_t)i * 2];
                if (chans > 1) out[(size_t)i * chans + 1] = tmp[(size_t)i * 2 + 1];
                for (int c = 2; c < chans; ++c) out[(size_t)i * chans + c] = 0;
            }
            rc->ReleaseBuffer(avail, 0);
        }
        client->Stop();
    }
    CloseHandle(ev);
    if (task) AvRevertMmThreadCharacteristics(task);
    CoUninitialize();
}

// ---------------------------------------------------------------------------
static const PROPERTYKEY kPKEY_EnumeratorName = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 24};

Transport deviceTransport(const std::string& id, const std::string& name) {
    if (isVirtualDeviceName(name)) return Transport::Virtual;
    std::string en;
    auto e = enumerator(); Com<IMMDevice> d;
    if (e && SUCCEEDED(e->GetDevice(toWide(id).c_str(), d.put()))) {
        Com<IPropertyStore> ps;
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, ps.put()))) {
            PROPVARIANT v; PropVariantInit(&v);
            if (SUCCEEDED(ps->GetValue(kPKEY_EnumeratorName, &v)) && v.vt == VT_LPWSTR) en = toUtf8(v.pwszVal);
            PropVariantClear(&v);
        }
    }
    for (auto& c : en) c = (char)toupper((unsigned char)c);
    if (en.find("BTH") != std::string::npos) return Transport::Bluetooth;
    if (en == "USB") return Transport::USB;
    if (en.find("HDAUDIO") != std::string::npos) return Transport::BuiltIn;
    std::string u = name; for (auto& c : u) c = (char)toupper((unsigned char)c);
    if (u.find("AIRPODS") != std::string::npos || u.find("BLUETOOTH") != std::string::npos) return Transport::Bluetooth;
    return Transport::Other;
}

static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
bool setLaunchAtLogin(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return false;
    LONG r;
    if (on) {
        wchar_t path[MAX_PATH]; GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(path) + L"\"";
        r = RegSetValueExW(k, L"VoxStudio", 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else r = RegDeleteValueW(k, L"VoxStudio");
    RegCloseKey(k);
    return r == ERROR_SUCCESS || (!on && r == ERROR_FILE_NOT_FOUND);
}
bool launchAtLoginEnabled() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"VoxStudio", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

// Fonctions propres à macOS : sans effet ici
bool setDefaultInput(const std::string&) { return false; }
double deviceSampleRate(const std::string&) { return 0; }
int audioChanges() { return -1; }
bool VoiceEngine::updateMonitor(const std::string&, bool) { return false; }
