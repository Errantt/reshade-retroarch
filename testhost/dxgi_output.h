#pragma once
// Declaring a DXGI swap chain's output as SDR, HDR10 or scRGB, shared by the Direct3D 11
// and 12 backends of the test host.

#include "backend.h"

#include <dxgi1_4.h>

// Tells Windows what the swap chain's pixels mean: HDR10 when `hdr10` is set, scRGB for
// rgba16f, else SDR. If Windows refuses (HDR is off, or the display has none): with
// `mark_hdr`, notes it on the swap chain in the place where ReShade keeps it (HDR mods
// write it there too), so the add-on treats the output as HDR; otherwise returns false
// and sets `unsupported`.
inline bool declare_output(IDXGISwapChain *swap, Format f, bool hdr10, bool mark_hdr, std::string &error,
                           bool &unsupported)
{
    const DXGI_COLOR_SPACE_TYPE space = hdr10                  ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                        : f == Format::rgba16f ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                               : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    IDXGISwapChain3 *swap3 = nullptr;
    HRESULT hr = swap->QueryInterface(IID_PPV_ARGS(&swap3));
    if (SUCCEEDED(hr))
    {
        hr = swap3->SetColorSpace1(space);
        swap3->Release();
    }
    if (FAILED(hr) && !mark_hdr)
    {
        error = std::string(hdr10 ? "HDR10" : f == Format::rgba16f ? "scRGB" : "SDR") + " colour space not available";
        unsupported = true;
        return false;
    }
    if (mark_hdr)
    {
        // {018B57E4-1493-4953-ADF2-DE6D99CC05E5}
        static const GUID kColorSpace = {0x18b57e4, 0x1493, 0x4953, {0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x5, 0xe5}};
        swap->SetPrivateData(kColorSpace, sizeof(space), &space);
    }
    return true;
}
