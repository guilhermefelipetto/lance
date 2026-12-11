#pragma once
// Windows side: Win32 + COM + D3D11 headers on top of the shared core.
#include <windows.h>
#include <wrl/client.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include "core/common.h"

using Microsoft::WRL::ComPtr;

std::string narrow(const std::wstring& w);
std::wstring widen(const std::string& s);
