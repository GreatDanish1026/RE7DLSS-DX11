/* rdx (D3D11): the methods rdx hooks, and their vtable slot numbers (rdx_slots.c fills them in from the
   Windows SDK's C interface declarations). */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum RdxSlot {
    /* ID3D11Device */
    kDevCreateBuffer,
    kDevCreateTexture1D,
    kDevCreateTexture2D,
    kDevCreateTexture3D,
    kDevCreateShaderResourceView,
    kDevCreateUnorderedAccessView,
    kDevCreateRenderTargetView,
    kDevCreateDepthStencilView,
    kDevCreateVertexShader,
    kDevCreatePixelShader,
    kDevCreateComputeShader,
    kDevCreateSamplerState,
    kDevCreateDeferredContext,
    kDevGetImmediateContext,
    /* ID3D11Device1..3 */
    kDevCreateDeferredContext1,
    kDevCreateDeferredContext2,
    kDevCreateTexture2D1,
    kDevCreateTexture3D1,
    kDevCreateShaderResourceView1,
    kDevCreateUnorderedAccessView1,
    kDevCreateRenderTargetView1,
    kDevCreateDeferredContext3,
    /* ID3D11DeviceContext */
    kCtxVSSetConstantBuffers,
    kCtxPSSetShaderResources,
    kCtxPSSetShader,
    kCtxPSSetSamplers,
    kCtxVSSetShader,
    kCtxDrawIndexed,
    kCtxDraw,
    kCtxMap,
    kCtxUnmap,
    kCtxPSSetConstantBuffers,
    kCtxDrawIndexedInstanced,
    kCtxDrawInstanced,
    kCtxVSSetShaderResources,
    kCtxOMSetRenderTargets,
    kCtxOMSetRenderTargetsAndUnorderedAccessViews,
    kCtxDrawAuto,
    kCtxDrawIndexedInstancedIndirect,
    kCtxDrawInstancedIndirect,
    kCtxDispatch,
    kCtxDispatchIndirect,
    kCtxRSSetViewports,
    kCtxRSSetScissorRects,
    kCtxCopySubresourceRegion,
    kCtxCopyResource,
    kCtxUpdateSubresource,
    kCtxClearRenderTargetView,
    kCtxResolveSubresource,
    kCtxExecuteCommandList,
    kCtxVSSetSamplers,
    kCtxCSSetShaderResources,
    kCtxCSSetUnorderedAccessViews,
    kCtxCSSetShader,
    kCtxCSSetSamplers,
    kCtxCSSetConstantBuffers,
    kCtxFinishCommandList,
    /* ID3D11DeviceContext1 */
    kCtxCopySubresourceRegion1,
    kCtxUpdateSubresource1,
    kCtxVSSetConstantBuffers1,
    kCtxPSSetConstantBuffers1,
    kCtxCSSetConstantBuffers1,
    /* IDXGIFactory / IDXGIFactory2 */
    kFactoryCreateSwapChain,
    kFactoryCreateSwapChainForHwnd,
    kSlotCount
};

void RdxFillSlots(int* slots);

#ifdef __cplusplus
}
#endif
