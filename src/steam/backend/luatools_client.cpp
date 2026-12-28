// SPDX-License-Identifier: GPL-3.0-or-later
#include "steam/backend/luatools_client.h"

#include "steam/backend/json.h"

#include <cstdio>

namespace playden::steam::luatools {
namespace {

std::string UrlEncode(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (const unsigned char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
        c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      char buf[4];
      std::snprintf(buf, sizeof(buf), "%%%02X", static_cast<unsigned>(c));
      out += buf;
    }
  }
  return out;
}

}  // namespace

LuaToolsClient::LuaToolsClient(std::string ca_bundle) : ca_bundle_(std::move(ca_bundle)) {
  http_ = std::make_unique<HttpClient>(ca_bundle_);
}

LuaToolsClient::LuaToolsClient(Perform perform) : perform_(std::move(perform)) {}

LuaToolsClient::~LuaToolsClient() = default;

HttpResponse LuaToolsClient::Send(const HttpRequest& request, const std::atomic<bool>& cancel) {
  if (perform_) return perform_(request, cancel);
  return http_->Perform(request, cancel);
}

std::map<std::string, std::string> LuaToolsClient::CheckSources(std::uint32_t app_id, const std::atomic<bool>& cancel,
                                                                std::string* error) {
  std::map<std::string, std::string> sources;
  HttpRequest req;
  req.method = HttpMethod::kGet;
  req.url = std::string(kManifestBackendUrl) + "/check_apis?appid=" + std::to_string(app_id);
  req.allow_plain_http = true;
  req.timeout_ms = 15'000;
  req.max_response_bytes = 256 * 1024;
  req.headers.push_back({"User-Agent", kManifestBackendUserAgent});

  const auto res = Send(req, cancel);
  if (res.error != HttpError::kNone) {
    if (error) *error = HttpErrorName(res.error);
    return sources;
  }
  if (res.status_code < 200 || res.status_code >= 300) {
    if (error) *error = "http " + std::to_string(res.status_code);
    return sources;
  }

  const std::string_view body(reinterpret_cast<const char*>(res.body.data()), res.body.size());
  const auto parsed = json::Parse(body);
  if (!parsed || !parsed->is_object()) {
    if (error) *error = "invalid json";
    return sources;
  }
  for (const auto& [k, v] : parsed->object()) {
    if (v.is_string()) sources[k] = v.text();
  }
  return sources;
}

LuaToolsHttpResult LuaToolsClient::DownloadManifestZip(std::uint32_t app_id, const std::string& source,
                                                       const std::string& bearer_token,
                                                       const std::atomic<bool>& cancel) {
  LuaToolsHttpResult out;
  HttpRequest req;
  req.method = HttpMethod::kGet;
  req.url = std::string(kLuaToolsApiBaseUrl) + "/api/manifest/download?appid=" + std::to_string(app_id) +
            "&source=" + UrlEncode(source);
  req.timeout_ms = 120'000;
  req.depot_manifest = true;
  req.max_response_bytes = kMaxHttpManifestResponseBytes;
  if (!bearer_token.empty()) req.headers.push_back({"Authorization", "Bearer " + bearer_token});

  const auto res = Send(req, cancel);
  out.status_code = res.status_code;
  if (res.error != HttpError::kNone) {
    out.error = HttpErrorName(res.error);
    return out;
  }
  if (res.status_code < 200 || res.status_code >= 300) {
    out.error = "http " + std::to_string(res.status_code);
    return out;
  }
  out.ok = true;
  out.body = std::move(res.body);
  return out;
}

LuaToolsHttpResult LuaToolsClient::DownloadDepotManifest(std::uint32_t depot_id, std::uint64_t manifest_gid,
                                                         const std::string& bearer_token,
                                                         const std::atomic<bool>& cancel) {
  LuaToolsHttpResult out;
  HttpRequest req;
  req.method = HttpMethod::kGet;
  req.url = std::string(kLuaToolsApiBaseUrl) + "/api/givemethemanifestpunk/" + std::to_string(depot_id) + "/" +
            std::to_string(manifest_gid);
  req.timeout_ms = 60'000;
  req.depot_manifest = true;
  req.max_response_bytes = kMaxHttpManifestResponseBytes;
  if (!bearer_token.empty()) req.headers.push_back({"Authorization", "Bearer " + bearer_token});

  const auto res = Send(req, cancel);
  out.status_code = res.status_code;
  if (res.error != HttpError::kNone) {
    out.error = HttpErrorName(res.error);
    return out;
  }
  if (res.status_code < 200 || res.status_code >= 300) {
    out.error = "http " + std::to_string(res.status_code);
    return out;
  }
  out.ok = true;
  out.body = std::move(res.body);
  return out;
}

std::vector<SteamSearchEntry> LuaToolsClient::SearchSteamStore(const std::string& query,
                                                               const std::atomic<bool>& cancel, std::string* error) {
  std::vector<SteamSearchEntry> items;
  HttpRequest req;
  req.method = HttpMethod::kGet;
  req.url = std::string(kSteamStoreSearchUrl) + "?term=" + UrlEncode(query) + "&l=english&cc=US";
  req.timeout_ms = 15'000;
  req.max_response_bytes = 512 * 1024;

  const auto res = Send(req, cancel);
  if (res.error != HttpError::kNone) {
    if (error) *error = HttpErrorName(res.error);
    return items;
  }
  if (res.status_code < 200 || res.status_code >= 300) {
    if (error) *error = "http " + std::to_string(res.status_code);
    return items;
  }
  const std::string_view body(reinterpret_cast<const char*>(res.body.data()), res.body.size());
  const auto parsed = json::Parse(body);
  if (!parsed || !parsed->is_object()) {
    if (error) *error = "invalid json";
    return items;
  }
  const auto* arr = parsed->Find("items");
  if (!arr || !arr->is_array()) return items;
  for (const auto& item : arr->array()) {
    if (!item.is_object()) continue;
    const auto* id_val = item.Find("id");
    const auto* name_val = item.Find("name");
    if (!id_val || !name_val || !name_val->is_string()) continue;
    const auto id = id_val->AsUint64();
    if (!id || *id == 0 || *id > 0xFFFFFFFFu) continue;
    items.push_back({static_cast<std::uint32_t>(*id), name_val->text()});
    if (items.size() >= 12) break;
  }
  return items;
}

std::vector<SteamSearchEntry> LuaToolsClient::FetchFeaturedGames(const std::atomic<bool>& cancel,
                                                                 std::string* error) {
  std::vector<SteamSearchEntry> items;
  HttpRequest req;
  req.method = HttpMethod::kGet;
  req.url = kSteamFeaturedUrl;
  req.timeout_ms = 15'000;
  req.max_response_bytes = 1024 * 1024;

  const auto res = Send(req, cancel);
  if (res.error != HttpError::kNone) {
    if (error) *error = HttpErrorName(res.error);
    return items;
  }
  if (res.status_code < 200 || res.status_code >= 300) {
    if (error) *error = "http " + std::to_string(res.status_code);
    return items;
  }
  const std::string_view body(reinterpret_cast<const char*>(res.body.data()), res.body.size());
  const auto parsed = json::Parse(body);
  if (!parsed || !parsed->is_object()) {
    if (error) *error = "invalid json";
    return items;
  }
  const auto* top = parsed->Find("top_sellers");
  const auto* arr = top && top->is_object() ? top->Find("items") : nullptr;
  if (!arr || !arr->is_array()) return items;
  for (const auto& item : arr->array()) {
    if (!item.is_object()) continue;
    const auto* type_val = item.Find("type");
    if (type_val && type_val->AsUint64().value_or(0) != 0) continue;
    const auto* id_val = item.Find("id");
    const auto* name_val = item.Find("name");
    if (!id_val || !name_val || !name_val->is_string()) continue;
    const auto id = id_val->AsUint64();
    if (!id || *id == 0 || *id > 0xFFFFFFFFu) continue;
    bool dup = false;
    for (const auto& existing : items) {
      if (existing.app_id == static_cast<std::uint32_t>(*id)) { dup = true; break; }
    }
    if (!dup) items.push_back({static_cast<std::uint32_t>(*id), name_val->text()});
    if (items.size() >= 15) break;
  }
  return items;
}

LuaToolsAuthTokens LuaToolsClient::RefreshAccessToken(const std::string& refresh_token, const std::atomic<bool>& cancel) {
  LuaToolsAuthTokens out;
  if (refresh_token.empty()) {
    out.error = "empty refresh token";
    return out;
  }
  HttpRequest req;
  req.method = HttpMethod::kPost;
  req.url = std::string(kSupabaseUrl) + "/auth/v1/token?grant_type=refresh_token";
  req.timeout_ms = 15'000;
  req.max_response_bytes = 64 * 1024;
  req.headers.push_back({"apikey", kSupabaseAnonKey});
  req.headers.push_back({"Content-Type", "application/json"});
  const std::string payload = "{\"refresh_token\":\"" + refresh_token + "\"}";
  req.body.assign(payload.begin(), payload.end());

  const auto res = Send(req, cancel);
  if (res.error != HttpError::kNone) {
    out.error = HttpErrorName(res.error);
    return out;
  }
  if (res.status_code < 200 || res.status_code >= 300) {
    out.error = "http " + std::to_string(res.status_code);
    return out;
  }
  const std::string_view body(reinterpret_cast<const char*>(res.body.data()), res.body.size());
  const auto parsed = json::Parse(body);
  if (!parsed || !parsed->is_object()) {
    out.error = "invalid json";
    return out;
  }
  const auto* acc = parsed->Find("access_token");
  const auto* ref = parsed->Find("refresh_token");
  if (!acc || !acc->is_string() || acc->text().empty()) {
    out.error = "missing access_token";
    return out;
  }
  out.ok = true;
  out.access_token = acc->text();
  if (ref && ref->is_string() && !ref->text().empty()) out.refresh_token = ref->text();
  return out;
}

}  // namespace playden::steam::luatools
