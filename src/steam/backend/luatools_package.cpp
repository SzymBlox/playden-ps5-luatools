// SPDX-License-Identifier: GPL-3.0-or-later
#include "steam/backend/luatools_package.h"

#include "steam/backend/depot_chunk.h"

#include <miniz.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <set>

namespace playden::steam::luatools {
namespace {

constexpr std::size_t kMaxLuaFileBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxPackageFileBytes = 128 * 1024 * 1024;

std::string_view Trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
    s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
    s.remove_suffix(1);
  return s;
}

bool StartsWithNoCase(std::string_view s, std::string_view prefix) {
  if (s.size() < prefix.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
      return false;
  }
  return true;
}

bool ContainsNoCase(std::string_view s, std::string_view needle) {
  if (needle.empty()) return true;
  if (s.size() < needle.size()) return false;
  for (std::size_t i = 0; i + needle.size() <= s.size(); ++i) {
    if (StartsWithNoCase(s.substr(i), needle)) return true;
  }
  return false;
}

bool ParseU32(std::string_view s, std::uint32_t* out) {
  s = Trim(s);
  if (s.empty()) return false;
  std::uint32_t val = 0;
  const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
  if (ec != std::errc{} || ptr != s.data() + s.size()) return false;
  *out = val;
  return true;
}

bool ParseU64(std::string_view s, std::uint64_t* out) {
  s = Trim(s);
  if (s.empty()) return false;
  std::uint64_t val = 0;
  const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
  if (ec != std::errc{} || ptr != s.data() + s.size()) return false;
  *out = val;
  return true;
}

int HexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

std::string CleanComment(std::string_view raw) {
  raw = Trim(raw);
  if (raw.empty()) return {};
  if (ContainsNoCase(raw, "setManifestid") || ContainsNoCase(raw, "addappid") || ContainsNoCase(raw, "addtoken"))
    return {};
  // Strip trailing "(123456) ..." tail if present.
  const auto paren = raw.rfind('(');
  if (paren != std::string_view::npos) {
    const auto close = raw.find(')', paren);
    if (close != std::string_view::npos && close > paren + 1) {
      std::uint64_t dummy = 0;
      if (ParseU64(raw.substr(paren + 1, close - paren - 1), &dummy))
        raw = Trim(raw.substr(0, paren));
    }
  }
  return std::string(raw);
}

bool ParseAddAppId(std::string_view line, std::uint32_t* out_id, std::string* out_key_hex, std::string* out_comment) {
  if (!StartsWithNoCase(line, "addappid")) return false;
  auto rest = Trim(line.substr(8));
  if (rest.empty() || rest.front() != '(') return false;
  rest.remove_prefix(1);

  const auto close = rest.find(')');
  if (close == std::string_view::npos) return false;
  const auto args = rest.substr(0, close);
  auto after = Trim(rest.substr(close + 1));

  if (after.size() >= 2 && after[0] == '-' && after[1] == '-') {
    *out_comment = CleanComment(after.substr(2));
  } else {
    out_comment->clear();
  }

  // Split args by ','
  std::vector<std::string_view> parts;
  std::size_t pos = 0;
  while (pos <= args.size()) {
    const auto comma = args.find(',', pos);
    if (comma == std::string_view::npos) {
      parts.push_back(Trim(args.substr(pos)));
      break;
    }
    parts.push_back(Trim(args.substr(pos, comma - pos)));
    pos = comma + 1;
  }
  if (parts.empty() || !ParseU32(parts[0], out_id)) return false;

  out_key_hex->clear();
  if (parts.size() >= 3) {
    auto k = parts[2];
    if (k.size() >= 2 && k.front() == '"' && k.back() == '"') {
      k = k.substr(1, k.size() - 2);
      *out_key_hex = std::string(k);
    }
  }
  return true;
}

bool ParseSetManifestId(std::string_view line, std::uint32_t* out_depot, std::uint64_t* out_gid,
                        std::uint64_t* out_size) {
  const auto pos_kw = line.find("setManifestid");
  const auto pos_kw_ci = (pos_kw != std::string_view::npos) ? pos_kw : [&]() -> std::size_t {
    for (std::size_t i = 0; i + 13 <= line.size(); ++i) {
      if (StartsWithNoCase(line.substr(i), "setManifestid")) return i;
    }
    return std::string_view::npos;
  }();
  if (pos_kw_ci == std::string_view::npos) return false;
  auto rest = Trim(line.substr(pos_kw_ci + 13));
  if (rest.empty() || rest.front() != '(') return false;
  rest.remove_prefix(1);
  const auto close = rest.find(')');
  if (close == std::string_view::npos) return false;
  const auto args = rest.substr(0, close);

  std::vector<std::string_view> parts;
  std::size_t pos = 0;
  while (pos <= args.size()) {
    const auto comma = args.find(',', pos);
    if (comma == std::string_view::npos) {
      parts.push_back(Trim(args.substr(pos)));
      break;
    }
    parts.push_back(Trim(args.substr(pos, comma - pos)));
    pos = comma + 1;
  }
  if (parts.size() < 2) return false;
  if (!ParseU32(parts[0], out_depot)) return false;
  auto gid_str = parts[1];
  if (gid_str.size() >= 2 && gid_str.front() == '"' && gid_str.back() == '"')
    gid_str = gid_str.substr(1, gid_str.size() - 2);
  if (!ParseU64(gid_str, out_gid)) return false;

  *out_size = 0;
  if (parts.size() >= 3) {
    std::uint64_t sz = 0;
    if (ParseU64(parts[2], &sz)) *out_size = sz;
  }
  return true;
}

bool MakeDirs(const std::string& path) {
  if (path.empty()) return false;
  std::string current;
  std::size_t start = 0;
  if (path[0] == '/') {
    current = "/";
    start = 1;
  }
  while (start <= path.size()) {
    const auto slash = path.find('/', start);
    const auto part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    if (!part.empty()) {
      if (current.size() > 1 || (current.size() == 1 && current[0] != '/')) current += '/';
      current += part;
      if (mkdir(current.c_str(), 0777) != 0) {
        struct stat info {};
        if (stat(current.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) return false;
      }
    }
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return true;
}

bool ReadFileBytes(const std::string& path, std::size_t max_bytes, std::vector<std::uint8_t>* out) {
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  struct stat st {};
  if (fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > max_bytes) {
    ::close(fd);
    return false;
  }
  out->resize(static_cast<std::size_t>(st.st_size));
  std::size_t offset = 0;
  while (offset < out->size()) {
    const auto got = ::read(fd, out->data() + offset, out->size() - offset);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) {
      ::close(fd);
      return false;
    }
    offset += static_cast<std::size_t>(got);
  }
  ::close(fd);
  return true;
}

bool WriteFileBytes(const std::string& path, const std::uint8_t* data, std::size_t size) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) return false;
  std::size_t offset = 0;
  while (offset < size) {
    const auto put = ::write(fd, data + offset, size - offset);
    if (put < 0 && errno == EINTR) continue;
    if (put <= 0) {
      ::close(fd);
      return false;
    }
    offset += static_cast<std::size_t>(put);
  }
  return ::close(fd) == 0;
}

bool InflateRawMiniz(const std::uint8_t* data, std::size_t size, std::size_t expected,
                     std::vector<std::uint8_t>* out) {
  if (expected > kMaxManifestBytes) return false;
  out->assign(expected, 0);
  mz_stream stream{};
  stream.next_in = data;
  stream.avail_in = static_cast<unsigned int>(size);
  stream.next_out = out->data();
  stream.avail_out = static_cast<unsigned int>(expected);
  if (mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) return false;
  const int rc = mz_inflate(&stream, MZ_FINISH);
  mz_inflateEnd(&stream);
  if (rc != MZ_STREAM_END || stream.total_out != expected) {
    out->clear();
    return false;
  }
  return true;
}

bool IsSafeLeafName(std::string_view name) {
  if (name.empty() || name.size() > 128) return false;
  if (name == "." || name == "..") return false;
  for (const char c : name) {
    if (c == '/' || c == '\\' || c == '\0') return false;
  }
  return true;
}

bool EndsWithNoCase(std::string_view s, std::string_view suffix) {
  if (s.size() < suffix.size()) return false;
  return StartsWithNoCase(s.substr(s.size() - suffix.size()), suffix);
}

bool RemoveDirRecursive(const std::string& path) {
  DIR* dir = ::opendir(path.c_str());
  if (!dir) return errno == ENOENT;
  bool ok = true;
  while (struct dirent* ent = ::readdir(dir)) {
    const std::string name = ent->d_name;
    if (name == "." || name == "..") continue;
    const std::string child = path + "/" + name;
    struct stat st {};
    if (::lstat(child.c_str(), &st) != 0) {
      ok = false;
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      if (!RemoveDirRecursive(child)) ok = false;
    } else {
      if (::unlink(child.c_str()) != 0) ok = false;
    }
  }
  ::closedir(dir);
  return ::rmdir(path.c_str()) == 0 && ok;
}

}  // namespace

bool ParseHexKey32(std::string_view hex, std::array<std::uint8_t, 32>* out) {
  if (hex.size() != 64) return false;
  for (std::size_t i = 0; i < 32; ++i) {
    const int hi = HexNibble(hex[i * 2]);
    const int lo = HexNibble(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    (*out)[i] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  return true;
}

std::optional<LuaContents> ParseLuaText(std::string_view text, std::uint32_t app_id_hint) {
  std::vector<std::uint32_t> order;
  std::map<std::uint32_t, std::string> key_by_id;
  std::map<std::uint32_t, std::string> comment_by_id;
  std::map<std::uint32_t, std::uint64_t> active_pins;
  std::map<std::uint32_t, std::uint64_t> commented_pins;
  std::map<std::uint32_t, std::uint64_t> sizes;
  std::vector<std::uint32_t> disabled_order;
  std::map<std::uint32_t, std::string> disabled_key_by_id;

  std::size_t pos = 0;
  while (pos <= text.size()) {
    const auto nl = text.find('\n', pos);
    const auto raw_line = (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? (text.size() + 1) : (nl + 1);

    const auto line = Trim(raw_line);
    if (line.empty()) continue;

    const bool commented = line.size() >= 2 && line[0] == '-' && line[1] == '-';
    auto stripped = line;
    while (!stripped.empty() && (stripped.front() == '-' || stripped.front() == ' ' || stripped.front() == '\t'))
      stripped.remove_prefix(1);

    // Header comment like "-- 1671210 - DELTARUNE"
    if (commented && app_id_hint != 0) {
      const auto dash = stripped.find(" - ");
      if (dash != std::string_view::npos) {
        std::uint32_t hdr_id = 0;
        if (ParseU32(stripped.substr(0, dash), &hdr_id) && hdr_id == app_id_hint) {
          const auto hdr_name = Trim(stripped.substr(dash + 3));
          if (!hdr_name.empty() && comment_by_id.find(hdr_id) == comment_by_id.end()) {
            comment_by_id[hdr_id] = std::string(hdr_name);
          }
        }
      }
    }

    std::uint32_t pin_depot = 0;
    std::uint64_t pin_gid = 0;
    std::uint64_t pin_size = 0;
    if (ParseSetManifestId(line, &pin_depot, &pin_gid, &pin_size)) {
      if (commented) {
        commented_pins[pin_depot] = pin_gid;
      } else {
        active_pins[pin_depot] = pin_gid;
      }
      if (pin_size > 0 && sizes.find(pin_depot) == sizes.end()) {
        sizes[pin_depot] = pin_size;
      }
    }

    std::uint32_t id = 0;
    std::string key_hex;
    std::string comment;
    if (!ParseAddAppId(commented ? stripped : line, &id, &key_hex, &comment)) continue;

    if (!comment.empty()) {
      auto it = comment_by_id.find(id);
      if (it == comment_by_id.end() || comment.size() > it->second.size()) {
        comment_by_id[id] = comment;
      }
    }

    if (commented) {
      auto it = disabled_key_by_id.find(id);
      if (it == disabled_key_by_id.end()) {
        disabled_key_by_id[id] = key_hex;
        disabled_order.push_back(id);
      } else if (it->second.empty() && !key_hex.empty()) {
        it->second = key_hex;
      }
      continue;
    }

    auto it = key_by_id.find(id);
    if (it == key_by_id.end()) {
      key_by_id[id] = key_hex;
      order.push_back(id);
    } else if (it->second.empty() && !key_hex.empty()) {
      it->second = key_hex;
    }
  }

  if (order.empty() && disabled_order.empty()) return std::nullopt;

  LuaContents result;
  result.base_app_id = !order.empty() ? order.front() : app_id_hint;
  result.active_pins = std::move(active_pins);
  result.commented_pins = std::move(commented_pins);

  auto make_entry = [&](std::uint32_t id, const std::string& khex) {
    LuaEntry e;
    e.id = id;
    e.key_hex = khex;
    e.has_key = ParseHexKey32(khex, &e.key);
    if (auto it = result.active_pins.find(id); it != result.active_pins.end()) e.manifest_gid = it->second;
    if (auto it = result.commented_pins.find(id); it != result.commented_pins.end())
      e.commented_manifest_gid = it->second;
    if (auto it = sizes.find(id); it != sizes.end()) e.size_on_disk = it->second;
    if (auto it = comment_by_id.find(id); it != comment_by_id.end()) e.comment = it->second;
    return e;
  };

  for (const auto id : order) result.entries.push_back(make_entry(id, key_by_id[id]));
  for (const auto id : disabled_order) {
    if (key_by_id.find(id) == key_by_id.end())
      result.disabled_entries.push_back(make_entry(id, disabled_key_by_id[id]));
  }
  return result;
}

const LuaEntry* LuaToolsPackage::FindDepotKey(std::uint32_t depot_id) const {
  if (!lua_) return nullptr;
  for (const auto& entry : lua_->entries) {
    if (entry.id == depot_id && entry.has_key) return &entry;
  }
  return nullptr;
}

std::optional<std::string> LuaToolsPackage::FindManifestPath(std::uint32_t depot_id,
                                                             std::uint64_t manifest_gid) const {
  if (manifest_gid != 0) {
    const std::string exact = std::to_string(depot_id) + "_" + std::to_string(manifest_gid);
    if (auto it = manifest_files_.find(exact); it != manifest_files_.end()) return it->second;
  }
  const std::string prefix = std::to_string(depot_id) + "_";
  for (const auto& [k, path] : manifest_files_) {
    if (k.size() > prefix.size() && k.compare(0, prefix.size(), prefix) == 0) return path;
  }
  if (auto it = manifest_files_.find(std::to_string(depot_id)); it != manifest_files_.end()) return it->second;
  return std::nullopt;
}

std::vector<DepotInfo> LuaToolsPackage::ResolveDepots() const {
  std::vector<DepotInfo> depots;
  if (!lua_) return depots;
  for (const auto& entry : lua_->entries) {
    if (!entry.has_key) continue;
    // Skip non-Windows depots (e.g. "(macos)", "(linux)").
    if (!entry.comment.empty() && !ContainsNoCase(entry.comment, "windows") &&
        (ContainsNoCase(entry.comment, "macos") || ContainsNoCase(entry.comment, "linux") ||
         ContainsNoCase(entry.comment, "(osx)"))) {
      continue;
    }

    std::uint64_t gid = entry.manifest_gid != 0 ? entry.manifest_gid : entry.commented_manifest_gid;
    if (gid == 0) {
      // Check if we have a local <depot>_<gid>.manifest file on disk.
      const std::string prefix = std::to_string(entry.id) + "_";
      for (const auto& [k, path] : manifest_files_) {
        if (k.size() > prefix.size() && k.compare(0, prefix.size(), prefix) == 0) {
          std::uint64_t parsed_gid = 0;
          if (ParseU64(std::string_view(k).substr(prefix.size()), &parsed_gid)) {
            gid = parsed_gid;
            break;
          }
        }
      }
    }
    // Skip base app key entries that have no manifest GID or local manifest file.
    if (gid == 0 && !FindManifestPath(entry.id, 0).has_value()) continue;

    DepotInfo info;
    info.id = entry.id;
    info.name = entry.comment.empty() ? ("Depot " + std::to_string(entry.id)) : entry.comment;
    info.os_list = "windows";
    info.source_app = app_id_;
    info.owner_app = app_id_;
    info.size = entry.size_on_disk;
    if (gid != 0) info.manifest_gid = gid;
    depots.push_back(std::move(info));
  }
  return depots;
}

DepotAccessResult LuaToolsPackage::BuildDepotAccess(const std::vector<DepotRequest>& requests) const {
  DepotAccessResult result;
  if (!lua_) {
    result.error = CmError::kProtocol;
    result.detail = "no luatools package";
    return result;
  }
  for (const auto& req : requests) {
    const auto* entry = FindDepotKey(req.depot_id);
    if (!entry) {
      if (req.optional) {
        result.skipped.push_back(req.depot_id);
        result.answers.push_back({req.depot_id, "luatools=missing_optional"});
        continue;
      }
      result.error = CmError::kRejected;
      result.detail = "missing depot key in lua for depot " + std::to_string(req.depot_id);
      result.answers.push_back({req.depot_id, "luatools=missing_key"});
      return result;
    }
    DepotGrant grant;
    grant.depot_id = req.depot_id;
    grant.manifest_gid = req.manifest_gid != 0 ? req.manifest_gid : entry->manifest_gid;
    grant.key = entry->key;
    grant.manifest_request_code = 0;
    result.grants.push_back(grant);
    result.answers.push_back({req.depot_id, "luatools=ok"});
  }
  result.error = CmError::kNone;
  return result;
}

bool LuaToolsPackage::LoadManifest(std::uint32_t depot_id, std::uint64_t manifest_gid,
                                   const std::array<std::uint8_t, 32>& key, DepotManifest* out,
                                   std::string* reason) const {
  const auto path = FindManifestPath(depot_id, manifest_gid);
  if (!path) {
    if (reason) *reason = "manifest file not found";
    return false;
  }
  std::vector<std::uint8_t> bytes;
  if (!ReadFileBytes(*path, kMaxManifestBytes, &bytes)) {
    if (reason) *reason = "failed to read manifest file";
    return false;
  }
  if (bytes.size() >= 2 && bytes[0] == 'P' && bytes[1] == 'K') {
    std::vector<std::uint8_t> raw;
    if (!UnzipFirstEntry(bytes, &InflateRawMiniz, &raw, kMaxManifestBytes)) {
      if (reason) *reason = "failed to unzip manifest";
      return false;
    }
    bytes = std::move(raw);
  }
  if (!ParseDepotManifest(bytes, out)) {
    if (reason) *reason = "failed to parse manifest";
    return false;
  }
  if (out->filenames_encrypted && !DecryptManifestFilenames(out, key, &SymmetricDecrypt)) {
    if (reason) *reason = "failed to decrypt manifest filenames (bad depot key?)";
    return false;
  }
  if (out->depot_id != depot_id) {
    if (reason) *reason = "manifest depot_id mismatch";
    return false;
  }
  if (manifest_gid != 0 && out->gid != manifest_gid) {
    if (reason) *reason = "manifest gid mismatch";
    return false;
  }
  std::string val_reason;
  if (!ValidateDepotManifest(*out, &val_reason)) {
    if (reason) *reason = "invalid manifest: " + val_reason;
    return false;
  }
  return true;
}

LuaToolsPackageInfo LuaToolsPackage::Info() const {
  LuaToolsPackageInfo info;
  info.app_id = app_id_;
  info.manifest_count = manifest_files_.size();
  if (lua_) {
    for (const auto& entry : lua_->entries) {
      if (entry.id == app_id_ && !entry.comment.empty()) info.name = entry.comment;
      if (entry.has_key) {
        ++info.depot_count;
        info.total_size += entry.size_on_disk;
      }
    }
  }
  if (info.name.empty()) info.name = "Steam app " + std::to_string(app_id_);
  return info;
}

std::string LuaToolsRootDir(const std::string& storage_root) {
  return storage_root + "/luatools";
}

bool EnsureLuaToolsDir(const std::string& storage_root) {
  if (storage_root.empty()) return false;
  return MakeDirs(LuaToolsRootDir(storage_root));
}

std::string LuaToolsAppDir(const std::string& storage_root, std::uint32_t app_id) {
  return LuaToolsRootDir(storage_root) + "/" + std::to_string(app_id);
}

std::optional<LuaToolsPackage> LoadLuaToolsPackage(const std::string& storage_root, std::uint32_t app_id) {
  if (storage_root.empty() || app_id == 0) return std::nullopt;
  const std::string dir_path = LuaToolsAppDir(storage_root, app_id);
  DIR* dir = ::opendir(dir_path.c_str());
  if (!dir) return std::nullopt;

  std::string preferred_lua = std::to_string(app_id) + ".lua";
  std::string found_lua;
  std::map<std::string, std::string> manifests;

  while (struct dirent* ent = ::readdir(dir)) {
    const std::string name = ent->d_name;
    if (name == "." || name == "..") continue;
    const std::string full = dir_path + "/" + name;
    if (name == preferred_lua) {
      found_lua = full;
    } else if (found_lua.empty() && EndsWithNoCase(name, ".lua")) {
      found_lua = full;
    } else if (EndsWithNoCase(name, ".manifest")) {
      const auto stem = std::string_view(name).substr(0, name.size() - 9);
      manifests[std::string(stem)] = full;
    }
  }
  ::closedir(dir);

  if (found_lua.empty()) return std::nullopt;

  std::vector<std::uint8_t> lua_bytes;
  if (!ReadFileBytes(found_lua, kMaxLuaFileBytes, &lua_bytes)) return std::nullopt;
  const std::string_view lua_text(reinterpret_cast<const char*>(lua_bytes.data()), lua_bytes.size());
  auto parsed = ParseLuaText(lua_text, app_id);
  if (!parsed) return std::nullopt;

  LuaToolsPackage pkg;
  pkg.app_id_ = app_id;
  pkg.directory_ = dir_path;
  pkg.lua_ = std::move(parsed);
  pkg.manifest_files_ = std::move(manifests);
  return pkg;
}

bool SaveLuaToolsZip(const std::string& storage_root, std::uint32_t app_id, const std::vector<std::uint8_t>& zip_bytes,
                     std::string* error) {
  if (storage_root.empty() || app_id == 0 || zip_bytes.empty()) {
    if (error) *error = "invalid arguments";
    return false;
  }
  // Some lua.tools sources (e.g. Luie) return a raw .lua file directly instead of a .zip archive.
  if (zip_bytes.size() < 2 || zip_bytes[0] != 'P' || zip_bytes[1] != 'K') {
    const std::string_view text(reinterpret_cast<const char*>(zip_bytes.data()), zip_bytes.size());
    if (ParseLuaText(text, app_id).has_value()) {
      return SaveLuaToolsFile(storage_root, app_id, std::to_string(app_id) + ".lua", zip_bytes, error);
    }
    if (error) *error = "response was neither a zip archive nor a valid .lua file";
    return false;
  }
  const std::string app_dir = LuaToolsAppDir(storage_root, app_id);
  if (!MakeDirs(app_dir)) {
    if (error) *error = "failed to create luatools directory";
    return false;
  }

  mz_zip_archive zip{};
  if (!mz_zip_reader_init_mem(&zip, zip_bytes.data(), zip_bytes.size(), 0)) {
    if (error) *error = "invalid zip archive";
    return false;
  }

  bool any_saved = false;
  const mz_uint count = mz_zip_reader_get_num_files(&zip);
  for (mz_uint i = 0; i < count; ++i) {
    mz_zip_archive_file_stat st{};
    if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
    if (st.m_is_directory) continue;
    if (st.m_uncomp_size > kMaxPackageFileBytes) continue;

    // Take leaf filename only, rejecting path traversal.
    std::string_view entry_name(st.m_filename);
    const auto slash = entry_name.find_last_of("/\\");
    if (slash != std::string_view::npos) entry_name = entry_name.substr(slash + 1);
    if (!IsSafeLeafName(entry_name)) continue;
    if (!EndsWithNoCase(entry_name, ".lua") && !EndsWithNoCase(entry_name, ".manifest")) continue;

    std::size_t out_size = 0;
    void* buf = mz_zip_reader_extract_to_heap(&zip, i, &out_size, 0);
    if (!buf) continue;
    const std::string dest = app_dir + "/" + std::string(entry_name);
    const bool written = WriteFileBytes(dest, static_cast<const std::uint8_t*>(buf), out_size);
    mz_free(buf);
    if (written) any_saved = true;
  }
  mz_zip_reader_end(&zip);

  if (!any_saved) {
    if (error) *error = "zip contained no .lua or .manifest files";
    return false;
  }
  return true;
}

bool SaveLuaToolsFile(const std::string& storage_root, std::uint32_t app_id, const std::string& filename,
                      const std::vector<std::uint8_t>& data, std::string* error) {
  if (storage_root.empty() || app_id == 0 || !IsSafeLeafName(filename)) {
    if (error) *error = "invalid filename or app_id";
    return false;
  }
  if (!EndsWithNoCase(filename, ".lua") && !EndsWithNoCase(filename, ".manifest")) {
    if (error) *error = "only .lua and .manifest files are allowed";
    return false;
  }
  const std::string app_dir = LuaToolsAppDir(storage_root, app_id);
  if (!MakeDirs(app_dir)) {
    if (error) *error = "failed to create luatools directory";
    return false;
  }
  if (!WriteFileBytes(app_dir + "/" + filename, data.data(), data.size())) {
    if (error) *error = "failed to write file";
    return false;
  }
  return true;
}

std::vector<LuaToolsPackageInfo> ListLuaToolsPackages(const std::string& storage_root) {
  std::vector<LuaToolsPackageInfo> result;
  const std::string root = LuaToolsRootDir(storage_root);
  DIR* dir = ::opendir(root.c_str());
  if (!dir) return result;
  while (struct dirent* ent = ::readdir(dir)) {
    std::uint32_t app_id = 0;
    if (!ParseU32(ent->d_name, &app_id) || app_id == 0) continue;
    if (auto pkg = LoadLuaToolsPackage(storage_root, app_id)) {
      result.push_back(pkg->Info());
    }
  }
  ::closedir(dir);
  std::sort(result.begin(), result.end(),
            [](const LuaToolsPackageInfo& a, const LuaToolsPackageInfo& b) { return a.app_id < b.app_id; });
  return result;
}

void ScanAndExtractLuaToolsZips(const std::string& storage_root) {
  if (storage_root.empty()) return;
  const std::string root = LuaToolsRootDir(storage_root);
  DIR* dir = ::opendir(root.c_str());
  if (!dir) return;
  while (struct dirent* ent = ::readdir(dir)) {
    const std::string_view name(ent->d_name);
    if (!EndsWithNoCase(name, ".zip")) continue;
    const auto stem = name.substr(0, name.size() - 4);
    std::uint32_t app_id = 0;
    if (!ParseU32(stem, &app_id) || app_id == 0) continue;
    std::vector<std::uint8_t> zip_bytes;
    if (ReadFileBytes(root + "/" + std::string(name), kMaxPackageFileBytes, &zip_bytes)) {
      SaveLuaToolsZip(storage_root, app_id, zip_bytes);
    }
  }
  ::closedir(dir);
}

bool RemoveLuaToolsPackage(const std::string& storage_root, std::uint32_t app_id) {
  if (storage_root.empty() || app_id == 0) return false;
  return RemoveDirRecursive(LuaToolsAppDir(storage_root, app_id));
}

std::string LoadLuaToolsToken(const std::string& storage_root) {
  if (storage_root.empty()) return {};
  std::vector<std::uint8_t> bytes;
  if (!ReadFileBytes(LuaToolsRootDir(storage_root) + "/token.txt", 16 * 1024, &bytes)) return {};
  const auto trimmed = Trim(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
  return std::string(trimmed);
}

bool SaveLuaToolsToken(const std::string& storage_root, std::string_view token) {
  if (storage_root.empty()) return false;
  const std::string dir = LuaToolsRootDir(storage_root);
  if (!MakeDirs(dir)) return false;
  const auto clean = Trim(token);
  return WriteFileBytes(dir + "/token.txt", reinterpret_cast<const std::uint8_t*>(clean.data()), clean.size());
}

std::string LoadLuaToolsRefreshToken(const std::string& storage_root) {
  if (storage_root.empty()) return {};
  std::vector<std::uint8_t> bytes;
  if (!ReadFileBytes(LuaToolsRootDir(storage_root) + "/refresh_token.txt", 4096, &bytes)) return {};
  const auto trimmed = Trim(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
  return std::string(trimmed);
}

bool SaveLuaToolsRefreshToken(const std::string& storage_root, std::string_view token) {
  if (storage_root.empty()) return false;
  const std::string dir = LuaToolsRootDir(storage_root);
  if (!MakeDirs(dir)) return false;
  const auto clean = Trim(token);
  return WriteFileBytes(dir + "/refresh_token.txt", reinterpret_cast<const std::uint8_t*>(clean.data()), clean.size());
}

}  // namespace playden::steam::luatools
