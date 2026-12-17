#include "PsoCacheDX12.h"
#include "RendererDX12Api.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace {
  constexpr std::uint32_t kMagic = 0x4F535052;  // "RPSO"
  constexpr std::uint32_t kVersion = 2;  // interleaved sprite input layout
  constexpr std::uint32_t kStaleSessions = 8;     // an entry unused this many sessions is not written again
  constexpr std::size_t kMaxEntries = 4096;
  constexpr std::size_t kMaxFile = 256u << 20;

  struct FileHeader {
    std::uint32_t magic, version;
    std::uint32_t vendor, device, subsystem, revision;
    std::uint64_t driver, shaders;
    std::uint32_t session, count;
  };
  struct Record {
    std::uint64_t id;
    std::uint32_t sessions, last, size, pad;
  };

  std::wstring CachePath() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&CachePath), &self);
    wchar_t path[MAX_PATH];
    const DWORD length = self ? GetModuleFileNameW(self, path, MAX_PATH) : 0;
    if (length == 0 || length >= MAX_PATH) return {};
    std::wstring result(path, length);
    result.erase(result.find_last_of(L"\\/") + 1);
    return result + L"RendererDX12.psocache";
  }
}

void PsoCacheDX12::Open(ID3D12Device* device, IDXGIFactory4* factory, std::uint64_t shaderHash) {
  Close();
  char flag[2] = {};
  if (GetEnvironmentVariableA("RENDERERDX12_PSOCACHE", flag, sizeof(flag)) && flag[0] == '0') {
    LogDX12("RendererDX12: pipeline cache off (RENDERERDX12_PSOCACHE=0)");
    return;
  }
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  DXGI_ADAPTER_DESC1 desc = {};
  LARGE_INTEGER driver = {};
  if (!device || !factory || FAILED(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) ||
      FAILED(adapter->GetDesc1(&desc)) || FAILED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver))) {
    LogDX12("RendererDX12: pipeline cache off (no adapter identity)");
    return;
  }
  m_path = CachePath();
  if (m_path.empty()) return;
  m_identity = {desc.VendorId, desc.DeviceId, desc.SubSysId, desc.Revision, std::uint64_t(driver.QuadPart), shaderHash};
  m_enabled = true;
  if (!Load()) {
    m_entries.clear();
    m_file.reset();
    m_session = 1;
    m_dirty = true;  // a stale or broken file is replaced
  }
  LogDX12("RendererDX12: pipeline cache on, %u pipelines from earlier sessions", unsigned(m_entries.size()));
}

bool PsoCacheDX12::Load() {
  const HANDLE file = CreateFileW(m_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size = {};
  bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= LONGLONG(sizeof(FileHeader)) && size.QuadPart <= LONGLONG(kMaxFile);
  const std::size_t bytes = ok ? std::size_t(size.QuadPart) : 0;
  if (ok) {
    m_file = std::make_unique<std::uint8_t[]>(bytes);
    DWORD read = 0;
    ok = ReadFile(file, m_file.get(), DWORD(bytes), &read, nullptr) && read == bytes;
  }
  CloseHandle(file);
  if (!ok) return false;

  FileHeader header;
  std::memcpy(&header, m_file.get(), sizeof(header));
  if (header.magic != kMagic || header.version != kVersion || header.vendor != m_identity.vendor ||
      header.device != m_identity.device || header.subsystem != m_identity.subsystem ||
      header.revision != m_identity.revision || header.driver != m_identity.driver || header.shaders != m_identity.shaders) {
    LogDX12("RendererDX12: pipeline cache from another GPU, driver or shader set; rebuilt");
    return false;
  }
  m_session = header.session + 1;
  std::size_t offset = sizeof(header);
  m_entries.reserve(header.count);
  for (std::uint32_t i = 0; i < header.count; ++i) {
    if (bytes - offset < sizeof(Record)) return false;
    Record record;
    std::memcpy(&record, m_file.get() + offset, sizeof(record));
    offset += sizeof(record);
    if (bytes - offset < record.size || record.size == 0) return false;
    Entry& entry = m_entries[record.id];
    entry.data = m_file.get() + offset;
    entry.size = record.size;
    entry.sessions = record.sessions;
    entry.last = record.last;
    offset += record.size;
  }
  return offset == bytes;
}

D3D12_CACHED_PIPELINE_STATE PsoCacheDX12::Blob(Kind kind, std::uint32_t key) const {
  if (!m_enabled) return {};
  const auto found = m_entries.find(Id(kind, key));
  if (found == m_entries.end() || !found->second.size) return {};
  return {found->second.data, found->second.size};
}

void PsoCacheDX12::MarkUsed(Entry& entry) {
  if (entry.last == m_session) return;
  entry.last = m_session;
  ++entry.sessions;
  m_dirty = true;
}

void PsoCacheDX12::Built(Kind kind, std::uint32_t key, ID3D12PipelineState* pipeline, bool fromBlob) {
  if (!m_enabled || !pipeline) return;
  Entry& entry = m_entries[Id(kind, key)];
  MarkUsed(entry);
  if (fromBlob && entry.size) return;
  Microsoft::WRL::ComPtr<ID3DBlob> blob;
  if (FAILED(pipeline->GetCachedBlob(&blob)) || !blob || !blob->GetBufferSize()) return;
  entry.owned = std::move(blob);
  entry.data = entry.owned->GetBufferPointer();
  entry.size = entry.owned->GetBufferSize();
  m_dirty = true;
}

void PsoCacheDX12::Reject(Kind kind, std::uint32_t key) {
  const auto found = m_entries.find(Id(kind, key));
  if (found == m_entries.end()) return;
  found->second.owned.Reset();
  found->second.data = nullptr;
  found->second.size = 0;
  m_dirty = true;
}

std::vector<PsoCacheDX12::Observed> PsoCacheDX12::PrewarmKeys(std::size_t limit) const {
  std::vector<const std::pair<const std::uint64_t, Entry>*> ranked;
  std::vector<Observed> keys;
  if (!m_enabled) return keys;
  ranked.reserve(m_entries.size());
  for (const auto& item : m_entries) {
    if (item.second.size && item.second.last + kStaleSessions > m_session)
      ranked.push_back(&item);
  }
  const std::size_t count = std::min(limit, ranked.size());
  std::partial_sort(ranked.begin(), ranked.begin() + count, ranked.end(), [](const auto* a, const auto* b) {
    return a->second.last != b->second.last ? a->second.last > b->second.last : a->second.sessions > b->second.sessions;
  });
  keys.reserve(count);
  for (std::size_t i = 0; i < count; ++i)
    keys.push_back({Kind(ranked[i]->first >> 32), std::uint32_t(ranked[i]->first)});
  return keys;
}

void PsoCacheDX12::Warm(Kind kind, std::uint32_t key, Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline) {
  const auto found = m_entries.find(Id(kind, key));
  if (found != m_entries.end() && !found->second.warm) found->second.warm = std::move(pipeline);
}

Microsoft::WRL::ComPtr<ID3D12PipelineState> PsoCacheDX12::Take(Kind kind, std::uint32_t key) {
  const auto found = m_entries.find(Id(kind, key));
  if (found == m_entries.end() || !found->second.warm) return nullptr;
  MarkUsed(found->second);
  return std::move(found->second.warm);
}

void PsoCacheDX12::Close() {
  if (m_enabled && m_dirty) {
    std::vector<std::pair<std::uint64_t, const Entry*>> kept;
    kept.reserve(m_entries.size());
    for (const auto& item : m_entries) {
      if (item.second.size && item.second.last + kStaleSessions > m_session) kept.push_back({item.first, &item.second});
    }
    if (kept.size() > kMaxEntries) {
      std::nth_element(kept.begin(), kept.begin() + kMaxEntries, kept.end(), [](const auto& a, const auto& b) {
        return a.second->last != b.second->last ? a.second->last > b.second->last : a.second->sessions > b.second->sessions;
      });
      kept.resize(kMaxEntries);
    }
    const std::wstring temporary = m_path + L".tmp";
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = file != INVALID_HANDLE_VALUE;
    if (ok) {
      const FileHeader header = {kMagic, kVersion, m_identity.vendor, m_identity.device, m_identity.subsystem,
                                 m_identity.revision, m_identity.driver, m_identity.shaders, m_session,
                                 std::uint32_t(kept.size())};
      DWORD written = 0;
      ok = WriteFile(file, &header, sizeof(header), &written, nullptr) && written == sizeof(header);
      for (const auto& [id, entry] : kept) {
        if (!ok) break;
        const Record record = {id, entry->sessions, entry->last, std::uint32_t(entry->size), 0};
        ok = WriteFile(file, &record, sizeof(record), &written, nullptr) && written == sizeof(record) &&
             WriteFile(file, entry->data, DWORD(entry->size), &written, nullptr) && written == entry->size;
      }
      CloseHandle(file);
      ok = ok && MoveFileExW(temporary.c_str(), m_path.c_str(), MOVEFILE_REPLACE_EXISTING);
      if (!ok) DeleteFileW(temporary.c_str());
    }
    if (!ok) LogDX12("RendererDX12: pipeline cache not saved (%lu)", GetLastError());
  }
  m_entries.clear();
  m_file.reset();
  m_enabled = m_dirty = false;
}
