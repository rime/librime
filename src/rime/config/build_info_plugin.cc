//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <filesystem>

#include <rime/algo/fs.h>
#include <rime/config/config_compiler.h>
#include <rime/config/config_types.h>
#include <rime/config/plugins.h>
#include <rime/service.h>

namespace rime {

bool BuildInfoPlugin::ReviewCompileOutput(ConfigCompiler* /*compiler*/,
                                          an<ConfigResource> /*resource*/) {
  return true;
}

bool BuildInfoPlugin::ReviewLinkOutput(ConfigCompiler* compiler,
                                       an<ConfigResource> resource) {
  auto build_info = (*resource)["__build_info"];
  build_info["rime_version"] = RIME_VERSION;
#ifndef RIME_NO_TIMESTAMP
  auto timestamps = build_info["timestamps"];
  compiler->EnumerateResources([&](an<ConfigResource> resource) {
    if (!resource->loaded) {
      LOG(INFO) << "resource '" << resource->resource_id << "' not loaded.";
      timestamps[resource->resource_id] = filesystem::kMissingFileTimestamp;
      return;
    }
    const auto& file_path = resource->data->file_path();
    if (file_path.empty()) {
      LOG(WARNING) << "resource '" << resource->resource_id
                   << "' is not persisted.";
      timestamps[resource->resource_id] = filesystem::kMissingFileTimestamp;
      return;
    }
    timestamps[resource->resource_id] =
        filesystem::file_timestamp(std::filesystem::last_write_time(file_path));
  });
#endif
  return true;
}

}  // namespace rime
