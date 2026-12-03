//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <boost/algorithm/string.hpp>
#include <rime/config/config_compiler_impl.h>
#include <rime/config/plugins.h>

namespace rime {

static string remove_suffix(const string& input, const string& suffix) {
  return boost::ends_with(input, suffix)
             ? input.substr(0, input.length() - suffix.length())
             : input;
}

// auto-patch applies to all loaded config resources, including dependencies.
// therefore it's done at the end of Compile phase.
bool AutoPatchConfigPlugin::ReviewCompileOutput(ConfigCompiler* compiler,
                                                an<ConfigResource> resource) {
  if (boost::ends_with(resource->resource_id, ".custom"))
    return true;
  // skip the regular custom patch if there is already an explicit `__patch`
  // at the root node; still load `post_patch` independently
  auto root_deps = compiler->GetDependencies(resource->resource_id + ":");
  bool apply_custom_patch =
      root_deps.empty() || root_deps.back()->priority() < kPatch;
  auto custom_resource_id =
      remove_suffix(resource->resource_id, ".schema") + ".custom";
  LOG(INFO) << "auto-patch " << resource->resource_id << " with "
            << custom_resource_id << ":/patch and " << custom_resource_id
            << ":/post_patch";
  compiler->Push(resource);
  if (apply_custom_patch) {
    compiler->AddDependency(
        New<PatchReference>(Reference{custom_resource_id, "patch", true}));
  }
  compiler->AddDependency(
      New<PatchReference>(Reference{custom_resource_id, "post_patch", true},
                          PatchReference::Kind::kPostPatch));
  compiler->Pop();
  return true;
}

bool AutoPatchConfigPlugin::ReviewLinkOutput(ConfigCompiler*,
                                             an<ConfigResource>) {
  return true;
}

}  // namespace rime
