#include "DeviceDX12.h"
#include "TextureDX12.h"

#include <d3dcompiler.h>

#include <dxgi1_5.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <type_traits>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace {
  constexpr DXGI_FORMAT colorFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
  constexpr DXGI_FORMAT depthFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  constexpr UINT cpuSrvCapacity = 16384;
  constexpr UINT kReserveSize = 32;  // text balloons over characters
  constexpr std::size_t kReserveCount = 4096;  // 16 MB; a hundred monsters casting at once need about 3000
  bool IsReserveTexture(const GpuResource& texture) {
    return texture.width == kReserveSize && texture.height == kReserveSize && texture.rtv == UINT(-1);
  }
  constexpr UINT rtvCapacity = 1024;
  constexpr UINT gpuSrvPerFrame = 8192;
  constexpr UINT64 uploadPageSize = 4u << 20;

  const char shaderSource[] = R"(
cbuffer DrawConstants : register(b0) {
  float2 targetSize; uint2 stage0a;
  uint4 stage0b;
  uint4 stage1a;
  uint4 stage1b;
  uint4 misc0;
  uint4 misc1;
};
Texture2D texture0 : register(t0);
Texture2D texture1 : register(t1);
SamplerState pointWrap : register(s0);
SamplerState pointClamp : register(s1);
SamplerState pointBorder : register(s2);
SamplerState linearWrap : register(s3);
SamplerState linearClamp : register(s4);
SamplerState linearBorder : register(s5);

struct VSIn {
  float4 position : POSITION;
  float4 diffuse : COLOR0;
  float4 specular : COLOR1;
  float2 uv0 : TEXCOORD0;
#ifdef LIGHTMAPPED
  float2 uv1 : TEXCOORD1;
#endif
};

struct PSIn {
  float4 position : SV_Position;
  float4 diffuse : COLOR0;
  float4 specular : COLOR1;
  float2 uv0 : TEXCOORD0;
  float2 uv1 : TEXCOORD1;
};

PSIn VSMain(VSIn input) {
  PSIn output;
  // D3D9 pixel centers sit on integer coordinates, D3D12's on half-integers.
  float x = (input.position.x + 0.5) / targetSize.x * 2.0 - 1.0;
  float y = 1.0 - (input.position.y + 0.5) / targetSize.y * 2.0;
  float w = input.position.w > 0.0 ? 1.0 / input.position.w : 1.0;
  output.position = float4(x * w, y * w, input.position.z * w, w);
  output.diffuse = input.diffuse;
  output.specular = input.specular;
  output.uv0 = input.uv0;
#ifdef LIGHTMAPPED
  output.uv1 = input.uv1;
#else
  output.uv1 = input.uv0;
#endif
  return output;
}

float4 SampleStage(Texture2D source, uint address, float2 uv) {
  uint mode = address & 0xFF;
  bool linearFilter = (address & 0x100) != 0;
  if (mode == 3) return linearFilter ? source.Sample(linearClamp, uv) : source.Sample(pointClamp, uv);
  if (mode == 4) return linearFilter ? source.Sample(linearBorder, uv) : source.Sample(pointBorder, uv);
  return linearFilter ? source.Sample(linearWrap, uv) : source.Sample(pointWrap, uv);
}

float4 Unpack(uint c) {
  return float4((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, c >> 24) / 255.0;
}

float4 Argument(uint arg, float4 diffuse, float4 current, float4 tex, float4 factor, float4 specular) {
  uint source = arg & 0xF;
  float4 v = current;
  if (source == 0) v = diffuse;
  else if (source == 2) v = tex;
  else if (source == 3) v = factor;
  else if (source == 4) v = specular;
  if (arg & 0x10) v = 1.0 - v;
  if (arg & 0x20) v = v.aaaa;
  return v;
}

float4 Operation(uint op, float4 a1, float4 a2, float4 diffuse, float4 current, float4 tex, float4 factor) {
  float4 r = a1;
  if (op == 3) r = a2;
  else if (op == 4) r = a1 * a2;
  else if (op == 5) r = a1 * a2 * 2.0;
  else if (op == 6) r = a1 * a2 * 4.0;
  else if (op == 7) r = a1 + a2;
  else if (op == 8) r = a1 + a2 - 0.5;
  else if (op == 9) r = (a1 + a2 - 0.5) * 2.0;
  else if (op == 10) r = a1 - a2;
  else if (op == 11) r = a1 + a2 - a1 * a2;
  else if (op == 12) r = lerp(a2, a1, diffuse.a);
  else if (op == 13) r = lerp(a2, a1, tex.a);
  else if (op == 14) r = lerp(a2, a1, factor.a);
  else if (op == 15) r = a1 + a2 * (1.0 - tex.a);
  else if (op == 16) r = lerp(a2, a1, current.a);
  else if (op == 18) r = a1 + a1.a * a2;          // MODULATEALPHA_ADDCOLOR
  else if (op == 19) r = a1 * a2 + a1.a;          // MODULATECOLOR_ADDALPHA
  else if (op == 20) r = a1 + (1.0 - a1.a) * a2;  // MODULATEINVALPHA_ADDCOLOR
  else if (op == 21) r = (1.0 - a1) * a2 + a1.a;  // MODULATEINVCOLOR_ADDALPHA
  else if (op == 24) r = saturate(dot(a1.rgb - 0.5, a2.rgb - 0.5) * 4.0);  // DOTPRODUCT3
  return saturate(r);
}

float4 Stage(uint colorOp, uint colorArg1, uint colorArg2, uint alphaOp, uint alphaArg1, uint alphaArg2, float4 tex, float4 diffuse,
             float4 current, float4 factor, float4 specular) {
  float4 c1 = Argument(colorArg1, diffuse, current, tex, factor, specular);
  float4 c2 = Argument(colorArg2, diffuse, current, tex, factor, specular);
  float3 rgb = Operation(colorOp, c1, c2, diffuse, current, tex, factor).rgb;
  float a = current.a;
  if (alphaOp > 1) {
    float4 x1 = Argument(alphaArg1, diffuse, current, tex, factor, specular);
    float4 x2 = Argument(alphaArg2, diffuse, current, tex, factor, specular);
    a = Operation(alphaOp, x1.aaaa, x2.aaaa, diffuse, current, tex, factor).a;
  }
  return float4(rgb, a);
}

bool AlphaPasses(uint func, uint value, uint reference) {
  if (func == 1) return false;
  if (func == 2) return value < reference;
  if (func == 3) return value == reference;
  if (func == 4) return value <= reference;
  if (func == 5) return value > reference;
  if (func == 6) return value != reference;
  if (func == 7) return value >= reference;
  return true;
}

float4 PSMain(PSIn input) : SV_Target {
  float4 factor = Unpack(misc1.w);
  float4 current = input.diffuse;
  if (stage0a.x > 1) {
    float4 tex0 = SampleStage(texture0, stage1b.z, misc0.x == 1 ? input.uv1 : input.uv0);
    current = Stage(stage0a.x, stage0a.y, stage0b.x, stage0b.y, stage0b.z, stage0b.w, tex0, input.diffuse, input.diffuse, factor, input.specular);
    if (stage1a.x > 1) {
      float4 tex1 = SampleStage(texture1, stage1b.w, misc0.y == 1 ? input.uv1 : input.uv0);
      current = Stage(stage1a.x, stage1a.y, stage1a.z, stage1a.w, stage1b.x, stage1b.y, tex1, input.diffuse, current, factor, input.specular);
    }
  }
  if (misc0.z != 0 && !AlphaPasses(misc0.w, (uint)round(saturate(current.a) * 255.0), misc1.x)) discard;
  if (misc1.y & 2) current.rgb = saturate(current.rgb + input.specular.rgb);
  if (misc1.y & 1) current.rgb = lerp(Unpack(misc1.z).rgb, current.rgb, input.specular.a);
  return current;
}
)";

  D3D12_RESOURCE_BARRIER TransitionBarrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
  }

  D3D12_RESOURCE_DESC TextureDesc(UINT width, UINT height, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = flags;
    return desc;
  }

  D3D12_RESOURCE_DESC BufferDesc(UINT64 size) {
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
  }

  D3D12_HEAP_PROPERTIES HeapProperties(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES properties = {};
    properties.Type = type;
    return properties;
  }

  HRESULT Compile(const char* entry, const char* target, const D3D_SHADER_MACRO* defines, ComPtr<ID3DBlob>& output) {
    ComPtr<ID3DBlob> errors;
    HRESULT result = D3DCompile(shaderSource, sizeof(shaderSource) - 1, "DeviceDX12", defines, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &output, &errors);
    if (errors) {
      OutputDebugStringA(static_cast<const char*>(errors->GetBufferPointer()));
    }
    return result;
  }

  D3D12_BLEND ColorBlend(std::uint32_t blend, bool source, bool textureTarget) {
    blend = OpaqueBlend(blend, textureTarget);
    switch (blend) {
      case D3DBLEND_BOTHSRCALPHA:
        return source ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_INV_SRC_ALPHA;
      case D3DBLEND_BOTHINVSRCALPHA:
        return source ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_SRC_ALPHA;
      case 0:
        return source ? D3D12_BLEND_ONE : D3D12_BLEND_ZERO;
      default:
        return static_cast<D3D12_BLEND>(blend);  // D3DBLEND 1-11, 14, 15 share D3D12_BLEND values
    }
  }

  D3D12_BLEND AlphaBlend(D3D12_BLEND blend) {
    switch (blend) {
      case D3D12_BLEND_SRC_COLOR:
        return D3D12_BLEND_SRC_ALPHA;
      case D3D12_BLEND_INV_SRC_COLOR:
        return D3D12_BLEND_INV_SRC_ALPHA;
      case D3D12_BLEND_DEST_COLOR:
        return D3D12_BLEND_DEST_ALPHA;
      case D3D12_BLEND_INV_DEST_COLOR:
        return D3D12_BLEND_INV_DEST_ALPHA;
      default:
        return blend;
    }
  }

  // The commands DeviceDX12 records, as plain data (DeviceDX12::Record): each starts with its OpType and takes a
  // multiple of 8 bytes in a chunk. Resources are referenced raw: everything they name lives until the frame's GPU
  // work is finished, long after the list is closed.
  enum class OpType : std::uint32_t {
    Barrier, BindRoot, Table, Pipeline, Constants, Topology, VertexBuffer, IndexBuffer, Draw, DrawIndexed, Targets, Viewport,
    ClearColor, ClearDepth, Query, Resolve, CopyResource, CopyRegion, CopyDescriptors,
  };
  struct OpBarrier { OpType type = OpType::Barrier; D3D12_RESOURCE_BARRIER barrier; };
  struct OpBindRoot { OpType type = OpType::BindRoot; ID3D12DescriptorHeap* heap; ID3D12RootSignature* root; };
  struct OpTable { OpType type = OpType::Table; D3D12_GPU_DESCRIPTOR_HANDLE table; };
  struct OpPipeline { OpType type = OpType::Pipeline; ID3D12PipelineState* pipeline; };
  struct OpConstants { OpType type = OpType::Constants; std::uint32_t values[24]; };
  struct OpTopology { OpType type = OpType::Topology; D3D_PRIMITIVE_TOPOLOGY topology; };
  struct OpVertexBuffer { OpType type = OpType::VertexBuffer; D3D12_VERTEX_BUFFER_VIEW view; };
  struct OpIndexBuffer { OpType type = OpType::IndexBuffer; D3D12_INDEX_BUFFER_VIEW view; };
  struct OpDraw { OpType type = OpType::Draw; UINT count; UINT first; };
  struct OpDrawIndexed { OpType type = OpType::DrawIndexed; UINT count; UINT firstIndex; INT baseVertex; };
  struct OpTargets { OpType type = OpType::Targets; BOOL depth; D3D12_CPU_DESCRIPTOR_HANDLE rtv; D3D12_CPU_DESCRIPTOR_HANDLE dsv; };
  struct OpViewport { OpType type = OpType::Viewport; UINT width; UINT height; };
  struct OpClearColor { OpType type = OpType::ClearColor; float rgba[4]; D3D12_CPU_DESCRIPTOR_HANDLE rtv; };
  struct OpClearDepth { OpType type = OpType::ClearDepth; D3D12_CPU_DESCRIPTOR_HANDLE dsv; };
  struct OpQuery { OpType type = OpType::Query; UINT index; ID3D12QueryHeap* heap; };
  struct OpResolve { OpType type = OpType::Resolve; UINT first; UINT count; ID3D12QueryHeap* heap; ID3D12Resource* readback; UINT64 offset; };
  struct OpCopyResource { OpType type = OpType::CopyResource; ID3D12Resource* destination; ID3D12Resource* source; };
  struct OpCopyRegion {
    OpType type = OpType::CopyRegion;
    UINT x, y;
    BOOL hasBox;
    D3D12_BOX box;
    D3D12_TEXTURE_COPY_LOCATION destination;
    D3D12_TEXTURE_COPY_LOCATION source;
  };
  // Device-level, not a list command; with the draw that uses them so the main thread does not call the driver.
  struct OpCopyDescriptors {
    OpType type = OpType::CopyDescriptors;
    UINT count;
    UINT step;  // the heap's descriptor increment
    D3D12_CPU_DESCRIPTOR_HANDLE destination;
    D3D12_CPU_DESCRIPTOR_HANDLE sources[2];
  };

  template <class Op>
  constexpr std::size_t OpSize = (sizeof(Op) + 7) & ~std::size_t(7);

  // Records the op at `at` into `list`; its size.
  std::size_t Apply(ID3D12Device* device, ID3D12GraphicsCommandList* list, const std::uint8_t* at) {
    switch (*reinterpret_cast<const OpType*>(at)) {
      case OpType::Barrier:
        list->ResourceBarrier(1, &reinterpret_cast<const OpBarrier*>(at)->barrier);
        return OpSize<OpBarrier>;
      case OpType::BindRoot: {
        const auto& op = *reinterpret_cast<const OpBindRoot*>(at);
        ID3D12DescriptorHeap* heaps[] = {op.heap};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(op.root);
        return OpSize<OpBindRoot>;
      }
      case OpType::Table:
        list->SetGraphicsRootDescriptorTable(1, reinterpret_cast<const OpTable*>(at)->table);
        return OpSize<OpTable>;
      case OpType::Pipeline:
        list->SetPipelineState(reinterpret_cast<const OpPipeline*>(at)->pipeline);
        return OpSize<OpPipeline>;
      case OpType::Constants:
        list->SetGraphicsRoot32BitConstants(0, 24, reinterpret_cast<const OpConstants*>(at)->values, 0);
        return OpSize<OpConstants>;
      case OpType::Topology:
        list->IASetPrimitiveTopology(reinterpret_cast<const OpTopology*>(at)->topology);
        return OpSize<OpTopology>;
      case OpType::VertexBuffer:
        list->IASetVertexBuffers(0, 1, &reinterpret_cast<const OpVertexBuffer*>(at)->view);
        return OpSize<OpVertexBuffer>;
      case OpType::IndexBuffer:
        list->IASetIndexBuffer(&reinterpret_cast<const OpIndexBuffer*>(at)->view);
        return OpSize<OpIndexBuffer>;
      case OpType::Draw: {
        const auto& op = *reinterpret_cast<const OpDraw*>(at);
        list->DrawInstanced(op.count, 1, op.first, 0);
        return OpSize<OpDraw>;
      }
      case OpType::DrawIndexed: {
        const auto& op = *reinterpret_cast<const OpDrawIndexed*>(at);
        list->DrawIndexedInstanced(op.count, 1, op.firstIndex, op.baseVertex, 0);
        return OpSize<OpDrawIndexed>;
      }
      case OpType::Targets: {
        const auto& op = *reinterpret_cast<const OpTargets*>(at);
        list->OMSetRenderTargets(1, &op.rtv, FALSE, op.depth ? &op.dsv : nullptr);
        return OpSize<OpTargets>;
      }
      case OpType::Viewport: {
        const auto& op = *reinterpret_cast<const OpViewport*>(at);
        const D3D12_VIEWPORT viewport = {0.0f, 0.0f, float(op.width), float(op.height), 0.0f, 1.0f};
        const D3D12_RECT scissor = {0, 0, LONG(op.width), LONG(op.height)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        return OpSize<OpViewport>;
      }
      case OpType::ClearColor: {
        const auto& op = *reinterpret_cast<const OpClearColor*>(at);
        list->ClearRenderTargetView(op.rtv, op.rgba, 0, nullptr);
        return OpSize<OpClearColor>;
      }
      case OpType::ClearDepth:
        list->ClearDepthStencilView(reinterpret_cast<const OpClearDepth*>(at)->dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0, 0,
                                    nullptr);
        return OpSize<OpClearDepth>;
      case OpType::Query: {
        const auto& op = *reinterpret_cast<const OpQuery*>(at);
        list->EndQuery(op.heap, D3D12_QUERY_TYPE_TIMESTAMP, op.index);
        return OpSize<OpQuery>;
      }
      case OpType::Resolve: {
        const auto& op = *reinterpret_cast<const OpResolve*>(at);
        list->ResolveQueryData(op.heap, D3D12_QUERY_TYPE_TIMESTAMP, op.first, op.count, op.readback, op.offset);
        return OpSize<OpResolve>;
      }
      case OpType::CopyResource: {
        const auto& op = *reinterpret_cast<const OpCopyResource*>(at);
        list->CopyResource(op.destination, op.source);
        return OpSize<OpCopyResource>;
      }
      case OpType::CopyRegion: {
        const auto& op = *reinterpret_cast<const OpCopyRegion*>(at);
        list->CopyTextureRegion(&op.destination, op.x, op.y, 0, &op.source, op.hasBox ? &op.box : nullptr);
        return OpSize<OpCopyRegion>;
      }
      case OpType::CopyDescriptors: {
        const auto& op = *reinterpret_cast<const OpCopyDescriptors*>(at);
        D3D12_CPU_DESCRIPTOR_HANDLE destination = op.destination;
        for (UINT i = 0; i < op.count; ++i) {
          device->CopyDescriptorsSimple(1, destination, op.sources[i], D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
          destination.ptr += op.step;
        }
        return OpSize<OpCopyDescriptors>;
      }
    }
    return std::size_t(-1);
  }

  float FloatBits(DWORD value) {
    float result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
  }

  DWORD DwordBits(float value) {
    DWORD result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
  }
}

// DeviceStateDX9::Initialize reads these from a fresh D3D9 device; they are the documented D3D9 defaults.
DeviceStateDX12::DeviceStateDX12() : render{}, textureStage{}, sampler{}, textures{} {
  render[D3DRS_ZENABLE] = D3DZB_TRUE;
  render[D3DRS_FILLMODE] = D3DFILL_SOLID;
  render[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
  render[D3DRS_ZWRITEENABLE] = TRUE;
  render[D3DRS_LASTPIXEL] = TRUE;
  render[D3DRS_SRCBLEND] = D3DBLEND_ONE;
  render[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
  render[D3DRS_CULLMODE] = D3DCULL_CCW;
  render[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
  render[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
  render[D3DRS_FOGEND] = DwordBits(1.0f);
  render[D3DRS_FOGDENSITY] = DwordBits(1.0f);
  render[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
  render[D3DRS_STENCILFAIL] = D3DSTENCILOP_KEEP;
  render[D3DRS_STENCILZFAIL] = D3DSTENCILOP_KEEP;
  render[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
  render[D3DRS_STENCILMASK] = 0xFFFFFFFFu;
  render[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFFu;
  render[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFFu;
  render[D3DRS_CLIPPING] = TRUE;
  render[D3DRS_LIGHTING] = TRUE;
  render[D3DRS_COLORVERTEX] = TRUE;
  render[D3DRS_LOCALVIEWER] = TRUE;
  render[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
  render[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
  render[D3DRS_POINTSIZE] = DwordBits(1.0f);
  render[D3DRS_POINTSIZE_MIN] = DwordBits(1.0f);
  render[D3DRS_POINTSCALE_A] = DwordBits(1.0f);
  render[D3DRS_POINTSIZE_MAX] = DwordBits(64.0f);
  render[D3DRS_MULTISAMPLEANTIALIAS] = TRUE;
  render[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFFu;
  render[D3DRS_COLORWRITEENABLE] = 0x0000000Fu;
  render[D3DRS_BLENDOP] = D3DBLENDOP_ADD;
  render[D3DRS_POSITIONDEGREE] = D3DDEGREE_CUBIC;
  render[D3DRS_NORMALDEGREE] = D3DDEGREE_LINEAR;
  render[D3DRS_MINTESSELLATIONLEVEL] = DwordBits(1.0f);
  render[D3DRS_MAXTESSELLATIONLEVEL] = DwordBits(1.0f);
  render[D3DRS_CCW_STENCILFAIL] = D3DSTENCILOP_KEEP;
  render[D3DRS_CCW_STENCILZFAIL] = D3DSTENCILOP_KEEP;
  render[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
  render[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
  render[D3DRS_COLORWRITEENABLE1] = 0x0000000Fu;
  render[D3DRS_COLORWRITEENABLE2] = 0x0000000Fu;
  render[D3DRS_COLORWRITEENABLE3] = 0x0000000Fu;
  render[D3DRS_BLENDFACTOR] = 0xFFFFFFFFu;
  render[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
  render[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
  render[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;

  for (UINT stage = 0; stage < 2; ++stage) {
    DWORD* ts = textureStage[stage];
    ts[D3DTSS_COLOROP] = stage == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
    ts[D3DTSS_COLORARG1] = D3DTA_TEXTURE;
    ts[D3DTSS_COLORARG2] = D3DTA_CURRENT;
    ts[D3DTSS_ALPHAOP] = stage == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
    ts[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
    ts[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
    ts[D3DTSS_TEXCOORDINDEX] = stage;
    ts[D3DTSS_COLORARG0] = D3DTA_CURRENT;
    ts[D3DTSS_ALPHAARG0] = D3DTA_CURRENT;
    ts[D3DTSS_RESULTARG] = D3DTA_CURRENT;

    DWORD* ss = sampler[stage];
    ss[D3DSAMP_ADDRESSU] = D3DTADDRESS_WRAP;
    ss[D3DSAMP_ADDRESSV] = D3DTADDRESS_WRAP;
    ss[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
    ss[D3DSAMP_MAGFILTER] = D3DTEXF_POINT;
    ss[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
    ss[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
    ss[D3DSAMP_MAXANISOTROPY] = 1;
  }
}

void DeviceStateDX12::Begin() {
  textures[0] = nullptr;
  textures[1] = nullptr;
}

void DeviceStateDX12::End() {
  textures[0] = nullptr;
  textures[1] = nullptr;
}

void DeviceStateDX12::SetRenderState(D3DRENDERSTATETYPE state, DWORD value) {
  if (static_cast<UINT>(state) < 210 && render[state] != value) {
    render[state] = value;
    ++version;
  }
}

void DeviceStateDX12::SetSamplerState(UINT stage, D3DSAMPLERSTATETYPE state, DWORD value) {
  if (stage < 2 && static_cast<UINT>(state) < 14 && sampler[stage][state] != value) {
    sampler[stage][state] = value;
    ++version;
  }
}

void DeviceStateDX12::SetTexture(UINT stage, GpuResource* texture) {
  if (stage < 2) {
    textures[stage] = texture;
  }
}

void DeviceStateDX12::SetTextureStageState(UINT stage, D3DTEXTURESTAGESTATETYPE state, DWORD value) {
  if (stage < 2 && static_cast<UINT>(state) < 33 && textureStage[stage][state] != value) {
    textureStage[stage][state] = value;
    ++version;
  }
}

ScopedDeviceStateDX12::ScopedDeviceStateDX12(DeviceStateDX12& state) : m_state(&state) {
  std::memcpy(m_render, state.render, sizeof(m_render));
  std::memcpy(m_textureStage, state.textureStage, sizeof(m_textureStage));
  std::memcpy(m_sampler, state.sampler, sizeof(m_sampler));
}

ScopedDeviceStateDX12::~ScopedDeviceStateDX12() {
  std::memcpy(m_state->render, m_render, sizeof(m_render));
  std::memcpy(m_state->textureStage, m_textureStage, sizeof(m_textureStage));
  std::memcpy(m_state->sampler, m_sampler, sizeof(m_sampler));
  ++m_state->version;
}

DeviceDX12::~DeviceDX12() {
  Close();
}

namespace {
  // The DXGI adapter with an output named displayDevice: the DX9 adapter list is per output, keyed by that name.
  ComPtr<IDXGIAdapter1> FindAdapter(IDXGIFactory4* factory, const char* displayDevice) {
    if (!displayDevice || !*displayDevice) return nullptr;
    wchar_t wanted[32];
    if (!MultiByteToWideChar(CP_ACP, 0, displayDevice, -1, wanted, 32)) return nullptr;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
      ComPtr<IDXGIOutput> output;
      for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
        DXGI_OUTPUT_DESC desc;
        if (SUCCEEDED(output->GetDesc(&desc)) && _wcsicmp(desc.DeviceName, wanted) == 0) return adapter;
      }
    }
    return nullptr;
  }
}

HRESULT DeviceDX12::InitializeDirect3D(const char* displayDevice) {
  // RENDERERDX12_DEBUG=1: the D3D12 debug layer validates every call and reports why one fails (DebugView, debugger).
  if (char flag[4] = {}; GetEnvironmentVariableA("RENDERERDX12_DEBUG", flag, sizeof(flag)) && flag[0] == '1') {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
    }
  }
  // DRED (RENDERERDX12_DRED=1): if the GPU hangs or faults, the device keeps the last commands it ran and the faulting
  // address, which ReportDeviceLost logs. Off by default: the runtime then wraps every command, which costs a third
  // of each draw call. Must be set before the device is created.
  if (char dredFlag[2] = {}; GetEnvironmentVariableA("RENDERERDX12_DRED", dredFlag, sizeof(dredFlag)) && dredFlag[0] == '1') {
    ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dred;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred)))) {
      dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
      dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    }
  }
  const bool gpuTime = [] {
    char flag[2] = {};
    return GetEnvironmentVariableA("RENDERERDX12_GPUTIME", flag, sizeof(flag)) && flag[0] == '1';
  }();
  HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&m_factory));
  if (FAILED(hr)) return hr;
  const ComPtr<IDXGIAdapter1> adapter = FindAdapter(m_factory.Get(), displayDevice);
  hr = adapter ? D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)) : E_FAIL;
  if (FAILED(hr)) hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device));
  if (FAILED(hr)) return hr;

  D3D12_COMMAND_QUEUE_DESC queueDesc = {};
  queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  hr = m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_queue));
  if (FAILED(hr)) return hr;
  const bool stats = gpuTime || [] {
    char flag[2] = {};
    return GetEnvironmentVariableA("RENDERERDX12_STATS", flag, sizeof(flag)) && flag[0] == '1';
  }();
  if (stats) m_counts = std::make_unique<Counts>();
  {
    char flag[2] = {};
    m_tableReuse = !(GetEnvironmentVariableA("RENDERERDX12_TABLES", flag, sizeof(flag)) && flag[0] == '0');
    if (!m_tableReuse) LogDX12("RendererDX12: descriptor table reuse off (RENDERERDX12_TABLES=0)");
  }
  if (gpuTime) {
    auto timer = std::make_unique<GpuTimer>();
    D3D12_QUERY_HEAP_DESC queryDesc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, FrameCount * GpuTimer::maxMarks, 0};
    D3D12_HEAP_PROPERTIES readbackHeap = HeapProperties(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC readbackDesc = BufferDesc(FrameCount * GpuTimer::maxMarks * sizeof(UINT64));
    if (SUCCEEDED(m_queue->GetTimestampFrequency(&timer->frequency)) &&
        SUCCEEDED(m_device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&timer->heap))) &&
        SUCCEEDED(m_device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &readbackDesc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                    nullptr, IID_PPV_ARGS(&timer->readback)))) {
      timer->lastLog = GetTickCount64();
      m_gpuTimer = std::move(timer);
    }
  }

  DXGI_SWAP_CHAIN_DESC1 swapDesc = {};
  swapDesc.Width = width;
  swapDesc.Height = height;
  swapDesc.Format = colorFormat;
  swapDesc.SampleDesc.Count = 1;
  swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  swapDesc.BufferCount = FrameCount;
  swapDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  // Uncapped: sync interval 0. In a window a flip-model swap chain still waits for the compositor unless tearing is
  // allowed (Windows 10 1607+, a driver that supports it); without it the rate is capped at the refresh rate there.
  m_swapChainFlags = 0;
  if (m_uncapped) {
    ComPtr<IDXGIFactory5> factory5;
    BOOL tearing = FALSE;
    if (SUCCEEDED(m_factory.As(&factory5)) &&
        SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing) {
      m_swapChainFlags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
  }
  swapDesc.Flags = m_swapChainFlags;
  ComPtr<IDXGISwapChain1> swapChain;
  hr = m_factory->CreateSwapChainForHwnd(m_queue.Get(), window, &swapDesc, nullptr, nullptr, &swapChain);
  if (FAILED(hr)) return hr;
  m_factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
  hr = swapChain.As(&m_swapChain);
  if (FAILED(hr)) return hr;

  for (Frame& frame : m_frames) {
    hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator));
    if (FAILED(hr)) return hr;
    hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.callbackAllocator));
    if (FAILED(hr)) return hr;
  }
  hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_spareAllocator));
  if (FAILED(hr)) return hr;
  m_backBuffer = m_swapChain->GetCurrentBackBufferIndex();
  m_stop = false;
  m_workerError = S_OK;
  m_workerWhere = nullptr;
  m_worker = CreateThread(nullptr, 0, &DeviceDX12::WorkerMain, this, 0, nullptr);
  if (!m_worker) return HRESULT_FROM_WIN32(GetLastError());

  hr = m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence));
  if (FAILED(hr)) return hr;
  m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!m_fenceEvent) return HRESULT_FROM_WIN32(GetLastError());

  D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
  heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  heapDesc.NumDescriptors = rtvCapacity;
  hr = m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_rtvHeap));
  if (FAILED(hr)) return hr;
  heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  heapDesc.NumDescriptors = 1;
  hr = m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_dsvHeap));
  if (FAILED(hr)) return hr;
  heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heapDesc.NumDescriptors = cpuSrvCapacity;
  hr = m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_cpuSrvHeap));
  if (FAILED(hr)) return hr;
  heapDesc.NumDescriptors = gpuSrvPerFrame * FrameCount;
  heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  hr = m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_gpuSrvHeap));
  if (FAILED(hr)) return hr;
  m_rtvSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  m_srvSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

  hr = CreateSizedResources();
  if (FAILED(hr)) return hr;

  if (!CreateTexture(1, 1, false, m_white)) return E_FAIL;

  hr = CreatePipelineObjects();
  if (FAILED(hr)) return hr;

  m_frame = 0;
  if (!BeginRecording()) return DXGI_ERROR_DEVICE_REMOVED;
  const std::uint32_t white = 0xFFFFFFFFu;
  UploadTexture(m_white, &white, 1, 0, 0, 1, 1);
  if (m_lost) return DXGI_ERROR_DEVICE_REMOVED;
  return S_OK;
}

HRESULT DeviceDX12::Initialize(HWND windowHandle, UINT targetWidth, UINT targetHeight, const char* displayDevice, int backend) {
  window = windowHandle;
  width = targetWidth;
  height = targetHeight;
  m_uncapped = UncappedDX12();
  if (backend == BackendDX12) {
    const HRESULT result = InitializeDirect3D(displayDevice);
    if (FAILED(result)) return result;
  } else {
    m_native = backend == BackendOpenGL ? CreateOpenGLDevice() : CreateVulkanDevice();
    if (!m_native) return E_OUTOFMEMORY;
    const HRESULT result = m_native->Initialize(window, width, height, displayDevice);
    if (FAILED(result)) return result;
    m_scene.width = width;
    m_scene.height = height;
  }
  Clear(true, true, 0xFF000000u);

  // DeviceOwnerDX9::SetInitialStates: the game relies on these instead of the D3D9 defaults.
  state.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  state.SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
  state.SetRenderState(D3DRS_ALPHATESTENABLE, 1);
  state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
  state.SetRenderState(D3DRS_ALPHAREF, 240);
  state.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  state.SetRenderState(D3DRS_ZWRITEENABLE, 1);
  state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
  state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
  state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
  state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
  state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
  state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
  state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
  for (UINT stage = 0; stage < 2; ++stage) {
    state.SetSamplerState(stage, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    state.SetSamplerState(stage, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    state.SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
  }
  state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
  state.SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
  state.SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
  state.SetSamplerState(1, D3DSAMP_BORDERCOLOR, 0xFF000000u);
  return S_OK;
}

void DeviceDX12::Close() {
  // Every packet the game handed over is drawn first; the device is the calling thread's from then on.
  StopRenderThread();
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (!m_lost && m_device && m_queue && m_fence && m_fenceEvent) {
    // The list is open (BeginRecording) after a successful Initialize; drain it before teardown.
    Drain();
    if (CheckWorker() && m_list) m_list->Close();
  }
  if (!m_lost && m_device && m_queue && m_fence && m_fenceEvent) {
    ++m_fenceValue;
    if (CheckGpu("signalling shutdown", m_queue->Signal(m_fence.Get(), m_fenceValue))) WaitForFence(m_fenceValue);
  }

  m_native.reset();
  StopWorker();
  m_pendingLists.clear();
  m_textureMap.clear();
  m_pipelines.clear();
  m_lastPipelineKey = ~0u;
  m_lastPipeline = nullptr;
  m_pixelShader.Reset();
  m_vertexShaderLightmapped.Reset();
  m_vertexShader.Reset();
  m_rootSignature.Reset();
  m_pipeline = nullptr;
  m_tableTextures[0] = m_tableTextures[1] = nullptr;
  m_target = nullptr;
  m_white = GpuResource();
  m_depth = GpuResource();
  m_scene = GpuResource();
  for (GpuResource& buffer : m_backBuffers) buffer = GpuResource();
  for (Frame& frame : m_frames) frame = Frame();
  m_spareAllocator.Reset();
  m_texturePool.clear();
  m_texturePoolBytes = 0;
  m_reserveInPool = 0;
  m_freeSrv.clear();
  m_freeRtv.clear();
  m_nextSrv = m_nextRtv = m_gpuSrvUsed = 0;
  m_gpuSrvHeap.Reset();
  m_cpuSrvHeap.Reset();
  m_dsvHeap.Reset();
  m_rtvHeap.Reset();
  if (m_fenceEvent) {
    CloseHandle(m_fenceEvent);
    m_fenceEvent = nullptr;
  }
  m_fence.Reset();
  m_list = nullptr;
  m_swapChain.Reset();
  m_queue.Reset();
  m_device.Reset();
  m_factory.Reset();
  m_fenceValue = 0;
  m_lost = false;
}

HRESULT DeviceDX12::CreateSizedResources() {
  for (UINT i = 0; i < FrameCount; ++i) {
    GpuResource& buffer = m_backBuffers[i];
    const HRESULT hr = m_swapChain->GetBuffer(i, IID_PPV_ARGS(&buffer.resource));
    if (FAILED(hr)) return hr;
    buffer.state = D3D12_RESOURCE_STATE_PRESENT;
    buffer.width = width;
    buffer.height = height;
  }

  if (!CreateTexture(width, height, true, m_scene)) return E_FAIL;

  D3D12_HEAP_PROPERTIES defaultHeap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
  // Typeless so that callbacks can read it (RendererDX12World.h): D32_FLOAT_S8X24_UINT as the depth buffer (the stencil
  // is the callbacks'), R32_FLOAT_X8X24_TYPELESS as a texture.
  D3D12_RESOURCE_DESC depthDesc = TextureDesc(width, height, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
  D3D12_CLEAR_VALUE depthClear = {};
  depthClear.Format = depthFormat;
  depthClear.DepthStencil.Depth = 1.0f;
  const HRESULT hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &depthDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                       &depthClear, IID_PPV_ARGS(&m_depth.resource));
  if (FAILED(hr)) return hr;
  m_depth.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  m_depth.width = width;
  m_depth.height = height;
  D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
  dsvDesc.Format = depthFormat;
  dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
  m_device->CreateDepthStencilView(m_depth.resource.Get(), &dsvDesc, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
  if (m_depth.srv == UINT(-1)) {
    m_depth.srv = AllocateDescriptor(m_freeSrv, m_nextSrv, cpuSrvCapacity);
    if (m_depth.srv == UINT(-1)) return E_OUTOFMEMORY;
  }
  D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
  srvDesc.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srvDesc.Texture2D.MipLevels = 1;
  D3D12_CPU_DESCRIPTOR_HANDLE srv = m_cpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
  srv.ptr += SIZE_T(m_depth.srv) * m_srvSize;
  m_device->CreateShaderResourceView(m_depth.resource.Get(), &srvDesc, srv);
  return S_OK;
}

HRESULT DeviceDX12::Resize(UINT targetWidth, UINT targetHeight) {
  if (Deferring()) {
    HRESULT result = E_FAIL;
    SyncCall([&] { result = Resize(targetWidth, targetHeight); });
    return result;
  }
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return DXGI_ERROR_DEVICE_REMOVED;
  if (m_native) {
    if (!targetWidth || !targetHeight) return E_INVALIDARG;
    const HRESULT result = m_native->Resize(targetWidth, targetHeight);
    if (SUCCEEDED(result)) {
      m_scene.width = width = targetWidth;
      m_scene.height = height = targetHeight;
    }
    return result;
  }
  if (!m_swapChain || targetWidth == 0 || targetHeight == 0) {
    return E_INVALIDARG;
  }

  // Everything recorded so far runs at the old size; then no command list references the old buffers.
  // The worker is idle after it: no Present or list of its own references the swap chain's buffers.
  if (!Submit() || !WaitForFence(m_fenceValue)) return DXGI_ERROR_DEVICE_REMOVED;
  WaitIdle();
  for (Frame& frame : m_frames) {
    DropRetired(frame);
  }

  // The scene's old content is dropped: the next frame redraws everything.
  if (m_target == &m_scene) {
    m_target = nullptr;
  }
  ReleaseTexture(m_scene);
  DropRetired(m_frames[m_frame]);
  const UINT depthSrv = m_depth.srv;
  m_depth = GpuResource();
  m_depth.srv = depthSrv;
  for (GpuResource& buffer : m_backBuffers) {
    buffer = GpuResource();
  }

  HRESULT hr = m_swapChain->ResizeBuffers(FrameCount, targetWidth, targetHeight, colorFormat, m_swapChainFlags);
  if (SUCCEEDED(hr)) {
    width = targetWidth;
    height = targetHeight;
    hr = CreateSizedResources();
  }
  m_backBuffer = m_swapChain->GetCurrentBackBufferIndex();
  m_frame = m_backBuffer % FrameCount;
  if (!CheckGpu("resizing the scene", hr)) return hr;
  if (!BeginRecording()) return DXGI_ERROR_DEVICE_REMOVED;
  return hr;
}

HRESULT DeviceDX12::CreatePipelineObjects() {
  D3D12_ROOT_PARAMETER parameters[2] = {};
  parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[0].Constants.ShaderRegister = 0;
  parameters[0].Constants.Num32BitValues = sizeof(DrawConstants) / 4;
  parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  D3D12_DESCRIPTOR_RANGE range = {};
  range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  range.NumDescriptors = 2;
  range.BaseShaderRegister = 0;
  parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[1].DescriptorTable.NumDescriptorRanges = 1;
  parameters[1].DescriptorTable.pDescriptorRanges = &range;
  parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

  // s0-s5: {point, linear} x {wrap, clamp, border}; the shader picks one from DrawConstants::address.
  D3D12_STATIC_SAMPLER_DESC samplers[6] = {};
  const D3D12_TEXTURE_ADDRESS_MODE modes[3] = {D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_BORDER};
  for (UINT i = 0; i < 6; ++i) {
    D3D12_STATIC_SAMPLER_DESC& s = samplers[i];
    s.Filter = i < 3 ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = modes[i % 3];
    s.MaxAnisotropy = 1;
    s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    s.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    s.ShaderRegister = i;
    s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  }

  D3D12_ROOT_SIGNATURE_DESC rootDesc = {};
  rootDesc.NumParameters = 2;
  rootDesc.pParameters = parameters;
  rootDesc.NumStaticSamplers = 6;
  rootDesc.pStaticSamplers = samplers;
  rootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
  ComPtr<ID3DBlob> serialized;
  ComPtr<ID3DBlob> errors;
  HRESULT hr = D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors);
  if (FAILED(hr)) return hr;
  hr = m_device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
  if (FAILED(hr)) return hr;

  const D3D_SHADER_MACRO lightmapped[] = {{"LIGHTMAPPED", "1"}, {nullptr, nullptr}};
  hr = Compile("VSMain", "vs_5_0", nullptr, m_vertexShader);
  if (FAILED(hr)) return hr;
  hr = Compile("VSMain", "vs_5_0", lightmapped, m_vertexShaderLightmapped);
  if (FAILED(hr)) return hr;
  return Compile("PSMain", "ps_5_0", nullptr, m_pixelShader);
}

ID3D12PipelineState* DeviceDX12::Pipeline(std::uint32_t key) {
  auto found = m_pipelines.find(key);
  if (found != m_pipelines.end()) {
    return found->second.Get();
  }

  const bool lightmapped = (key & keyLightmapped) != 0;
  const D3D12_INPUT_ELEMENT_DESC elements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"COLOR", 1, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
  };
  ID3DBlob* vertexShader = lightmapped ? m_vertexShaderLightmapped.Get() : m_vertexShader.Get();

  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = m_rootSignature.Get();
  desc.VS = {vertexShader->GetBufferPointer(), vertexShader->GetBufferSize()};
  desc.PS = {m_pixelShader->GetBufferPointer(), m_pixelShader->GetBufferSize()};
  desc.InputLayout = {elements, lightmapped ? 5u : 4u};

  const bool textureTarget = (key & keyTextureTarget) != 0;
  D3D12_RENDER_TARGET_BLEND_DESC& blend = desc.BlendState.RenderTarget[0];
  blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  blend.LogicOp = D3D12_LOGIC_OP_NOOP;
  if (key & keyBlend) {
    const std::uint32_t op = (key >> keyOpShift) & 7;
    blend.BlendEnable = TRUE;
    blend.SrcBlend = ColorBlend((key >> keySrcShift) & 15, true, textureTarget);
    blend.DestBlend = ColorBlend((key >> keyDstShift) & 15, false, textureTarget);
    blend.BlendOp = op ? static_cast<D3D12_BLEND_OP>(op) : D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = AlphaBlend(blend.SrcBlend);
    blend.DestBlendAlpha = AlphaBlend(blend.DestBlend);
    blend.BlendOpAlpha = blend.BlendOp;
  } else {
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  }

  desc.SampleMask = UINT_MAX;
  desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  switch ((key >> keyCullShift) & 3) {
    case D3DCULL_CW:
      desc.RasterizerState.CullMode = D3D12_CULL_MODE_FRONT;
      break;
    case D3DCULL_CCW:
      desc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
      break;
    default:
      desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
      break;
  }
  desc.RasterizerState.DepthClipEnable = TRUE;

  if (!textureTarget && (key & keyZEnable)) {
    const std::uint32_t func = (key >> keyZFuncShift) & 15;
    desc.DepthStencilState.DepthEnable = TRUE;
    desc.DepthStencilState.DepthWriteMask = (key & keyZWrite) ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = func ? static_cast<D3D12_COMPARISON_FUNC>(func) : D3D12_COMPARISON_FUNC_LESS_EQUAL;
  }

  switch ((key >> keyTopologyShift) & 3) {
    case 1:
      desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
      break;
    case 2:
      desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
      break;
    default:
      desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      break;
  }
  desc.NumRenderTargets = 1;
  desc.RTVFormats[0] = colorFormat;
  desc.DSVFormat = textureTarget ? DXGI_FORMAT_UNKNOWN : depthFormat;
  desc.SampleDesc.Count = 1;

  ComPtr<ID3D12PipelineState> pipeline;
  const HRESULT hr = m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline));
  if (FAILED(hr)) {
    // Cached as nullptr: a state that cannot be built is tried once, not on every draw (that froze the game).
    char line[160];
    std::snprintf(line, sizeof(line), "RendererDX12: no pipeline for state key 0x%08X (0x%08X); its draws are skipped\n",
                  key, static_cast<unsigned>(hr));
    OutputDebugStringA(line);
  }
  ID3D12PipelineState* result = pipeline.Get();
  m_pipelines.emplace(key, std::move(pipeline));
  return result;
}

DeviceDX12::Allocation DeviceDX12::Allocate(UINT64 size, UINT64 alignment) {
  Frame& frame = m_frames[m_frame];
  for (UploadPage& page : frame.pages) {
    const UINT64 offset = (page.used + alignment - 1) & ~(alignment - 1);
    if (offset + size <= page.size) {
      page.used = offset + size;
      return {page.cpu + offset, page.gpu + offset, page.buffer.Get(), offset};
    }
  }

  UploadPage page;
  page.size = std::max(uploadPageSize, (size + alignment + 0xFFFF) & ~UINT64(0xFFFF));
  D3D12_HEAP_PROPERTIES uploadHeap = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
  D3D12_RESOURCE_DESC desc = BufferDesc(page.size);
  if (!CheckGpu("allocating upload memory", m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc,
                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&page.buffer)))) return {};
  D3D12_RANGE noRead = {0, 0};
  void* cpu = nullptr;
  if (!CheckGpu("mapping upload memory", page.buffer->Map(0, &noRead, &cpu))) return {};
  page.cpu = static_cast<std::uint8_t*>(cpu);
  page.gpu = page.buffer->GetGPUVirtualAddress();
  page.used = size;  // a fresh page starts at offset 0, which satisfies every alignment
  frame.pages.push_back(std::move(page));
  UploadPage& added = frame.pages.back();
  return {added.cpu, added.gpu, added.buffer.Get(), 0};
}

void DeviceDX12::Transition(GpuResource& resource, D3D12_RESOURCE_STATES next) {
  if (resource.state == next) {
    return;
  }
  OpBarrier op;
  op.barrier = TransitionBarrier(resource.resource.Get(), resource.state, next);
  Record(op);
  resource.state = next;
  GpuResource* target = m_target ? m_target : &m_scene;
  if (&resource == target && next != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    m_targetBound = false;
  }
}

bool DeviceDX12::CheckGpu(const char* operation, HRESULT result) {
  if (SUCCEEDED(result)) return true;
  const HRESULT reason = m_device->GetDeviceRemovedReason();
  ReportDeviceLost(operation, FAILED(reason) ? reason : result);
  return false;
}

bool DeviceDX12::BeginRecording() {
  Frame& frame = m_frames[m_frame];
  // Once the slot's fence is reached the worker has submitted its lists and the GPU finished them: the allocators can
  // be reset, and the first list too (the worker records nothing on this slot's allocator before the Begin of a
  // later list, published after this).
  if (!WaitForFence(frame.fence) || !CheckGpu("resetting the allocator", frame.allocator->Reset()) ||
      !CheckGpu("resetting the callback allocator", frame.callbackAllocator->Reset())) return false;
  frame.listsUsed = frame.callbackListsUsed = 0;
  ID3D12GraphicsCommandList* list = NextList(frame.lists, frame.listsUsed);
  if (!list || !CheckGpu("resetting the command list", list->Reset(frame.allocator.Get(), nullptr))) return false;
  m_list = list;
  m_callbackOpen = false;
  for (UploadPage& page : frame.pages) {
    page.used = 0;
  }
  if (!frame.retired.empty()) m_reserveTaken = true;  // a burst releases them by the hundred: not a time to create more
  for (GpuResource& texture : frame.retired) {
    if (texture.srv != UINT(-1)) {
      m_texturePoolBytes += UINT64(texture.width) * texture.height * 4;
      m_reserveInPool += IsReserveTexture(texture);
      m_texturePool.push_back(std::move(texture));
    }
  }
  frame.retired.clear();
  // Bounded by memory, not count: a burst of balloons and names releases about a thousand small textures in one
  // frame and asks for as many right after, so a count limit would destroy and recreate most of them. Past this
  // much idle texture memory (or past what the descriptor heap can spare), the oldest are really released.
  constexpr UINT64 poolBytes = 64ull << 20;  // besides the balloon reserve (FillTextureReserve), 4 MB
  constexpr std::size_t poolCount = cpuSrvCapacity / 2;
  // The oldest go first. The newest kReserveCount 32x32 textures are the balloon reserve and stay: that is the size
  // released by the thousand, so keeping them is what stops a burst from creating them again.
  std::size_t reserveLeft = m_reserveInPool > kReserveCount ? m_reserveInPool - kReserveCount : 0;  // old 32x32 that may go
  UINT64 bytes = m_texturePoolBytes;
  std::size_t count = m_texturePool.size();
  const auto overLimit = [&] {
    return bytes > poolBytes + kReserveCount * kReserveSize * kReserveSize * 4 || count > poolCount;
  };
  // The pool holds thousands of textures: it is walked only when one of them has to go.
  if (reserveLeft > 0 || overLimit()) {
    auto keep = m_texturePool.begin();
    for (auto it = m_texturePool.begin(); it != m_texturePool.end(); ++it) {
      const bool reserve = IsReserveTexture(*it);
      if ((reserve && reserveLeft > 0) || (!reserve && overLimit())) {
        if (reserve) --reserveLeft, --m_reserveInPool;
        bytes -= UINT64(it->width) * it->height * 4;
        --count;
        FreeTextureDescriptors(*it);
        continue;
      }
      if (keep != it) *keep = std::move(*it);
      ++keep;
    }
    m_texturePool.erase(keep, m_texturePool.end());
    m_texturePoolBytes = bytes;
  }
  FillTextureReserve();
  m_gpuSrvUsed = 0;
  // The tables written in this slot's part of the heap before are gone.
  if (++m_tableCache->stamp == 0) {
    std::fill(std::begin(m_tableCache->stamps), std::end(m_tableCache->stamps), 0u);
    m_tableCache->stamp = 1;
  }
  m_tableTextures[0] = m_tableTextures[1] = nullptr;
  m_targetBound = false;
  m_pipeline = nullptr;
  m_rebind = false;
  ForgetInputBindings();

  OpBindRoot root;
  root.heap = m_gpuSrvHeap.Get();
  root.root = m_rootSignature.Get();
  Record(root);
  return true;
}

struct DeviceDX12::OpChunk {
  // Small enough that the worker starts early in the frame and little is left for the main thread at Submit.
  static constexpr std::size_t capacity = 16 * 1024;
  std::size_t size = 0;
  alignas(8) std::uint8_t data[capacity];
};

bool DeviceDX12::Submit() {
  return SubmitJob(false);
}

// The worker closes and executes the list, signals the fence and, with `present`, presents; the main thread does not
// wait for it.
bool DeviceDX12::SubmitJob(bool present) {
  if (m_lost || !CheckWorker()) return false;
  if (m_chunk && m_chunk->size) Publish();
  // A callback's list ends the frame: it goes after the game's lists, and the worker has no open list to close.
  ID3D12GraphicsCommandList* list = m_list;
  if (m_callbackOpen) {
    CloseCallbackList();
    list = nullptr;
  }
  ++m_fenceValue;
  m_frames[m_frame].fence = m_fenceValue;
  PublishJob({JobKind::Submit, nullptr, list, nullptr, m_fenceValue, present});
  m_list = nullptr;
  return true;
}

void DeviceDX12::PublishJob(const Job& job) {
  AcquireSRWLockExclusive(&m_queueLock);
  m_published.push_back(job);
  ++m_outstanding;
  ReleaseSRWLockExclusive(&m_queueLock);
  WakeConditionVariable(&m_queueWake);
}

ID3D12GraphicsCommandList* DeviceDX12::NextList(std::vector<ComPtr<ID3D12GraphicsCommandList>>& pool, UINT& used) {
  if (used == pool.size()) {
    // Made on the spare allocator and closed at once: it is reset on the frame's allocator before it records.
    ComPtr<ID3D12GraphicsCommandList> list;
    if (!CheckGpu("creating a command list",
                  m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_spareAllocator.Get(), nullptr, IID_PPV_ARGS(&list))) ||
        !CheckGpu("closing a new command list", list->Close())) return nullptr;
    pool.push_back(std::move(list));
  }
  return pool[used++].Get();
}

// The game's next commands go into a new list after a callback's: the worker resets it once it has closed the
// previous one on the same allocator.
void DeviceDX12::BeginGameList() {
  Frame& frame = m_frames[m_frame];
  ID3D12GraphicsCommandList* list = NextList(frame.lists, frame.listsUsed);
  if (!list) return;
  PublishJob({JobKind::Begin, nullptr, list, frame.allocator.Get(), 0, false});
  m_list = list;
}

void DeviceDX12::OpenCallbackList() {
  Frame& frame = m_frames[m_frame];
  ID3D12GraphicsCommandList* list = NextList(frame.callbackLists, frame.callbackListsUsed);
  if (!list || !CheckGpu("resetting a callback command list", list->Reset(frame.callbackAllocator.Get(), nullptr))) return;
  m_list = list;
  m_callbackOpen = true;
}

void DeviceDX12::CloseCallbackList() {
  ID3D12GraphicsCommandList* list = m_list;
  m_callbackOpen = false;
  m_list = nullptr;
  if (!CheckGpu("closing a callback command list", list->Close())) return;
  PublishJob({JobKind::Append, nullptr, list, nullptr, 0, false});
}

bool DeviceDX12::CheckWorker() {
  AcquireSRWLockExclusive(&m_queueLock);
  const HRESULT error = m_workerError;
  const char* where = m_workerWhere;
  ReleaseSRWLockExclusive(&m_queueLock);
  return SUCCEEDED(error) || CheckGpu(where, error);
}

bool DeviceDX12::WaitForFence(UINT64 value) {
  if (m_lost) return false;
  UINT64 done = m_fence->GetCompletedValue();
  if (done < value) {
    // The worker may not have signalled it yet, or have failed before: then it never will. Only that signal is
    // waited for, not the jobs queued after it (the frame just submitted and its Present).
    WaitSubmitted(value);
    if (!CheckWorker()) return false;
    if (!CheckGpu("arming the GPU fence", m_fence->SetEventOnCompletion(value, m_fenceEvent))) return false;
    for (;;) {
      const DWORD wait = WaitForSingleObject(m_fenceEvent, 5000);
      if (wait == WAIT_FAILED) return CheckGpu("waiting for the GPU", HRESULT_FROM_WIN32(GetLastError()));
      done = m_fence->GetCompletedValue();
      if (wait != WAIT_TIMEOUT || done >= value) break;
      // Slow work is not removal. Keep the same event armed and all referenced resources alive.
      if (!CheckGpu("waiting for the GPU", m_device->GetDeviceRemovedReason())) return false;
    }
  }
  // Removal reports UINT64_MAX even on the first poll. A wakeup alone never authorizes reuse.
  if (done == UINT64_MAX) return CheckGpu("waiting for the GPU", DXGI_ERROR_DEVICE_REMOVED);
  if (done < value) return CheckGpu("waiting for the GPU", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
  return true;
}

// Callbacks record into a list of their own on the main thread, in the game's order: the game's list so far goes to
// the worker to be closed, and the callback's list stays open (ops apply to it at once) until the game needs its own
// state again (Rebind), so consecutive callbacks share it.
class DeviceDX12::DirectScope {
public:
  explicit DirectScope(DeviceDX12& device) : m_device(device), m_previous(device.m_direct) {
    if (!device.m_callbackOpen && !device.m_lost) {
      if (device.m_chunk && device.m_chunk->size) device.Publish();
      device.PublishJob({JobKind::Close, nullptr, device.m_list, nullptr, 0, false});
      device.OpenCallbackList();
    }
    device.m_direct = true;
  }
  ~DirectScope() {
    m_device.m_direct = m_previous;
  }
  DirectScope(const DirectScope&) = delete;
  DirectScope& operator=(const DirectScope&) = delete;

private:
  DeviceDX12& m_device;
  bool m_previous;
};

namespace {
  void ReplayChunk(ID3D12Device* device, ID3D12GraphicsCommandList* list, const std::uint8_t* at, std::size_t size) {
    for (const std::uint8_t* end = at + size; at < end;) at += Apply(device, list, at);
  }
}

template <class Op>
void DeviceDX12::Record(const Op& op) {
  static_assert(std::is_trivially_copyable_v<Op> && alignof(Op) <= 8 && OpSize<Op> <= OpChunk::capacity);
  // After a loss the list is closed for good: nothing more goes into it.
  if (m_lost) return;
  if (m_counts) ++m_counts->ops[std::size_t(op.type)];
  // Into a callback's list: barriers, copies and queries keep the callback's bindings, which the next callback may
  // still use (RendererDX12Draw::continued). The game's state-dependent commands go through Rebind first.
  if (m_direct || m_callbackOpen) {
    Apply(m_device.Get(), m_list, reinterpret_cast<const std::uint8_t*>(&op));
    return;
  }
  if (!m_chunk) {
    m_chunk = TakeChunk();
  } else if (m_chunk->size + OpSize<Op> > OpChunk::capacity) {
    Publish();
    m_chunk = TakeChunk();
  }
  std::memcpy(m_chunk->data + m_chunk->size, &op, sizeof(Op));
  m_chunk->size += OpSize<Op>;
}

DeviceDX12::OpChunk* DeviceDX12::TakeChunk() {
  AcquireSRWLockExclusive(&m_queueLock);
  OpChunk* chunk = nullptr;
  if (!m_freeChunks.empty()) {
    chunk = m_freeChunks.back();
    m_freeChunks.pop_back();
  }
  ReleaseSRWLockExclusive(&m_queueLock);
  if (!chunk) {
    chunk = new OpChunk;
    AcquireSRWLockExclusive(&m_queueLock);
    m_chunks.push_back(chunk);
    ReleaseSRWLockExclusive(&m_queueLock);
  }
  chunk->size = 0;
  return chunk;
}

void DeviceDX12::Publish() {
  OpChunk* chunk = m_chunk;
  m_chunk = nullptr;
  PublishJob({JobKind::Replay, chunk, m_list, nullptr, 0, false});
}

void DeviceDX12::WaitSubmitted(UINT64 value) {
  AcquireSRWLockExclusive(&m_queueLock);
  while (m_submittedFence < value && SUCCEEDED(m_workerError) && m_outstanding != 0) {
    SleepConditionVariableSRW(&m_idleWake, &m_queueLock, INFINITE, 0);
  }
  ReleaseSRWLockExclusive(&m_queueLock);
}

void DeviceDX12::WaitIdle() {
  AcquireSRWLockExclusive(&m_queueLock);
  while (m_outstanding != 0) SleepConditionVariableSRW(&m_idleWake, &m_queueLock, INFINITE, 0);
  ReleaseSRWLockExclusive(&m_queueLock);
}

void DeviceDX12::Drain() {
  WaitIdle();
  if (!m_chunk) return;
  // After a failure of the worker nothing more is recorded (CheckWorker reports it).
  AcquireSRWLockExclusive(&m_queueLock);
  const bool failed = FAILED(m_workerError);
  ReleaseSRWLockExclusive(&m_queueLock);
  if (failed) {
    m_chunk->size = 0;
    return;
  }
  // The worker is idle and only the main thread publishes: the list is this thread's now.
  if (!m_lost) ReplayChunk(m_device.Get(), m_list, m_chunk->data, m_chunk->size);
  m_chunk->size = 0;
}

DWORD WINAPI DeviceDX12::WorkerMain(void* self) {
  static_cast<DeviceDX12*>(self)->WorkerLoop();
  return 0;
}

void DeviceDX12::WorkerLoop() {
  AcquireSRWLockExclusive(&m_queueLock);
  for (;;) {
    if (m_publishedHead == m_published.size()) {
      m_published.clear();
      m_publishedHead = 0;
      if (m_stop) break;
      SleepConditionVariableSRW(&m_queueWake, &m_queueLock, INFINITE, 0);
      continue;
    }
    const Job job = m_published[m_publishedHead++];
    const bool failed = FAILED(m_workerError);
    ReleaseSRWLockExclusive(&m_queueLock);
    // The lists, the queue and the swap chain stay valid while jobs are outstanding: Resize, Close and StopWorker
    // wait for the worker first.
    if (!failed) RunJob(job);
    AcquireSRWLockExclusive(&m_queueLock);
    if (job.chunk) m_freeChunks.push_back(job.chunk);
    if (--m_outstanding == 0) WakeAllConditionVariable(&m_idleWake);
  }
  ReleaseSRWLockExclusive(&m_queueLock);
}

void DeviceDX12::RunJob(const Job& job) {
  const char* where = nullptr;
  HRESULT hr = S_OK;
  switch (job.kind) {
  case JobKind::Replay:
    ReplayChunk(m_device.Get(), job.list, job.chunk->data, job.chunk->size);
    return;
  case JobKind::Begin:
    hr = job.list->Reset(job.allocator, nullptr);
    where = "resetting the command list";
    break;
  case JobKind::Close:
    hr = job.list->Close();
    if (SUCCEEDED(hr)) ExecutePending(job.list);
    where = "closing the command list";
    break;
  case JobKind::Append:
    ExecutePending(job.list);
    return;
  case JobKind::Submit:
    break;
  }
  if (job.kind != JobKind::Submit) {
    if (FAILED(hr)) {
      AcquireSRWLockExclusive(&m_queueLock);
      m_workerError = hr;
      m_workerWhere = where;
      ReleaseSRWLockExclusive(&m_queueLock);
    }
    return;
  }
  if (job.list) {
    hr = job.list->Close();
    if (SUCCEEDED(hr)) ExecutePending(job.list);
  }
  if (FAILED(hr)) {
    where = "closing the command list";
  } else {
    FlushPending();
    hr = m_queue->Signal(m_fence.Get(), job.fence);
    InterlockedIncrement(&m_signals);
    if (FAILED(hr)) {
      where = "signalling the GPU fence";
    } else {
      // Before Present: the main thread waiting for this fence (WaitForFence) can arm its event now.
      AcquireSRWLockExclusive(&m_queueLock);
      m_submittedFence = job.fence;
      ReleaseSRWLockExclusive(&m_queueLock);
      WakeAllConditionVariable(&m_idleWake);
    }
  }
  if (SUCCEEDED(hr) && job.present) {
    // ALLOW_TEARING is only valid with sync interval 0 and not in exclusive fullscreen (this renderer never enters it).
    LARGE_INTEGER start = {}, end = {};
    if (m_gpuTimer) QueryPerformanceCounter(&start);
    hr = m_uncapped ? m_swapChain->Present(0, m_swapChainFlags ? DXGI_PRESENT_ALLOW_TEARING : 0) : m_swapChain->Present(1, 0);
    if (m_gpuTimer) {
      QueryPerformanceCounter(&end);
      InterlockedExchangeAdd64(&m_presentTicks, end.QuadPart - start.QuadPart);
    }
    if (FAILED(hr)) where = "presenting";
  }
  if (FAILED(hr)) {
    AcquireSRWLockExclusive(&m_queueLock);
    m_workerError = hr;
    m_workerWhere = where;
    ReleaseSRWLockExclusive(&m_queueLock);
  }
}

// Each list goes to the GPU as soon as it is closed, in recording order (resource states carry from one to the next):
// the GPU starts on the frame while the rest of it is still recorded, instead of waiting for Submit.
void DeviceDX12::ExecutePending(ID3D12CommandList* list) {
  if (!m_optimized || !m_earlySubmit) {
    m_pendingLists.push_back(list);
    return;
  }
  FlushPending();
  m_queue->ExecuteCommandLists(1, &list);
  InterlockedIncrement(&m_executes);
}

void DeviceDX12::FlushPending() {
  if (m_pendingLists.empty()) return;
  m_queue->ExecuteCommandLists(UINT(m_pendingLists.size()), m_pendingLists.data());
  InterlockedIncrement(&m_executes);
  m_pendingLists.clear();
}

void DeviceDX12::StopWorker() {
  if (m_worker) {
    AcquireSRWLockExclusive(&m_queueLock);
    m_stop = true;
    ReleaseSRWLockExclusive(&m_queueLock);
    WakeConditionVariable(&m_queueWake);
    WaitForSingleObject(m_worker, INFINITE);
    CloseHandle(m_worker);
    m_worker = nullptr;
  }
  for (OpChunk* chunk : m_chunks) delete chunk;
  m_chunks.clear();
  m_freeChunks.clear();
  m_published.clear();
  m_publishedHead = 0;
  m_outstanding = 0;
  m_chunk = nullptr;
  m_direct = false;
  m_callbackOpen = false;
}

void DeviceDX12::Mark(const char* point) {
  if (!m_gpuTimer) return;
  if (Defer([this, point] { Mark(point); })) return;
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  UINT& count = m_gpuTimer->marks[m_frame];
  if (count >= GpuTimer::maxMarks) return;
  m_gpuTimer->names[m_frame][count] = point;
  OpQuery op;
  op.index = m_frame * GpuTimer::maxMarks + count;
  op.heap = m_gpuTimer->heap.Get();
  Record(op);
  ++count;
}

void DeviceDX12::CollectGpuTimes(UINT frame) {
  GpuTimer& timer = *m_gpuTimer;
  timer.presentTicks += InterlockedExchange64(&m_presentTicks, 0);
  const UINT count = timer.marks[frame];
  timer.marks[frame] = 0;
  if (count < 2) {
    Mark("frame start");
    return;
  }
  UINT64* ticks = nullptr;
  const D3D12_RANGE range = {frame * GpuTimer::maxMarks * sizeof(UINT64), (frame + 1) * GpuTimer::maxMarks * sizeof(UINT64)};
  if (SUCCEEDED(timer.readback->Map(0, &range, reinterpret_cast<void**>(&ticks)))) {
    const UINT64* t = ticks + frame * GpuTimer::maxMarks;
    for (UINT i = 1; i < count; ++i) {
      timer.sums[i] += double(t[i] - t[i - 1]) * 1000.0 / double(timer.frequency);
      timer.sumNames[i] = timer.names[frame][i];
    }
    timer.sums[0] += double(t[count - 1] - t[0]) * 1000.0 / double(timer.frequency);
    if (m_counts) {
      m_counts->gpuMs += double(t[count - 1] - t[0]) * 1000.0 / double(timer.frequency);
      ++m_counts->gpuFrames;
    }
    const D3D12_RANGE none = {0, 0};
    timer.readback->Unmap(0, &none);
    ++timer.frames;
  }
  const ULONGLONG now = GetTickCount64();
  if (now - timer.lastLog >= 5000 && timer.frames) {
    char line[1024];
    int at = std::snprintf(line, sizeof(line), "RendererDX12: GPU ms/frame over %u frames: total %.3f", timer.frames, timer.sums[0] / timer.frames);
    for (UINT i = 1; i < GpuTimer::maxMarks && timer.sumNames[i]; ++i) {
      at += std::snprintf(line + at, sizeof(line) - at, ", until %s %.3f", timer.sumNames[i], timer.sums[i] / timer.frames);
      if (at >= int(sizeof(line))) break;
    }
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    LogDX12("%s; CPU in Present %.3f ms, uncapped %d, tearing %d", line,
            double(timer.presentTicks) * 1000.0 / double(frequency.QuadPart) / timer.frames, m_uncapped ? 1 : 0, m_swapChainFlags ? 1 : 0);
    LogDX12("RendererDX12: textures: %u created (%.1f ms), %u reused, %u released, %zu pooled", timer.texturesCreated,
            timer.createMs, timer.texturesReused, timer.texturesReleased, m_texturePool.size());
    const std::size_t* q = timer.queueMax;
    LogDX12("RendererDX12: largest queues: opaque %zu, depthAlpha %zu, alphaTested %zu, noDepthAlpha %zu, alpha %zu, "
            "secondaryAlpha %zu, depthAdditive %zu, additive %zu, noDepthAdditive %zu, customBlend %zu, topmostAlpha %zu, "
            "highAlphaRef %zu, noDepthCustom %zu",
            q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], q[8], q[9], q[10], q[11], q[12]);
    for (const auto& [size, count] : timer.createdSizes) {
      if (count >= 5) LogDX12("RendererDX12:   created %ux%u x%u", size >> 16, size & 0xFFFF, count);
    }
    GpuTimer fresh;
    fresh.heap = timer.heap;
    fresh.readback = timer.readback;
    fresh.frequency = timer.frequency;
    fresh.lastLog = now;
    *m_gpuTimer = std::move(fresh);
  }
  Mark("frame start");
}

bool DeviceDX12::Flush() {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_native) return m_native->Flush();
  return Submit() && BeginRecording();
}

HRESULT DeviceDX12::Present() {
  if (Deferring()) {
    HRESULT result = E_FAIL;
    SyncCall([&] { result = Present(); });
    return result;
  }
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_native) {
    if (HasFrameCallbacksDX12()) RunFrameCallbacksDX12(*this);
    return m_native->Present(m_uncapped);
  }
  if (m_lost || !CheckWorker()) {
    return DXGI_ERROR_DEVICE_REMOVED;
  }
  // Dependent plugins draw over the finished frame (scene and HUD) before it is copied to the swap chain. The frame
  // so far is in the list first: a capture tool (RenderDocCapture) ends its capture there.
  if (HasFrameCallbacksDX12()) {
    Drain();
    RunFrameCallbacksDX12(*this);
  }
  if (m_lost) return DXGI_ERROR_DEVICE_REMOVED;
  // Tracked here: the swap chain's own index moves only when the worker has presented. Flip-model back buffers are
  // presented in turn.
  GpuResource& backBuffer = m_backBuffers[m_backBuffer];
  m_backBuffer = (m_backBuffer + 1) % FrameCount;
  Transition(m_scene, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Transition(backBuffer, D3D12_RESOURCE_STATE_COPY_DEST);
  Record(OpCopyResource{OpType::CopyResource, backBuffer.resource.Get(), m_scene.resource.Get()});
  Transition(backBuffer, D3D12_RESOURCE_STATE_PRESENT);
  if (m_gpuTimer && m_gpuTimer->marks[m_frame]) {
    Mark("present copy");
    Record(OpResolve{OpType::Resolve, m_frame * GpuTimer::maxMarks, m_gpuTimer->marks[m_frame], m_gpuTimer->heap.Get(),
                     m_gpuTimer->readback.Get(), UINT64(m_frame) * GpuTimer::maxMarks * sizeof(UINT64)});
  }
  if (!SubmitJob(true)) return DXGI_ERROR_DEVICE_REMOVED;
  m_frame = (m_frame + 1) % FrameCount;
  if (!BeginRecording()) return DXGI_ERROR_DEVICE_REMOVED;
  // The slot's previous frame is finished (BeginRecording waited for it): its timestamps can be read.
  if (m_gpuTimer) CollectGpuTimes(m_frame);
  if (m_counts) RollStats();
  return S_OK;
}

void DeviceDX12::RollStats() {
  Counts& c = *m_counts;
  ++c.frames;
  const ULONGLONG now = GetTickCount64();
  if (!c.start) c.start = now;
  if (now - c.start < 1000) return;
  const float n = float(c.frames);
  const auto per = [&](UINT64 value) { return float(value) / n; };
  const UINT64* o = c.ops;
  RendererDX12Stats s = {};
  s.frames = n * 1000.0f / float(now - c.start);
  s.draws = per(o[std::size_t(OpType::Draw)] + o[std::size_t(OpType::DrawIndexed)]);
  s.pipelines = per(o[std::size_t(OpType::Pipeline)]);
  s.rootBinds = per(o[std::size_t(OpType::BindRoot)]);
  s.tables = per(o[std::size_t(OpType::Table)]);
  s.tablesReused = per(c.tablesReused);
  s.descriptorCopies = per(o[std::size_t(OpType::CopyDescriptors)] * 2);
  s.constants = per(o[std::size_t(OpType::Constants)]);
  s.vertexBinds = per(o[std::size_t(OpType::VertexBuffer)] + o[std::size_t(OpType::IndexBuffer)]);
  s.barriers = per(o[std::size_t(OpType::Barrier)]);
  s.copies = per(o[std::size_t(OpType::CopyRegion)] + o[std::size_t(OpType::CopyResource)]);
  s.executes = float(InterlockedExchange(&m_executes, 0)) / n;
  s.signals = float(InterlockedExchange(&m_signals, 0)) / n;
  s.gpuMs = c.gpuFrames ? float(c.gpuMs / c.gpuFrames) : 0.0f;
  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  const LONGLONG waited = m_waitTicks;
  s.waitMs = float(double(waited - m_statsWaitTicks) * 1000.0 / double(frequency.QuadPart)) / n;
  s.sortedEntries = per(c.sorted);
  s.sortMs = float(double(c.sortTicks) * 1000.0 / double(frequency.QuadPart)) / n;
  m_statsWaitTicks = waited;
  AcquireSRWLockExclusive(&m_statsLock);
  const bool log = now - m_statsLogged >= 5000;
  m_stats = s;
  ReleaseSRWLockExclusive(&m_statsLock);
  if (log) {
    m_statsLogged = now;
    char gpu[48];
    if (m_gpuTimer) {
      std::snprintf(gpu, sizeof(gpu), "%.3f ms", s.gpuMs);
    } else {
      std::snprintf(gpu, sizeof(gpu), "off (RENDERERDX12_GPUTIME=1)");
    }
    LogDX12("RendererDX12: per frame at %.0f FPS: %.0f draws, %.0f pipelines, %.1f root binds, %.0f tables (%.0f reused), "
            "%.0f descriptor copies, %.0f constants, %.0f vertex/index binds, %.0f barriers, %.1f copies, %.2f executes, "
            "%.2f signals; %.0f sorted entries in %.3f ms; GPU %s; game thread waited %.3f ms; optimized %d, "
            "early submit %d, render thread %d",
            s.frames, s.draws, s.pipelines, s.rootBinds, s.tables, s.tablesReused, s.descriptorCopies, s.constants, s.vertexBinds,
            s.barriers, s.copies, s.executes, s.signals, s.sortedEntries, s.sortMs, gpu, s.waitMs, m_optimized ? 1 : 0,
            m_earlySubmit ? 1 : 0,
            m_renderThread ? 1 : 0);
  }
  c = Counts();
  c.start = now;
}

bool DeviceDX12::Stats(RendererDX12Stats& out) {
  if (!m_counts) return false;
  AcquireSRWLockExclusive(&m_statsLock);
  out = m_stats;
  ReleaseSRWLockExclusive(&m_statsLock);
  return true;
}


namespace {
  const char* DredOperation(D3D12_AUTO_BREADCRUMB_OP op) {
    switch (op) {
    case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return "SetMarker";
    case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return "BeginEvent";
    case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return "EndEvent";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return "DrawInstanced";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return "DrawIndexedInstanced";
    case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return "CopyBufferRegion";
    case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return "CopyTextureRegion";
    case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return "CopyResource";
    case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE: return "ResolveSubresource";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return "ClearRenderTargetView";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW: return "ClearDepthStencilView";
    case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return "ResourceBarrier";
    case D3D12_AUTO_BREADCRUMB_OP_EXECUTEBUNDLE: return "ExecuteBundle";
    case D3D12_AUTO_BREADCRUMB_OP_PRESENT: return "Present";
    default: return "other";
    }
  }
}

void DeviceDX12::ReportDeviceLost(const char* where, HRESULT result) {
  if (m_lost) {
    return;
  }
  m_lost = true;
  LogDX12("RendererDX12: the GPU stopped answering while %s (0x%08X: %s); nothing more is drawn, restart the game",
          where, static_cast<unsigned>(result),
          result == DXGI_ERROR_DEVICE_HUNG ? "a command ran too long, the driver was reset" :
          result == DXGI_ERROR_DEVICE_RESET ? "the driver was reset" :
          result == DXGI_ERROR_DEVICE_REMOVED ? "device removed" :
          result == DXGI_ERROR_DRIVER_INTERNAL_ERROR ? "driver internal error" :
          result == DXGI_ERROR_INVALID_CALL ? "an invalid command (bad resource or state)" : "see the code");
  ComPtr<ID3D12DeviceRemovedExtendedData> dred;
  if (FAILED(m_device.As(&dred))) {
    LogDX12("RendererDX12: no DRED data (unsupported by this Windows or driver)");
    return;
  }
  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs = {};
  if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&breadcrumbs))) {
    // Each command list: the operations it recorded, and how many the GPU finished. The first list not finished
    // holds the command that hung or faulted.
    for (const D3D12_AUTO_BREADCRUMB_NODE* node = breadcrumbs.pHeadAutoBreadcrumbNode; node; node = node->pNext) {
      const UINT done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
      if (done >= node->BreadcrumbCount) {
        continue;
      }
      LogDX12("RendererDX12: DRED: a command list stopped after %u of %u operations:", done, node->BreadcrumbCount);
      const UINT first = done > 8 ? done - 8 : 0;
      for (UINT index = first; index < node->BreadcrumbCount && index < done + 4; ++index) {
        LogDX12("RendererDX12: DRED:   %s%u %s", index == done ? "-> " : "   ", index, DredOperation(node->pCommandHistory[index]));
      }
    }
  }
  D3D12_DRED_PAGE_FAULT_OUTPUT fault = {};
  if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&fault)) && fault.PageFaultVA) {
    LogDX12("RendererDX12: DRED: GPU page fault at 0x%llX (%s)", static_cast<unsigned long long>(fault.PageFaultVA),
            fault.pHeadRecentFreedAllocationNode ? "near a resource freed just before" :
            fault.pHeadExistingAllocationNode ? "in a live resource" : "in no known resource");
  }
}

void DeviceDX12::SetRenderTarget(GpuResource* target) {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (target == &m_scene) {
    target = nullptr;
  }
  if (target != m_target) {
    m_target = target;
    m_targetBound = false;
  }
}

void DeviceDX12::BindTarget() {
  Rebind();
  GpuResource& target = m_target ? *m_target : m_scene;
  Transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET);
  if (m_targetBound) {
    return;
  }

  OpTargets targets;
  targets.rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
  targets.rtv.ptr += SIZE_T(target.rtv) * m_rtvSize;
  targets.depth = m_target ? FALSE : TRUE;
  targets.dsv = {};
  if (!m_target) {
    Transition(m_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    targets.dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
  }
  Record(targets);
  Record(OpViewport{OpType::Viewport, target.width, target.height});
  m_targetBound = true;
}

void DeviceDX12::Clear(bool color, bool depth, DWORD argb) {
  if (Defer([this, color, depth, argb] { Clear(color, depth, argb); })) return;
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (m_native) return m_native->Clear(m_target, color, depth, argb);
  BindTarget();
  if (color) {
    GpuResource& target = m_target ? *m_target : m_scene;
    OpClearColor op = {OpType::ClearColor,
                       {((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f, (argb & 0xFF) / 255.0f, (argb >> 24) / 255.0f},
                       m_rtvHeap->GetCPUDescriptorHandleForHeapStart()};
    op.rtv.ptr += SIZE_T(target.rtv) * m_rtvSize;
    Record(op);
  }
  if (depth && !m_target) {
    Record(OpClearDepth{OpType::ClearDepth, m_dsvHeap->GetCPUDescriptorHandleForHeapStart()});
  }
}

GpuResource* DeviceDX12::Bound(UINT stage) {
  GpuResource* resource = state.textures[stage];
  return resource && resource->resource ? resource : &m_white;
}

void DeviceDX12::Draw(D3DPRIMITIVETYPE type, UINT primitiveCount, const void* vertices, UINT vertexCount, UINT stride, const std::uint16_t* indices,
                      UINT indexCount, bool lightmapped) {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (primitiveCount == 0 || vertexCount == 0) {
    return;
  }

  D3D_PRIMITIVE_TOPOLOGY topology;
  std::uint32_t topologyType = 0;
  UINT count;
  switch (type) {
    case D3DPT_POINTLIST:
      topology = D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
      topologyType = 2;
      count = primitiveCount;
      break;
    case D3DPT_LINELIST:
      topology = D3D_PRIMITIVE_TOPOLOGY_LINELIST;
      topologyType = 1;
      count = primitiveCount * 2;
      break;
    case D3DPT_LINESTRIP:
      topology = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
      topologyType = 1;
      count = primitiveCount + 1;
      break;
    case D3DPT_TRIANGLESTRIP:
      topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
      count = primitiveCount + 2;
      break;
    case D3DPT_TRIANGLEFAN:
      topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
      count = primitiveCount * 3;
      break;
    default:
      topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
      count = primitiveCount * 3;
      break;
  }

  if (type == D3DPT_TRIANGLEFAN) {
    m_fanIndices.resize(count);
    for (UINT i = 0; i < primitiveCount; ++i) {
      std::uint16_t* triangle = &m_fanIndices[i * 3];
      if (indices) {
        triangle[0] = indices[0];
        triangle[1] = indices[i + 1];
        triangle[2] = indices[i + 2];
      } else {
        triangle[0] = 0;
        triangle[1] = std::uint16_t(i + 1);
        triangle[2] = std::uint16_t(i + 2);
      }
    }
    indices = m_fanIndices.data();
  } else if (indices) {
    count = std::min(count, indexCount);
  }

  const bool textureTarget = m_target != nullptr;
  const GpuResource& target = textureTarget ? *m_target : m_scene;
  DerivedState& derived = m_derived;
  if (!m_optimized || derived.version != state.version || derived.target != &target || derived.lightmapped != lightmapped ||
      derived.targetWidth != target.width || derived.targetHeight != target.height) {
    derived.version = state.version;
    derived.target = &target;
    derived.targetWidth = target.width;
    derived.targetHeight = target.height;
    derived.lightmapped = lightmapped;
    DeriveState(derived, target, textureTarget, lightmapped);
  }
  const auto key = derived.key | (topologyType << keyTopologyShift);
  if (m_native) {
    return m_native->Draw(m_target, topology, count, vertices, vertexCount, stride, indices, key, derived.constants,
                          state.textures[0], state.textures[1]);
  }
  DrawRaw(topology, count, vertices, vertexCount, stride, indices, key, derived.constants, Bound(0), Bound(1));
}

void DeviceDX12::DeriveState(DerivedState& derived, const GpuResource& target, bool textureTarget, bool lightmapped) {
  const DWORD* rs = state.render;
  std::uint32_t key = (rs[D3DRS_CULLMODE] & 3) << keyCullShift;
  if (rs[D3DRS_ALPHABLENDENABLE]) {
    key |= keyBlend | ((rs[D3DRS_SRCBLEND] & 15) << keySrcShift) | ((rs[D3DRS_DESTBLEND] & 15) << keyDstShift) | ((rs[D3DRS_BLENDOP] & 7) << keyOpShift);
  }
  if (!textureTarget && rs[D3DRS_ZENABLE]) {
    key |= keyZEnable | ((rs[D3DRS_ZFUNC] & 15) << keyZFuncShift);
    if (rs[D3DRS_ZWRITEENABLE]) {
      key |= keyZWrite;
    }
  }
  if (lightmapped) key |= keyLightmapped;
  if (textureTarget) key |= keyTextureTarget;
  derived.key = key;

  DrawConstants& constants = derived.constants;
  constants.targetWidth = float(target.width);
  constants.targetHeight = float(target.height);
  for (UINT stage = 0; stage < 2; ++stage) {
    const DWORD* ts = state.textureStage[stage];
    const DWORD* ss = state.sampler[stage];
    constants.stage[stage][0] = ts[D3DTSS_COLOROP];
    constants.stage[stage][1] = ts[D3DTSS_COLORARG1];
    constants.stage[stage][2] = ts[D3DTSS_COLORARG2];
    constants.stage[stage][3] = ts[D3DTSS_ALPHAOP];
    constants.stage[stage][4] = ts[D3DTSS_ALPHAARG1];
    constants.stage[stage][5] = ts[D3DTSS_ALPHAARG2];
    const bool linearFilter = ss[D3DSAMP_MAGFILTER] >= D3DTEXF_LINEAR || ss[D3DSAMP_MINFILTER] >= D3DTEXF_LINEAR;
    constants.address[stage] = (ss[D3DSAMP_ADDRESSU] & 0xFF) | (linearFilter ? 0x100u : 0u);
    constants.coordinate[stage] = lightmapped ? (ts[D3DTSS_TEXCOORDINDEX] & 1) : 0;
  }
  constants.alphaTest = rs[D3DRS_ALPHATESTENABLE] ? 1 : 0;
  constants.alphaFunction = rs[D3DRS_ALPHAFUNC];
  constants.alphaReference = rs[D3DRS_ALPHAREF] & 0xFF;
  constants.fog = ((rs[D3DRS_FOGENABLE] && rs[D3DRS_FOGTABLEMODE] == D3DFOG_NONE) ? 1u : 0u) | (rs[D3DRS_SPECULARENABLE] ? 2u : 0u);
  constants.fogColor = rs[D3DRS_FOGCOLOR];
  constants.textureFactor = rs[D3DRS_TEXTUREFACTOR];
}

void DeviceDX12::DrawRaw(D3D_PRIMITIVE_TOPOLOGY topology, UINT count, const void* vertices, UINT vertexCount, UINT stride,
                         const std::uint16_t* indices, std::uint32_t key, const DrawConstants& constants, GpuResource* texture0,
                         GpuResource* texture1) {
  // Consecutive draws mostly share their pipeline: the last one found is kept instead of hashing the key again.
  ID3D12PipelineState* pipeline;
  if (m_optimized && key == m_lastPipelineKey) {
    pipeline = m_lastPipeline;
  } else {
    pipeline = Pipeline(key);
    if (!pipeline) {
      return;
    }
    m_lastPipelineKey = key;
    m_lastPipeline = pipeline;
  }
  Rebind();

  // Descriptors first: running out flushes, which recycles this frame's upload memory.
  if (m_gpuSrvUsed < 2 || m_tableTextures[0] != texture0 || m_tableTextures[1] != texture1) {
    // A pair of textures bound earlier in this frame: its table is still in this slot's part of the heap, unchanged
    // (only appended to), so it is bound again without copying descriptors (a sprite atlas page alternating with the
    // white texture, a model's few textures).
    static_assert(cpuSrvCapacity <= 1u << 14, "two srv indices in the key");
    const std::uint32_t key = texture0->srv << 14 | texture1->srv;
    TableCache& cache = *m_tableCache;
    const UINT slot = (key * 2654435761u) >> 20 & (TableCache::size - 1);
    if (m_optimized && m_tableReuse && cache.stamps[slot] == cache.stamp && cache.keys[slot] == key && m_gpuSrvUsed >= 2) {
      const UINT base = cache.bases[slot];
      m_tableTextures[0] = texture0;
      m_tableTextures[1] = texture1;
      OpTable table;
      table.table = m_gpuSrvHeap->GetGPUDescriptorHandleForHeapStart();
      table.table.ptr += UINT64(base) * m_srvSize;
      Record(table);
      if (m_counts) ++m_counts->tablesReused;
      goto tableBound;
    }
    if (m_gpuSrvUsed + 2 > gpuSrvPerFrame) {
      if (!Flush()) return;
    }
    const UINT base = m_frame * gpuSrvPerFrame + m_gpuSrvUsed;
    cache.keys[slot] = key;
    cache.bases[slot] = base;
    cache.stamps[slot] = cache.stamp;
    OpCopyDescriptors copy;
    copy.count = 2;
    copy.step = m_srvSize;
    copy.destination = m_gpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
    copy.destination.ptr += SIZE_T(base) * m_srvSize;
    const D3D12_CPU_DESCRIPTOR_HANDLE sources = m_cpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
    copy.sources[0].ptr = sources.ptr + SIZE_T(texture0->srv) * m_srvSize;
    copy.sources[1].ptr = sources.ptr + SIZE_T(texture1->srv) * m_srvSize;
    Record(copy);
    m_gpuSrvUsed += 2;
    m_tableTextures[0] = texture0;
    m_tableTextures[1] = texture1;
    OpTable table;
    table.table = m_gpuSrvHeap->GetGPUDescriptorHandleForHeapStart();
    table.table.ptr += UINT64(base) * m_srvSize;
    Record(table);
  }
tableBound:

  Transition(*texture0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  Transition(*texture1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  BindTarget();

  if (pipeline != m_pipeline) {
    Record(OpPipeline{OpType::Pipeline, pipeline});
    m_pipeline = pipeline;
  }
  // Only what changed is recorded: most consecutive draws share their constants, topology and upload page.
  if (!m_constantsBound || std::memcmp(&constants, &m_boundConstants, sizeof(DrawConstants)) != 0) {
    OpConstants op;
    static_assert(sizeof(op.values) == sizeof(DrawConstants));
    std::memcpy(op.values, &constants, sizeof(DrawConstants));
    Record(op);
    m_boundConstants = constants;
    m_constantsBound = true;
  }
  if (topology != m_boundTopology) {
    Record(OpTopology{OpType::Topology, topology});
    m_boundTopology = topology;
  }

  // Vertices go at a multiple of the stride in the current upload page, which stays bound as the vertex buffer: the
  // draw picks its vertices by start index instead of rebinding a buffer.
  const UINT vertexBytes = vertexCount * stride;
  const Allocation vertexMemory = Allocate(vertexBytes + stride, 4);
  if (!vertexMemory.cpu) return;
  const UINT64 vertexOffset = (vertexMemory.offset + stride - 1) / stride * stride;
  std::memcpy(vertexMemory.cpu + (vertexOffset - vertexMemory.offset), vertices, vertexBytes);
  const D3D12_GPU_VIRTUAL_ADDRESS pageBase = vertexMemory.gpu - vertexMemory.offset;
  if (pageBase != m_boundVertexBase || stride != m_boundStride) {
    Record(OpVertexBuffer{OpType::VertexBuffer, {pageBase, UINT(PageSize(vertexMemory.buffer)), stride}});
    m_boundVertexBase = pageBase;
    m_boundStride = stride;
  }
  const UINT firstVertex = UINT(vertexOffset / stride);

  if (indices) {
    const UINT indexBytes = count * sizeof(std::uint16_t);
    const Allocation indexMemory = Allocate(indexBytes, 4);
    if (!indexMemory.cpu) return;
    std::memcpy(indexMemory.cpu, indices, indexBytes);
    const D3D12_GPU_VIRTUAL_ADDRESS indexBase = indexMemory.gpu - indexMemory.offset;
    if (indexBase != m_boundIndexBase) {
      Record(OpIndexBuffer{OpType::IndexBuffer, {indexBase, UINT(PageSize(indexMemory.buffer)), DXGI_FORMAT_R16_UINT}});
      m_boundIndexBase = indexBase;
    }
    Record(OpDrawIndexed{OpType::DrawIndexed, count, UINT(indexMemory.offset / sizeof(std::uint16_t)), INT(firstVertex)});
  } else {
    Record(OpDraw{OpType::Draw, count, firstVertex});
  }
}


UINT64 DeviceDX12::PageSize(ID3D12Resource* buffer) const {
  for (const UploadPage& page : m_frames[m_frame].pages) {
    if (page.buffer.Get() == buffer) return page.size;
  }
  return 0;
}

void DeviceDX12::RunWorldCallbacks() {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (m_native || !HasWorldCallbacksDX12()) {
    return;
  }
  // The scene is the target: the world was drawn on it, and the interface follows.
  SetRenderTarget(nullptr);
  {
    const DirectScope direct(*this);
    if (m_lost) return;
    RunWorldCallbacksDX12(WorldContext());
  }
  RebindAfterCallback();
}

void DeviceDX12::RunStageCallbacks(unsigned stage) {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (m_native || !HasStageCallbacksDX12()) {
    return;
  }
  SetRenderTarget(nullptr);
  {
    const DirectScope direct(*this);
    if (m_lost) return;
    RunStageCallbacksDX12(WorldContext(), stage);
  }
  RebindAfterCallback();
}

D3D12_CPU_DESCRIPTOR_HANDLE DeviceDX12::TextureSrv(GpuResource* resource) {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return {};
  if (!resource || !resource->resource) resource = &m_white;
  Transition(*resource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  D3D12_CPU_DESCRIPTOR_HANDLE srv = m_cpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
  srv.ptr += SIZE_T(resource->srv) * m_srvSize;
  return srv;
}

bool DeviceDX12::RunDrawCallbacks(const void* command) {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return false;
  // With the render thread, only the queues of a frame: the published state callbacks read belongs to it.
  if (m_native || (m_renderThread && !drawing.active) || !HasDrawCallbacksDX12() || m_target || !DrawWantedDX12(command)) {
    return false;
  }
  // Still bound in the callback's list when the previous command was drawn by a callback and nothing since.
  const bool continued = m_rebind;
  bool drawn;
  {
    const DirectScope direct(*this);
    if (m_lost) return false;
    GpuResource* texture = Bound(0);
    Transition(*texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    D3D12_CPU_DESCRIPTOR_HANDLE textureSrv = m_cpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
    textureSrv.ptr += SIZE_T(texture->srv) * m_srvSize;
    const DWORD* rs = state.render;
    const RendererDX12Draw draw = {command, texture->resource.Get(), textureSrv, continued, rs[D3DRS_ALPHATESTENABLE], rs[D3DRS_ALPHAFUNC], rs[D3DRS_ALPHAREF]};
    drawn = RunDrawCallbacksDX12(WorldContext(), draw);
  }
  if (drawn) {
    RebindAfterCallback();
  }
  return drawn;
}

RendererDX12WorldContext DeviceDX12::WorldContext() {
  Transition(m_scene, D3D12_RESOURCE_STATE_RENDER_TARGET);
  D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
  rtv.ptr += SIZE_T(m_scene.rtv) * m_rtvSize;
  D3D12_CPU_DESCRIPTOR_HANDLE depthSrv = m_cpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
  depthSrv.ptr += SIZE_T(m_depth.srv) * m_srvSize;
  return {m_device.Get(), m_list, m_scene.resource.Get(), rtv, width, height, colorFormat, m_frame, FrameCount,
          m_depth.resource.Get(), m_dsvHeap->GetCPUDescriptorHandleForHeapStart(), depthSrv, &m_depth.state};
}

void DeviceDX12::RebindAfterCallback() {
  m_rebind = true;
}

void DeviceDX12::Rebind() {
  // The game needs its own state again: a callback's list ends here, and the game's next list starts with nothing
  // bound.
  if (m_callbackOpen && !m_direct) {
    CloseCallbackList();
    BeginGameList();
    m_rebind = true;
  }
  if (!m_rebind) {
    return;
  }
  m_rebind = false;
  OpBindRoot root;
  root.heap = m_gpuSrvHeap.Get();
  root.root = m_rootSignature.Get();
  Record(root);
  m_pipeline = nullptr;
  m_tableTextures[0] = m_tableTextures[1] = nullptr;
  m_targetBound = false;
  ForgetInputBindings();
}

void DeviceDX12::ForgetInputBindings() {
  m_constantsBound = false;
  m_boundTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  m_boundVertexBase = m_boundIndexBase = 0;
  m_boundStride = 0;
}

void DeviceDX12::Blit(GpuResource& source, const RECT& from, const RECT& to) {
  GpuResource* const pointer = &source;
  if (Defer([this, pointer, from, to] { Blit(*pointer, from, to); })) return;
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (m_native) return m_native->Blit(source, from, to);
  struct Vertex {
    float x, y, z, rhw;
    DWORD diffuse, specular;
    float u, v;
  };
  const float sw = float(source.width);
  const float sh = float(source.height);
  // D3D9 pixel-edge coordinates: the shader's +0.5 lands these on the rectangle borders.
  const float left = float(to.left) - 0.5f;
  const float top = float(to.top) - 0.5f;
  const float right = float(to.right) - 0.5f;
  const float bottom = float(to.bottom) - 0.5f;
  const Vertex quad[4] = {
      {left, top, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.left / sw, from.top / sh},
      {right, top, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.right / sw, from.top / sh},
      {left, bottom, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.left / sw, from.bottom / sh},
      {right, bottom, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.right / sw, from.bottom / sh},
  };

  const bool stretched = (from.right - from.left) != (to.right - to.left) || (from.bottom - from.top) != (to.bottom - to.top);
  DrawConstants constants = {};
  constants.targetWidth = float(m_scene.width);
  constants.targetHeight = float(m_scene.height);
  constants.stage[0][0] = D3DTOP_SELECTARG1;
  constants.stage[0][1] = D3DTA_TEXTURE;
  constants.stage[0][2] = D3DTA_DIFFUSE;
  constants.stage[0][3] = D3DTOP_SELECTARG1;
  constants.stage[0][4] = D3DTA_TEXTURE;
  constants.stage[0][5] = D3DTA_DIFFUSE;
  constants.stage[1][0] = D3DTOP_DISABLE;
  constants.stage[1][3] = D3DTOP_DISABLE;
  constants.address[0] = D3DTADDRESS_CLAMP | (stretched ? 0x100u : 0u);
  constants.address[1] = D3DTADDRESS_CLAMP;
  constants.alphaFunction = D3DCMP_ALWAYS;
  constants.textureFactor = 0xFFFFFFFFu;

  GpuResource* previous = m_target;
  SetRenderTarget(nullptr);
  DrawRaw(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 4, quad, 4, sizeof(Vertex), nullptr, std::uint32_t(D3DCULL_NONE) << keyCullShift, constants,
          &source, &m_white);
  SetRenderTarget(previous);
}

UINT DeviceDX12::AllocateDescriptor(std::vector<UINT>& free, UINT& next, UINT capacity) {
  if (!free.empty()) {
    const UINT index = free.back();
    free.pop_back();
    return index;
  }
  return next < capacity ? next++ : UINT(-1);
}

// Text balloons over characters (a skill name, a chat line) are 32x32 surfaces the game creates and destroys by the
// hundred when a crowd casts at once, each a new texture on the main thread. The pool keeps a reserve of them, made
// a few per frame while the game is calm, so a burst takes ready ones instead of creating a thousand at once.
void DeviceDX12::FillTextureReserve() {
  if (m_native) return;
  constexpr std::size_t perFrame = 4;
  // Topped up only while the game is calm: not within a second of a frame that took from the pool or released
  // textures (a burst), when a texture creation would only add to an already long frame.
  const ULONGLONG now = GetTickCount64();
  if (m_reserveTaken) {
    m_reserveTaken = false;
    m_reserveBusyUntil = now + 1000;
    return;
  }
  if (now < m_reserveBusyUntil) return;
  for (std::size_t made = 0; made < perFrame && m_reserveInPool < kReserveCount; ++made) {
    GpuResource texture;
    if (!CreateTextureResource(kReserveSize, kReserveSize, false, texture)) return;
    m_texturePoolBytes += UINT64(kReserveSize) * kReserveSize * 4;
    ++m_reserveInPool;
    m_texturePool.insert(m_texturePool.begin(), std::move(texture));  // the oldest end: used after the released ones
  }
}

bool DeviceDX12::CreateTexture(UINT textureWidth, UINT textureHeight, bool renderTarget, GpuResource& output) {
  // A failure shows on the render thread: the texture then has no resource and samples white.
  GpuResource* const pointer = &output;
  if (Defer([this, textureWidth, textureHeight, renderTarget, pointer] { CreateTexture(textureWidth, textureHeight, renderTarget, *pointer); }))
    return true;
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return false;
  if (m_native) {
    output.width = textureWidth;
    output.height = textureHeight;
    return m_native->CreateTexture(output, renderTarget);
  }
  if (&output != &m_scene) {
    // Newest first: a pooled texture keeps its views; its contents are rewritten before use (Commit, render).
    for (auto it = m_texturePool.rbegin(); it != m_texturePool.rend(); ++it) {
      if (it->width == textureWidth && it->height == textureHeight && (it->rtv != UINT(-1)) == renderTarget) {
        m_texturePoolBytes -= UINT64(it->width) * it->height * 4;
        m_reserveInPool -= IsReserveTexture(*it);
        output = std::move(*it);
        m_texturePool.erase(std::next(it).base());
        if (m_gpuTimer) ++m_gpuTimer->texturesReused;
        m_reserveTaken = true;
        return true;
      }
    }
  }
  if (m_gpuTimer) {
    ++m_gpuTimer->texturesCreated;
    ++m_gpuTimer->createdSizes[(textureWidth << 16) | textureHeight];
  }
  return CreateTextureResource(textureWidth, textureHeight, renderTarget, output);
}

bool DeviceDX12::CreateTextureResource(UINT textureWidth, UINT textureHeight, bool renderTarget, GpuResource& output) {
  D3D12_HEAP_PROPERTIES defaultHeap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
  D3D12_RESOURCE_DESC desc = TextureDesc(textureWidth, textureHeight, colorFormat,
                                         renderTarget ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE);
  // Startup and ClearDepth use opaque black; world fog can still override it. Offscreen targets clear to zero.
  D3D12_CLEAR_VALUE clear = {};
  clear.Format = colorFormat;
  if (&output == &m_scene) clear.Color[3] = 1.0f;
  LARGE_INTEGER createStart = {}, createEnd = {};
  if (m_gpuTimer) QueryPerformanceCounter(&createStart);
  ComPtr<ID3D12Resource> resource;
  if (FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                               renderTarget ? &clear : nullptr, IID_PPV_ARGS(&resource)))) {
    return false;
  }
  if (m_gpuTimer) {
    QueryPerformanceCounter(&createEnd);
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    m_gpuTimer->createMs += double(createEnd.QuadPart - createStart.QuadPart) * 1000.0 / double(frequency.QuadPart);
  }

  const UINT srv = AllocateDescriptor(m_freeSrv, m_nextSrv, cpuSrvCapacity);
  if (srv == UINT(-1)) {
    return false;
  }
  UINT rtv = UINT(-1);
  if (renderTarget) {
    rtv = AllocateDescriptor(m_freeRtv, m_nextRtv, rtvCapacity);
    if (rtv == UINT(-1)) {
      m_freeSrv.push_back(srv);
      return false;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += SIZE_T(rtv) * m_rtvSize;
    m_device->CreateRenderTargetView(resource.Get(), nullptr, handle);
  }
  D3D12_CPU_DESCRIPTOR_HANDLE handle = m_cpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += SIZE_T(srv) * m_srvSize;
  m_device->CreateShaderResourceView(resource.Get(), nullptr, handle);

  output.resource = std::move(resource);
  output.state = D3D12_RESOURCE_STATE_COMMON;
  output.width = textureWidth;
  output.height = textureHeight;
  output.srv = srv;
  output.rtv = rtv;
  return true;
}

void DeviceDX12::ReleaseTexture(GpuResource& texture) {
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (&texture == m_target) {
    SetRenderTarget(nullptr);
  }
  if (m_native) {
    for (auto& bound : state.textures) if (bound == &texture) bound = nullptr;
    if (texture.native) m_native->ReleaseTexture(texture);
    texture = {};
    return;
  }
  if (m_tableTextures[0] == &texture || m_tableTextures[1] == &texture) {
    m_tableTextures[0] = m_tableTextures[1] = nullptr;
  }
  if (&texture == &m_scene) {
    // The scene keeps no pooled views: it is only released to be recreated at another size.
    FreeTextureDescriptors(texture);
    texture.srv = texture.rtv = UINT(-1);
  }
  if (texture.resource) {
    if (m_gpuTimer) ++m_gpuTimer->texturesReleased;
    // Kept with its views until the GPU is done with this frame, then pooled (BeginRecording).
    m_frames[m_frame].retired.push_back(std::move(texture));
  } else {
    FreeTextureDescriptors(texture);
  }
  texture = GpuResource();
}

void DeviceDX12::RetireTexture(const void* owner, GpuResource* texture) {
  const auto retire = [this, owner, texture] {
    ReleaseTexture(*texture);
    if (owner && !m_native) {
      const auto found = m_textureMap.find(owner);
      if (found != m_textureMap.end() && found->second == texture) m_textureMap.erase(found);
    }
    delete texture;
  };
  if (!DeferAfter(retire)) retire();
}

void DeviceDX12::MapTexture(const void* owner, GpuResource* texture) {
  if (m_native) return;  // Only the asynchronous queue needs the owner-to-resource history.
  if (!Defer([this, owner, texture] { m_textureMap[owner] = texture; })) m_textureMap[owner] = texture;
}

GpuResource* DeviceDX12::ResolveTexture(const void* owner) {
  if (!owner) return nullptr;
  if (!m_renderThread) return static_cast<CTextureDX12*>(static_cast<CTexture*>(const_cast<void*>(owner)))->Resource();
  const auto found = m_textureMap.find(owner);
  return found != m_textureMap.end() ? found->second : nullptr;
}

void DeviceDX12::StartRenderThread() {
  if (m_renderThread) return;
  m_renderStop = false;
  m_renderThread = CreateThread(nullptr, 0, &RenderThreadMain, this, 0, &m_renderThreadId);
  if (!m_renderThread) LogDX12("RendererDX12: the render thread could not start; frames are drawn on the game's thread");
}

DWORD WINAPI DeviceDX12::RenderThreadMain(void* self) {
  static_cast<DeviceDX12*>(self)->RenderLoop();
  return 0;
}

void DeviceDX12::RenderLoop() {
  for (;;) {
    AcquireSRWLockExclusive(&m_packetLock);
    while (m_packets.empty() && !m_renderStop) SleepConditionVariableSRW(&m_packetWake, &m_packetLock, INFINITE, 0);
    if (m_packets.empty()) {
      ReleaseSRWLockExclusive(&m_packetLock);
      return;
    }
    Packet packet = std::move(m_packets.front());
    m_packets.pop_front();
    ReleaseSRWLockExclusive(&m_packetLock);
    for (auto& op : packet.ops) op();
    for (auto& op : packet.after) op();
    AcquireSRWLockExclusive(&m_packetLock);
    --m_inFlight;
    ReleaseSRWLockExclusive(&m_packetLock);
    WakeAllConditionVariable(&m_packetDone);
  }
}

void DeviceDX12::StopRenderThread() {
  if (!m_renderThread) return;
  SubmitPacket();
  AcquireSRWLockExclusive(&m_packetLock);
  m_renderStop = true;
  ReleaseSRWLockExclusive(&m_packetLock);
  WakeAllConditionVariable(&m_packetWake);
  WaitForSingleObject(m_renderThread, INFINITE);
  CloseHandle(m_renderThread);
  m_renderThread = nullptr;
  m_renderThreadId = 0;
}

bool DeviceDX12::Defer(std::function<void()> op) {
  if (!Deferring()) return false;
  AcquireSRWLockExclusive(&m_buildLock);
  m_building.ops.push_back(std::move(op));
  // A map load uploads hundreds of textures between two frames: they go on without waiting for the next Present.
  const bool full = m_building.ops.size() >= 4096;
  ReleaseSRWLockExclusive(&m_buildLock);
  if (full) SubmitPacket();
  return true;
}

bool DeviceDX12::DeferAfter(std::function<void()> op) {
  if (!Deferring()) return false;
  AcquireSRWLockExclusive(&m_buildLock);
  m_building.after.push_back(std::move(op));
  ReleaseSRWLockExclusive(&m_buildLock);
  return true;
}

void DeviceDX12::FrameDrawn(unsigned sequence) {
  AcquireSRWLockExclusive(&m_packetLock);
  m_drawnFrames = sequence + 1;
  ReleaseSRWLockExclusive(&m_packetLock);
  WakeAllConditionVariable(&m_packetDone);
}

void DeviceDX12::WaitDrawn(unsigned frames) {
  if (!m_renderThread) return;
  AcquireSRWLockExclusive(&m_packetLock);
  const bool waiting = m_drawnFrames < frames;
  ReleaseSRWLockExclusive(&m_packetLock);
  if (!waiting) return;
  // The frame may still be in the packet being built (two draws before a Present): hand it over first.
  SubmitPacket();
  LARGE_INTEGER start, end;
  QueryPerformanceCounter(&start);
  AcquireSRWLockExclusive(&m_packetLock);
  while (m_drawnFrames < frames && !m_renderStop) SleepConditionVariableSRW(&m_packetDone, &m_packetLock, INFINITE, 0);
  ReleaseSRWLockExclusive(&m_packetLock);
  QueryPerformanceCounter(&end);
  InterlockedExchangeAdd64(&m_waitTicks, end.QuadPart - start.QuadPart);
}

void DeviceDX12::SubmitPacket() {
  if (!m_renderThread) return;
  // Packets are handed over in the order they were taken: both under m_packetLock.
  AcquireSRWLockExclusive(&m_packetLock);
  if (m_inFlight >= 2 && !m_renderStop) {
    LARGE_INTEGER start, end;
    QueryPerformanceCounter(&start);
    while (m_inFlight >= 2 && !m_renderStop) SleepConditionVariableSRW(&m_packetDone, &m_packetLock, INFINITE, 0);
    QueryPerformanceCounter(&end);
    InterlockedExchangeAdd64(&m_waitTicks, end.QuadPart - start.QuadPart);
  }
  AcquireSRWLockExclusive(&m_buildLock);
  Packet packet = std::move(m_building);
  m_building = Packet();
  ReleaseSRWLockExclusive(&m_buildLock);
  const bool empty = packet.ops.empty() && packet.after.empty();
  if (!empty) {
    m_packets.push_back(std::move(packet));
    ++m_inFlight;
  }
  ReleaseSRWLockExclusive(&m_packetLock);
  if (!empty) WakeConditionVariable(&m_packetWake);
}

void DeviceDX12::SyncCall(const std::function<void()>& call) {
  if (!Deferring()) {
    call();
    return;
  }
  const HANDLE done = CreateEventA(nullptr, TRUE, FALSE, nullptr);
  Defer([&call, done] {
    call();
    SetEvent(done);
  });
  SubmitPacket();
  WaitForSingleObject(done, INFINITE);
  CloseHandle(done);
}

void DeviceDX12::DropRetired(Frame& frame) {
  for (const GpuResource& texture : frame.retired) FreeTextureDescriptors(texture);
  frame.retired.clear();
}

void DeviceDX12::FreeTextureDescriptors(const GpuResource& texture) {
  if (texture.srv != UINT(-1)) m_freeSrv.push_back(texture.srv);
  if (texture.rtv != UINT(-1)) m_freeRtv.push_back(texture.rtv);
}

void DeviceDX12::UploadTexture(GpuResource& texture, const std::uint32_t* pixels, UINT pitchPixels, UINT x, UINT y, UINT copyWidth, UINT copyHeight) {
  if (Deferring()) {
    if (copyWidth == 0 || copyHeight == 0) return;
    // The pixels are the caller's: copied now, uploaded in order on the render thread.
    std::vector<std::uint32_t> copy(SIZE_T(copyWidth) * copyHeight);
    for (UINT row = 0; row < copyHeight; ++row) {
      std::memcpy(copy.data() + SIZE_T(row) * copyWidth, pixels + SIZE_T(row) * pitchPixels, copyWidth * 4);
    }
    GpuResource* const pointer = &texture;
    Defer([this, pointer, copy = std::move(copy), x, y, copyWidth, copyHeight] {
      UploadTexture(*pointer, copy.data(), copyWidth, x, y, copyWidth, copyHeight);
    });
    return;
  }
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (m_native) {
    if (texture.native && copyWidth && copyHeight) m_native->UploadTexture(texture, pixels, pitchPixels, x, y, copyWidth, copyHeight);
    return;
  }
  if (!texture.resource || copyWidth == 0 || copyHeight == 0) {
    return;
  }
  const UINT rowPitch = (copyWidth * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  const Allocation memory = Allocate(UINT64(rowPitch) * copyHeight, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
  if (!memory.cpu) return;
  for (UINT row = 0; row < copyHeight; ++row) {
    std::memcpy(memory.cpu + SIZE_T(row) * rowPitch, pixels + SIZE_T(row) * pitchPixels, copyWidth * 4);
  }

  OpCopyRegion op = {};
  op.type = OpType::CopyRegion;
  op.x = x;
  op.y = y;
  op.destination.pResource = texture.resource.Get();
  op.destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  op.source.pResource = memory.buffer;
  op.source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  op.source.PlacedFootprint.Offset = memory.offset;
  op.source.PlacedFootprint.Footprint = {colorFormat, copyWidth, copyHeight, 1, rowPitch};
  Transition(texture, D3D12_RESOURCE_STATE_COPY_DEST);
  Record(op);
}

void DeviceDX12::CopyTexture(GpuResource& destination, GpuResource& source) {
  GpuResource* const to = &destination;
  GpuResource* const from = &source;
  if (Defer([this, to, from] { CopyTexture(*to, *from); })) return;
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return;
  if (m_native) {
    if (&destination != &source) m_native->CopyTexture(destination, source);
    return;
  }
  if (!destination.resource || !source.resource || &destination == &source) {
    return;
  }
  Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Transition(destination, D3D12_RESOURCE_STATE_COPY_DEST);
  if (destination.width == source.width && destination.height == source.height) {
    Record(OpCopyResource{OpType::CopyResource, destination.resource.Get(), source.resource.Get()});
    return;
  }
  OpCopyRegion op = {};
  op.type = OpType::CopyRegion;
  op.destination.pResource = destination.resource.Get();
  op.destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  op.source.pResource = source.resource.Get();
  op.source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  op.hasBox = TRUE;
  op.box = {0, 0, 0, std::min(destination.width, source.width), std::min(destination.height, source.height), 1};
  Record(op);
}

std::vector<std::uint32_t> DeviceDX12::ReadScene() {
  if (Deferring()) {
    std::vector<std::uint32_t> pixels;
    SyncCall([&] { pixels = ReadScene(); });
    return pixels;
  }
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_lost) return {};
  if (m_native) return m_native->ReadScene();
  const UINT rowPitch = (width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  D3D12_HEAP_PROPERTIES readbackHeap = HeapProperties(D3D12_HEAP_TYPE_READBACK);
  D3D12_RESOURCE_DESC desc = BufferDesc(UINT64(rowPitch) * height);
  ComPtr<ID3D12Resource> readback;
  if (FAILED(m_device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&readback)))) {
    return {};
  }

  OpCopyRegion op = {};
  op.type = OpType::CopyRegion;
  op.destination.pResource = readback.Get();
  op.destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  op.destination.PlacedFootprint.Footprint = {colorFormat, width, height, 1, rowPitch};
  op.source.pResource = m_scene.resource.Get();
  op.source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  Transition(m_scene, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Record(op);
  if (!Flush()) return {};

  std::vector<std::uint32_t> pixels(SIZE_T(width) * height);
  const D3D12_RANGE range = {0, SIZE_T(desc.Width)};
  void* mapped = nullptr;
  if (SUCCEEDED(readback->Map(0, &range, &mapped))) {
    const std::uint8_t* rows = static_cast<const std::uint8_t*>(mapped);
    for (UINT row = 0; row < height; ++row) {
      std::memcpy(&pixels[SIZE_T(row) * width], rows + SIZE_T(row) * rowPitch, SIZE_T(width) * 4);
    }
    const D3D12_RANGE written = {0, 0};
    readback->Unmap(0, &written);
  }
  return pixels;
}

void DeviceDX12::WriteScene(const std::uint32_t* pixels) {
  if (Deferring()) {
    SyncCall([&] { WriteScene(pixels); });
    return;
  }
  const std::lock_guard<DeviceLockDX12> lock(m_lock);
  if (m_native) return m_native->WriteScene(pixels);
  UploadTexture(m_scene, pixels, width, 0, 0, width, height);
}
