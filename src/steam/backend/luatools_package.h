// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "steam/backend/app_info.h"
#include "steam/backend/cm_client.h"
#include "steam/backend/depot_manifest.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace playden::steam::luatools {

// One addappid / setManifestid declaration parsed from a LuaTools stplug-in .lua file.
struct LuaEntry {
  std::uint32_t id = 0;
  std::string key_hex;                  // 64 hex chars when present, empty for bare addappid(id)
  std::array<std::uint8_t, 32> key{};   // decoded depot decryption key
  bool has_key = false;
  std::uint64_t manifest_gid = 0;       // active setManifestid(id, "gid", size) pin, 0 if none
  std::uint64_t commented_manifest_gid = 0;
  std::uint64_t size_on_disk = 0;       // optional 3rd arg of setManifestid
  std::string comment;                  // trailing -- comment (human depot/DLC name)
};

struct LuaContents {
  std::uint32_t base_app_id = 0;
  std::vector<LuaEntry> entries;
  std::vector<LuaEntry> disabled_entries;  // -- addappid(...) lines
  std::map<std::uint32_t, std::uint64_t> active_pins;
  std::map<std::uint32_t, std::uint64_t> commented_pins;
};

struct LuaToolsPackageInfo {
  std::uint32_t app_id = 0;
  std::string name;
  std::size_t depot_count = 0;
  std::size_t manifest_count = 0;
  std::uint64_t total_size = 0;
};

// Parses a LuaTools .lua file (addappid / setManifestid / comments).
std::optional<LuaContents> ParseLuaText(std::string_view text, std::uint32_t app_id_hint = 0);

// Decodes a 64-character hex depot key into 32 bytes.
bool ParseHexKey32(std::string_view hex, std::array<std::uint8_t, 32>* out);

// A loaded LuaTools package for one Steam app (directory <storage_root>/luatools/<app_id>/).
class LuaToolsPackage {
 public:
  bool valid() const { return lua_.has_value() && app_id_ != 0; }
  std::uint32_t app_id() const { return app_id_; }
  const std::string& directory() const { return directory_; }
  const LuaContents& lua() const { return *lua_; }

  // Finds the entry for `depot_id` (if it carries a 32-byte key).
  const LuaEntry* FindDepotKey(std::uint32_t depot_id) const;

  // Resolves depot list from .lua entries + local .manifest metadata (no Steam CM needed).
  std::vector<DepotInfo> ResolveDepots() const;

  // Builds DepotAccessResult directly from .lua keys (no account ownership check).
  DepotAccessResult BuildDepotAccess(const std::vector<DepotRequest>& requests) const;

  // Path to a local .manifest file for (depot_id, manifest_gid), if present.
  std::optional<std::string> FindManifestPath(std::uint32_t depot_id, std::uint64_t manifest_gid) const;

  // Loads, unzips (if PK-wrapped), parses, decrypts filenames and validates a local .manifest.
  bool LoadManifest(std::uint32_t depot_id, std::uint64_t manifest_gid, const std::array<std::uint8_t, 32>& key,
                    DepotManifest* out, std::string* reason = nullptr) const;

  // Summary metadata for UI / Web API.
  LuaToolsPackageInfo Info() const;

 private:
  friend std::optional<LuaToolsPackage> LoadLuaToolsPackage(const std::string& storage_root, std::uint32_t app_id);
  std::uint32_t app_id_ = 0;
  std::string directory_;
  std::optional<LuaContents> lua_;
  std::map<std::string, std::string> manifest_files_;  // "<depot>_<gid>" or "<depot>" -> path
};

// Returns "<storage_root>/luatools".
std::string LuaToolsRootDir(const std::string& storage_root);

// Ensures "<storage_root>/luatools" exists on disk.
bool EnsureLuaToolsDir(const std::string& storage_root);

// Returns "<storage_root>/luatools/<app_id>".
std::string LuaToolsAppDir(const std::string& storage_root, std::uint32_t app_id);

// Loads a LuaTools package if <storage_root>/luatools/<app_id>/ has a valid .lua file.
std::optional<LuaToolsPackage> LoadLuaToolsPackage(const std::string& storage_root, std::uint32_t app_id);

// Extracts a LuaTools <app_id>.zip (containing .lua and .manifest files) into <storage_root>/luatools/<app_id>/.
// Rejects path traversal and files exceeding kMaxPackageFileBytes.
bool SaveLuaToolsZip(const std::string& storage_root, std::uint32_t app_id, const std::vector<std::uint8_t>& zip_bytes,
                     std::string* error = nullptr);

// Saves a single .lua or .manifest file into <storage_root>/luatools/<app_id>/<filename>.
bool SaveLuaToolsFile(const std::string& storage_root, std::uint32_t app_id, const std::string& filename,
                      const std::vector<std::uint8_t>& data, std::string* error = nullptr);

// Lists all valid LuaTools packages under <storage_root>/luatools/.
std::vector<LuaToolsPackageInfo> ListLuaToolsPackages(const std::string& storage_root);

// Scans <storage_root>/luatools/ for <app_id>.zip archives and extracts them into <storage_root>/luatools/<app_id>/.
void ScanAndExtractLuaToolsZips(const std::string& storage_root);

// Removes <storage_root>/luatools/<app_id>/ recursively.
bool RemoveLuaToolsPackage(const std::string& storage_root, std::uint32_t app_id);

// Loads/saves the optional lua.tools Bearer token at <storage_root>/luatools/token.txt.
std::string LoadLuaToolsToken(const std::string& storage_root);
bool SaveLuaToolsToken(const std::string& storage_root, std::string_view token);

// Loads/saves the optional Supabase refresh_token at <storage_root>/luatools/refresh_token.txt.
std::string LoadLuaToolsRefreshToken(const std::string& storage_root);
bool SaveLuaToolsRefreshToken(const std::string& storage_root, std::string_view token);

}  // namespace playden::steam::luatools
