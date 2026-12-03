//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/config/config_compiler.h>
#include <rime/config/plugins.h>

namespace rime {

bool PostPatchConfigPlugin::ReviewCompileOutput(ConfigCompiler*,
                                                an<ConfigResource>) {
  return true;
}

bool PostPatchConfigPlugin::ReviewLinkOutput(ConfigCompiler* compiler,
                                             an<ConfigResource>) {
  compiler->ApplyPostPatches();
  return true;
}

}  // namespace rime
