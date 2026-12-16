#pragma once
// Persistent secondary command buffers for world batches. Each frame slot keeps the secondaries its last
// submission executed, in recording order; a batch whose inputs (pipeline, descriptor sets, dynamic offset,
// constants, vertex buffer, viewport and draw parameters) match an entry executes it again instead of being
// recorded. Entries belong to one slot, so an entry is only rewritten once that slot's fence has passed.

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "vulkan/vulkan_core.h"
#include "NativeDevice.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// Everything a recorded world batch depends on besides buffer contents. Built zeroed, so memcmp compares it.
struct ReusableKey {
  enum Mode : std::uint32_t { Direct, Indirect, GpuCulled };
  VkPipeline pipeline;
  VkDescriptorSet set, instances;
  VkBuffer vertices, indirect;
  VkDeviceSize indirectOffset, countOffset;
  DrawConstants constants;
  VkExtent2D extent;
  std::uint32_t dynamicOffset, mode, count;  // count: direct draws, indirect draws or the culled maximum

  ReusableKey() { std::memset(this, 0, sizeof(*this)); }
  ReusableKey(const ReusableKey& other) { std::memcpy(this, &other, sizeof(*this)); }
  ReusableKey& operator=(const ReusableKey& other) {
    std::memcpy(this, &other, sizeof(*this));  // with the padding operator== compares
    return *this;
  }
  bool operator==(const ReusableKey& other) const { return std::memcmp(this, &other, sizeof(*this)) == 0; }
};

struct ReusableSlot {
  static constexpr std::size_t capacity = 4096;  // secondaries one slot keeps
  static constexpr std::size_t lookahead = 16;   // entries skipped over when batches were removed since

  struct Entry {
    VkCommandBuffer commands = VK_NULL_HANDLE;
    ReusableKey key;
    std::vector<VkDrawIndirectCommand> draws;  // Direct mode: the recorded draws
    std::uint64_t epoch = 0;                   // descriptor epoch when recorded
    bool used = false;                         // executed by the submission being recorded
  };

  VkCommandPool pool = VK_NULL_HANDLE;  // resettable buffers, apart from the frame's transient pool
  std::vector<Entry> entries;           // the last submission's, in its order
  std::vector<VkCommandBuffer> spare;   // recorded for batches that did not come again
  std::size_t next = 0, allocated = 0;

  // Once the slot's fence has passed: the entries its submission used stay in order, the rest become spare.
  void Recycle() {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (!entries[i].used) {
        spare.push_back(entries[i].commands);
        continue;
      }
      entries[i].used = false;
      if (kept != i) entries[kept] = std::move(entries[i]);
      ++kept;
    }
    entries.resize(kept);
    next = 0;
  }

  // The entry for this batch: `reused` when its commands match and can execute as they are, else to be
  // recorded. Null when the slot holds `capacity` secondaries, all needed by this submission.
  Entry* Take(VkDevice device, PFN_vkAllocateCommandBuffers allocate, const ReusableKey& key, const VkDrawIndirectCommand* draws,
              std::uint64_t epoch, bool& reused) {
    const std::size_t drawCount = key.mode == ReusableKey::Direct ? key.count : 0;
    const std::size_t end = next + lookahead < entries.size() ? next + lookahead : entries.size();
    for (std::size_t i = next; i < end; ++i) {
      Entry& entry = entries[i];
      if (!(entry.key == key) || entry.draws.size() != drawCount ||
          (drawCount && std::memcmp(entry.draws.data(), draws, drawCount * sizeof(VkDrawIndirectCommand)) != 0))
        continue;
      reused = entry.epoch == epoch;
      entry.epoch = epoch;
      entry.used = true;
      next = i + 1;
      return &entry;
    }
    reused = false;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    if (!spare.empty()) {
      commands = spare.back();
      spare.pop_back();
    } else if (allocated < capacity) {
      VkCommandBufferAllocateInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      info.commandPool = pool;
      info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
      info.commandBufferCount = 1;
      if (allocate(device, &info, &commands) != VK_SUCCESS) return nullptr;
      ++allocated;
    } else if (next < entries.size()) {
      // Full: rewrite the next entry, which this submission has not executed.
      Entry& entry = entries[next++];
      Assign(entry, key, draws, drawCount, epoch);
      return &entry;
    } else {
      return nullptr;
    }
    Entry& entry = *entries.emplace(entries.begin() + std::ptrdiff_t(next++));
    entry.commands = commands;
    Assign(entry, key, draws, drawCount, epoch);
    return &entry;
  }

 private:
  static void Assign(Entry& entry, const ReusableKey& key, const VkDrawIndirectCommand* draws, std::size_t drawCount, std::uint64_t epoch) {
    entry.key = key;
    if (drawCount) entry.draws.assign(draws, draws + drawCount);
    else entry.draws.clear();
    entry.epoch = epoch;
    entry.used = true;
  }
};
