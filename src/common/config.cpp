#include "common/config.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>

namespace hw {

std::wstring Ini::GetStr(const wchar_t* section, const wchar_t* key, const wchar_t* def) const {
    wchar_t buf[1024];
    GetPrivateProfileStringW(section, key, def, buf, 1024, path_.c_str());
    std::wstring s(buf);
    // strip trailing comment and whitespace
    size_t c = s.find(L" ;");
    if (c != std::wstring::npos) s.erase(c);
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    return s;
}

int Ini::GetInt(const wchar_t* section, const wchar_t* key, int def) const {
    std::wstring s = GetStr(section, key, L"");
    if (s.empty()) return def;
    return (int)wcstol(s.c_str(), nullptr, 0);
}

double Ini::GetFloat(const wchar_t* section, const wchar_t* key, double def) const {
    std::wstring s = GetStr(section, key, L"");
    if (s.empty()) return def;
    return wcstod(s.c_str(), nullptr);
}

void Ini::SetStr(const wchar_t* section, const wchar_t* key, const std::wstring& value) const {
    WritePrivateProfileStringW(section, key, value.c_str(), path_.c_str());
}

void Ini::SetInt(const wchar_t* section, const wchar_t* key, int value) const {
    SetStr(section, key, std::to_wstring(value));
}

void Ini::SetFloat(const wchar_t* section, const wchar_t* key, double value) const {
    wchar_t buf[64];
    swprintf(buf, 64, L"%.4g", value);
    SetStr(section, key, buf);
}

namespace gamereg {

static const wchar_t* kKey = L"Software\\Refinery\\hardman\\Config";

bool GetInt(const wchar_t* name, int& out) {
    DWORD v = 0, cb = sizeof(v), type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_DWORD, &type, &v, &cb) != ERROR_SUCCESS) return false;
    out = (int)v;
    return true;
}

int GetIntOr(const wchar_t* name, int def) {
    int v;
    return GetInt(name, v) ? v : def;
}

bool GetStr(const wchar_t* name, std::wstring& out) {
    wchar_t buf[1024];
    DWORD cb = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_SZ, nullptr, buf, &cb) != ERROR_SUCCESS) return false;
    out = buf;
    return true;
}

bool SetInt(const wchar_t* name, int value) {
    DWORD v = (DWORD)value;
    return RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_DWORD, &v, sizeof(v)) == ERROR_SUCCESS;
}

bool SetStr(const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_SZ, value.c_str(),
                           (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

}  // namespace gamereg

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

}  // namespace hw
