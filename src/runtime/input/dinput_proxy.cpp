// dinput8.dll exports. In the game, DirectInput objects are wrapped so synthetic input
// (debug script, controller mapping) can be merged into what the game reads; elsewhere
// every call goes straight to the system dinput8.dll.
#include <windows.h>
#include <dinput.h>
#include <cstring>

#include "input/inject.h"
#include "input/pad.h"
#include "input/script.h"
#include "boot/window.h"
#include "runtime.h"

namespace hw {

static HMODULE s_sys = nullptr;

static FARPROC SysProc(const char* name) {
    if (!s_sys) s_sys = SystemDll(L"dinput8.dll");
    return s_sys ? GetProcAddress(s_sys, name) : nullptr;
}

enum class DevKind { Keyboard, Mouse, Other };

static const char* KindName(DevKind k) {
    return k == DevKind::Keyboard ? "keyboard" : k == DevKind::Mouse ? "mouse" : "controller";
}

// ---------------------------------------------------------------------------------------
class DeviceWrap final : public IDirectInputDevice8A {
public:
    DeviceWrap(IDirectInputDevice8A* real, DevKind kind) : real_(real), kind_(kind) {}

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectInputDevice8A || riid == IID_IDirectInputDevice7A ||
            riid == IID_IDirectInputDevice2A || riid == IID_IDirectInputDeviceA) {
            *out = this;
            AddRef();
            return S_OK;
        }
        return real_->QueryInterface(riid, out);
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) {
            real_->Release();
            delete this;
        }
        return r;
    }

    // IDirectInputDevice8A
    STDMETHODIMP GetCapabilities(LPDIDEVCAPS caps) override { return real_->GetCapabilities(caps); }
    STDMETHODIMP EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKA cb, LPVOID ref, DWORD flags) override {
        return real_->EnumObjects(cb, ref, flags);
    }
    STDMETHODIMP GetProperty(REFGUID prop, LPDIPROPHEADER ph) override { return real_->GetProperty(prop, ph); }
    STDMETHODIMP SetProperty(REFGUID prop, LPCDIPROPHEADER ph) override {
        if (&prop == &DIPROP_BUFFERSIZE && ph)
            LOGI("dinput %s: buffer size %u", KindName(kind_), (unsigned)((const DIPROPDWORD*)ph)->dwData);
        else if (&prop == &DIPROP_AXISMODE && ph)
            LOGI("dinput %s: axis mode %s", KindName(kind_), ((const DIPROPDWORD*)ph)->dwData == DIPROPAXISMODE_REL ? "relative" : "absolute");
        else if (&prop == &DIPROP_RANGE && ph)
            LOGI("dinput %s: range obj=%u how=%u [%d..%d]", KindName(kind_), (unsigned)ph->dwObj, (unsigned)ph->dwHow,
                 (int)((const DIPROPRANGE*)ph)->lMin, (int)((const DIPROPRANGE*)ph)->lMax);
        else if (&prop == &DIPROP_DEADZONE && ph)
            LOGI("dinput %s: deadzone obj=%u how=%u %u", KindName(kind_), (unsigned)ph->dwObj, (unsigned)ph->dwHow,
                 (unsigned)((const DIPROPDWORD*)ph)->dwData);
        else
            LOGI("dinput %s: SetProperty %u", KindName(kind_), (unsigned)(UINT_PTR)&prop);
        return real_->SetProperty(prop, ph);
    }
    STDMETHODIMP Acquire() override {
        HRESULT hr = real_->Acquire();
        if (FAILED(hr) && inject::Active()) return DI_OK;
        return hr;
    }
    STDMETHODIMP Unacquire() override { return real_->Unacquire(); }

    STDMETHODIMP GetDeviceState(DWORD cb, LPVOID data) override {
        HRESULT hr = real_->GetDeviceState(cb, data);
        if (!states_++) LOGI("dinput %s: first GetDeviceState(%u) -> %08X", KindName(kind_), (unsigned)cb, (unsigned)hr);
        if (kind_ == DevKind::Keyboard) pad::Frame();
        if (!data) return hr;
        if (FAILED(hr)) {
            if (!inject::Active()) return hr;   // the game re-acquires the device itself
            memset(data, 0, cb);
            hr = DI_OK;
        }
        if (kind_ == DevKind::Keyboard && cb >= 256) {
            inject::MergeKeyState((BYTE*)data);
        } else if (kind_ == DevKind::Mouse && cb >= sizeof(DIMOUSESTATE)) {
            inject::MouseUsesEvents(false);
            auto* m = (DIMOUSESTATE*)data;
            LONG dx, dy;
            inject::TakeMouseDelta(dx, dy);
            m->lX += dx;
            m->lY += dy;
            BYTE b = inject::MouseButtons();
            for (int i = 0; i < 4; ++i)
                if (b & (1 << i)) m->rgbButtons[i] |= 0x80;
        }
        return hr;
    }

    STDMETHODIMP GetDeviceData(DWORD cbObj, LPDIDEVICEOBJECTDATA rg, LPDWORD inOut, DWORD flags) override {
        DWORD capacity = inOut ? *inOut : 0;
        HRESULT hr = real_->GetDeviceData(cbObj, rg, inOut, flags);
        if (!datas_++)
            LOGI("dinput %s: first GetDeviceData(cb=%u, cap=%u, flags=%u) -> %08X", KindName(kind_), (unsigned)cbObj,
                 (unsigned)capacity, (unsigned)flags, (unsigned)hr);
        if (kind_ == DevKind::Keyboard) pad::Frame();
        if (!inOut) return hr;
        if (FAILED(hr)) {
            if (!inject::Active()) return hr;
            *inOut = 0;
            hr = DI_OK;
        }
        if (!rg || (flags & DIGDD_PEEK)) return hr;
        DWORD n = *inOut;
        auto put = [&](DWORD ofs, DWORD value) {
            auto* e = (DIDEVICEOBJECTDATA*)((BYTE*)rg + (size_t)n * cbObj);
            memset(e, 0, cbObj);
            e->dwOfs = ofs;
            e->dwData = value;
            e->dwTimeStamp = GetTickCount();
            e->dwSequence = ++seq_;
            ++n;
        };
        if (kind_ == DevKind::Keyboard) {
            inject::KeyEvent ev;
            while (n < capacity && inject::PopKeyEvent(ev)) put(ev.scan, ev.down ? 0x80 : 0);
        } else if (kind_ == DevKind::Mouse) {
            inject::MouseUsesEvents(true);
            inject::MouseEvent ev;
            while (n < capacity && inject::PopMouseEvent(ev)) put((DWORD)ev.ofs, (DWORD)ev.data);
        }
        *inOut = n;
        return hr;
    }

    STDMETHODIMP SetDataFormat(LPCDIDATAFORMAT df) override {
        if (df)
            LOGI("dinput %s: data format size=%u objs=%u flags=%u", KindName(kind_), (unsigned)df->dwDataSize,
                 (unsigned)df->dwNumObjs, (unsigned)df->dwFlags);
        return real_->SetDataFormat(df);
    }
    STDMETHODIMP SetEventNotification(HANDLE h) override { return real_->SetEventNotification(h); }
    STDMETHODIMP SetCooperativeLevel(HWND hwnd, DWORD flags) override {
        LOGI("dinput %s: cooperative level hwnd=%p flags=%X (%s %s)", KindName(kind_), (void*)hwnd, (unsigned)flags,
             (flags & DISCL_EXCLUSIVE) ? "exclusive" : "nonexclusive", (flags & DISCL_FOREGROUND) ? "foreground" : "background");
        window::Attach(hwnd);
        return real_->SetCooperativeLevel(hwnd, flags);
    }
    STDMETHODIMP GetObjectInfo(LPDIDEVICEOBJECTINSTANCEA a, DWORD b, DWORD c) override { return real_->GetObjectInfo(a, b, c); }
    STDMETHODIMP GetDeviceInfo(LPDIDEVICEINSTANCEA a) override { return real_->GetDeviceInfo(a); }
    STDMETHODIMP RunControlPanel(HWND a, DWORD b) override { return real_->RunControlPanel(a, b); }
    STDMETHODIMP Initialize(HINSTANCE a, DWORD b, REFGUID c) override { return real_->Initialize(a, b, c); }
    STDMETHODIMP CreateEffect(REFGUID a, LPCDIEFFECT b, LPDIRECTINPUTEFFECT* c, LPUNKNOWN d) override {
        LOGI("dinput %s: CreateEffect", KindName(kind_));
        return real_->CreateEffect(a, b, c, d);
    }
    STDMETHODIMP EnumEffects(LPDIENUMEFFECTSCALLBACKA a, LPVOID b, DWORD c) override { return real_->EnumEffects(a, b, c); }
    STDMETHODIMP GetEffectInfo(LPDIEFFECTINFOA a, REFGUID b) override { return real_->GetEffectInfo(a, b); }
    STDMETHODIMP GetForceFeedbackState(LPDWORD a) override { return real_->GetForceFeedbackState(a); }
    STDMETHODIMP SendForceFeedbackCommand(DWORD a) override { return real_->SendForceFeedbackCommand(a); }
    STDMETHODIMP EnumCreatedEffectObjects(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK a, LPVOID b, DWORD c) override {
        return real_->EnumCreatedEffectObjects(a, b, c);
    }
    STDMETHODIMP Escape(LPDIEFFESCAPE a) override { return real_->Escape(a); }
    STDMETHODIMP Poll() override {
        HRESULT hr = real_->Poll();
        if (FAILED(hr) && inject::Active()) return DI_OK;
        return hr;
    }
    STDMETHODIMP SendDeviceData(DWORD a, LPCDIDEVICEOBJECTDATA b, LPDWORD c, DWORD d) override {
        return real_->SendDeviceData(a, b, c, d);
    }
    STDMETHODIMP EnumEffectsInFile(LPCSTR a, LPDIENUMEFFECTSINFILECALLBACK b, LPVOID c, DWORD d) override {
        return real_->EnumEffectsInFile(a, b, c, d);
    }
    STDMETHODIMP WriteEffectToFile(LPCSTR a, DWORD b, LPDIFILEEFFECT c, DWORD d) override {
        return real_->WriteEffectToFile(a, b, c, d);
    }
    STDMETHODIMP BuildActionMap(LPDIACTIONFORMATA a, LPCSTR b, DWORD c) override { return real_->BuildActionMap(a, b, c); }
    STDMETHODIMP SetActionMap(LPDIACTIONFORMATA a, LPCSTR b, DWORD c) override { return real_->SetActionMap(a, b, c); }
    STDMETHODIMP GetImageInfo(LPDIDEVICEIMAGEINFOHEADERA a) override { return real_->GetImageInfo(a); }

private:
    LONG ref_ = 1;
    IDirectInputDevice8A* real_;
    DevKind kind_;
    DWORD seq_ = 0x40000000;
    unsigned states_ = 0, datas_ = 0;
};

// ---------------------------------------------------------------------------------------
class DInputWrap final : public IDirectInput8A {
public:
    explicit DInputWrap(IDirectInput8A* real) : real_(real) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectInput8A) {
            *out = this;
            AddRef();
            return S_OK;
        }
        return real_->QueryInterface(riid, out);
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) {
            real_->Release();
            delete this;
        }
        return r;
    }

    STDMETHODIMP CreateDevice(REFGUID guid, LPDIRECTINPUTDEVICE8A* out, LPUNKNOWN outer) override {
        if (guid == pad::kVirtualInstanceGuid) {
            if (!out) return E_POINTER;
            *out = pad::CreateVirtualDevice();
            LOGI("dinput: the game opened the controller's virtual joystick");
            return DI_OK;
        }
        IDirectInputDevice8A* dev = nullptr;
        HRESULT hr = real_->CreateDevice(guid, &dev, outer);
        DevKind kind = guid == GUID_SysKeyboard ? DevKind::Keyboard : guid == GUID_SysMouse ? DevKind::Mouse : DevKind::Other;
        LOGI("dinput: CreateDevice(%s) -> %08X", KindName(kind), (unsigned)hr);
        if (FAILED(hr)) return hr;
        *out = new DeviceWrap(dev, kind);
        script::StartOnce();
        return hr;
    }

    struct EnumCtx {
        LPDIENUMDEVICESCALLBACKA cb;
        LPVOID ref;
    };
    static BOOL CALLBACK EnumThunk(LPCDIDEVICEINSTANCEA inst, LPVOID ref) {
        auto* ctx = (EnumCtx*)ref;
        bool hide = pad::Enabled() && pad::IsXInputProduct(inst->guidProduct);
        LOGI("dinput: enumerated device '%s' / '%s' type=%08X%s", inst->tszInstanceName, inst->tszProductName, (unsigned)inst->dwDevType,
             hide ? " (an XInput controller: hidden, the runtime handles it)" : "");
        if (hide) return DIENUM_CONTINUE;
        return ctx->cb(inst, ctx->ref);
    }
    STDMETHODIMP EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKA cb, LPVOID ref, DWORD flags) override {
        LOGI("dinput: EnumDevices(type=%u, flags=%X)", (unsigned)type, (unsigned)flags);
        // The controller's virtual joystick comes first: the game uses the first game controller it is shown.
        if (cb && pad::Enabled() && (type == DI8DEVCLASS_ALL || type == DI8DEVCLASS_GAMECTRL || type == DI8DEVTYPE_JOYSTICK)) {
            DIDEVICEINSTANCEA inst;
            inst.dwSize = sizeof(inst);
            pad::FillInstance(&inst);
            if (cb(&inst, ref) == DIENUM_STOP) return DI_OK;
        }
        EnumCtx ctx{cb, ref};
        return real_->EnumDevices(type, EnumThunk, &ctx, flags);
    }
    STDMETHODIMP GetDeviceStatus(REFGUID g) override { return real_->GetDeviceStatus(g); }
    STDMETHODIMP RunControlPanel(HWND a, DWORD b) override { return real_->RunControlPanel(a, b); }
    STDMETHODIMP Initialize(HINSTANCE a, DWORD b) override { return real_->Initialize(a, b); }
    STDMETHODIMP FindDevice(REFGUID a, LPCSTR b, LPGUID c) override { return real_->FindDevice(a, b, c); }
    STDMETHODIMP EnumDevicesBySemantics(LPCSTR a, LPDIACTIONFORMATA b, LPDIENUMDEVICESBYSEMANTICSCBA c, LPVOID d, DWORD e) override {
        return real_->EnumDevicesBySemantics(a, b, c, d, e);
    }
    STDMETHODIMP ConfigureDevices(LPDICONFIGUREDEVICESCALLBACK a, LPDICONFIGUREDEVICESPARAMSA b, DWORD c, LPVOID d) override {
        return real_->ConfigureDevices(a, b, c, d);
    }

private:
    LONG ref_ = 1;
    IDirectInput8A* real_;
};

}  // namespace hw

// ---- exports ------------------------------------------------------------------------------
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD version, REFIID riid, LPVOID* out, LPUNKNOWN outer) {
    using Fn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    Fn real = (Fn)hw::SysProc("DirectInput8Create");
    if (!real) return E_FAIL;
    HRESULT hr = real(inst, version, riid, out, outer);
    if (SUCCEEDED(hr) && hw::g_rt.isGame && out && *out && riid == IID_IDirectInput8A) {
        LOGI("dinput: DirectInput8Create wrapped");
        *out = new hw::DInputWrap((IDirectInput8A*)*out);
    }
    return hr;
}

extern "C" HRESULT WINAPI DllCanUnloadNow() {
    using Fn = HRESULT(WINAPI*)();
    Fn real = (Fn)hw::SysProc("DllCanUnloadNow");
    return real ? real() : S_FALSE;
}

extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* out) {
    using Fn = HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*);
    Fn real = (Fn)hw::SysProc("DllGetClassObject");
    return real ? real(clsid, riid, out) : CLASS_E_CLASSNOTAVAILABLE;
}

extern "C" HRESULT WINAPI DllRegisterServer() {
    using Fn = HRESULT(WINAPI*)();
    Fn real = (Fn)hw::SysProc("DllRegisterServer");
    return real ? real() : E_FAIL;
}

extern "C" HRESULT WINAPI DllUnregisterServer() {
    using Fn = HRESULT(WINAPI*)();
    Fn real = (Fn)hw::SysProc("DllUnregisterServer");
    return real ? real() : E_FAIL;
}

extern "C" LPCDIDATAFORMAT WINAPI GetdfDIJoystick() {
    using Fn = LPCDIDATAFORMAT(WINAPI*)();
    Fn real = (Fn)hw::SysProc("GetdfDIJoystick");
    return real ? real() : nullptr;
}
