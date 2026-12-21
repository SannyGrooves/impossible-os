#!/usr/bin/env python3
"""Generate the private-name Windows import library and header from abi/tiers.json. Stdlib only."""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import tiers as tiers_mod

TIERS = Path(__file__).resolve().parents[1] / "abi" / "tiers.json"
PREFIX = "im$"

_GPU_RESOLVED_CATALOG = {
    ("d3d11.dll", "D3D11CreateDevice"): (
        "typedef IM_D3D_HRESULT (IM_D3D_CALL *PFN_im_D3D11CreateDevice)(\n"
        "    IM_IDXGIAdapter *pAdapter,\n"
        "    uint32_t DriverType,\n"
        "    IM_D3D_HMODULE Software,\n"
        "    uint32_t Flags,\n"
        "    const uint32_t *pFeatureLevels,\n"
        "    uint32_t FeatureLevels,\n"
        "    uint32_t SDKVersion,\n"
        "    IM_ID3D11Device **ppDevice,\n"
        "    uint32_t *pFeatureLevel,\n"
        "    IM_ID3D11DeviceContext **ppImmediateContext);"
    ),
    ("dxgi.dll", "CreateDXGIFactory1"): (
        "typedef IM_D3D_HRESULT (IM_D3D_CALL *PFN_im_CreateDXGIFactory1)(\n"
        "    const IM_D3D_GUID *riid,\n"
        "    void **ppFactory);"
    ),
}

# Authoritative COM interface catalog: IID + exact vtable slot index -> (ret_type, params, arg_names).
_D3D_INTERFACE_CATALOG = {
    "ID3D11BlendState": {
        "iid": "0x75b68faau, 0x347du, 0x4159u, {0x8fu, 0x45u, 0xa0u, 0x64u, 0x0fu, 0x01u, 0xcdu, 0x9au}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11BlendState *This", ""),
        },
    },
    "ID3D11Buffer": {
        "iid": "0x48570b85u, 0xd1eeu, 0x4fcdu, {0xa2u, 0x50u, 0xebu, 0x35u, 0x07u, 0x22u, 0xb0u, 0x37u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11Buffer *This", ""),
        },
    },
    "ID3D11Device": {
        "iid": "0xdb6f6ddbu, 0xac77u, 0x4e88u, {0x82u, 0x53u, 0x81u, 0x9du, 0xf9u, 0xbbu, 0xf1u, 0x40u}",
        "slots": {
            0: ("QueryInterface", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const IM_D3D_GUID *riid, void **ppvObject", "riid, ppvObject"),
            2: ("Release", "uint32_t", "IM_ID3D11Device *This", ""),
            3: ("CreateBuffer", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const IM_D3D11_BUFFER_DESC *pDesc, const IM_D3D11_SUBRESOURCE_DATA *pInitialData, IM_ID3D11Buffer **ppBuffer", "pDesc, pInitialData, ppBuffer"),
            5: ("CreateTexture2D", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const IM_D3D11_TEXTURE2D_DESC *pDesc, const IM_D3D11_SUBRESOURCE_DATA *pInitialData, IM_ID3D11Texture2D **ppTexture2D", "pDesc, pInitialData, ppTexture2D"),
            7: ("CreateShaderResourceView", "IM_D3D_HRESULT", "IM_ID3D11Device *This, IM_ID3D11Resource *pResource, const IM_D3D11_SHADER_RESOURCE_VIEW_DESC *pDesc, IM_ID3D11ShaderResourceView **ppSRView", "pResource, pDesc, ppSRView"),
            9: ("CreateRenderTargetView", "IM_D3D_HRESULT", "IM_ID3D11Device *This, IM_ID3D11Resource *pResource, const IM_D3D11_RENDER_TARGET_VIEW_DESC *pDesc, IM_ID3D11RenderTargetView **ppRTView", "pResource, pDesc, ppRTView"),
            11: ("CreateInputLayout", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const IM_D3D11_INPUT_ELEMENT_DESC *pInputElementDescs, uint32_t NumElements, const void *pShaderBytecodeWithInputSignature, size_t BytecodeLength, IM_ID3D11InputLayout **ppInputLayout", "pInputElementDescs, NumElements, pShaderBytecodeWithInputSignature, BytecodeLength, ppInputLayout"),
            12: ("CreateVertexShader", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const void *pShaderBytecode, size_t BytecodeLength, IM_ID3D11ClassLinkage *pClassLinkage, IM_ID3D11VertexShader **ppVertexShader", "pShaderBytecode, BytecodeLength, pClassLinkage, ppVertexShader"),
            15: ("CreatePixelShader", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const void *pShaderBytecode, size_t BytecodeLength, IM_ID3D11ClassLinkage *pClassLinkage, IM_ID3D11PixelShader **ppPixelShader", "pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader"),
            20: ("CreateBlendState", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const IM_D3D11_BLEND_DESC *pBlendStateDesc, IM_ID3D11BlendState **ppBlendState", "pBlendStateDesc, ppBlendState"),
            22: ("CreateRasterizerState", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const IM_D3D11_RASTERIZER_DESC *pRasterizerDesc, IM_ID3D11RasterizerState **ppRasterizerState", "pRasterizerDesc, ppRasterizerState"),
            23: ("CreateSamplerState", "IM_D3D_HRESULT", "IM_ID3D11Device *This, const IM_D3D11_SAMPLER_DESC *pSamplerDesc, IM_ID3D11SamplerState **ppSamplerState", "pSamplerDesc, ppSamplerState"),
            39: ("GetDeviceRemovedReason", "IM_D3D_HRESULT", "IM_ID3D11Device *This", ""),
        },
    },
    "ID3D11DeviceContext": {
        "iid": "0xc0bfa96cu, 0xe089u, 0x44fbu, {0x8eu, 0xafu, 0x26u, 0xf8u, 0x79u, 0x61u, 0x90u, 0xdau}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11DeviceContext *This", ""),
            7: ("VSSetConstantBuffers", "void", "IM_ID3D11DeviceContext *This, uint32_t StartSlot, uint32_t NumBuffers, IM_ID3D11Buffer *const *ppConstantBuffers", "StartSlot, NumBuffers, ppConstantBuffers"),
            8: ("PSSetShaderResources", "void", "IM_ID3D11DeviceContext *This, uint32_t StartSlot, uint32_t NumViews, IM_ID3D11ShaderResourceView *const *ppShaderResourceViews", "StartSlot, NumViews, ppShaderResourceViews"),
            9: ("PSSetShader", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11PixelShader *pPixelShader, IM_ID3D11ClassInstance *const *ppClassInstances, uint32_t NumClassInstances", "pPixelShader, ppClassInstances, NumClassInstances"),
            10: ("PSSetSamplers", "void", "IM_ID3D11DeviceContext *This, uint32_t StartSlot, uint32_t NumSamplers, IM_ID3D11SamplerState *const *ppSamplers", "StartSlot, NumSamplers, ppSamplers"),
            11: ("VSSetShader", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11VertexShader *pVertexShader, IM_ID3D11ClassInstance *const *ppClassInstances, uint32_t NumClassInstances", "pVertexShader, ppClassInstances, NumClassInstances"),
            12: ("DrawIndexed", "void", "IM_ID3D11DeviceContext *This, uint32_t IndexCount, uint32_t StartIndexLocation, int32_t BaseVertexLocation", "IndexCount, StartIndexLocation, BaseVertexLocation"),
            14: ("Map", "IM_D3D_HRESULT", "IM_ID3D11DeviceContext *This, IM_ID3D11Resource *pResource, uint32_t Subresource, uint32_t MapType, uint32_t MapFlags, IM_D3D11_MAPPED_SUBRESOURCE *pMappedResource", "pResource, Subresource, MapType, MapFlags, pMappedResource"),
            15: ("Unmap", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11Resource *pResource, uint32_t Subresource", "pResource, Subresource"),
            16: ("PSSetConstantBuffers", "void", "IM_ID3D11DeviceContext *This, uint32_t StartSlot, uint32_t NumBuffers, IM_ID3D11Buffer *const *ppConstantBuffers", "StartSlot, NumBuffers, ppConstantBuffers"),
            17: ("IASetInputLayout", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11InputLayout *pInputLayout", "pInputLayout"),
            18: ("IASetVertexBuffers", "void", "IM_ID3D11DeviceContext *This, uint32_t StartSlot, uint32_t NumBuffers, IM_ID3D11Buffer *const *ppVertexBuffers, const uint32_t *pStrides, const uint32_t *pOffsets", "StartSlot, NumBuffers, ppVertexBuffers, pStrides, pOffsets"),
            19: ("IASetIndexBuffer", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11Buffer *pIndexBuffer, uint32_t Format, uint32_t Offset", "pIndexBuffer, Format, Offset"),
            24: ("IASetPrimitiveTopology", "void", "IM_ID3D11DeviceContext *This, uint32_t Topology", "Topology"),
            33: ("OMSetRenderTargets", "void", "IM_ID3D11DeviceContext *This, uint32_t NumViews, IM_ID3D11RenderTargetView *const *ppRenderTargetViews, IM_ID3D11DepthStencilView *pDepthStencilView", "NumViews, ppRenderTargetViews, pDepthStencilView"),
            35: ("OMSetBlendState", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11BlendState *pBlendState, const float BlendFactor[4], uint32_t SampleMask", "pBlendState, BlendFactor, SampleMask"),
            43: ("RSSetState", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11RasterizerState *pRasterizerState", "pRasterizerState"),
            44: ("RSSetViewports", "void", "IM_ID3D11DeviceContext *This, uint32_t NumViewports, const IM_D3D11_VIEWPORT *pViewports", "NumViewports, pViewports"),
            45: ("RSSetScissorRects", "void", "IM_ID3D11DeviceContext *This, uint32_t NumRects, const IM_D3D_RECT *pRects", "NumRects, pRects"),
            47: ("CopyResource", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11Resource *pDstResource, IM_ID3D11Resource *pSrcResource", "pDstResource, pSrcResource"),
            48: ("UpdateSubresource", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11Resource *pDstResource, uint32_t DstSubresource, const IM_D3D11_BOX *pDstBox, const void *pSrcData, uint32_t SrcRowPitch, uint32_t SrcDepthPitch", "pDstResource, DstSubresource, pDstBox, pSrcData, SrcRowPitch, SrcDepthPitch"),
            50: ("ClearRenderTargetView", "void", "IM_ID3D11DeviceContext *This, IM_ID3D11RenderTargetView *pRenderTargetView, const float ColorRGBA[4]", "pRenderTargetView, ColorRGBA"),
            110: ("ClearState", "void", "IM_ID3D11DeviceContext *This", ""),
        },
    },
    "ID3D11InputLayout": {
        "iid": "0xe4819ddcu, 0x4cf0u, 0x4025u, {0xbdu, 0x26u, 0x5du, 0xe8u, 0x2au, 0x3eu, 0x07u, 0xb7u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11InputLayout *This", ""),
        },
    },
    "ID3D11PixelShader": {
        "iid": "0xea82e40du, 0x51dcu, 0x4f33u, {0x93u, 0xd4u, 0xdbu, 0x7cu, 0x91u, 0x25u, 0xaeu, 0x8cu}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11PixelShader *This", ""),
        },
    },
    "ID3D11RasterizerState": {
        "iid": "0x9bb4ab81u, 0xab1au, 0x4d8fu, {0xb5u, 0x06u, 0xfcu, 0x04u, 0x20u, 0x0bu, 0x6eu, 0xe7u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11RasterizerState *This", ""),
        },
    },
    "ID3D11RenderTargetView": {
        "iid": "0xdfdba067u, 0x0b8du, 0x4865u, {0x87u, 0x5bu, 0xd7u, 0xb4u, 0x51u, 0x6cu, 0xc1u, 0x64u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11RenderTargetView *This", ""),
        },
    },
    "ID3D11SamplerState": {
        "iid": "0xda6fea51u, 0x564cu, 0x4487u, {0x98u, 0x10u, 0xf0u, 0xd0u, 0xf9u, 0xb4u, 0xe3u, 0xa5u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11SamplerState *This", ""),
        },
    },
    "ID3D11ShaderResourceView": {
        "iid": "0xb0e06fe0u, 0x8192u, 0x4e1au, {0xb1u, 0xcau, 0x36u, 0xd7u, 0x41u, 0x47u, 0x10u, 0xb2u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11ShaderResourceView *This", ""),
        },
    },
    "ID3D11Texture2D": {
        "iid": "0x6f15aaf2u, 0xd208u, 0x4e89u, {0x9au, 0xb4u, 0x48u, 0x95u, 0x35u, 0xd3u, 0x4fu, 0x9cu}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11Texture2D *This", ""),
        },
    },
    "ID3D11VertexShader": {
        "iid": "0x3b301d64u, 0xd678u, 0x4289u, {0x88u, 0x97u, 0x22u, 0xf8u, 0x92u, 0x8bu, 0x72u, 0xf3u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_ID3D11VertexShader *This", ""),
        },
    },
    "IDXGIAdapter": {
        "iid": "0x2411e7e1u, 0x12acu, 0x4ccfu, {0xbdu, 0x14u, 0x97u, 0x98u, 0xe8u, 0x53u, 0x4du, 0xc0u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_IDXGIAdapter *This", ""),
            6: ("GetParent", "IM_D3D_HRESULT", "IM_IDXGIAdapter *This, const IM_D3D_GUID *riid, void **parent", "riid, parent"),
        },
    },
    "IDXGIDevice": {
        "iid": "0x54ec77fau, 0x1377u, 0x44e6u, {0x8cu, 0x32u, 0x88u, 0xfdu, 0x5fu, 0x44u, 0xc8u, 0x4cu}",
        "slots": {
            2: ("Release", "uint32_t", "IM_IDXGIDevice *This", ""),
            7: ("GetAdapter", "IM_D3D_HRESULT", "IM_IDXGIDevice *This, IM_IDXGIAdapter **adapter", "adapter"),
        },
    },
    "IDXGIFactory2": {
        "iid": "0x50c83a1cu, 0xe072u, 0x4c48u, {0x87u, 0xb0u, 0x36u, 0x30u, 0xfau, 0x36u, 0xa6u, 0xd0u}",
        "slots": {
            2: ("Release", "uint32_t", "IM_IDXGIFactory2 *This", ""),
            8: ("MakeWindowAssociation", "IM_D3D_HRESULT", "IM_IDXGIFactory2 *This, IM_D3D_HWND window, uint32_t flags", "window, flags"),
            15: ("CreateSwapChainForHwnd", "IM_D3D_HRESULT", "IM_IDXGIFactory2 *This, IM_IUnknown *pDevice, IM_D3D_HWND hWnd, const IM_DXGI_SWAP_CHAIN_DESC1 *pDesc, const IM_DXGI_SWAP_CHAIN_FULLSCREEN_DESC *pFullscreenDesc, IM_IDXGIOutput *pRestrictToOutput, IM_IDXGISwapChain1 **ppSwapChain", "pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain"),
        },
    },
    "IDXGISwapChain1": {
        "iid": "0x790a45f7u, 0x0d42u, 0x4876u, {0x98u, 0x3au, 0x0au, 0x55u, 0xcfu, 0xe6u, 0xf4u, 0xaau}",
        "slots": {
            2: ("Release", "uint32_t", "IM_IDXGISwapChain1 *This", ""),
            8: ("Present", "IM_D3D_HRESULT", "IM_IDXGISwapChain1 *This, uint32_t sync_interval, uint32_t flags", "sync_interval, flags"),
            9: ("GetBuffer", "IM_D3D_HRESULT", "IM_IDXGISwapChain1 *This, uint32_t buffer_idx, const IM_D3D_GUID *riid, void **surface", "buffer_idx, riid, surface"),
            13: ("ResizeBuffers", "IM_D3D_HRESULT", "IM_IDXGISwapChain1 *This, uint32_t buffer_count, uint32_t width, uint32_t height, uint32_t format, uint32_t flags", "buffer_count, width, height, format, flags"),
        },
    },
}

_D3D_HEADER_PREAMBLE = """\
/* Generated by tools/gen_imports.py from abi/tiers.json. Do not edit. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) || defined(__MINGW32__)
#define IM_D3D_CALL __stdcall
#else
#define IM_D3D_CALL
#endif

typedef int32_t IM_D3D_HRESULT;
typedef int32_t IM_D3D_BOOL;
typedef void *IM_D3D_HWND;
typedef void *IM_D3D_HMODULE;

typedef struct IM_D3D_GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
} IM_D3D_GUID;

typedef struct IM_D3D_RECT {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} IM_D3D_RECT;

#define IM_D3D_S_OK ((IM_D3D_HRESULT)0)
#define IM_D3D_FAILED(hr) ((IM_D3D_HRESULT)(hr) < 0)
#define IM_D3D_SUCCEEDED(hr) ((IM_D3D_HRESULT)(hr) >= 0)

#define IM_DXGI_ERROR_DEVICE_REMOVED ((IM_D3D_HRESULT)0x887A0005u)
#define IM_DXGI_ERROR_DEVICE_RESET ((IM_D3D_HRESULT)0x887A0007u)
#define IM_DXGI_ERROR_UNSUPPORTED ((IM_D3D_HRESULT)0x887A0004u)

#define IM_D3D11_SDK_VERSION 7u
#define IM_D3D_DRIVER_TYPE_HARDWARE 1u
#define IM_D3D_DRIVER_TYPE_WARP 5u
#define IM_D3D_FEATURE_LEVEL_11_0 0xb000u

#define IM_DXGI_FORMAT_UNKNOWN 0u
#define IM_DXGI_FORMAT_R32G32B32A32_FLOAT 2u
#define IM_DXGI_FORMAT_R32G32_FLOAT 16u
#define IM_DXGI_FORMAT_R8G8B8A8_UNORM 28u
#define IM_DXGI_FORMAT_R16_UINT 57u
#define IM_DXGI_FORMAT_R32_UINT 42u
#define IM_DXGI_FORMAT_B8G8R8A8_UNORM 87u

#define IM_DXGI_USAGE_RENDER_TARGET_OUTPUT 0x00000020u
#define IM_DXGI_SCALING_STRETCH 0u
#define IM_DXGI_SCALING_NONE 1u
#define IM_DXGI_SWAP_EFFECT_DISCARD 0u
#define IM_DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL 3u
#define IM_DXGI_SWAP_EFFECT_FLIP_DISCARD 4u
#define IM_DXGI_ALPHA_MODE_UNSPECIFIED 0u
#define IM_DXGI_ALPHA_MODE_IGNORE 3u
#define IM_DXGI_MWA_NO_ALT_ENTER 2u

#define IM_D3D11_USAGE_DEFAULT 0u
#define IM_D3D11_USAGE_IMMUTABLE 1u
#define IM_D3D11_USAGE_DYNAMIC 2u
#define IM_D3D11_USAGE_STAGING 3u

#define IM_D3D11_BIND_VERTEX_BUFFER 0x1u
#define IM_D3D11_BIND_INDEX_BUFFER 0x2u
#define IM_D3D11_BIND_CONSTANT_BUFFER 0x4u
#define IM_D3D11_BIND_SHADER_RESOURCE 0x8u
#define IM_D3D11_BIND_RENDER_TARGET 0x20u

#define IM_D3D11_CPU_ACCESS_WRITE 0x10000u
#define IM_D3D11_CPU_ACCESS_READ 0x20000u

#define IM_D3D11_MAP_READ 1u
#define IM_D3D11_MAP_WRITE 2u
#define IM_D3D11_MAP_READ_WRITE 3u
#define IM_D3D11_MAP_WRITE_DISCARD 4u

#define IM_D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST 4u
#define IM_D3D11_INPUT_PER_VERTEX_DATA 0u
#define IM_D3D11_SRV_DIMENSION_TEXTURE2D 4u
#define IM_D3D11_RTV_DIMENSION_TEXTURE2D 4u

#define IM_D3D11_BLEND_ZERO 1u
#define IM_D3D11_BLEND_ONE 2u
#define IM_D3D11_BLEND_SRC_ALPHA 5u
#define IM_D3D11_BLEND_INV_SRC_ALPHA 6u
#define IM_D3D11_BLEND_OP_ADD 1u
#define IM_D3D11_COLOR_WRITE_ENABLE_ALL 0x0fu

#define IM_D3D11_FILL_SOLID 3u
#define IM_D3D11_CULL_NONE 1u
#define IM_D3D11_CULL_BACK 3u

#define IM_D3D11_FILTER_MIN_MAG_MIP_POINT 0u
#define IM_D3D11_FILTER_MIN_MAG_MIP_LINEAR 0x15u
#define IM_D3D11_TEXTURE_ADDRESS_WRAP 1u
#define IM_D3D11_TEXTURE_ADDRESS_CLAMP 3u
#define IM_D3D11_COMPARISON_NEVER 1u
#define IM_D3D11_COMPARISON_ALWAYS 8u

typedef struct IM_DXGI_SAMPLE_DESC {
    uint32_t Count;
    uint32_t Quality;
} IM_DXGI_SAMPLE_DESC;

typedef struct IM_DXGI_RATIONAL {
    uint32_t Numerator;
    uint32_t Denominator;
} IM_DXGI_RATIONAL;

typedef struct IM_DXGI_SWAP_CHAIN_DESC1 {
    uint32_t Width;
    uint32_t Height;
    uint32_t Format;
    IM_D3D_BOOL Stereo;
    IM_DXGI_SAMPLE_DESC SampleDesc;
    uint32_t BufferUsage;
    uint32_t BufferCount;
    uint32_t Scaling;
    uint32_t SwapEffect;
    uint32_t AlphaMode;
    uint32_t Flags;
} IM_DXGI_SWAP_CHAIN_DESC1;

typedef struct IM_DXGI_SWAP_CHAIN_FULLSCREEN_DESC {
    IM_DXGI_RATIONAL RefreshRate;
    uint32_t ScanlineOrdering;
    uint32_t Scaling;
    IM_D3D_BOOL Windowed;
} IM_DXGI_SWAP_CHAIN_FULLSCREEN_DESC;

typedef struct IM_D3D11_BUFFER_DESC {
    uint32_t ByteWidth;
    uint32_t Usage;
    uint32_t BindFlags;
    uint32_t CPUAccessFlags;
    uint32_t MiscFlags;
    uint32_t StructureByteStride;
} IM_D3D11_BUFFER_DESC;

typedef struct IM_D3D11_SUBRESOURCE_DATA {
    const void *pSysMem;
    uint32_t SysMemPitch;
    uint32_t SysMemSlicePitch;
} IM_D3D11_SUBRESOURCE_DATA;

typedef struct IM_D3D11_MAPPED_SUBRESOURCE {
    void *pData;
    uint32_t RowPitch;
    uint32_t DepthPitch;
} IM_D3D11_MAPPED_SUBRESOURCE;

typedef struct IM_D3D11_TEXTURE2D_DESC {
    uint32_t Width;
    uint32_t Height;
    uint32_t MipLevels;
    uint32_t ArraySize;
    uint32_t Format;
    IM_DXGI_SAMPLE_DESC SampleDesc;
    uint32_t Usage;
    uint32_t BindFlags;
    uint32_t CPUAccessFlags;
    uint32_t MiscFlags;
} IM_D3D11_TEXTURE2D_DESC;

typedef struct IM_D3D11_TEX2D_SRV {
    uint32_t MostDetailedMip;
    uint32_t MipLevels;
} IM_D3D11_TEX2D_SRV;

typedef struct IM_D3D11_SHADER_RESOURCE_VIEW_DESC {
    uint32_t Format;
    uint32_t ViewDimension;
    union {
        IM_D3D11_TEX2D_SRV Texture2D;
        uint32_t _raw[4];
    };
} IM_D3D11_SHADER_RESOURCE_VIEW_DESC;

typedef struct IM_D3D11_TEX2D_RTV {
    uint32_t MipSlice;
} IM_D3D11_TEX2D_RTV;

typedef struct IM_D3D11_RENDER_TARGET_VIEW_DESC {
    uint32_t Format;
    uint32_t ViewDimension;
    union {
        IM_D3D11_TEX2D_RTV Texture2D;
        uint32_t _raw[3];
    };
} IM_D3D11_RENDER_TARGET_VIEW_DESC;

typedef struct IM_D3D11_INPUT_ELEMENT_DESC {
    const char *SemanticName;
    uint32_t SemanticIndex;
    uint32_t Format;
    uint32_t InputSlot;
    uint32_t AlignedByteOffset;
    uint32_t InputSlotClass;
    uint32_t InstanceDataStepRate;
} IM_D3D11_INPUT_ELEMENT_DESC;

typedef struct IM_D3D11_RENDER_TARGET_BLEND_DESC {
    IM_D3D_BOOL BlendEnable;
    uint32_t SrcBlend;
    uint32_t DestBlend;
    uint32_t BlendOp;
    uint32_t SrcBlendAlpha;
    uint32_t DestBlendAlpha;
    uint32_t BlendOpAlpha;
    uint8_t RenderTargetWriteMask;
} IM_D3D11_RENDER_TARGET_BLEND_DESC;

typedef struct IM_D3D11_BLEND_DESC {
    IM_D3D_BOOL AlphaToCoverageEnable;
    IM_D3D_BOOL IndependentBlendEnable;
    IM_D3D11_RENDER_TARGET_BLEND_DESC RenderTarget[8];
} IM_D3D11_BLEND_DESC;

typedef struct IM_D3D11_RASTERIZER_DESC {
    uint32_t FillMode;
    uint32_t CullMode;
    IM_D3D_BOOL FrontCounterClockwise;
    int32_t DepthBias;
    float DepthBiasClamp;
    float SlopeScaledDepthBias;
    IM_D3D_BOOL DepthClipEnable;
    IM_D3D_BOOL ScissorEnable;
    IM_D3D_BOOL MultisampleEnable;
    IM_D3D_BOOL AntialiasedLineEnable;
} IM_D3D11_RASTERIZER_DESC;

typedef struct IM_D3D11_SAMPLER_DESC {
    uint32_t Filter;
    uint32_t AddressU;
    uint32_t AddressV;
    uint32_t AddressW;
    float MipLODBias;
    uint32_t MaxAnisotropy;
    uint32_t ComparisonFunc;
    float BorderColor[4];
    float MinLOD;
    float MaxLOD;
} IM_D3D11_SAMPLER_DESC;

typedef struct IM_D3D11_VIEWPORT {
    float TopLeftX;
    float TopLeftY;
    float Width;
    float Height;
    float MinDepth;
    float MaxDepth;
} IM_D3D11_VIEWPORT;

typedef struct IM_D3D11_BOX {
    uint32_t left;
    uint32_t top;
    uint32_t front;
    uint32_t right;
    uint32_t bottom;
    uint32_t back;
} IM_D3D11_BOX;

typedef struct IM_IUnknown IM_IUnknown;
typedef struct IM_ID3D11Resource IM_ID3D11Resource;
typedef struct IM_ID3D11ClassLinkage IM_ID3D11ClassLinkage;
typedef struct IM_ID3D11ClassInstance IM_ID3D11ClassInstance;
typedef struct IM_ID3D11DepthStencilView IM_ID3D11DepthStencilView;
typedef struct IM_IDXGIOutput IM_IDXGIOutput;
"""


class GenImportsError(ValueError):
    """Raised when abi/tiers.json cannot be lowered to a conflict-free private import library."""


def collect_functions(path=TIERS):
    """Return {dll_lower: [sorted function names]} across all tiers, rejecting conflicting DLL owners."""
    doc = tiers_mod.load(path)
    owner = {}
    by_dll = {}
    for tier in doc["tiers"]:
        for dll, names in tier["functions"].items():
            dll_key = dll.lower()
            bucket = by_dll.setdefault(dll_key, set())
            for name in names:
                prev = owner.get(name)
                if prev is not None and prev != dll_key:
                    raise GenImportsError(
                        f"conflicting DLL owners for function {name!r}: {prev} and {dll_key}"
                    )
                owner[name] = dll_key
                bucket.add(name)
    return {dll: sorted(names) for dll, names in sorted(by_dll.items()) if names}


def render_header(by_dll):
    """Render im_private.h mapping each listed Windows function name to im$<Name>."""
    all_names = sorted({name for names in by_dll.values() for name in names})
    lines = [
        "/* Generated by tools/gen_imports.py from abi/tiers.json. Do not edit. */",
        "#pragma once",
        "",
    ]
    for name in all_names:
        lines.append(f"#define {name} {PREFIX}{name}")
    lines.append("")
    return "\n".join(lines)


def render_def(dll, names):
    """Render a module-definition file exporting im$<Name>==<Name> for one DLL."""
    lines = [f"LIBRARY {dll}", "EXPORTS"]
    for name in sorted(names):
        lines.append(f"{PREFIX}{name}=={name}")
    lines.append("")
    return "\n".join(lines)


def _atomic_write_bytes(path, data):
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.is_file() and target.read_bytes() == data:
        os.utime(target, None)
        return
    fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.", dir=target.parent)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
        os.replace(tmp_name, target)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def collect_gpu_contract(path=TIERS):
    """Return (by_iface, resolved_pairs) from the GPU tier's own methods and resolved records."""
    doc = tiers_mod.load(path)
    gpu_tiers = [t for t in doc["tiers"] if t.get("name") == "GPU" or "shaders" in t or t.get("methods")]
    if len(gpu_tiers) != 1:
        raise GenImportsError(f"expected exactly one GPU tier in {Path(path).name}, found {len(gpu_tiers)}")
    gpu = gpu_tiers[0]
    raw_methods = gpu.get("methods") or {}
    if not raw_methods:
        raise GenImportsError(f"GPU tier {gpu['tier']} declares no COM methods")
    by_iface = {}
    for iface, method_list in sorted(raw_methods.items()):
        if iface not in _D3D_INTERFACE_CATALOG:
            raise GenImportsError(f"unsupported COM interface in abi/tiers.json: {iface!r}")
        known_by_name = {info[0]: (slot, info) for slot, info in _D3D_INTERFACE_CATALOG[iface]["slots"].items()}
        for mname in method_list:
            if mname not in known_by_name:
                raise GenImportsError(f"unsupported COM method {iface}::{mname} in abi/tiers.json")
        by_iface[iface] = sorted(method_list)

    raw_resolved = gpu.get("resolved") or {}
    resolved_pairs = []
    for dll, names in sorted(raw_resolved.items()):
        dll_key = dll.lower()
        for sym in sorted(names):
            pair = (dll_key, sym)
            if pair not in _GPU_RESOLVED_CATALOG:
                raise GenImportsError(
                    f"unsupported GPU resolved export ({dll_key}, {sym}) in tier {gpu['tier']} of {Path(path).name}"
                )
            resolved_pairs.append(pair)
    missing_resolved = sorted(set(_GPU_RESOLVED_CATALOG) - set(resolved_pairs))
    if missing_resolved:
        desc = ", ".join(f"{dll}:{sym}" for dll, sym in missing_resolved)
        raise GenImportsError(
            f"GPU tier {gpu['tier']} in {Path(path).name} is missing required resolved export(s): {desc}"
        )
    return by_iface, resolved_pairs


def render_d3d_header(by_iface, resolved_pairs):
    """Render src/gpu/im_d3d.h declaring only the listed COM methods and resolved GPU entry points."""
    lines = [_D3D_HEADER_PREAMBLE.rstrip("\n"), ""]
    # Always forward-declare every known catalog interface as an opaque struct so removing one
    # interface's last callable method never breaks surviving signatures that take pointers to it.
    for iface in sorted(_D3D_INTERFACE_CATALOG):
        lines.append(f"typedef struct IM_{iface} IM_{iface};")
    for iface in sorted(by_iface):
        lines.append(f"typedef struct IM_{iface}Vtbl IM_{iface}Vtbl;")
    lines.append("")

    for iface in sorted(by_iface):
        iid = _D3D_INTERFACE_CATALOG[iface]["iid"]
        lines.append(f"static const IM_D3D_GUID IM_IID_{iface} = {{ {iid} }};")
    lines.append("")

    for iface in sorted(by_iface):
        wanted = set(by_iface[iface])
        cat_slots = _D3D_INTERFACE_CATALOG[iface]["slots"]
        listed_slots = {slot: info for slot, info in cat_slots.items() if info[0] in wanted}
        max_slot = max(listed_slots)
        lines.append(f"struct IM_{iface}Vtbl {{")
        for slot in range(max_slot + 1):
            if slot in listed_slots:
                mname, ret, params, _ = listed_slots[slot]
                lines.append(f"    {ret} (IM_D3D_CALL *{mname})({params});")
            else:
                lines.append(f"    void *_im_reserved_slot_{slot};")
        lines.append("};")
        lines.append("")
        lines.append(f"struct IM_{iface} {{")
        lines.append(f"    const IM_{iface}Vtbl *lpVtbl;")
        lines.append("};")
        lines.append("")
        for slot in sorted(listed_slots):
            mname, ret, params, arg_names = listed_slots[slot]
            call_args = f"This, {arg_names}" if arg_names else "This"
            lines.append(f"static inline {ret} IM_{iface}_{mname}({params}) {{")
            if ret == "void":
                lines.append(f"    This->lpVtbl->{mname}({call_args});")
            else:
                lines.append(f"    return This->lpVtbl->{mname}({call_args});")
            lines.append("}")
        lines.append("")

    for pair in resolved_pairs:
        lines.append(_GPU_RESOLVED_CATALOG[pair])
        lines.append("")

    return "\n".join(lines).rstrip("\n") + "\n"


def write_d3d_header(by_iface, resolved_pairs, header_path, *, check=False):
    """Write src/gpu/im_d3d.h atomically, or verify it matches without writing when check=True."""
    expected = render_d3d_header(by_iface, resolved_pairs).encode("utf-8")
    target = Path(header_path)
    if check:
        if not target.is_file():
            raise GenImportsError(f"{target} does not exist; run tools/gen_imports.py --d3d-header {target}")
        if target.read_bytes() != expected:
            raise GenImportsError(f"{target} is out of date with abi/tiers.json; run tools/gen_imports.py --d3d-header {target}")
        return
    _atomic_write_bytes(target, expected)


def write_header(by_dll, header_path):
    """Write the generated im_private.h atomically."""
    _atomic_write_bytes(header_path, render_header(by_dll).encode("utf-8"))


def build_import_lib(by_dll, lib_path, *, dlltool, ar, machine="i386:x86-64"):
    """Build one merged deterministic static import archive from all DLL .def files."""
    if not by_dll:
        raise GenImportsError("abi/tiers.json declares no functions to export")
    lib_target = Path(lib_path).resolve()
    lib_target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=lib_target.parent, prefix=".im_win_") as td:
        work = Path(td)
        per_dll_libs = []
        for idx, (dll, names) in enumerate(sorted(by_dll.items())):
            stem = f"{idx:03d}_{dll.replace('.', '_')}"
            def_path = work / f"{stem}.def"
            out_a = work / f"{stem}.a"
            def_path.write_text(render_def(dll, names), encoding="utf-8", newline="\n")
            res = subprocess.run(
                [str(dlltool), "-m", machine, "-d", str(def_path), "-l", str(out_a)],
                capture_output=True, text=True, check=False, timeout=120,
            )
            if res.returncode != 0:
                raise GenImportsError(f"llvm-dlltool failed for {dll}: {res.stderr.strip() or res.stdout.strip()}")
            per_dll_libs.append(out_a)

        merged = work / "libim_win.a"
        mri_lines = [f"CREATE {merged.name}"]
        for item in per_dll_libs:
            mri_lines.append(f"ADDLIB {item.name}")
        mri_lines.extend(["SAVE", "END", ""])
        res_ar = subprocess.run(
            [str(ar), "-M"],
            input="\n".join(mri_lines),
            cwd=work,
            capture_output=True, text=True, check=False, timeout=120,
        )
        if res_ar.returncode != 0:
            raise GenImportsError(f"llvm-ar failed merging import libraries: {res_ar.stderr.strip() or res_ar.stdout.strip()}")
        data = merged.read_bytes()
    _atomic_write_bytes(lib_target, data)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tiers", type=Path, default=TIERS)
    parser.add_argument("--header", type=Path, help="output path for im_private.h")
    parser.add_argument("--lib", type=Path, help="output path for merged private import archive (.a)")
    parser.add_argument("--d3d-header", type=Path, help="output path for generated src/gpu/im_d3d.h")
    parser.add_argument("--check", action="store_true", help="check --d3d-header matches abi/tiers.json without writing")
    parser.add_argument("--dlltool", type=Path, help="path to pinned llvm-dlltool")
    parser.add_argument("--ar", type=Path, help="path to pinned llvm-ar")
    parser.add_argument("--machine", default="i386:x86-64")
    args = parser.parse_args(argv)

    if not args.header and not args.lib and not args.d3d_header:
        parser.error("specify --header, --lib, and/or --d3d-header")
    if args.check and (args.header or args.lib or not args.d3d_header):
        parser.error("--check is read-only and may only be used with --d3d-header (without --header or --lib)")
    try:
        if args.header or args.lib:
            by_dll = collect_functions(args.tiers)
            if args.header:
                write_header(by_dll, args.header)
            if args.lib:
                if not args.dlltool or not args.ar:
                    parser.error("--lib requires --dlltool and --ar")
                build_import_lib(by_dll, args.lib, dlltool=args.dlltool, ar=args.ar, machine=args.machine)
        if args.d3d_header:
            by_iface, resolved_pairs = collect_gpu_contract(args.tiers)
            write_d3d_header(by_iface, resolved_pairs, args.d3d_header, check=args.check)
    except (GenImportsError, tiers_mod.TiersError, OSError) as err:
        print(f"gen_imports: {err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
