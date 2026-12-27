// SPDX-License-Identifier: GPL-3.0-or-later
#include "steam/backend/luatools_package.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

using namespace playden::steam::luatools;

int main() {
  // 1. ParseHexKey32
  std::array<std::uint8_t, 32> key{};
  assert(!ParseHexKey32("short", &key));
  assert(!ParseHexKey32(std::string(64, 'z'), &key));
  const std::string hex =
      "00112233445566778899aabbccddeeff"
      "ffeeddccbbaa99887766554433221100";
  assert(ParseHexKey32(hex, &key));
  assert(key[0] == 0x00 && key[1] == 0x11 && key[15] == 0xff && key[31] == 0x00);

  // 2. ParseLuaText: base app, keyed depot, DLC without key, setManifestid, commented entries
  const std::string lua =
      "addappid(620) -- Portal 2\n"
      "addappid(621, 1, \"" + hex + "\") -- Portal 2 Content (621) デポ\n"
      "setManifestid(621, \"1234567890123456789\", 104857600)\n"
      "addappid(247120) -- Portal 2 DLC\n"
      "-- addappid(999999, 1, \"" + hex + "\") -- Disabled Depot\n"
      "-- setManifestid(999999, \"987654321\", 4096)\n";

  const auto parsed = ParseLuaText(lua, 620);
  assert(parsed.has_value());
  assert(parsed->base_app_id == 620);
  assert(parsed->entries.size() == 3);
  assert(parsed->disabled_entries.size() == 1);
  assert(parsed->disabled_entries[0].id == 999999);

  assert(parsed->entries[0].id == 620);
  assert(!parsed->entries[0].has_key);
  assert(parsed->entries[0].comment == "Portal 2");

  assert(parsed->entries[1].id == 621);
  assert(parsed->entries[1].has_key);
  assert(parsed->entries[1].manifest_gid == 1234567890123456789ULL);
  assert(parsed->entries[1].size_on_disk == 104857600ULL);
  assert(parsed->entries[1].comment == "Portal 2 Content");

  assert(parsed->entries[2].id == 247120);
  assert(!parsed->entries[2].has_key);

  std::printf("luatools_package_test: OK\n");
  return 0;
}
