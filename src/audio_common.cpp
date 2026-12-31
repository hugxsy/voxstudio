// Vox Studio - parties communes du moteur audio
#include "audio_api.h"
#include <map>
#include <cctype>

void VoiceEngine::setStatus(const std::string& s, bool fail) {
    std::lock_guard<std::mutex> l(statusMx_);
    status_ = s;
    if (fail) failed_ = true;
}

bool VoiceEngine::start(const std::string& inputId, Channel ch, const std::string& cableId, const std::string& monitorId) {
    stop();
    if (inputId.empty() || cableId.empty()) { setStatus("Choisis un micro et une sortie micro virtuel", true); return false; }
    stopFlag_ = false; failed_ = false;
    chain_.prepare();
    ringOut_.clear(); ringMon_.clear(); ringAna_.clear();
    { std::lock_guard<std::mutex> l(statusMx_); status_ = "Démarrage…"; monStatus_.clear(); }
    running_ = true;
    if (!platformStart(inputId, ch, cableId, monitorId)) { running_ = true; return false; }
    return true;
}

void VoiceEngine::stop() {
    stopFlag_ = true;
    platformStop();
    if (running_) { std::lock_guard<std::mutex> l(statusMx_); status_ = "Arrêté"; }
    running_ = false;
}

void VoiceEngine::processCaptured(float* mono, size_t n) {
    chain_.process(mono, (int)n, params, meters);
    if (muted) for (size_t i = 0; i < n; ++i) mono[i] = 0.0f;
    ringOut_.push(mono, n);
    ringMon_.push(mono, n);
    ringAna_.push(mono, n);
}

static std::string upper(std::string s) { for (auto& c : s) c = (char)std::toupper((unsigned char)c); return s; }

bool isVirtualDeviceName(const std::string& name) {
    std::string u = upper(name);
    for (const char* k : {"CABLE", "VOICEMEETER", "VB-AUDIO", "VIRTUAL", "BLACKHOLE", "LOOPBACK", "SOUNDFLOWER", "AGGREGATE", "AGRÉGAT", "MULTI-OUTPUT", "VOX STUDIO"})
        if (u.find(k) != std::string::npos) return true;
    return false;
}

std::string appLabelFor(const std::string& key) {
    static const std::map<std::string, std::string> known = {
        {"discord", "Discord"}, {"spotify", "Spotify"}, {"chrome", "Chrome"}, {"google chrome", "Chrome"}, {"msedge", "Edge"},
        {"arc", "Arc"}, {"firefox", "Firefox"}, {"brave", "Brave"}, {"brave browser", "Brave"}, {"opera", "Opera"}, {"safari", "Safari"},
        {"obs64", "OBS"}, {"obs", "OBS"}, {"vlc", "VLC"}, {"steam", "Steam"}, {"steamwebhelper", "Steam"}, {"steam helper", "Steam"},
        {"whatsapp", "WhatsApp"}, {"slack", "Slack"}, {"teams", "Teams"}, {"ms-teams", "Teams"}, {"microsoft teams", "Teams"},
        {"zoom", "Zoom"}, {"zoom.us", "Zoom"}, {"dazn", "DAZN"}, {"premiere pro", "Premiere Pro"}, {"notion", "Notion"},
        {"music", "Musique"}, {"facetime", "FaceTime"}, {"__system", "Sons système"},
    };
    auto it = known.find(key);
    if (it != known.end()) return it->second;
    std::string s = key; if (!s.empty()) s[0] = (char)std::toupper((unsigned char)s[0]);
    return s;
}
