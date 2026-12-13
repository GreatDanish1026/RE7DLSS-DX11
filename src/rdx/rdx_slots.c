/* rdx (D3D11): vtable slot numbers from the Windows SDK's C interface declarations. */
#define CINTERFACE
#define COBJMACROS
#include <stddef.h>
#include <d3d11_3.h>
#include <dxgi1_2.h>

#include "rdx_slots.h"

#define SLOT(vtbl, m) (int)(offsetof(vtbl, m) / sizeof(void*))

void RdxFillSlots(int* s) {
    s[kDevCreateBuffer] = SLOT(ID3D11DeviceVtbl, CreateBuffer);
    s[kDevCreateTexture1D] = SLOT(ID3D11DeviceVtbl, CreateTexture1D);
    s[kDevCreateTexture2D] = SLOT(ID3D11DeviceVtbl, CreateTexture2D);
    s[kDevCreateTexture3D] = SLOT(ID3D11DeviceVtbl, CreateTexture3D);
    s[kDevCreateShaderResourceView] = SLOT(ID3D11DeviceVtbl, CreateShaderResourceView);
    s[kDevCreateUnorderedAccessView] = SLOT(ID3D11DeviceVtbl, CreateUnorderedAccessView);
    s[kDevCreateRenderTargetView] = SLOT(ID3D11DeviceVtbl, CreateRenderTargetView);
    s[kDevCreateDepthStencilView] = SLOT(ID3D11DeviceVtbl, CreateDepthStencilView);
    s[kDevCreateVertexShader] = SLOT(ID3D11DeviceVtbl, CreateVertexShader);
    s[kDevCreatePixelShader] = SLOT(ID3D11DeviceVtbl, CreatePixelShader);
    s[kDevCreateComputeShader] = SLOT(ID3D11DeviceVtbl, CreateComputeShader);
    s[kDevCreateSamplerState] = SLOT(ID3D11DeviceVtbl, CreateSamplerState);
    s[kDevCreateDeferredContext] = SLOT(ID3D11DeviceVtbl, CreateDeferredContext);
    s[kDevGetImmediateContext] = SLOT(ID3D11DeviceVtbl, GetImmediateContext);
    s[kDevCreateDeferredContext1] = SLOT(ID3D11Device1Vtbl, CreateDeferredContext1);
    s[kDevCreateDeferredContext2] = SLOT(ID3D11Device2Vtbl, CreateDeferredContext2);
    s[kDevCreateTexture2D1] = SLOT(ID3D11Device3Vtbl, CreateTexture2D1);
    s[kDevCreateTexture3D1] = SLOT(ID3D11Device3Vtbl, CreateTexture3D1);
    s[kDevCreateShaderResourceView1] = SLOT(ID3D11Device3Vtbl, CreateShaderResourceView1);
    s[kDevCreateUnorderedAccessView1] = SLOT(ID3D11Device3Vtbl, CreateUnorderedAccessView1);
    s[kDevCreateRenderTargetView1] = SLOT(ID3D11Device3Vtbl, CreateRenderTargetView1);
    s[kDevCreateDeferredContext3] = SLOT(ID3D11Device3Vtbl, CreateDeferredContext3);

    s[kCtxVSSetConstantBuffers] = SLOT(ID3D11DeviceContextVtbl, VSSetConstantBuffers);
    s[kCtxPSSetShaderResources] = SLOT(ID3D11DeviceContextVtbl, PSSetShaderResources);
    s[kCtxPSSetShader] = SLOT(ID3D11DeviceContextVtbl, PSSetShader);
    s[kCtxPSSetSamplers] = SLOT(ID3D11DeviceContextVtbl, PSSetSamplers);
    s[kCtxVSSetShader] = SLOT(ID3D11DeviceContextVtbl, VSSetShader);
    s[kCtxDrawIndexed] = SLOT(ID3D11DeviceContextVtbl, DrawIndexed);
    s[kCtxDraw] = SLOT(ID3D11DeviceContextVtbl, Draw);
    s[kCtxMap] = SLOT(ID3D11DeviceContextVtbl, Map);
    s[kCtxUnmap] = SLOT(ID3D11DeviceContextVtbl, Unmap);
    s[kCtxPSSetConstantBuffers] = SLOT(ID3D11DeviceContextVtbl, PSSetConstantBuffers);
    s[kCtxDrawIndexedInstanced] = SLOT(ID3D11DeviceContextVtbl, DrawIndexedInstanced);
    s[kCtxDrawInstanced] = SLOT(ID3D11DeviceContextVtbl, DrawInstanced);
    s[kCtxVSSetShaderResources] = SLOT(ID3D11DeviceContextVtbl, VSSetShaderResources);
    s[kCtxOMSetRenderTargets] = SLOT(ID3D11DeviceContextVtbl, OMSetRenderTargets);
    s[kCtxOMSetRenderTargetsAndUnorderedAccessViews] = SLOT(ID3D11DeviceContextVtbl, OMSetRenderTargetsAndUnorderedAccessViews);
    s[kCtxDrawAuto] = SLOT(ID3D11DeviceContextVtbl, DrawAuto);
    s[kCtxDrawIndexedInstancedIndirect] = SLOT(ID3D11DeviceContextVtbl, DrawIndexedInstancedIndirect);
    s[kCtxDrawInstancedIndirect] = SLOT(ID3D11DeviceContextVtbl, DrawInstancedIndirect);
    s[kCtxDispatch] = SLOT(ID3D11DeviceContextVtbl, Dispatch);
    s[kCtxDispatchIndirect] = SLOT(ID3D11DeviceContextVtbl, DispatchIndirect);
    s[kCtxRSSetViewports] = SLOT(ID3D11DeviceContextVtbl, RSSetViewports);
    s[kCtxRSSetScissorRects] = SLOT(ID3D11DeviceContextVtbl, RSSetScissorRects);
    s[kCtxCopySubresourceRegion] = SLOT(ID3D11DeviceContextVtbl, CopySubresourceRegion);
    s[kCtxCopyResource] = SLOT(ID3D11DeviceContextVtbl, CopyResource);
    s[kCtxUpdateSubresource] = SLOT(ID3D11DeviceContextVtbl, UpdateSubresource);
    s[kCtxClearRenderTargetView] = SLOT(ID3D11DeviceContextVtbl, ClearRenderTargetView);
    s[kCtxResolveSubresource] = SLOT(ID3D11DeviceContextVtbl, ResolveSubresource);
    s[kCtxExecuteCommandList] = SLOT(ID3D11DeviceContextVtbl, ExecuteCommandList);
    s[kCtxVSSetSamplers] = SLOT(ID3D11DeviceContextVtbl, VSSetSamplers);
    s[kCtxCSSetShaderResources] = SLOT(ID3D11DeviceContextVtbl, CSSetShaderResources);
    s[kCtxCSSetUnorderedAccessViews] = SLOT(ID3D11DeviceContextVtbl, CSSetUnorderedAccessViews);
    s[kCtxCSSetShader] = SLOT(ID3D11DeviceContextVtbl, CSSetShader);
    s[kCtxCSSetSamplers] = SLOT(ID3D11DeviceContextVtbl, CSSetSamplers);
    s[kCtxCSSetConstantBuffers] = SLOT(ID3D11DeviceContextVtbl, CSSetConstantBuffers);
    s[kCtxFinishCommandList] = SLOT(ID3D11DeviceContextVtbl, FinishCommandList);
    s[kCtxCopySubresourceRegion1] = SLOT(ID3D11DeviceContext1Vtbl, CopySubresourceRegion1);
    s[kCtxUpdateSubresource1] = SLOT(ID3D11DeviceContext1Vtbl, UpdateSubresource1);
    s[kCtxVSSetConstantBuffers1] = SLOT(ID3D11DeviceContext1Vtbl, VSSetConstantBuffers1);
    s[kCtxPSSetConstantBuffers1] = SLOT(ID3D11DeviceContext1Vtbl, PSSetConstantBuffers1);
    s[kCtxCSSetConstantBuffers1] = SLOT(ID3D11DeviceContext1Vtbl, CSSetConstantBuffers1);
    s[kFactoryCreateSwapChain] = SLOT(IDXGIFactoryVtbl, CreateSwapChain);
    s[kFactoryCreateSwapChainForHwnd] = SLOT(IDXGIFactory2Vtbl, CreateSwapChainForHwnd);
}
