#ifndef RAGEXE_PLUGIN_RENDERERDX12_DEVICEDX12_H
#define RAGEXE_PLUGIN_RENDERERDX12_DEVICEDX12_H

// The D3D9 enums (D3DRS_*, D3DTSS_*, D3DSAMP_*, D3DBLEND_*, ...) are the vocabulary of the game's DX9 queue code;
// DeviceStateDX12 keeps them so that code ports onto DX12 line for line.
#include <d3d9.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include "RendererDX12Api.h"
#include "../RendererCore/RenderDevice.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

struct DX12Texture : GpuResource {
  ComPtr<ID3D12Resource> resource;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  UINT srv = UINT(-1);
  UINT rtv = UINT(-1);
};

class DeviceDX12 final : public RenderDevice, public RenderExtensions {
public:
  // Frames in flight: the CPU records one while the GPU runs the others, so neither waits for the other each frame.
  static constexpr UINT FrameCount = 3;

  DeviceDX12() { extensions = this; }
  ~DeviceDX12();
  DeviceDX12(const DeviceDX12&) = delete;
  DeviceDX12& operator=(const DeviceDX12&) = delete;

  // displayDevice: the GDI display device name of the selected adapter (RenderAdapter::deviceName, "\\.\DISPLAY1");
  // the DXGI adapter driving that output is used, the default adapter when none matches or it cannot run D3D12.
  HRESULT Initialize(HWND window, UINT width, UINT height, const char* displayDevice, bool uncapped) override;
  void Close();
  // RENDERERDX12_GPUTIME=1: GPU timestamps at named points of the frame; Present logs the average GPU milliseconds
  // between consecutive points every few seconds. Without it, Mark does nothing.
  void Mark(const char* point);
  // Resizes the swap chain, the scene and the depth buffer to width x height (all GPU work is finished first). The
  // window must already have its new size; render-target textures and every other resource are kept.
  HRESULT Resize(UINT width, UINT height);

  // Copies the scene into the swap chain, presents, and starts recording the next frame.
  HRESULT Present();
  // Executes everything recorded so far and waits for the GPU.
  bool Flush();

  // nullptr: the scene (the game's back buffer, with depth); otherwise a render-target texture, without depth.
  RENDERERDX12_API void SetRenderTarget(GpuResource* target);
  void Clear(bool color, bool depth, DWORD argb);

  // DrawPrimitiveUP / DrawIndexedPrimitiveUP with the current state.
  RENDERERDX12_API void Draw(D3DPRIMITIVETYPE type, UINT primitiveCount, const void* vertices, UINT vertexCount, UINT stride,
                             const std::uint16_t* indices, UINT indexCount, bool lightmapped);
  // Runs the world-stage callbacks (RendererDX12World.h) on the scene, then binds the device's own state again.
  void RunWorldCallbacks();
  // Runs the stage callbacks (RendererDX12World.h) for `stage` on the scene, then binds the device's own state again.
  void RunStageCallbacks(unsigned stage);
  // A texture of this device (the white one for none) as a shader resource for a callback: its descriptor in the
  // non-shader-visible heap, the texture transitioned to D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE.
  D3D12_CPU_DESCRIPTOR_HANDLE TextureSrv(GpuResource* texture);
  // Offers a command the game is about to draw to the draw callbacks (RendererDX12World.h): true when one drew it.
  // Only for the scene with its depth buffer as the target; the device's own state is bound again after a callback.
  bool RunDrawCallbacks(const void* command);
  // StretchRect onto the scene: no blending, depth, fog or alpha test.
  void Blit(GpuResource& source, const RECT& from, const RECT& to);

  bool CreateTexture(UINT width, UINT height, bool renderTarget, DX12Texture& output);
  void ReleaseTexture(DX12Texture& texture);
  // A texture's or surface's GPU side, allocated with new, that its owner no longer uses: released and deleted, with
  // the render thread after every packet op queued so far (a frame queued before may still draw it).
  // `owner`: the CTexture it belonged to (ResolveTexture), or null.
  void RetireTexture(const void* owner, GpuResource* texture);
  // `texture` is the GPU side of the CTexture `owner` from now on, for ResolveTexture on the render thread.
  void MapTexture(const void* owner, GpuResource* texture);
  // On the render thread: the GPU side the CTexture `owner` had when the frame being drawn was queued; null for none.
  GpuResource* ResolveTexture(const void* owner);
  bool CreateTextureResource(UINT width, UINT height, bool renderTarget, DX12Texture& output);  // a new one, no pool
  void FillTextureReserve();
  // 32-bit BGRA rows into texture rectangle (x, y, width, height).
  void UploadTexture(GpuResource& texture, const std::uint32_t* pixels, UINT pitchPixels, UINT x, UINT y, UINT width, UINT height);
  void CopyTexture(DX12Texture& destination, DX12Texture& source);

  std::vector<std::uint32_t> ReadScene();
  void WriteScene(const std::uint32_t* pixels);

  DX12Texture& Scene() {
    return m_scene;
  }

  // RenderThread (RendererDX12's setting): one thread records every frame, its uploads and its Present while the
  // game builds the next. Any other thread's request that records GPU work (Clear, uploads, copies, blits, texture
  // releases, the renderer's queued frames and Present) becomes an op of the packet being built, run in call order
  // on the render thread; what must answer at once (ReadScene, Resize, Present outside a frame) waits for it (Sync).
  void StartRenderThread();
  // Draws every packet handed over, then records on the calling thread again (the game's).
  void StopRenderThread();
  // Each closed command list executed at once (the GPU starts on a frame while the rest is recorded) instead of a
  // frame's lists together at Submit. Set per frame by PluginRenderer::Draw.
  void SetEarlySubmit(bool enabled) { m_earlySubmit = enabled; }
  // QueryPerformanceCounter ticks the game's thread has spent blocked on the render thread (SubmitPacket, WaitDrawn),
  // in total: each reader keeps its own last value.
  LONGLONG WaitTicks() const { return m_waitTicks; }
  // RENDERERDX12_STATS=1 (or RENDERERDX12_GPUTIME=1): the averages of the last full second, false without.
  bool Stats(RendererDX12Stats& out);
  bool Counting() const { return m_counts != nullptr; }
  // A depth sort of `entries` that took `ticks` (QueryPerformanceCounter), for the statistics.
  void CountSort(std::size_t entries, LONGLONG ticks) {
    m_counts->sorted += entries;
    m_counts->sortTicks += ticks;
  }
  bool Threaded() const { return m_renderThread != nullptr; }
  // Threaded and called off the render thread: requests must be deferred or synchronous.
  bool Deferring() const { return m_renderThread && GetCurrentThreadId() != m_renderThreadId; }
  // When Deferring: queues `op` into the packet being built and returns true; false otherwise (run it now).
  bool Defer(std::function<void()> op);
  // As Defer, after the packet's other ops (texture releases: a draw queued in the same packet may still use it).
  bool DeferAfter(std::function<void()> op);
  // Hands the packet built so far to the render thread; waits first while two are in flight.
  void SubmitPacket();
  // The frame with this publish sequence is drawn: every frame before it too.
  void FrameDrawn(unsigned sequence);
  // Waits until the frames with sequence below `frames` are drawn, handing over the packet being built if needed.
  void WaitDrawn(unsigned frames);
  // Runs `call` on the render thread after everything queued so far, and waits for it; at once when not Deferring.
  void SyncCall(const std::function<void()>& call);

  bool ThreadAllowed() const override;
  void Publish(unsigned sequence) override;
  bool HasDrawCallbacks() const override;
  bool DrawWanted(const void* command) const override;
  GpuResource* AllocateTexture(UINT width, UINT height, bool target) override;
  GpuResource* Target() override { return m_target; }
  void SubmitDraw(D3D_PRIMITIVE_TOPOLOGY topology, UINT count, const void* vertices, UINT vertexCount, UINT stride,
                  const std::uint16_t* indices, std::uint32_t key, const DrawConstants& constants) override;

private:
  struct UploadPage {
    ComPtr<ID3D12Resource> buffer;
    std::uint8_t* cpu = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
    UINT64 size = 0;
    UINT64 used = 0;
  };

  struct Allocation {
    std::uint8_t* cpu;
    D3D12_GPU_VIRTUAL_ADDRESS gpu;
    ID3D12Resource* buffer;
    UINT64 offset;
  };

  // A frame is a run of command lists executed together at Submit: the game's own commands go into `lists`, recorded
  // by the worker one after another with `allocator`; each run of plugin callbacks goes into one of `callbackLists`,
  // recorded on the main thread with `callbackAllocator` meanwhile. Same commands in the same order as one list.
  struct Frame {
    ComPtr<ID3D12CommandAllocator> allocator;
    std::vector<ComPtr<ID3D12GraphicsCommandList>> lists;
    UINT listsUsed = 0;
    ComPtr<ID3D12CommandAllocator> callbackAllocator;
    std::vector<ComPtr<ID3D12GraphicsCommandList>> callbackLists;
    UINT callbackListsUsed = 0;
    UINT64 fence = 0;
    std::vector<UploadPage> pages;
    std::vector<DX12Texture> retired;
  };
  // Textures the GPU finished with, kept for reuse by the next texture of the same size and kind: creating and
  // destroying a committed resource goes to the kernel, and the interface makes and drops textures every frame.
  std::vector<DX12Texture> m_texturePool;
  UINT64 m_texturePoolBytes = 0;
  std::size_t m_reserveInPool = 0;  // 32x32 textures in m_texturePool (IsReserveTexture), kept as it changes
  bool m_reserveTaken = false;  // a texture came from or went to the pool since the last FillTextureReserve
  ULONGLONG m_reserveBusyUntil = 0;
  void FreeTextureDescriptors(const DX12Texture& texture);
  void DropRetired(Frame& frame);
  UINT64 PageSize(ID3D12Resource* buffer) const;
  void ForgetInputBindings();

  HRESULT InitializeDirect3D(const char* displayDevice);
  // What the command list has bound since it was reset or a callback recorded into it (ForgetInputBindings).
  struct GpuTimer {
    static constexpr UINT maxMarks = 16;
    ComPtr<ID3D12QueryHeap> heap;
    ComPtr<ID3D12Resource> readback;  // FrameCount * maxMarks timestamps
    const char* names[FrameCount][maxMarks] = {};
    UINT marks[FrameCount] = {};
    UINT64 frequency = 0;
    double sums[maxMarks] = {};
    const char* sumNames[maxMarks] = {};
    UINT frames = 0;
    ULONGLONG lastLog = 0;
    LONGLONG presentTicks = 0;  // CPU time inside the swap chain's Present
    UINT texturesCreated = 0, texturesReused = 0, texturesReleased = 0;
    std::size_t queueMax[13] = {};  // largest size of each queue (PluginRenderer::DrawQueues order)
    std::unordered_map<std::uint32_t, UINT> createdSizes;  // (width << 16 | height) -> count
    double createMs = 0;  // CPU time creating new textures
  };
  std::unique_ptr<GpuTimer> m_gpuTimer;
  void CollectGpuTimes(UINT frame);
  // Counters (RENDERERDX12_STATS=1 or RENDERERDX12_GPUTIME=1): ops by OpType on the recording thread, executes and
  // signals by the worker; RollStats turns a second of them into m_stats at Present.
  struct Counts {
    UINT64 ops[24] = {};
    UINT64 descriptorCopies = 0, tablesReused = 0;
    UINT64 sorted = 0;
    LONGLONG sortTicks = 0;
    double gpuMs = 0;
    UINT gpuFrames = 0, frames = 0;
    ULONGLONG start = 0;
  };
  std::unique_ptr<Counts> m_counts;
  void RollStats();
  volatile LONG m_executes = 0, m_signals = 0;
  RendererDX12Stats m_stats = {};  // the last full window (under m_statsLock)
  SRWLOCK m_statsLock = SRWLOCK_INIT;
  ULONGLONG m_statsLogged = 0;
  LONGLONG m_statsWaitTicks = 0;

public:
  bool Timing() const { return m_gpuTimer != nullptr; }
  void CountQueues(const std::size_t* sizes, std::size_t count) {
    for (std::size_t i = 0; i < count && i < 13; ++i) m_gpuTimer->queueMax[i] = std::max(m_gpuTimer->queueMax[i], sizes[i]);
  }

private:
  DrawConstants m_boundConstants = {};
  bool m_constantsBound = false;
  std::uint32_t m_lastPipelineKey = ~0u;
  ID3D12PipelineState* m_lastPipeline = nullptr;
  D3D_PRIMITIVE_TOPOLOGY m_boundTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  D3D12_GPU_VIRTUAL_ADDRESS m_boundVertexBase = 0;
  D3D12_GPU_VIRTUAL_ADDRESS m_boundIndexBase = 0;
  UINT m_boundStride = 0;

  HRESULT CreateSizedResources();
  HRESULT CreatePipelineObjects();
  ID3D12PipelineState* Pipeline(std::uint32_t key);
  Allocation Allocate(UINT64 size, UINT64 alignment);
  void Transition(DX12Texture& resource, D3D12_RESOURCE_STATES state);
  bool CheckGpu(const char* operation, HRESULT result);
  bool BeginRecording();
  bool Submit();
  bool SubmitJob(bool present);
  bool WaitForFence(UINT64 value);
  // Once the GPU stops answering (a driver reset: Windows event 153 from nvlddmkm, or a removed device), logs the
  // reason and, with DRED, the last commands the GPU ran and the faulting address. Further frames are not drawn.
  void ReportDeviceLost(const char* where, HRESULT result);
  void BindTarget();
  RendererDX12WorldContext WorldContext();
  // After a callback recorded its own work: the device's heaps, root signature, pipeline, table and target are bound
  // again before its next draw or clear (Rebind), not right away, so consecutive draw callbacks keep their state.
  void RebindAfterCallback();
  void Rebind();
  DX12Texture* Bound(UINT stage);
  void DrawRaw(D3D_PRIMITIVE_TOPOLOGY topology, UINT count, const void* vertices, UINT vertexCount, UINT stride, const std::uint16_t* indices,
               std::uint32_t key, const DrawConstants& constants, DX12Texture* texture0, DX12Texture* texture1);
  UINT AllocateDescriptor(std::vector<UINT>& free, UINT& next, UINT capacity);

  // Recording on a worker thread. Every command for the game's list is a POD op: the main thread decides it (state
  // tracking, descriptor and upload allocation, vertex copies) and appends it to a chunk; full chunks go to the
  // worker, which replays them into their list in order. A plugin callback records into a list of its own on the main
  // thread (DirectScope): the game's list so far is closed by the worker, the callback's list follows it, and the
  // game's next commands start a new list. The worker executes the frame's lists together, in order, at Submit, then
  // signals the fence and (Present) presents; the main thread goes on recording the next frame in the next slot.
  struct OpChunk;
  enum class JobKind : std::uint8_t {
    Replay,  // replay `chunk` into `list`
    Begin,   // reset `list` on `allocator`
    Close,   // close `list` and queue it for the frame's execution
    Append,  // queue `list`, closed on the main thread, for the frame's execution
    Submit,  // close `list` (if any), execute the queued lists, signal `fence`, and present with `present`
  };
  struct Job {
    JobKind kind;
    OpChunk* chunk;
    ID3D12GraphicsCommandList* list;
    ID3D12CommandAllocator* allocator;
    UINT64 fence;
    bool present;
  };
  void PublishJob(const Job& job);
  // A closed list from `pool` (made on m_spareAllocator when the pool is short), counting it in `used`.
  ID3D12GraphicsCommandList* NextList(std::vector<ComPtr<ID3D12GraphicsCommandList>>& pool, UINT& used);
  void BeginGameList();
  void OpenCallbackList();
  void CloseCallbackList();
  ComPtr<ID3D12CommandAllocator> m_spareAllocator;  // only lists are created on it, closed at once
  void ExecutePending(ID3D12CommandList* list);
  bool m_callbackOpen = false;  // m_list is a callback list: nothing of the game's was recorded since the callback
  class DirectScope;
  template <class Op>
  void Record(const Op& op);
  OpChunk* TakeChunk();
  void Publish();
  void WaitIdle();
  void Drain();
  void RunJob(const Job& job);
  // A failure the worker met (closing, signalling, presenting) reported as a device loss, on the main thread.
  bool CheckWorker();
  struct Packet {
    std::vector<std::function<void()>> ops, after;
  };
  Packet m_building;                     // (under m_buildLock): the game's thread and the map loader append
  SRWLOCK m_buildLock = SRWLOCK_INIT;
  std::deque<Packet> m_packets;          // handed over, not run yet (under m_packetLock)
  UINT m_inFlight = 0;                   // handed over and not finished (under m_packetLock)
  unsigned m_drawnFrames = 0;            // frames drawn: sequences below it are finished (under m_packetLock)
  bool m_renderStop = false;             // (under m_packetLock)
  SRWLOCK m_packetLock = SRWLOCK_INIT;
  CONDITION_VARIABLE m_packetWake = CONDITION_VARIABLE_INIT;  // a packet was handed over, or stop
  CONDITION_VARIABLE m_packetDone = CONDITION_VARIABLE_INIT;  // m_inFlight went down
  HANDLE m_renderThread = nullptr;
  DWORD m_renderThreadId = 0;
  // The CTexture -> GPU side map ResolveTexture reads with the render thread: kept on the recording thread always, so
  // the render thread can start at any frame (RenderThread switched on live).
  std::unordered_map<const void*, GpuResource*> m_textureMap;
  static DWORD WINAPI RenderThreadMain(void* self);
  void RenderLoop();
  void FlushPending();
  volatile bool m_earlySubmit = true;
  volatile LONGLONG m_waitTicks = 0;  // QueryPerformanceCounter ticks the game's thread waited (TakeWaitMs)
  // Per frame-slot cache of shader-visible descriptor tables by the source descriptors (srv indices) they hold: a
  // table already written this frame is bound again instead of copied again. Valid until the slot is recorded again
  // (BeginRecording): descriptors of released textures are freed only once the GPU finished their frame.
  struct TableCache {
    static constexpr UINT size = 4096;
    std::uint32_t keys[size];
    UINT bases[size];
    std::uint32_t stamps[size];
    std::uint32_t stamp = 1;
  };
  std::unique_ptr<TableCache> m_tableCache = std::make_unique<TableCache>();
  bool m_tableReuse = true;  // RENDERERDX12_TABLES=0 turns it off (with /optimize on)
  std::vector<ID3D12CommandList*> m_pendingLists;  // closed, not executed yet (worker only; m_optimized off)
  static DWORD WINAPI WorkerMain(void* self);
  void WorkerLoop();
  void StopWorker();
  OpChunk* m_chunk = nullptr;          // being appended to (under m_lock)
  std::vector<OpChunk*> m_chunks;      // every chunk, owned
  std::vector<Job> m_published;        // published, run from m_publishedHead (under m_queueLock)
  std::size_t m_publishedHead = 0;
  std::vector<OpChunk*> m_freeChunks;  // (under m_queueLock)
  SRWLOCK m_queueLock = SRWLOCK_INIT;
  CONDITION_VARIABLE m_queueWake = CONDITION_VARIABLE_INIT;  // a chunk was published, or stop
  CONDITION_VARIABLE m_idleWake = CONDITION_VARIABLE_INIT;   // m_outstanding reached 0
  UINT m_outstanding = 0;              // published chunks the worker has not finished (under m_queueLock)
  UINT64 m_submittedFence = 0;         // the last fence value the worker signalled on the queue (under m_queueLock)
  void WaitSubmitted(UINT64 value);
  bool m_stop = false;                 // (under m_queueLock)
  HRESULT m_workerError = S_OK;        // the first failure of the worker (under m_queueLock); it then runs nothing more
  const char* m_workerWhere = nullptr;
  volatile LONGLONG m_presentTicks = 0;  // CPU time inside the swap chain's Present, on the worker
  UINT m_backBuffer = 0;               // the swap chain's back buffer the next Present shows
  HANDLE m_worker = nullptr;
  bool m_direct = false;               // the main thread owns m_list: ops are recorded at once

  ComPtr<IDXGIFactory4> m_factory;
  ComPtr<ID3D12Device> m_device;
  ComPtr<ID3D12CommandQueue> m_queue;
  ComPtr<IDXGISwapChain3> m_swapChain;
  ID3D12GraphicsCommandList* m_list = nullptr;  // the list being recorded: the game's, or a callback's (m_callbackOpen)
  ComPtr<ID3D12Fence> m_fence;
  HANDLE m_fenceEvent = nullptr;
  UINT64 m_fenceValue = 0;
  Frame m_frames[FrameCount];
  UINT m_frame = 0;

  DX12Texture m_backBuffers[FrameCount];
  DX12Texture m_scene;
  DX12Texture m_depth;
  DX12Texture m_white;
  DX12Texture* m_target = nullptr;

  ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
  ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
  ComPtr<ID3D12DescriptorHeap> m_cpuSrvHeap;
  ComPtr<ID3D12DescriptorHeap> m_gpuSrvHeap;
  UINT m_rtvSize = 0;
  UINT m_srvSize = 0;
  std::vector<UINT> m_freeSrv;
  std::vector<UINT> m_freeRtv;
  UINT m_nextSrv = 0;
  UINT m_nextRtv = 0;
  UINT m_gpuSrvUsed = 0;
  DX12Texture* m_tableTextures[2] = {};
  bool m_targetBound = false;
  bool m_rebind = false;        // a callback bound its own state (RebindAfterCallback)
  bool m_uncapped = false;      // Present with sync interval 0
  UINT m_swapChainFlags = 0;    // DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING when uncapped and supported
  ID3D12PipelineState* m_pipeline = nullptr;

  ComPtr<ID3D12RootSignature> m_rootSignature;
  ComPtr<ID3DBlob> m_vertexShader;
  ComPtr<ID3DBlob> m_vertexShaderLightmapped;
  ComPtr<ID3DBlob> m_pixelShader;
  std::unordered_map<std::uint32_t, ComPtr<ID3D12PipelineState>> m_pipelines;
};

#endif
