// Vox Studio - mises à jour : partie commune (vérification du manifeste, états)
#include "updater.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>

// Extraction JSON minimale : valeur texte qui suit "key": à partir de pos
static std::string jsonString(const std::string& j, const std::string& key, size_t from = 0, size_t* at = nullptr) {
    std::string k = "\"" + key + "\"";
    size_t p = j.find(k, from);
    if (p == std::string::npos) return {};
    p = j.find(':', p + k.size()); if (p == std::string::npos) return {};
    p = j.find('"', p); if (p == std::string::npos) return {};
    std::string v;
    for (size_t i = p + 1; i < j.size(); ++i) {
        char ch = j[i];
        if (ch == '\\' && i + 1 < j.size()) {
            char n = j[++i];
            if (n == 'n') v += '\n'; else if (n == 'r') {} else if (n == 't') v += ' ';
            else if (n == 'u' && i + 4 < j.size()) { // \uXXXX -> UTF-8
                unsigned cp = (unsigned)strtoul(j.substr(i + 1, 4).c_str(), nullptr, 16); i += 4;
                if (cp < 0x80) v += (char)cp;
                else if (cp < 0x800) { v += (char)(0xC0 | (cp >> 6)); v += (char)(0x80 | (cp & 0x3F)); }
                else { v += (char)(0xE0 | (cp >> 12)); v += (char)(0x80 | ((cp >> 6) & 0x3F)); v += (char)(0x80 | (cp & 0x3F)); }
            } else v += n;
        } else if (ch == '"') { if (at) *at = i; return v; }
        else v += ch;
    }
    return v;
}

bool Updater::versionNewer(const std::string& a, const std::string& b) {
    int x[3] = {0, 0, 0}, y[3] = {0, 0, 0};
    sscanf(a.c_str() + (a.size() && (a[0] == 'v' || a[0] == 'V')), "%d.%d.%d", &x[0], &x[1], &x[2]);
    sscanf(b.c_str() + (b.size() && (b[0] == 'v' || b[0] == 'V')), "%d.%d.%d", &y[0], &y[1], &y[2]);
    for (int i = 0; i < 3; ++i) if (x[i] != y[i]) return x[i] > y[i];
    return false;
}

void Updater::checkAsync() {
    State s = state_;
    if (s == Checking || s == Downloading || s == Ready) return;
    if (th_.joinable()) th_.join();
    state_ = Checking;
    th_ = std::thread(&Updater::run, this, false);
}
void Updater::installAsync() {
    if (state_ != Available) return;
    if (th_.joinable()) th_.join();
    state_ = Downloading; progress_ = 0;
    th_ = std::thread(&Updater::run, this, true);
}

void Updater::run(bool install) {
    std::string err;
    if (!install) {
        std::vector<char> body;
        std::string murl = std::string(VOX_MANIFEST_URL) + "?t=" + std::to_string((long long)std::chrono::steady_clock::now().time_since_epoch().count()); // contourne le cache du CDN
        if (!httpGet(murl, body, err)) { std::lock_guard<std::mutex> l(mx_); error_ = err; state_ = Failed; return; }
        std::string j(body.begin(), body.end());
        std::string tag = jsonString(j, "version"), notes = jsonString(j, "notes"), url = jsonString(j, "url");
        std::lock_guard<std::mutex> l(mx_);
        latest_ = tag; notes_ = notes; url_ = url;
        if (tag.empty() || url.empty()) { error_ = "manifeste de version incomplet"; state_ = Failed; }
        else state_ = versionNewer(tag, VOX_VERSION) ? Available : UpToDate;
        return;
    }
    std::string url; { std::lock_guard<std::mutex> l(mx_); url = url_; }
    std::vector<char> bin;
    if (!httpGet(url, bin, err, &progress_)) { std::lock_guard<std::mutex> l(mx_); error_ = err; state_ = Failed; return; }
    if (!installPackage(bin, err)) { std::lock_guard<std::mutex> l(mx_); error_ = err; state_ = Failed; return; }
    progress_ = 1; state_ = Ready;
}
