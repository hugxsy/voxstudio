// Vox Studio - mises à jour : partie Windows (WinHTTP, remplacement de l'exe)
#include "updater.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#include <vector>
#include <cstdio>
#include <string>

static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}

// GET HTTPS, suit les redirections. progress : 0..1 si la taille est connue.
bool Updater::httpGet(const std::string& url, std::vector<char>& out, std::string& err, std::atomic<float>* progress) {
    std::wstring wurl = widen(url);
    URL_COMPONENTS uc{}; uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    wchar_t extra[1024]; uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 1024;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { err = "adresse invalide"; return false; }
    std::wstring fullPath = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);

    HINTERNET s = WinHttpOpen(L"VoxStudio/" VOX_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"VoxStudio/" VOX_VERSION, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { err = "réseau indisponible"; return false; }
    HINTERNET c = WinHttpConnect(s, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET r = nullptr;
    if (c) r = WinHttpOpenRequest(c, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                  uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    bool ok = false;
    if (r) {
        const wchar_t* hdr = L"Cache-Control: no-cache\r\n";
        if (WinHttpSendRequest(r, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
            DWORD code = 0, sz = sizeof code;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
            DWORD total = 0; sz = sizeof total;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &total, &sz, WINHTTP_NO_HEADER_INDEX);
            if (code == 200) {
                out.clear();
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(r, &avail) && avail) {
                    size_t old = out.size(); out.resize(old + avail);
                    DWORD got = 0;
                    if (!WinHttpReadData(r, out.data() + old, avail, &got)) break;
                    out.resize(old + got);
                    if (progress && total) *progress = (float)out.size() / total;
                }
                ok = true;
            } else if (code == 404) err = "aucune version publiée";
            else { char b[48]; snprintf(b, sizeof b, "erreur serveur %lu", (unsigned long)code); err = b; }
        } else err = "pas de connexion Internet";
        WinHttpCloseHandle(r);
    } else if (err.empty()) err = "connexion impossible";
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

static std::wstring exePath() {
    wchar_t b[MAX_PATH]; GetModuleFileNameW(nullptr, b, MAX_PATH); return b;
}
static std::wstring sibling(const wchar_t* name) {
    std::wstring p = exePath(); size_t s = p.find_last_of(L"\\/");
    return p.substr(0, s + 1) + name;
}

void Updater::cleanupOld() {
    std::wstring old = sibling(L"VoxStudio.old.exe");
    for (int i = 0; i < 20 && GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES; ++i) {
        if (DeleteFileW(old.c_str())) break;
        Sleep(250);
    }
    DeleteFileW(sibling(L"VoxStudio.new.exe").c_str());
}

bool Updater::installPackage(const std::vector<char>& bin, std::string& err) {
    if (bin.size() < 200000 || bin[0] != 'M' || bin[1] != 'Z') { err = "fichier téléchargé invalide"; return false; }
    std::wstring cur = exePath(), nw = sibling(L"VoxStudio.new.exe"), old = sibling(L"VoxStudio.old.exe");
    FILE* f = _wfopen(nw.c_str(), L"wb");
    if (!f || fwrite(bin.data(), 1, bin.size(), f) != bin.size()) { if (f) fclose(f); err = "écriture impossible dans le dossier de Vox Studio"; return false; }
    fclose(f);
    // Windows autorise à renommer un exe en cours d'exécution : on met l'ancien de côté
    DeleteFileW(old.c_str());
    if (!MoveFileExW(cur.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) || !MoveFileExW(nw.c_str(), cur.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(old.c_str(), cur.c_str(), 0); // retour arrière
        err = "remplacement impossible"; return false;
    }
    return true;
}

bool Updater::relaunch() {
    std::wstring cmd = L"\"" + exePath() + L"\" --updated";
    STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
