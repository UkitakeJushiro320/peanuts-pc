#include "platform.hpp"
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <memory>

namespace pc {
using Microsoft::WRL::ComPtr;
HRESULT play(HANDLE stop, const Mixer& mix) {
    if (!stop || !mix) return E_INVALIDARG;
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> output;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(devices.GetAddressOf()));
    if (FAILED(hr)) return hr;
    hr = devices->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr)) return hr;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(client.GetAddressOf()));
    if (FAILED(hr)) return hr;
    WAVEFORMATEX* raw = nullptr;
    hr = client->GetMixFormat(&raw);
    if (FAILED(hr)) return hr;
    std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> format(raw, CoTaskMemFree);
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 500000, 0, raw, nullptr);
    if (FAILED(hr)) return hr;
    UINT32 capacity;
    hr = client->GetBufferSize(&capacity);
    if (FAILED(hr)) return hr;
    hr = client->GetService(IID_PPV_ARGS(output.GetAddressOf()));
    if (FAILED(hr)) return hr;
    for (bool started = false;;) {
        UINT32 padding;
        hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) return hr;
        const auto frames = capacity - padding;
        if (frames) {
            BYTE* buffer;
            hr = output->GetBuffer(frames, &buffer);
            if (FAILED(hr)) return hr;
            try {
                mix(*format, std::span<BYTE>(buffer, size_t(frames) * raw->nBlockAlign));
            } catch (...) {
                output->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT);
                return E_FAIL;
            }
            hr = output->ReleaseBuffer(frames, 0);
            if (FAILED(hr)) return hr;
        }
        if (!started) {
            hr = client->Start();
            if (FAILED(hr)) return hr;
            started = true;
        }
        DWORD result = WaitForSingleObject(stop, 5);
        if (result == WAIT_OBJECT_0) return client->Stop();
        if (result != WAIT_TIMEOUT) return HRESULT_FROM_WIN32(GetLastError());
    }
}
}
