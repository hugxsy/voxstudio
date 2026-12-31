// Vox Studio - moteur audio macOS (CoreAudio, Process Taps pour le volume par appli)
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <AudioToolbox/AudioToolbox.h>
#import <ServiceManagement/ServiceManagement.h>
#include "audio_api.h"
#include "drift.h"
#include <chrono>
#include <map>
#include <set>
#include <cmath>
#include <algorithm>
#include <cctype>
#include <unistd.h>

// ============================================================ Outils CoreAudio
static AudioObjectPropertyAddress addr(AudioObjectPropertySelector s, AudioObjectPropertyScope sc = kAudioObjectPropertyScopeGlobal,
                                       AudioObjectPropertyElement e = kAudioObjectPropertyElementMain) {
    return AudioObjectPropertyAddress{s, sc, e};
}

static std::string cfToStd(CFStringRef s) {
    if (!s) return {};
    char buf[1024];
    if (CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8)) return buf;
    return {};
}

static std::string strProp(AudioObjectID obj, AudioObjectPropertySelector sel) {
    auto a = addr(sel);
    CFStringRef s = nullptr; UInt32 sz = sizeof s;
    if (AudioObjectGetPropertyData(obj, &a, 0, nullptr, &sz, &s) != noErr || !s) return {};
    std::string r = cfToStd(s); CFRelease(s);
    return r;
}

static UInt32 u32Prop(AudioObjectID o, AudioObjectPropertySelector s) {
    auto a = addr(s); UInt32 v = 0, sz = sizeof v;
    AudioObjectGetPropertyData(o, &a, 0, nullptr, &sz, &v);
    return v;
}
static Transport transportOf(AudioDeviceID d, const std::string& name);

static std::vector<AudioDeviceID> allDevices() {
    auto a = addr(kAudioHardwarePropertyDevices);
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &sz) != noErr) return {};
    std::vector<AudioDeviceID> ids(sz / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &sz, ids.data()) != noErr) return {};
    return ids;
}

static int channelCount(AudioDeviceID d, bool input) {
    auto a = addr(kAudioDevicePropertyStreamConfiguration, input ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput);
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(d, &a, 0, nullptr, &sz) != noErr || sz == 0) return 0;
    std::vector<uint8_t> buf(sz);
    auto* abl = reinterpret_cast<AudioBufferList*>(buf.data());
    if (AudioObjectGetPropertyData(d, &a, 0, nullptr, &sz, abl) != noErr) return 0;
    int n = 0; for (UInt32 i = 0; i < abl->mNumberBuffers; ++i) n += (int)abl->mBuffers[i].mNumberChannels;
    return n;
}

static AudioDeviceID deviceForUID(const std::string& uid) {
    for (AudioDeviceID d : allDevices()) if (strProp(d, kAudioDevicePropertyDeviceUID) == uid) return d;
    return kAudioObjectUnknown;
}

static AudioDeviceID defaultDevice(bool input) {
    auto a = addr(input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice);
    AudioDeviceID d = kAudioObjectUnknown; UInt32 sz = sizeof d;
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &sz, &d);
    return d;
}

static Float64 sampleRate(AudioDeviceID d) {
    auto a = addr(kAudioDevicePropertyNominalSampleRate);
    Float64 r = 0; UInt32 sz = sizeof r;
    AudioObjectGetPropertyData(d, &a, 0, nullptr, &sz, &r);
    return r;
}

static void trySetSampleRate(AudioDeviceID d, Float64 r) {
    if (std::fabs(sampleRate(d) - r) < 1) return;
    auto a = addr(kAudioDevicePropertyNominalSampleRate);
    AudioObjectSetPropertyData(d, &a, 0, nullptr, sizeof r, &r);
    for (int i = 0; i < 20 && std::fabs(sampleRate(d) - r) > 1; ++i) usleep(25000);
}

static void setBufferFrames(AudioDeviceID d, UInt32 frames) {
    auto a = addr(kAudioDevicePropertyBufferFrameSize);
    AudioObjectSetPropertyData(d, &a, 0, nullptr, sizeof frames, &frames);
}

static UInt32 bufferFrames(AudioDeviceID d) {
    UInt32 v = u32Prop(d, kAudioDevicePropertyBufferFrameSize);
    return v ? v : 512;
}

static std::string gMirrorUID = "com.hugxsy.voxstudio.multisortie";
static std::string gMirrorRealDefault;   // sortie principale « réelle » quand la diffusion est active

// ============================================================ Périphériques
std::vector<DeviceInfo> listDevices(bool capture) {
    std::vector<DeviceInfo> out;
    for (AudioDeviceID d : allDevices()) {
        if (channelCount(d, capture) <= 0) continue;
        std::string uid = strProp(d, kAudioDevicePropertyDeviceUID);
        if (uid.empty() || uid == gMirrorUID) continue;
        std::string name = strProp(d, kAudioObjectPropertyName);
        if (name.rfind("CADefaultDeviceAggregate", 0) == 0) continue;   // agrégats internes de macOS
        out.push_back({uid, name});
    }
    std::sort(out.begin(), out.end(), [](const DeviceInfo& a, const DeviceInfo& b) { return a.name < b.name; });
    return out;
}

std::string defaultDeviceId(bool capture) {
    std::string uid = strProp(defaultDevice(capture), kAudioDevicePropertyDeviceUID);
    if (!capture && uid == gMirrorUID && !gMirrorRealDefault.empty()) return gMirrorRealDefault;
    return uid;
}

bool setDefaultOutput(const std::string& id) {
    AudioDeviceID d = deviceForUID(id);
    if (d == kAudioObjectUnknown) return false;
    auto a = addr(kAudioHardwarePropertyDefaultOutputDevice);
    bool ok = AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof d, &d) == noErr;
    auto s = addr(kAudioHardwarePropertyDefaultSystemOutputDevice);
    AudioObjectSetPropertyData(kAudioObjectSystemObject, &s, 0, nullptr, sizeof d, &d);
    return ok;
}

bool setDefaultInput(const std::string& id) {
    AudioDeviceID d = deviceForUID(id);
    if (d == kAudioObjectUnknown) return false;
    auto a = addr(kAudioHardwarePropertyDefaultInputDevice);
    return AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof d, &d) == noErr;
}

double deviceSampleRate(const std::string& id) {
    AudioDeviceID d = deviceForUID(id);
    return d == kAudioObjectUnknown ? 0 : sampleRate(d);
}

// macOS nous prévient des changements : inutile d'interroger les périphériques en boucle
int audioChanges() {
    static std::atomic<int> count{0};
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        for (AudioObjectPropertySelector sel : {kAudioHardwarePropertyDevices, kAudioHardwarePropertyDefaultOutputDevice,
                                                kAudioHardwarePropertyDefaultInputDevice, kAudioHardwarePropertyProcessObjectList}) {
            auto a = addr(sel);
            AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &a, dispatch_get_main_queue(),
                                                ^(UInt32, const AudioObjectPropertyAddress*) { count.fetch_add(1); });
        }
    });
    return count.load();
}

// ============================================================ Moteur voix
struct RenderSide {
    AudioDeviceID dev = kAudioObjectUnknown;
    AudioDeviceIOProcID proc = nullptr;
    bool isMonitor = false;
    Float64 rate = 48000;      // taux de la sortie au moment de l'ouverture
    float gCur = 0.0f;
    DriftReader reader;        // absorbe l'écart d'horloge entre le micro et la sortie
    std::vector<float> tmp;
    std::atomic<unsigned> calls{0};
};

struct VoiceEngine::Plat {
    AudioDeviceID inDev = kAudioObjectUnknown;
    AudioDeviceIOProcID inProc = nullptr;
    int inChannel = 0;   // 0, 1 ou 2 (les deux)
    double inRatio = 1.0;
    double inFrac = 0.0; float inLast = 0;
    std::vector<float> mono, res;
    RenderSide out, mon;
    std::string monId;                 // retour actuellement ouvert
    std::string monWant;               // retour demandé
    double monRetryAt = 0;
    unsigned monSeen = 0; double monSeenAt = 0;
};

static OSStatus inputProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp*,
                          AudioBufferList*, const AudioTimeStamp*, void* user) {
    auto* ve = static_cast<VoiceEngine*>(user);
    auto& P = *ve->plat_;
    if (!in || in->mNumberBuffers == 0) return noErr;
    // repère les canaux 1 et 2 à travers les flux (entrelacés par flux)
    UInt32 frames = 0;
    const float* c1 = nullptr; const float* c2 = nullptr; UInt32 s1 = 1, s2 = 1;
    int seen = 0;
    for (UInt32 b = 0; b < in->mNumberBuffers && seen < 2; ++b) {
        const AudioBuffer& ab = in->mBuffers[b];
        if (!ab.mData || ab.mNumberChannels == 0) continue;
        UInt32 fr = ab.mDataByteSize / (sizeof(float) * ab.mNumberChannels);
        if (!frames) frames = fr;
        for (UInt32 ch = 0; ch < ab.mNumberChannels && seen < 2; ++ch, ++seen) {
            const float* p = static_cast<const float*>(ab.mData) + ch;
            if (seen == 0) { c1 = p; s1 = ab.mNumberChannels; } else { c2 = p; s2 = ab.mNumberChannels; }
        }
    }
    if (!frames || !c1) return noErr;
    if (P.mono.size() < frames) P.mono.resize(frames);
    for (UInt32 i = 0; i < frames; ++i) {
        float a = c1[i * s1], b = c2 ? c2[i * s2] : a;
        P.mono[i] = P.inChannel == 0 ? a : (P.inChannel == 1 ? b : 0.5f * (a + b));
    }
    if (std::fabs(P.inRatio - 1.0) < 1e-6) { ve->processCaptured(P.mono.data(), frames); return noErr; }
    // conversion vers 48 kHz
    P.res.clear();
    double step = 1.0 / P.inRatio;   // pas en échantillons d'entrée par échantillon de sortie
    for (UInt32 i = 0; i < frames;) {
        float prev = i == 0 ? P.inLast : P.mono[i - 1], cur = P.mono[i];
        while (P.inFrac < 1.0) { P.res.push_back(prev + (cur - prev) * (float)P.inFrac); P.inFrac += step; }
        P.inFrac -= 1.0; ++i;
    }
    P.inLast = P.mono[frames - 1];
    if (!P.res.empty()) ve->processCaptured(P.res.data(), P.res.size());
    return noErr;
}

struct RenderCtx { VoiceEngine* ve; RenderSide* side; };
static RenderCtx gOutCtx, gMonCtx;

static OSStatus outputProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                           AudioBufferList* out, const AudioTimeStamp*, void* user) {
    auto* ctx = static_cast<RenderCtx*>(user);
    VoiceEngine* ve = ctx->ve; RenderSide& R = *ctx->side;
    if (!out || out->mNumberBuffers == 0) return noErr;
    const AudioBuffer& b0 = out->mBuffers[0];
    UInt32 frames = b0.mNumberChannels ? b0.mDataByteSize / (sizeof(float) * b0.mNumberChannels) : 0;
    if (!frames) return noErr;
    R.calls.fetch_add(1, std::memory_order_relaxed);
    frames = std::min<UInt32>(frames, (UInt32)R.tmp.size());   // jamais d'allocation dans le fil audio
    R.reader.render(R.tmp.data(), frames);
    float gTarget = R.isMonitor ? (ve->monitorOn ? ve->monitorVolume.load() : 0.0f) : 1.0f;
    if (!R.isMonitor) R.gCur = 1.0f;
    for (UInt32 i = 0; i < frames; ++i) {
        R.gCur += (gTarget - R.gCur) * 0.002f;
        float v = R.tmp[i] * R.gCur;
        int k = 0;
        for (UInt32 bi = 0; bi < out->mNumberBuffers; ++bi) {
            AudioBuffer& ab = out->mBuffers[bi];
            float* d = static_cast<float*>(ab.mData);
            if (!d) { k += (int)ab.mNumberChannels; continue; }
            for (UInt32 c = 0; c < ab.mNumberChannels; ++c, ++k) d[i * ab.mNumberChannels + c] = k < 2 ? v : 0.0f;
        }
    }
    if (R.isMonitor) ve->monDropouts_ = R.reader.dropouts();
    else ve->latencyMs_ = (float)ve->ringOut_.size() / 48.0f + 12.0f;
    return noErr;
}

VoiceEngine::VoiceEngine() : plat_(new Plat) {}
VoiceEngine::~VoiceEngine() { stop(); }

static double steadyNow() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

static void stopRender(RenderSide& R) {
    if (R.proc) { AudioDeviceStop(R.dev, R.proc); AudioDeviceDestroyIOProcID(R.dev, R.proc); R.proc = nullptr; }
}

static bool startRender(VoiceEngine* ve, RenderSide& R, RenderCtx& ctx, const std::string& uid, Ring* ring, bool isMonitor, bool bluetooth,
                        UInt32 inFrames, std::string& err) {
    stopRender(R);
    R.dev = deviceForUID(uid);
    if (R.dev == kAudioObjectUnknown) { err = "périphérique introuvable"; return false; }
    // Écouteurs Bluetooth : ne jamais toucher à leur fréquence, ça relancerait la liaison pour toutes les applis
    if (!bluetooth) trySetSampleRate(R.dev, 48000);
    Float64 sr = sampleRate(R.dev); if (sr < 8000) sr = 48000;
    R.rate = sr; R.isMonitor = isMonitor; R.gCur = 0;
    setBufferFrames(R.dev, bluetooth ? 512 : isMonitor ? 128 : 256);
    // réserve : large en Bluetooth (réveils irréguliers), minimale sur la carte son pour garder un retour immédiat
    size_t reserve = inFrames + (bluetooth ? 832 : isMonitor ? 32 : 256);
    R.reader.prepare(ring, 48000.0 / sr, reserve, sr);
    R.tmp.assign(16384, 0.0f);
    R.calls = 0;
    ctx.ve = ve; ctx.side = &R;
    if (AudioDeviceCreateIOProcID(R.dev, outputProc, &ctx, &R.proc) != noErr) { R.proc = nullptr; err = "ouverture impossible"; return false; }
    if (AudioDeviceStart(R.dev, R.proc) != noErr) { AudioDeviceDestroyIOProcID(R.dev, R.proc); R.proc = nullptr; err = "démarrage impossible"; return false; }
    return true;
}

bool VoiceEngine::updateMonitor(const std::string& id, bool bluetooth) {
    auto& P = *plat_;
    if (!P.inProc) return true;   // moteur arrêté : rien à faire
    double now = steadyNow();
    if (id != P.monWant) { P.monWant = id; P.monRetryAt = 0; }
    if (P.mon.proc && P.monId == id) {
        unsigned c = P.mon.calls.load();
        if (c != P.monSeen) { P.monSeen = c; P.monSeenAt = now; }
        bool stalled = now - P.monSeenAt > 4.0;                              // la liaison s'est figée
        bool rateChanged = std::fabs(sampleRate(P.mon.dev) - P.mon.rate) > 1; // ex. passage en mode « appel »
        if (!stalled && !rateChanged) return true;
    }
    if (P.mon.proc) { stopRender(P.mon); P.monId.clear(); }
    if (id.empty()) { setMonitorStatus(""); return true; }
    if (now < P.monRetryAt) return true;
    P.monRetryAt = now + 3.0;
    std::string err;
    if (startRender(this, P.mon, gMonCtx, id, &ringMon_, true, bluetooth, bufferFrames(P.inDev), err)) {
        P.monId = id; P.monSeen = 0; P.monSeenAt = now; setMonitorStatus("");
    } else setMonitorStatus(err);
    return true;
}

bool VoiceEngine::platformStart(const std::string& inputId, Channel ch, const std::string& cableId, const std::string&) {
    auto& P = *plat_;
    P.inDev = deviceForUID(inputId);
    if (P.inDev == kAudioObjectUnknown) { setStatus("Micro : périphérique introuvable", true); return false; }
    trySetSampleRate(P.inDev, 48000);
    Float64 sr = sampleRate(P.inDev); if (sr < 8000) sr = 48000;
    P.inRatio = 48000.0 / sr; P.inFrac = 0; P.inLast = 0;
    P.inChannel = (int)ch;
    P.mono.assign(16384, 0.0f); P.res.reserve(65536);
    setBufferFrames(P.inDev, 128);
    std::string err;
    if (!startRender(this, P.out, gOutCtx, cableId, &ringOut_, false, false, bufferFrames(P.inDev), err)) { setStatus("Micro virtuel : " + err, true); return false; }
    // le retour est ouvert ensuite par updateMonitor, et seulement s'il est activé
    if (AudioDeviceCreateIOProcID(P.inDev, inputProc, this, &P.inProc) != noErr || AudioDeviceStart(P.inDev, P.inProc) != noErr) {
        setStatus("Micro : ouverture impossible (accès au micro refusé ?)", true);
        return false;
    }
    setStatus("En marche", false);
    return true;
}

void VoiceEngine::platformStop() {
    auto& P = *plat_;
    if (P.inProc) { AudioDeviceStop(P.inDev, P.inProc); AudioDeviceDestroyIOProcID(P.inDev, P.inProc); P.inProc = nullptr; }
    stopRender(P.out);
    stopRender(P.mon);
    P.monId.clear(); P.monWant.clear(); P.monRetryAt = 0;
}

// ============================================================ Sorties
struct MacOut { AudioDeviceID dev; };

static bool hasProp(AudioObjectID o, AudioObjectPropertyAddress a) { return AudioObjectHasProperty(o, &a); }

static float getVolume(AudioDeviceID d) {
    auto a = addr(kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput);
    Float32 v = 1; UInt32 sz = sizeof v;
    if (AudioObjectHasProperty(d, &a) && AudioObjectGetPropertyData(d, &a, 0, nullptr, &sz, &v) == noErr) return v;
    return 1.0f;
}
static void setVolumeDev(AudioDeviceID d, float v) {
    auto a = addr(kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput);
    Float32 f = v;
    if (AudioObjectHasProperty(d, &a)) AudioObjectSetPropertyData(d, &a, 0, nullptr, sizeof f, &f);
}
static bool getMute(AudioDeviceID d) {
    auto a = addr(kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput);
    UInt32 m = 0, sz = sizeof m;
    if (hasProp(d, a)) AudioObjectGetPropertyData(d, &a, 0, nullptr, &sz, &m);
    return m != 0;
}
static void setMuteDev(AudioDeviceID d, bool m) {
    auto a = addr(kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput);
    UInt32 v = m ? 1 : 0;
    if (hasProp(d, a)) AudioObjectSetPropertyData(d, &a, 0, nullptr, sizeof v, &v);
}

float OutputDevice::peak() const { return 0.0f; }   // macOS n'expose pas le niveau de sortie d'un périphérique
void OutputDevice::setVolume(float v) { volume = v; if (auto* o = static_cast<MacOut*>(h.get())) setVolumeDev(o->dev, v); }
void OutputDevice::setMute(bool m) { mute = m; if (auto* o = static_cast<MacOut*>(h.get())) setMuteDev(o->dev, m); }

void OutputManager::refresh() {
    std::vector<OutputDevice> next;
    std::string def = defaultDeviceId(false);
    for (AudioDeviceID d : allDevices()) {
        if (channelCount(d, false) <= 0) continue;
        std::string uid = strProp(d, kAudioDevicePropertyDeviceUID);
        if (uid.empty() || uid == gMirrorUID) continue;
        std::string name = strProp(d, kAudioObjectPropertyName);
        if (name.rfind("CADefaultDeviceAggregate", 0) == 0) continue;
        OutputDevice o;
        o.id = uid; o.name = name;
        o.isVirtual = isVirtualDeviceName(name);
        o.transport = transportOf(d, name);
        o.isDefault = uid == def;
        o.volume = getVolume(d); o.mute = getMute(d);
        auto h = std::make_shared<MacOut>(); h->dev = d; o.h = h;
        next.push_back(o);
    }
    std::sort(next.begin(), next.end(), [](const OutputDevice& a, const OutputDevice& b) {
        if (a.isVirtual != b.isVirtual) return !a.isVirtual;
        return a.name < b.name;
    });
    devs_ = std::move(next);
}

// ============================================================ Diffusion multiple (agrégat multi-sortie natif)
struct MirrorEngine::Plat { AudioDeviceID agg = kAudioObjectUnknown; std::string realDefault; };

MirrorEngine::MirrorEngine() : plat_(new Plat) {}
MirrorEngine::~MirrorEngine() { stop(); }

void MirrorEngine::start(const std::string& sourceIdIn, const std::vector<std::string>& targets) {
    std::string sourceId = sourceIdIn == gMirrorUID ? gMirrorRealDefault : sourceIdIn;
    stop();
    std::vector<std::string> ids;
    for (auto& t : targets) if (!t.empty() && t != sourceId && t != gMirrorUID) ids.push_back(t);
    if (sourceId.empty() || ids.empty()) { setStatus(""); return; }
    // L'horloge de référence est un appareil filaire quand il y en a un : celle du Bluetooth est trop irrégulière
    std::string master = sourceId;
    if (deviceTransport(sourceId, "") == Transport::Bluetooth)
        for (auto& t : ids) if (deviceTransport(t, "") != Transport::Bluetooth) { master = t; break; }
    ids.insert(ids.begin(), sourceId);
    NSMutableArray* subs = [NSMutableArray array];
    for (auto& t : ids)
        [subs addObject:@{@kAudioSubDeviceUIDKey: [NSString stringWithUTF8String:t.c_str()], @kAudioSubDeviceDriftCompensationKey: t == master ? @NO : @YES}];
    NSDictionary* desc = @{
        @kAudioAggregateDeviceNameKey: @"Vox Studio (diffusion)",
        @kAudioAggregateDeviceUIDKey: [NSString stringWithUTF8String:gMirrorUID.c_str()],
        @kAudioAggregateDeviceMainSubDeviceKey: [NSString stringWithUTF8String:master.c_str()],
        @kAudioAggregateDeviceIsStackedKey: @YES,      // multi-sortie : le même son sur chaque périphérique
        @kAudioAggregateDeviceIsPrivateKey: @NO,
        @kAudioAggregateDeviceSubDeviceListKey: subs,
    };
    AudioDeviceID agg = kAudioObjectUnknown;
    OSStatus st = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)desc, &agg);
    if (st != noErr) { setStatus("Diffusion impossible (erreur " + std::to_string((int)st) + ")"); return; }
    plat_->agg = agg;
    plat_->realDefault = sourceId;
    gMirrorRealDefault = sourceId;
    usleep(150000);
    auto a = addr(kAudioHardwarePropertyDefaultOutputDevice);
    AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof agg, &agg);
    running_ = true;
    setStatus("Diffusion en cours");
}

void MirrorEngine::stop() {
    auto& P = *plat_;
    if (P.agg != kAudioObjectUnknown) {
        // rendre la main à la sortie principale réelle avant de détruire l'agrégat
        AudioDeviceID real = deviceForUID(P.realDefault);
        if (real != kAudioObjectUnknown && defaultDevice(false) == P.agg) {
            auto a = addr(kAudioHardwarePropertyDefaultOutputDevice);
            AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof real, &real);
        }
        AudioHardwareDestroyAggregateDevice(P.agg);
        P.agg = kAudioObjectUnknown;
    }
    gMirrorRealDefault.clear();
    running_ = false;
}

// ============================================================ Mixeur par appli (Process Taps, macOS 14.2+)
// Chaque appli dont le volume est modifié est « tapée » : son audio est intercepté (et coupé à la source),
// puis rejoué vers la sortie principale avec le volume choisi.
struct AppTap {
    std::vector<AudioObjectID> procs;
    CATapDescription* desc = nil;
    AudioObjectID tap = kAudioObjectUnknown;
    AudioDeviceID agg = kAudioObjectUnknown;
    AudioDeviceIOProcID proc = nullptr;
    std::atomic<float> volume{1.0f}, peak{0.0f};
    std::atomic<bool> mute{false};
    float gCur = 1.0f;
    std::string outUID;
    int inOffset = 0;   // nombre de canaux d'entrée de la sortie principale, placés avant le tap dans l'agrégat
};

struct MacApp {
    std::string key;
    std::vector<AudioObjectID> procs;
    std::shared_ptr<AppTap> tap;
    float volume = 1.0f; bool mute = false;
    int tapTries = 0; std::string tapTriesOut;   // relances si la nouvelle sortie n'est pas encore prête
};

struct AppMixer::Plat {
    std::map<std::string, std::shared_ptr<MacApp>> apps;   // par clé, conservé entre deux rafraîchissements
    std::set<std::string> seen;
    bool tapsDenied = false;
};

// Liste les canaux d'un AudioBufferList, qu'ils soient entrelacés (un tampon, N canaux) ou séparés (N tampons)
struct ChanRef { float* p; UInt32 stride; UInt32 frames; };
static int listChannels(const AudioBufferList* abl, ChanRef* out, int maxCh) {
    int n = 0;
    if (!abl) return 0;
    for (UInt32 b = 0; b < abl->mNumberBuffers && n < maxCh; ++b) {
        const AudioBuffer& ab = abl->mBuffers[b];
        if (!ab.mData || !ab.mNumberChannels) continue;
        UInt32 frames = ab.mDataByteSize / (sizeof(float) * ab.mNumberChannels);
        for (UInt32 c = 0; c < ab.mNumberChannels && n < maxCh; ++c)
            out[n++] = ChanRef{static_cast<float*>(ab.mData) + c, ab.mNumberChannels, frames};
    }
    return n;
}

static OSStatus tapProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp*,
                        AudioBufferList* out, const AudioTimeStamp*, void* user) {
    auto* T = static_cast<AppTap*>(user);
    if (!out) return noErr;
    ChanRef all[64], dst[16];
    int na = listChannels(in, all, 64), nd = listChannels(out, dst, 16);
    if (!nd) return noErr;
    // ne garder que les canaux du tap (sinon on renverrait le micro de la carte son dans la sortie)
    const ChanRef* src = all + std::min(T->inOffset, na);
    int ns = std::max(0, std::min(2, na - T->inOffset));
    float target = T->mute ? 0.0f : T->volume.load();
    float pk = 0, g = T->gCur;
    UInt32 frames = dst[0].frames;
    for (UInt32 i = 0; i < frames; ++i) {
        g += (target - g) * 0.003f;
        for (int c = 0; c < nd; ++c) {
            float v = 0.0f;
            // gauche -> sortie 1, droite -> sortie 2 ; les autres sorties restent muettes
            if (ns && c < 2) { const ChanRef& s = src[std::min(c, ns - 1)]; if (i < s.frames) v = s.p[i * s.stride] * g; }
            if (i < dst[c].frames) dst[c].p[i * dst[c].stride] = v;
            pk = std::max(pk, std::fabs(v));
        }
    }
    T->gCur = g;
    T->peak = std::max(pk, T->peak.load() * 0.9f);
    return noErr;
}

static void destroyTap(AppTap& T) {
    if (T.proc) { AudioDeviceStop(T.agg, T.proc); AudioDeviceDestroyIOProcID(T.agg, T.proc); T.proc = nullptr; }
    if (T.agg != kAudioObjectUnknown) { AudioHardwareDestroyAggregateDevice(T.agg); T.agg = kAudioObjectUnknown; }
    if (T.tap != kAudioObjectUnknown) {
        if (@available(macOS 14.2, *)) AudioHardwareDestroyProcessTap(T.tap);
        T.tap = kAudioObjectUnknown;
    }
}

static std::shared_ptr<AppTap> createTap(const std::vector<AudioObjectID>& procs, float vol, bool mute, std::string& err) {
    if (@available(macOS 14.2, *)) {
        auto T = std::make_shared<AppTap>();
        T->procs = procs; T->volume = vol; T->mute = mute; T->gCur = mute ? 0 : vol;
        T->outUID = defaultDeviceId(false);   // déjà ramené à la vraie sortie si la diffusion est active
        AudioDeviceID outDev = deviceForUID(T->outUID);
        if (outDev == kAudioObjectUnknown) { err = "sortie principale introuvable"; return nullptr; }
        T->inOffset = channelCount(outDev, true);
        NSMutableArray<NSNumber*>* list = [NSMutableArray array];
        for (AudioObjectID p : procs) [list addObject:@(p)];
        CATapDescription* desc = [[CATapDescription alloc] initStereoMixdownOfProcesses:list];
        desc.name = @"Vox Studio";
        desc.privateTap = YES;
        desc.muteBehavior = CATapMutedWhenTapped;
        AudioObjectID tap = kAudioObjectUnknown;
        OSStatus st = AudioHardwareCreateProcessTap(desc, &tap);
        if (st != noErr) { err = "capture audio refusée"; return nullptr; }
        T->tap = tap; T->desc = desc;
        NSString* tapUID = desc.UUID.UUIDString;
        NSString* outUID = [NSString stringWithUTF8String:T->outUID.c_str()];
        NSDictionary* aggDesc = @{
            @kAudioAggregateDeviceNameKey: @"Vox Studio (appli)",
            @kAudioAggregateDeviceUIDKey: [[NSUUID UUID] UUIDString],
            @kAudioAggregateDeviceMainSubDeviceKey: outUID,
            @kAudioAggregateDeviceIsPrivateKey: @YES,
            @kAudioAggregateDeviceIsStackedKey: @NO,
            @kAudioAggregateDeviceTapAutoStartKey: @YES,
            @kAudioAggregateDeviceSubDeviceListKey: @[@{@kAudioSubDeviceUIDKey: outUID}],
            @kAudioAggregateDeviceTapListKey: @[@{@kAudioSubTapDriftCompensationKey: @YES, @kAudioSubTapUIDKey: tapUID}],
        };
        AudioDeviceID agg = kAudioObjectUnknown;
        if (AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)aggDesc, &agg) != noErr) { destroyTap(*T); err = "agrégat impossible"; return nullptr; }
        T->agg = agg;
        if (transportOf(outDev, "") == Transport::Bluetooth) setBufferFrames(agg, 1024);   // marge contre les coupures
        if (AudioDeviceCreateIOProcID(agg, tapProc, T.get(), &T->proc) != noErr || AudioDeviceStart(agg, T->proc) != noErr) {
            destroyTap(*T); err = "lecture impossible"; return nullptr;
        }
        return T;
    }
    err = "nécessite macOS 14.2 ou plus récent";
    return nullptr;
}

// L'appli a ouvert ou fermé un processus (onglet, etc.) : on met à jour la capture sans interrompre le son
static bool updateTapProcs(AppTap& T, const std::vector<AudioObjectID>& procs) {
    if (@available(macOS 14.2, *)) {
        if (!T.desc || T.tap == kAudioObjectUnknown) return false;
        NSMutableArray<NSNumber*>* list = [NSMutableArray array];
        for (AudioObjectID p : procs) [list addObject:@(p)];
        T.desc.processes = list;
        auto a = addr(kAudioTapPropertyDescription);
        void* d = (__bridge void*)T.desc;
        if (AudioObjectSetPropertyData(T.tap, &a, 0, nullptr, sizeof d, &d) != noErr) return false;
        T.procs = procs;
        return true;
    }
    return false;
}

static std::vector<AudioObjectID> processObjects() {
    std::vector<AudioObjectID> v;
    if (@available(macOS 14.2, *)) {
        auto a = addr(kAudioHardwarePropertyProcessObjectList);
        UInt32 sz = 0;
        if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &sz) != noErr) return v;
        v.resize(sz / sizeof(AudioObjectID));
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &sz, v.data()) != noErr) v.clear();
    }
    return v;
}


// Regroupe les processus auxiliaires (« Google Chrome Helper », « Discord Helper ») sous leur appli
static std::string groupKey(const std::string& bundle, pid_t pid, std::string& label) {
    std::string b = bundle;
    for (const char* suf : {".helper", ".Helper"}) { size_t p = b.find(suf); if (p != std::string::npos) b = b.substr(0, p); }
    NSArray<NSRunningApplication*>* apps = b.empty() ? nil : [NSRunningApplication runningApplicationsWithBundleIdentifier:[NSString stringWithUTF8String:b.c_str()]];
    NSRunningApplication* ra = apps.count ? apps.firstObject : [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    std::string name = ra.localizedName ? std::string(ra.localizedName.UTF8String) : b;
    std::string key = name; for (auto& c : key) c = (char)std::tolower((unsigned char)c);
    label = appLabelFor(key);
    if (label == key && !name.empty()) label = name;
    return b.empty() ? key : b;
}

float AppGroup::peak() const {
    auto* m = static_cast<MacApp*>(h.get());
    return (m && m->tap) ? m->tap->peak.load() : 0.0f;
}

void AppGroup::setVolume(float v) {
    volume = v;
    auto* m = static_cast<MacApp*>(h.get()); if (!m) return;
    m->volume = v;
    if (m->tap && v >= 0.999f && !m->mute) { destroyTap(*m->tap); m->tap.reset(); return; }   // 100 % : l'appli rejoue normalement
    if (m->tap) { m->tap->volume = v; return; }
    if (v < 0.999f || m->mute) { std::string err; m->tap = createTap(m->procs, v, m->mute, err); }
}

void AppGroup::setMute(bool mu) {
    mute = mu;
    auto* m = static_cast<MacApp*>(h.get()); if (!m) return;
    m->mute = mu;
    if (m->tap && !mu && m->volume >= 0.999f) { destroyTap(*m->tap); m->tap.reset(); return; }
    if (m->tap) { m->tap->mute = mu; return; }
    if (mu || m->volume < 0.999f) { std::string err; m->tap = createTap(m->procs, m->volume, mu, err); }
}

AppMixer::AppMixer() : plat_(new Plat) {}
AppMixer::~AppMixer() {
    for (auto& kv : plat_->apps) if (kv.second->tap) destroyTap(*kv.second->tap);
}

void AppMixer::refresh() {
    auto& P = *plat_;
    if (@available(macOS 14.2, *)) {} else { notice_ = "Le volume par appli nécessite macOS 14.2 ou plus récent."; groups_.clear(); return; }
    pid_t self = getpid();
    std::map<std::string, std::vector<AudioObjectID>> procsByKey;
    std::map<std::string, std::string> labels;
    std::set<std::string> active;
    for (AudioObjectID po : processObjects()) {
        pid_t pid = (pid_t)u32Prop(po, kAudioProcessPropertyPID);
        if (pid == self || pid <= 0) continue;
        std::string bundle = strProp(po, kAudioProcessPropertyBundleID);
        bool playing = u32Prop(po, kAudioProcessPropertyIsRunningOutput) != 0;
        std::string label;
        std::string key = groupKey(bundle, pid, label);
        if (key.empty()) continue;
        if (bundle.rfind("com.apple.", 0) == 0 && key != "com.apple.Music" && key != "com.apple.Safari" && key != "com.apple.FaceTime") continue;  // services système
        procsByKey[key].push_back(po);
        labels[key] = label;
        if (playing) { active.insert(key); P.seen.insert(key); }
    }
    std::vector<AppGroup> next;
    std::string outUID = defaultDeviceId(false);
    for (auto& kv : procsByKey) {
        const std::string& key = kv.first;
        bool tapped = P.apps.count(key) && P.apps[key]->tap;
        if (!P.seen.count(key) && !tapped) continue;   // n'afficher que les applis qui ont joué du son
        auto& m = P.apps[key];
        if (!m) { m = std::make_shared<MacApp>(); m->key = key; }
        std::sort(kv.second.begin(), kv.second.end());   // l'ordre fourni par macOS varie : ce n'est pas un changement
        bool sameOut = m->tap && m->tap->outUID == outUID;
        if (m->tap && !(sameOut && (m->tap->procs == kv.second || updateTapProcs(*m->tap, kv.second)))) { destroyTap(*m->tap); m->tap.reset(); }
        m->procs = kv.second;
        if (m->tapTriesOut != outUID) { m->tapTriesOut = outUID; m->tapTries = 0; }
        if (!m->tap && (m->volume < 0.999f || m->mute) && m->tapTries < 12) {
            std::string err; m->tap = createTap(m->procs, m->volume, m->mute, err);
            if (m->tap) m->tapTries = 0; else ++m->tapTries;
        }
        AppGroup g; g.key = key; g.label = labels[key]; g.volume = m->volume; g.mute = m->mute; g.h = m;
        next.push_back(g);
    }
    // applis fermées : on libère leur tap
    for (auto it = P.apps.begin(); it != P.apps.end();) {
        if (!procsByKey.count(it->first)) { if (it->second->tap) destroyTap(*it->second->tap); it = P.apps.erase(it); }
        else ++it;
    }
    auto rank = [](const std::string& label) {
        static const char* order[] = {"Discord", "Spotify", "Chrome", "Arc", "Safari", "Firefox"};
        for (int i = 0; i < 6; ++i) if (label == order[i]) return i;
        return 50;
    };
    std::sort(next.begin(), next.end(), [&](const AppGroup& a, const AppGroup& b) {
        int ra = rank(a.label), rb = rank(b.label);
        return ra != rb ? ra < rb : a.label < b.label;
    });
    groups_ = std::move(next);
    notice_.clear();
}

// ============================================================ Type de liaison, démarrage auto
static Transport transportOf(AudioDeviceID d, const std::string& name) {
    if (isVirtualDeviceName(name)) return Transport::Virtual;
    UInt32 t = u32Prop(d, kAudioDevicePropertyTransportType);
    switch (t) {
    case kAudioDeviceTransportTypeBuiltIn: return Transport::BuiltIn;
    case kAudioDeviceTransportTypeBluetooth: case kAudioDeviceTransportTypeBluetoothLE: return Transport::Bluetooth;
    case kAudioDeviceTransportTypeUSB: return Transport::USB;
    case kAudioDeviceTransportTypeVirtual: case kAudioDeviceTransportTypeAggregate: return Transport::Virtual;
    default: return Transport::Other;
    }
}

Transport deviceTransport(const std::string& id, const std::string& name) {
    AudioDeviceID d = deviceForUID(id);
    return d == kAudioObjectUnknown ? Transport::Other : transportOf(d, name);
}

bool setLaunchAtLogin(bool on) {
    NSError* e = nil;
    SMAppService* svc = [SMAppService mainAppService];
    BOOL ok = on ? [svc registerAndReturnError:&e] : [svc unregisterAndReturnError:&e];
    return ok;
}
bool launchAtLoginEnabled() { return [SMAppService mainAppService].status == SMAppServiceStatusEnabled; }
