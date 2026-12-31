// Vox Studio - API audio commune (Windows : win_audio.cpp, macOS : mac_audio.mm)
// Les identifiants de périphériques sont des chaînes UTF-8 sur toutes les plateformes.
#pragma once
#include <string>
#include <vector>
#include <atomic>
#include <memory>
#include <mutex>
#include "dsp.h"
#include "ring.h"

struct DeviceInfo {
    std::string id;
    std::string name;
};

std::vector<DeviceInfo> listDevices(bool capture);
std::string defaultDeviceId(bool capture);
bool setDefaultOutput(const std::string& id);
bool setDefaultInput(const std::string& id);          // macOS uniquement (false ailleurs)
double deviceSampleRate(const std::string& id);       // 0 si inconnu
int audioChanges();                                   // compteur de changements signalés par le système, -1 si non disponible
bool isVirtualDeviceName(const std::string& name);   // VB-Cable, BlackHole, Voicemeeter…
enum class Transport { Other = 0, BuiltIn, Bluetooth, USB, Virtual };
Transport deviceTransport(const std::string& id, const std::string& name);
bool setLaunchAtLogin(bool on);                       // lancer Vox Studio à l'ouverture de session
bool launchAtLoginEnabled();
std::string appLabelFor(const std::string& key);      // "discord" -> "Discord"

// Moteur voix : micro -> effets -> micro virtuel + retour casque
class VoiceEngine {
public:
    enum Channel { Ch1 = 0, Ch2 = 1, Both = 2 };

    dsp::VoiceParams params;
    dsp::VoiceMeters meters;
    std::atomic<float> monitorVolume{0.8f};
    std::atomic<bool>  monitorOn{false};
    std::atomic<bool>  muted{false};

    VoiceEngine();
    ~VoiceEngine();
    bool start(const std::string& inputId, Channel ch, const std::string& cableId, const std::string& monitorId);
    void stop();
    // Change ou coupe (id vide) le retour sans toucher au micro ni au micro virtuel, et le répare si besoin.
    // Renvoie false si la plateforme ne sait pas le faire à chaud.
    bool updateMonitor(const std::string& id, bool bluetooth);
    unsigned monitorDropouts() const { return monDropouts_.load(); }
    bool running() const { return running_.load(); }
    bool failed() const { return failed_.load(); }
    std::string status() { std::lock_guard<std::mutex> l(statusMx_); return status_; }
    std::string monitorStatus() { std::lock_guard<std::mutex> l(statusMx_); return monStatus_; }
    float latencyMs() const { return latencyMs_.load(); }
    size_t readAnalysis(float* dst, size_t n) { return ringAna_.pop(dst, n); }

    // ---- interne, utilisé par les implémentations plateforme ----
    void setStatus(const std::string& s, bool fail);
    void setMonitorStatus(const std::string& s) { std::lock_guard<std::mutex> l(statusMx_); monStatus_ = s; }
    void processCaptured(float* mono, size_t n);     // effets + envoi vers les files
    Ring ringOut_{48000}, ringMon_{48000}, ringAna_{16384};
    std::atomic<bool> stopFlag_{false};
    std::atomic<float> latencyMs_{0};
    std::atomic<unsigned> monDropouts_{0};
    struct Plat;
    std::unique_ptr<Plat> plat_;

private:
    bool platformStart(const std::string& inputId, Channel ch, const std::string& cableId, const std::string& monitorId);
    void platformStop();
    std::atomic<bool> running_{false}, failed_{false};
    std::mutex statusMx_;
    std::string status_ = "Arrêté", monStatus_;
    dsp::VoiceChain chain_;
};

// Diffusion multiple : le son de la sortie principale part aussi sur d'autres sorties
class MirrorEngine {
public:
    MirrorEngine();
    ~MirrorEngine();
    void start(const std::string& sourceId, const std::vector<std::string>& targets);
    void stop();
    bool running() const { return running_.load(); }
    std::string status() { std::lock_guard<std::mutex> l(mx_); return status_; }
    void setStatus(const std::string& s) { std::lock_guard<std::mutex> l(mx_); status_ = s; }
    std::atomic<bool> running_{false};
    struct Plat;
    std::unique_ptr<Plat> plat_;
private:
    std::mutex mx_;
    std::string status_;
};

// Mixeur des applis
struct AppGroup {
    std::string key;        // identifiant stable (nom d'exe ou bundle)
    std::string label;      // nom affiché
    float volume = 1.0f;
    bool  mute = false;
    std::shared_ptr<void> h;   // poignées plateforme
    float peak() const;
    void  setVolume(float v);
    void  setMute(bool m);
};

class AppMixer {
public:
    AppMixer();
    ~AppMixer();
    void refresh();
    std::vector<AppGroup>& groups() { return groups_; }
    std::string notice() const { return notice_; }   // message à afficher (ex. permission manquante)
    struct Plat;
    std::unique_ptr<Plat> plat_;
    std::vector<AppGroup> groups_;
    std::string notice_;
};

// Périphériques de sortie
struct OutputDevice {
    std::string id;
    std::string name;
    bool isDefault = false;
    bool isVirtual = false;
    Transport transport = Transport::Other;
    float volume = 1.0f;
    bool  mute = false;
    std::shared_ptr<void> h;
    float peak() const;
    void  setVolume(float v);
    void  setMute(bool m);
};

class OutputManager {
public:
    void refresh();
    std::vector<OutputDevice>& devices() { return devs_; }
    std::vector<OutputDevice> devs_;
};
