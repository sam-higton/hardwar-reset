#pragma once
// hardwar-reset.ini access (runtime settings) and the game's own registry settings.
#include <string>

namespace hw {

class Ini {
public:
    void SetPath(const std::wstring& path) { path_ = path; }
    const std::wstring& Path() const { return path_; }

    std::wstring GetStr(const wchar_t* section, const wchar_t* key, const wchar_t* def = L"") const;
    int GetInt(const wchar_t* section, const wchar_t* key, int def) const;
    double GetFloat(const wchar_t* section, const wchar_t* key, double def) const;
    bool GetBool(const wchar_t* section, const wchar_t* key, bool def) const { return GetInt(section, key, def ? 1 : 0) != 0; }

    void SetStr(const wchar_t* section, const wchar_t* key, const std::wstring& value) const;
    void SetInt(const wchar_t* section, const wchar_t* key, int value) const;
    void SetFloat(const wchar_t* section, const wchar_t* key, double value) const;

private:
    std::wstring path_;
};

// HKCU\Software\Refinery\hardman\Config, the key the original manager and the game use.
namespace gamereg {
// A test run's stand-ins for the registry, so that a test changes nothing of the player's.
// In the runtime: asked first for every number read here (see dllmain.cpp).
void SetTestValues(bool (*lookup)(const wchar_t* name, int& out));
// In the launcher: a settings file whose [testreg] (numbers) and [testreg.text] (texts) sections
// are read before the registry and take everything written. Empty = the registry itself.
void SetTestFile(const std::wstring& ini);
bool GetInt(const wchar_t* name, int& out);
int GetIntOr(const wchar_t* name, int def);
bool GetStr(const wchar_t* name, std::wstring& out);
bool SetInt(const wchar_t* name, int value);
bool SetStr(const wchar_t* name, const std::wstring& value);
}  // namespace gamereg

std::string Narrow(const std::wstring& w);
std::wstring Widen(const std::string& s);

}  // namespace hw
