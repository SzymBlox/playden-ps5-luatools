// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "steam/backend/http_client.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace playden::steam::luatools {

inline constexpr const char* kLuaToolsApiBaseUrl = "https://lua.tools";
inline constexpr const char* kSupabaseUrl = "https://db.lua.tools";
inline constexpr const char* kSupabaseAnonKey =
    "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJpYXQiOjE3NzYwMzkzNzYsImV4cCI6MTg5MzQ1NjAwMCwicm9sZSI6ImFub24iLCJpc3MiOiJzdXBhYmFzZSJ9.f_-K38u3odjltP-g_67FVmG32Vg-_-k-lNBvIaVUVBM";
inline constexpr const char* kManifestBackendUrl = "http://167.235.229.108";
inline constexpr const char* kManifestBackendUserAgent = "secretgoonpoon";
inline constexpr const char* kSteamStoreSearchUrl = "https://store.steampowered.com/api/storesearch/";
inline constexpr const char* kSteamFeaturedUrl = "https://store.steampowered.com/api/featuredcategories?cc=us&l=english";

struct SteamSearchEntry {
  std::uint32_t app_id = 0;
  std::string name;
};

struct LuaToolsHttpResult {
  bool ok = false;
  long status_code = 0;
  std::string error;
  std::vector<std::uint8_t> body;
};

struct LuaToolsAuthTokens {
  bool ok = false;
  std::string access_token;
  std::string refresh_token;
  std::string error;
};

// HTTP client for LuaTools manifest backend, lua.tools API, and Steam store search.
class LuaToolsClient {
 public:
  using Perform = std::function<HttpResponse(const HttpRequest&, const std::atomic<bool>&)>;

  explicit LuaToolsClient(std::string ca_bundle);
  explicit LuaToolsClient(Perform perform);
  ~LuaToolsClient();

  // Checks available manifest sources for `app_id` (source_name -> status, e.g. "available").
  std::map<std::string, std::string> CheckSources(std::uint32_t app_id, const std::atomic<bool>& cancel,
                                                  std::string* error = nullptr);

  // Downloads `<app_id>.zip` from lua.tools for the given source using a Supabase bearer token.
  LuaToolsHttpResult DownloadManifestZip(std::uint32_t app_id, const std::string& source,
                                         const std::string& bearer_token, const std::atomic<bool>& cancel);

  // Downloads one raw `<depot_id>_<manifest_gid>.manifest` from lua.tools.
  LuaToolsHttpResult DownloadDepotManifest(std::uint32_t depot_id, std::uint64_t manifest_gid,
                                           const std::string& bearer_token, const std::atomic<bool>& cancel);

  // Public Steam store search (no auth required).
  std::vector<SteamSearchEntry> SearchSteamStore(const std::string& query, const std::atomic<bool>& cancel,
                                                 std::string* error = nullptr);

  // Public Steam featured top sellers (no auth required).
  std::vector<SteamSearchEntry> FetchFeaturedGames(const std::atomic<bool>& cancel, std::string* error = nullptr);

  // Refreshes an expired access_token using a Supabase refresh_token.
  LuaToolsAuthTokens RefreshAccessToken(const std::string& refresh_token, const std::atomic<bool>& cancel);

 private:
  HttpResponse Send(const HttpRequest& request, const std::atomic<bool>& cancel);

  std::string ca_bundle_;
  Perform perform_;
  std::unique_ptr<HttpClient> http_;
};

}  // namespace playden::steam::luatools
