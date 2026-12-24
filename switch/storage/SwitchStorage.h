// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace SwitchStorage
{
struct SmbShare
{
  std::string id;
  std::string name;
  std::string server;
  std::string share;
  std::string path;
  std::string user;
  std::string password;
  std::string domain;
  bool autoMount = true;
};

struct Location
{
  // The same whatever umsN: the drive gets
  std::string id;
  std::string path;
  std::string label;
  std::string mount_alias;
};

struct UsbSnapshot
{
  std::uint64_t generation = 0;
  std::vector<Location> locations;
};

using UsbStatusCallback = void (*)(void* user_data);

bool InitializeUsb(std::string* error = nullptr);
bool IsUsbInitialized();
std::uint64_t UsbStatusGeneration();
// Registers a lightweight wake callback for USB topology changes and for SMB
// shares that drop or connect again. The callback runs on a storage thread and
// must not block. Passing null unregisters it; when this function returns, an
// old callback is no longer in flight.
void SetUsbStatusCallback(UsbStatusCallback callback, void* user_data = nullptr);
// Returns the generation and volume list from one consistent callback snapshot.
// Diff Location::id against the previous snapshot for targeted hotplug updates.
UsbSnapshot GetUsbSnapshot();
std::vector<Location> ListUsbLocations();
// Flushes/unmounts every partition on the physical disk containing id and
// stops its logical units. The disk may be unplugged after this returns true.
bool SafelyEjectUsb(const std::string& id, std::string* error = nullptr);

// A connection that drops is made again in the background, at once, then
// after 5 to 40 s, then every 60 s.
bool MountSmb(const SmbShare& share, std::string* error = nullptr,
              const std::atomic_bool* cancel = nullptr);
// Returns at once: the connection is closed in the background.
bool UnmountSmb(const std::string& id);
// False for a share whose connection dropped.
bool IsSmbMounted(const std::string& id);
std::string SmbRootPath(const std::string& id);
std::string SmbBrowsePath(const SmbShare& share);
// The shares in the launcher's launcher.ini, for a core.
std::vector<SmbShare> LoadSmbShares(const std::string& ini_path);

void Shutdown();
}  // namespace SwitchStorage
