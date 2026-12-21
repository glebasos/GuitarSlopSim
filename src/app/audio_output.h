#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmsystem.h>
#include <avrt.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace pg::audio {

enum class DriverMode : int {
    Standard = 0,        // WASAPI Shared (compatible with VB-Audio Virtual Cable, VoiceMeeter, speakers)
    WasapiExclusive = 1  // WASAPI Exclusive (low-latency direct hardware access)
};

inline const char* driverModeName(DriverMode m) {
    switch (m) {
    case DriverMode::Standard:        return "Standard (WASAPI Shared)";
    case DriverMode::WasapiExclusive: return "WASAPI Exclusive";
    default:                          return "Standard (WASAPI Shared)";
    }
}

enum class ChannelMode : int {
    StereoPair = 0, // Routes L/R to (channelStart, channelStart + 1)
    Mono       = 1  // Routes 0.5*(L+R) to channelStart
};

struct ChannelRouteOption {
    ChannelMode mode = ChannelMode::StereoPair;
    int startChannel = 0; // 0-based
    std::string label;    // e.g. "1/2 (stereo)", "3/4 (stereo)", "1 (mono)"
};

inline std::vector<ChannelRouteOption> buildChannelOptions(int deviceChannels) {
    const int ch = std::max(1, deviceChannels);
    std::vector<ChannelRouteOption> opts;
    if (ch >= 2) {
        for (int c = 0; c + 1 < ch; c += 2) {
            ChannelRouteOption o{};
            o.mode = ChannelMode::StereoPair;
            o.startChannel = c;
            o.label = std::to_string(c + 1) + "/" + std::to_string(c + 2) + " (stereo)";
            opts.push_back(std::move(o));
        }
    }
    for (int c = 0; c < ch; ++c) {
        ChannelRouteOption o{};
        o.mode = ChannelMode::Mono;
        o.startChannel = c;
        o.label = std::to_string(c + 1) + " (mono)";
        opts.push_back(std::move(o));
    }
    return opts;
}

inline int findChannelOptionIndex(const std::vector<ChannelRouteOption>& opts, ChannelMode mode, int startCh) {
    for (size_t i = 0; i < opts.size(); ++i) {
        if (opts[i].mode == mode && opts[i].startChannel == startCh) return static_cast<int>(i);
    }
    return 0;
}

constexpr std::array<int, 5> kBufferSizes = {128, 256, 512, 1024, 2048};

inline int sanitizeBufferSize(int n) {
    for (int v : kBufferSizes) {
        if (v == n) return v;
    }
    return 1024;
}

struct AudioDeviceInfo {
    std::wstring id;       // Empty = Windows Default Playback Device
    std::wstring name;     // Friendly display name
    int mixChannels = 2;
    int mixSampleRate = 48000;
    bool isDefault = false;
};

struct MidiDeviceInfo {
    int deviceIndex = -1;  // -1 = None
    std::wstring name;
};

struct AudioSettings {
    DriverMode driverMode = DriverMode::Standard;
    std::wstring deviceId;     // Empty = Default Output
    std::wstring deviceName;   // Cached friendly name for fallback matching
    ChannelMode channelMode = ChannelMode::StereoPair;
    int channelStart = 0;      // 0-based channel index
    int bufferSizeSamples = 1024;
    std::wstring midiDeviceName; // Empty = Auto / First available; L"__NONE__" = Disabled
};

struct AudioRuntimeStatus {
    bool active = false;
    bool usedFallback = false;
    std::wstring activeDeviceName;
    int sampleRate = 48000;
    int channels = 2;
    int bufferFrames = 0;
    DriverMode driverMode = DriverMode::Standard;
    std::wstring message;
};

// ---- UTF-8 / UTF-16 helpers ----
inline std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(std::max(0, n)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// ---- Settings persistence (%APPDATA%\PhysicalGuitar\audio_settings.ini) ----
inline std::filesystem::path defaultSettingsPath() {
    PWSTR appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        std::filesystem::path p(appData);
        CoTaskMemFree(appData);
        return p / L"PhysicalGuitar" / L"audio_settings.ini";
    }
    if (appData) CoTaskMemFree(appData);
    return std::filesystem::path(L"audio_settings.ini");
}

inline bool saveAudioSettings(const AudioSettings& s, const std::filesystem::path& path = defaultSettingsPath()) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << "driver_mode=" << static_cast<int>(s.driverMode) << "\n";
    f << "device_id=" << toUtf8(s.deviceId) << "\n";
    f << "device_name=" << toUtf8(s.deviceName) << "\n";
    f << "channel_mode=" << static_cast<int>(s.channelMode) << "\n";
    f << "channel_start=" << s.channelStart << "\n";
    f << "buffer_size=" << sanitizeBufferSize(s.bufferSizeSamples) << "\n";
    f << "midi_device=" << toUtf8(s.midiDeviceName) << "\n";
    return f.good();
}

inline AudioSettings loadAudioSettings(const std::filesystem::path& path = defaultSettingsPath()) {
    AudioSettings s{};
    std::ifstream f(path, std::ios::binary);
    if (!f) return s;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        try {
            if (key == "driver_mode") {
                const int m = std::stoi(val);
                s.driverMode = (m == static_cast<int>(DriverMode::WasapiExclusive))
                                   ? DriverMode::WasapiExclusive
                                   : DriverMode::Standard;
            } else if (key == "device_id") {
                s.deviceId = fromUtf8(val);
            } else if (key == "device_name") {
                s.deviceName = fromUtf8(val);
            } else if (key == "channel_mode") {
                const int cm = std::stoi(val);
                s.channelMode = (cm == static_cast<int>(ChannelMode::Mono))
                                    ? ChannelMode::Mono
                                    : ChannelMode::StereoPair;
            } else if (key == "channel_start") {
                s.channelStart = std::max(0, std::stoi(val));
            } else if (key == "buffer_size") {
                s.bufferSizeSamples = sanitizeBufferSize(std::stoi(val));
            } else if (key == "midi_device") {
                s.midiDeviceName = fromUtf8(val);
            }
        } catch (...) {
            // Ignore malformed numeric values
        }
    }
    return s;
}

// ---- Sample format conversion & channel routing ----
enum class SampleFormat : uint8_t {
    Float32,
    Int16,
    Int24, // packed, 3 bytes per sample
    Int32
};

inline SampleFormat pcmFormat(int containerBits) {
    return containerBits == 32 ? SampleFormat::Int32 : containerBits == 24 ? SampleFormat::Int24 : SampleFormat::Int16;
}

inline SampleFormat detectSampleFormat(const WAVEFORMATEX* pwfx) {
    if (!pwfx) return SampleFormat::Float32;
    if (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return SampleFormat::Float32;
    if (pwfx->wFormatTag == WAVE_FORMAT_PCM) {
        return pcmFormat(pwfx->wBitsPerSample);
    }
    if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pwfx->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pwfx);
        if (ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) return SampleFormat::Float32;
        if (ext->SubFormat == KSDATAFORMAT_SUBTYPE_PCM) {
            return pcmFormat(pwfx->wBitsPerSample);
        }
    }
    return SampleFormat::Float32;
}

inline void writeRoutedFrame(void* buffer,
                             uint32_t frameIdx,
                             int nChannels,
                             SampleFormat fmt,
                             ChannelMode chMode,
                             int chStart,
                             float sL,
                             float sR) {
    if (nChannels <= 0 || !buffer) return;
    sL = std::clamp(sL, -1.0f, 1.0f);
    sR = std::clamp(sR, -1.0f, 1.0f);

    const int c0 = (chStart >= 0 && chStart < nChannels) ? chStart : 0;
    const int c1 = (c0 + 1 < nChannels) ? (c0 + 1) : c0;
    const float mono = 0.5f * (sL + sR);

    auto sampleForChannel = [&](int c) -> float {
        if (chMode == ChannelMode::Mono) {
            return (c == c0) ? mono : 0.0f;
        }
        if (nChannels == 1) return mono;
        if (c == c0) return sL;
        if (c == c1) return sR;
        return 0.0f;
    };

    if (fmt == SampleFormat::Float32) {
        float* out = reinterpret_cast<float*>(buffer) + static_cast<size_t>(frameIdx) * static_cast<size_t>(nChannels);
        for (int c = 0; c < nChannels; ++c) out[c] = sampleForChannel(c);
    } else if (fmt == SampleFormat::Int32) {
        int32_t* out = reinterpret_cast<int32_t*>(buffer) + static_cast<size_t>(frameIdx) * static_cast<size_t>(nChannels);
        for (int c = 0; c < nChannels; ++c) {
            const double scaled = std::clamp(static_cast<double>(sampleForChannel(c)) * 2147483647.0,
                                             -2147483647.0, 2147483647.0);
            out[c] = static_cast<int32_t>(scaled);
        }
    } else if (fmt == SampleFormat::Int24) {
        uint8_t* out = reinterpret_cast<uint8_t*>(buffer) + static_cast<size_t>(frameIdx) * static_cast<size_t>(nChannels) * 3;
        for (int c = 0; c < nChannels; ++c) {
            const int32_t v = static_cast<int32_t>(std::lround(static_cast<double>(sampleForChannel(c)) * 8388607.0));
            out[3 * c] = static_cast<uint8_t>(v & 0xFF);
            out[3 * c + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
            out[3 * c + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        }
    } else {
        int16_t* out = reinterpret_cast<int16_t*>(buffer) + static_cast<size_t>(frameIdx) * static_cast<size_t>(nChannels);
        for (int c = 0; c < nChannels; ++c) {
            out[c] = static_cast<int16_t>(std::clamp(sampleForChannel(c) * 32767.0f, -32767.0f, 32767.0f));
        }
    }
}

// ---- WASAPI Device Enumeration ----
inline std::wstring readDeviceFriendlyName(IMMDevice* pDev) {
    if (!pDev) return L"Unknown Device";
    IPropertyStore* pProps = nullptr;
    if (FAILED(pDev->OpenPropertyStore(STGM_READ, &pProps)) || !pProps) return L"Unknown Device";
    PROPVARIANT varName;
    PropVariantInit(&varName);
    std::wstring name = L"Unknown Device";
    if (SUCCEEDED(pProps->GetValue(PKEY_Device_FriendlyName, &varName)) &&
        varName.vt == VT_LPWSTR && varName.pwszVal) {
        name = varName.pwszVal;
    }
    PropVariantClear(&varName);
    pProps->Release();
    return name;
}

inline void queryDeviceMixFormat(IMMDevice* pDev, int& outChannels, int& outSampleRate) {
    outChannels = 2;
    outSampleRate = 48000;
    if (!pDev) return;
    IAudioClient* pClient = nullptr;
    if (SUCCEEDED(pDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&pClient))) && pClient) {
        WAVEFORMATEX* pwfx = nullptr;
        if (SUCCEEDED(pClient->GetMixFormat(&pwfx)) && pwfx) {
            outChannels = std::max<int>(1, pwfx->nChannels);
            outSampleRate = std::max<int>(8000, static_cast<int>(pwfx->nSamplesPerSec));
            CoTaskMemFree(pwfx);
        }
        pClient->Release();
    }
}

inline std::vector<AudioDeviceInfo> enumerateAudioOutputDevices() {
    std::vector<AudioDeviceInfo> result;

    // Ensure COM is initialized on calling thread (safe if already initialized)
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool didInit = SUCCEEDED(coHr);

    IMMDeviceEnumerator* pEnum = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&pEnum));
    if (FAILED(hr) || !pEnum) {
        if (didInit) CoUninitialize();
        AudioDeviceInfo def{};
        def.name = L"Default Output";
        def.isDefault = true;
        result.push_back(std::move(def));
        return result;
    }

    // Query default render endpoint
    std::wstring defaultId;
    std::wstring defaultName = L"System Default";
    int defCh = 2, defSr = 48000;
    {
        IMMDevice* pDef = nullptr;
        if (SUCCEEDED(pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDef)) && pDef) {
            LPWSTR wid = nullptr;
            if (SUCCEEDED(pDef->GetId(&wid)) && wid) {
                defaultId = wid;
                CoTaskMemFree(wid);
            }
            defaultName = readDeviceFriendlyName(pDef);
            queryDeviceMixFormat(pDef, defCh, defSr);
            pDef->Release();
        }
    }

    AudioDeviceInfo defEntry{};
    defEntry.id.clear(); // empty means follow system default
    defEntry.name = L"Default (" + defaultName + L")";
    defEntry.mixChannels = defCh;
    defEntry.mixSampleRate = defSr;
    defEntry.isDefault = true;
    result.push_back(std::move(defEntry));

    // Enumerate all active render endpoints (includes speakers, USB interfaces, VB-Audio Virtual Cable, VoiceMeeter, etc.)
    IMMDeviceCollection* pCol = nullptr;
    if (SUCCEEDED(pEnum->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &pCol)) && pCol) {
        UINT count = 0;
        pCol->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IMMDevice* pDev = nullptr;
            if (FAILED(pCol->Item(i, &pDev)) || !pDev) continue;
            LPWSTR wid = nullptr;
            std::wstring id;
            if (SUCCEEDED(pDev->GetId(&wid)) && wid) {
                id = wid;
                CoTaskMemFree(wid);
            }
            AudioDeviceInfo info{};
            info.id = id;
            info.name = readDeviceFriendlyName(pDev);
            queryDeviceMixFormat(pDev, info.mixChannels, info.mixSampleRate);
            info.isDefault = (!defaultId.empty() && id == defaultId);
            result.push_back(std::move(info));
            pDev->Release();
        }
        pCol->Release();
    }

    pEnum->Release();
    if (didInit) CoUninitialize();
    return result;
}

inline std::vector<MidiDeviceInfo> enumerateMidiInputDevices() {
    std::vector<MidiDeviceInfo> list;
    list.push_back(MidiDeviceInfo{-1, L"- None -"});
    const UINT n = midiInGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            list.push_back(MidiDeviceInfo{static_cast<int>(i), caps.szPname});
        }
    }
    return list;
}

// ---- Test Tone Generator ("Check" button) ----
class TestChime {
public:
    void trigger(double sampleRate) {
        sr_ = std::max(8000.0, sampleRate);
        phase_ = 0.0;
        samplesLeft_ = static_cast<int>(sr_ * 0.40);
        totalSamples_ = samplesLeft_;
    }

    bool active() const { return samplesLeft_ > 0; }

    void nextSample(float& outL, float& outR) {
        if (samplesLeft_ <= 0) {
            outL = outR = 0.0f;
            return;
        }
        const double t = static_cast<double>(totalSamples_ - samplesLeft_) / sr_;
        const double env = std::min(1.0, t / 0.006) * std::exp(-t * 8.5);
        // Clean A4 (440 Hz) + A5 (880 Hz) gentle chime
        const double s = 0.35 * env * (0.75 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * t) +
                                       0.25 * std::sin(2.0 * 3.14159265358979323846 * 880.0 * t));
        outL = static_cast<float>(s);
        outR = static_cast<float>(s);
        --samplesLeft_;
    }

private:
    double sr_ = 48000.0;
    double phase_ = 0.0;
    int samplesLeft_ = 0;
    int totalSamples_ = 1;
};

// ---- Shared thread-safe Audio Control State between UI and Audio Thread ----
class AudioController {
public:
    void init(const AudioSettings& initial) {
        std::lock_guard<std::mutex> lk(mu_);
        settings_ = initial;
        gen_.fetch_add(1, std::memory_order_release);
    }

    AudioSettings getSettings() const {
        std::lock_guard<std::mutex> lk(mu_);
        return settings_;
    }

    void applySettings(const AudioSettings& s, bool persist = true) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            settings_ = s;
            settings_.bufferSizeSamples = sanitizeBufferSize(settings_.bufferSizeSamples);
        }
        if (persist) saveAudioSettings(s);
        gen_.fetch_add(1, std::memory_order_release);
    }

    uint32_t generation() const {
        return gen_.load(std::memory_order_acquire);
    }

    void triggerCheckTone() {
        checkToneReq_.fetch_add(1, std::memory_order_release);
    }

    bool consumeCheckTone(uint32_t& seenCounter) {
        const uint32_t cur = checkToneReq_.load(std::memory_order_acquire);
        if (cur != seenCounter) {
            seenCounter = cur;
            return true;
        }
        return false;
    }

    void publishStatus(const AudioRuntimeStatus& st) {
        std::lock_guard<std::mutex> lk(statusMu_);
        status_ = st;
    }

    AudioRuntimeStatus getStatus() const {
        std::lock_guard<std::mutex> lk(statusMu_);
        return status_;
    }

private:
    mutable std::mutex mu_;
    AudioSettings settings_{};
    std::atomic<uint32_t> gen_{1};
    std::atomic<uint32_t> checkToneReq_{0};

    mutable std::mutex statusMu_;
    AudioRuntimeStatus status_{};
};

// ---- Active WASAPI Output Stream (owned exclusively by the audio thread) ----
struct WasapiStream {
    IMMDevice* pDevice = nullptr;
    IAudioClient* pClient = nullptr;
    IAudioRenderClient* pRender = nullptr;
    WAVEFORMATEX* pwfx = nullptr;

    double sampleRate = 48000.0;
    int channels = 2;
    UINT32 bufferFrames = 0;
    SampleFormat sampleFmt = SampleFormat::Float32;
    std::wstring deviceName;
    DriverMode actualMode = DriverMode::Standard;

    void close() {
        if (pClient) pClient->Stop();
        if (pRender) { pRender->Release(); pRender = nullptr; }
        if (pwfx)    { CoTaskMemFree(pwfx); pwfx = nullptr; }
        if (pClient) { pClient->Release(); pClient = nullptr; }
        if (pDevice) { pDevice->Release(); pDevice = nullptr; }
        bufferFrames = 0;
    }

    ~WasapiStream() { close(); }

    // Resolves IMMDevice from settings (by ID, then friendly name, then default)
    static IMMDevice* resolveDevice(IMMDeviceEnumerator* pEnum,
                                    const std::wstring& deviceId,
                                    const std::wstring& deviceName,
                                    bool& usedFallback) {
        usedFallback = false;
        if (!pEnum) return nullptr;

        if (!deviceId.empty()) {
            IMMDevice* pDev = nullptr;
            if (SUCCEEDED(pEnum->GetDevice(deviceId.c_str(), &pDev)) && pDev) {
                DWORD state = 0;
                if (SUCCEEDED(pDev->GetState(&state)) && state == DEVICE_STATE_ACTIVE) {
                    return pDev;
                }
                pDev->Release();
            }
            // Try matching by friendly name (useful when virtual cable or USB port ID changed)
            if (!deviceName.empty()) {
                IMMDeviceCollection* pCol = nullptr;
                if (SUCCEEDED(pEnum->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &pCol)) && pCol) {
                    UINT count = 0;
                    pCol->GetCount(&count);
                    for (UINT i = 0; i < count; ++i) {
                        IMMDevice* cand = nullptr;
                        if (SUCCEEDED(pCol->Item(i, &cand)) && cand) {
                            if (readDeviceFriendlyName(cand) == deviceName) {
                                pCol->Release();
                                return cand;
                            }
                            cand->Release();
                        }
                    }
                    pCol->Release();
                }
            }
            usedFallback = true;
        }

        IMMDevice* pDef = nullptr;
        if (SUCCEEDED(pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDef)) && pDef) {
            return pDef;
        }
        return nullptr;
    }

    bool open(IMMDeviceEnumerator* pEnum, const AudioSettings& cfg, AudioRuntimeStatus& outStatus) {
        close();
        outStatus = AudioRuntimeStatus{};

        bool fallback = false;
        pDevice = resolveDevice(pEnum, cfg.deviceId, cfg.deviceName, fallback);
        if (!pDevice) {
            outStatus.active = false;
            outStatus.message = L"No active Windows audio output device found.";
            return false;
        }

        deviceName = readDeviceFriendlyName(pDevice);
        HRESULT hr = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(&pClient));
        if (FAILED(hr) || !pClient) {
            close();
            outStatus.active = false;
            outStatus.message = L"Failed to activate audio device: " + deviceName;
            return false;
        }

        hr = pClient->GetMixFormat(&pwfx);
        if (FAILED(hr) || !pwfx) {
            close();
            outStatus.active = false;
            outStatus.message = L"Failed to query mix format for: " + deviceName;
            return false;
        }

        const int reqSamples = sanitizeBufferSize(cfg.bufferSizeSamples);
        const REFERENCE_TIME hnsBufDur = static_cast<REFERENCE_TIME>(
            (static_cast<double>(reqSamples) / std::max<DWORD>(8000, pwfx->nSamplesPerSec)) * 10000000.0);

        actualMode = cfg.driverMode;
        bool initialized = false;

        if (cfg.driverMode == DriverMode::WasapiExclusive) {
            WAVEFORMATEX* pClosest = nullptr;
            WAVEFORMATEX* pUseFmt = pwfx;
            WAVEFORMATEX pcm16{};
            HRESULT sup = pClient->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, pwfx, nullptr);
            if (sup != S_OK) {
                // Fallback exclusive format: 16-bit PCM stereo at device mix sample rate
                pcm16.wFormatTag = WAVE_FORMAT_PCM;
                pcm16.nChannels = std::min<WORD>(pwfx->nChannels, 2);
                pcm16.nSamplesPerSec = pwfx->nSamplesPerSec;
                pcm16.wBitsPerSample = 16;
                pcm16.nBlockAlign = pcm16.nChannels * (pcm16.wBitsPerSample / 8);
                pcm16.nAvgBytesPerSec = pcm16.nSamplesPerSec * pcm16.nBlockAlign;
                pcm16.cbSize = 0;
                if (pClient->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &pcm16, nullptr) == S_OK) {
                    pUseFmt = &pcm16;
                }
            }
            if (pClosest) CoTaskMemFree(pClosest);

            REFERENCE_TIME minPeriod = 0, defPeriod = 0;
            pClient->GetDevicePeriod(&defPeriod, &minPeriod);
            const REFERENCE_TIME exclDur = std::max(hnsBufDur, minPeriod > 0 ? minPeriod : defPeriod);

            hr = pClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, exclDur, exclDur, pUseFmt, nullptr);
            if (SUCCEEDED(hr)) {
                if (pUseFmt == &pcm16) {
                    // Replace pwfx fields we inspect
                    pwfx->wFormatTag = pcm16.wFormatTag;
                    pwfx->nChannels = pcm16.nChannels;
                    pwfx->nSamplesPerSec = pcm16.nSamplesPerSec;
                    pwfx->wBitsPerSample = pcm16.wBitsPerSample;
                    pwfx->nBlockAlign = pcm16.nBlockAlign;
                    pwfx->nAvgBytesPerSec = pcm16.nAvgBytesPerSec;
                    pwfx->cbSize = 0;
                }
                initialized = true;
            } else {
                // Fall back cleanly to Shared mode so the user never loses sound
                fallback = true;
                actualMode = DriverMode::Standard;
                pClient->Release();
                pClient = nullptr;
                hr = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(&pClient));
                if (FAILED(hr) || !pClient) {
                    close();
                    outStatus.active = false;
                    outStatus.message = L"Exclusive mode failed and could not re-open device.";
                    return false;
                }
            }
        }

        if (!initialized) {
            // Shared mode: honor requested buffer duration (minimum 10ms or device default period)
            REFERENCE_TIME defPeriod = 0, minPeriod = 0;
            pClient->GetDevicePeriod(&defPeriod, &minPeriod);
            const REFERENCE_TIME sharedDur = std::max(hnsBufDur, defPeriod);
            hr = pClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, sharedDur, 0, pwfx, nullptr);
            if (FAILED(hr)) {
                close();
                outStatus.active = false;
                outStatus.message = L"WASAPI Initialize failed for: " + deviceName;
                return false;
            }
        }

        hr = pClient->GetBufferSize(&bufferFrames);
        if (FAILED(hr) || bufferFrames == 0) {
            close();
            outStatus.active = false;
            outStatus.message = L"Failed to query WASAPI buffer size.";
            return false;
        }

        hr = pClient->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&pRender));
        if (FAILED(hr) || !pRender) {
            close();
            outStatus.active = false;
            outStatus.message = L"Failed to acquire IAudioRenderClient.";
            return false;
        }

        sampleRate = static_cast<double>(pwfx->nSamplesPerSec);
        channels = std::max<int>(1, pwfx->nChannels);
        sampleFmt = detectSampleFormat(pwfx);

        hr = pClient->Start();
        if (FAILED(hr)) {
            close();
            outStatus.active = false;
            outStatus.message = L"Failed to start audio stream on: " + deviceName;
            return false;
        }

        outStatus.active = true;
        outStatus.usedFallback = fallback;
        outStatus.activeDeviceName = deviceName;
        outStatus.sampleRate = static_cast<int>(pwfx->nSamplesPerSec);
        outStatus.channels = channels;
        outStatus.bufferFrames = static_cast<int>(bufferFrames);
        outStatus.driverMode = actualMode;
        if (fallback && cfg.driverMode == DriverMode::WasapiExclusive) {
            outStatus.message = L"Exclusive mode unavailable on this device; fell back to Standard (Shared).";
        } else if (fallback) {
            outStatus.message = L"Saved device unavailable; using Default (" + deviceName + L").";
        } else {
            outStatus.message = L"Active";
        }
        return true;
    }
};

} // namespace pg::audio
