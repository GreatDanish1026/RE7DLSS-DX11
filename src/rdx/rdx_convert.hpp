// rdx (D3D11): ReShade's D3D11 type conversions (rdx_convert.cpp, from ReShade's source, BSD-3-Clause).
#pragma once

#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <reshade_api_pipeline.hpp>

namespace reshade::d3d11 {
auto convert_format(api::format format) -> DXGI_FORMAT;
auto convert_format(DXGI_FORMAT format) -> api::format;
auto convert_color_space(api::color_space type) -> DXGI_COLOR_SPACE_TYPE;
auto convert_color_space(DXGI_COLOR_SPACE_TYPE type) -> api::color_space;
auto convert_access_flags(api::map_access access) -> D3D11_MAP;
api::map_access convert_access_flags(D3D11_MAP map_type);

void convert_sampler_desc(const api::sampler_desc& desc, D3D11_SAMPLER_DESC& internal_desc);
api::sampler_desc convert_sampler_desc(const D3D11_SAMPLER_DESC& internal_desc);

void convert_resource_desc(const api::resource_desc& desc, D3D11_BUFFER_DESC& internal_desc);
void convert_resource_desc(const api::resource_desc& desc, D3D11_TEXTURE1D_DESC& internal_desc);
void convert_resource_desc(const api::resource_desc& desc, D3D11_TEXTURE2D_DESC& internal_desc);
void convert_resource_desc(const api::resource_desc& desc, D3D11_TEXTURE2D_DESC1& internal_desc);
void convert_resource_desc(const api::resource_desc& desc, D3D11_TEXTURE3D_DESC& internal_desc);
void convert_resource_desc(const api::resource_desc& desc, D3D11_TEXTURE3D_DESC1& internal_desc);
api::resource_desc convert_resource_desc(const D3D11_BUFFER_DESC& internal_desc);
api::resource_desc convert_resource_desc(const D3D11_TEXTURE1D_DESC& internal_desc);
api::resource_desc convert_resource_desc(const D3D11_TEXTURE2D_DESC& internal_desc);
api::resource_desc convert_resource_desc(const D3D11_TEXTURE2D_DESC1& internal_desc);
api::resource_desc convert_resource_desc(const D3D11_TEXTURE3D_DESC& internal_desc);
api::resource_desc convert_resource_desc(const D3D11_TEXTURE3D_DESC1& internal_desc);

void convert_resource_view_desc(const api::resource_view_desc& desc, D3D11_DEPTH_STENCIL_VIEW_DESC& internal_desc);
void convert_resource_view_desc(const api::resource_view_desc& desc, D3D11_RENDER_TARGET_VIEW_DESC& internal_desc);
void convert_resource_view_desc(const api::resource_view_desc& desc, D3D11_RENDER_TARGET_VIEW_DESC1& internal_desc);
void convert_resource_view_desc(const api::resource_view_desc& desc, D3D11_SHADER_RESOURCE_VIEW_DESC& internal_desc);
void convert_resource_view_desc(const api::resource_view_desc& desc, D3D11_SHADER_RESOURCE_VIEW_DESC1& internal_desc);
void convert_resource_view_desc(const api::resource_view_desc& desc, D3D11_UNORDERED_ACCESS_VIEW_DESC& internal_desc);
void convert_resource_view_desc(const api::resource_view_desc& desc, D3D11_UNORDERED_ACCESS_VIEW_DESC1& internal_desc);
api::resource_view_desc convert_resource_view_desc(const D3D11_DEPTH_STENCIL_VIEW_DESC& internal_desc);
api::resource_view_desc convert_resource_view_desc(const D3D11_RENDER_TARGET_VIEW_DESC& internal_desc);
api::resource_view_desc convert_resource_view_desc(const D3D11_RENDER_TARGET_VIEW_DESC1& internal_desc);
api::resource_view_desc convert_resource_view_desc(const D3D11_SHADER_RESOURCE_VIEW_DESC& internal_desc);
api::resource_view_desc convert_resource_view_desc(const D3D11_SHADER_RESOURCE_VIEW_DESC1& internal_desc);
api::resource_view_desc convert_resource_view_desc(const D3D11_UNORDERED_ACCESS_VIEW_DESC& internal_desc);
api::resource_view_desc convert_resource_view_desc(const D3D11_UNORDERED_ACCESS_VIEW_DESC1& internal_desc);
}  // namespace reshade::d3d11
