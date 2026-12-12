//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_SCHEMA_DEPLOYMENT_H_
#define RIME_SCHEMA_DEPLOYMENT_H_

#include <rime/component.h>
#include <rime/lever/compile_unit.h>

namespace rime {

class Deployer;

// Register a factory during module initialization. Each workspace update,
// single-schema deployment or prebuild constructs a fresh instance at the
// start of the batch. Registration follows the usual Registry lifetime.
class SchemaDeploymentPlugin : public Class<SchemaDeploymentPlugin, Deployer*> {
 public:
  RIME_DLL static void Register(const string& name, Component* component);
  virtual ~SchemaDeploymentPlugin() = default;

  // Called serially before compiling the configuration of an existing schema.
  // Return false to fail this schema. The source path is the resolved input.
  virtual bool PrepareSchema(const string& /*schema_id*/,
                             const path& /*source*/) {
    return true;
  }

  // Called only when all built-in schema work succeeded. Plugins can inspect
  // the deployed configuration, add their own units and declare shared outputs.
  // Returning false discards the plugin graph. Units must own their inputs or
  // keep them in this instance, which outlives the scheduler.
  virtual bool AddCompileUnits(const set<string>& /*built_schemas*/,
                               CompileGraph* /*graph*/) {
    return true;
  }

  // Called once, after all workers have joined, including on failure.
  // built_schemas contains the successful built-in schemas. Success also
  // accounts for plugin work. This callback observes the final outcome.
  virtual void Finish(const set<string>& /*built_schemas*/, bool /*success*/) {}
};

}  // namespace rime

#endif  // RIME_SCHEMA_DEPLOYMENT_H_
