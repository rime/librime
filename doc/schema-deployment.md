# Deploying data from a native plugin

The plugin's module initializer registers its `SchemaDeploymentPlugin` factory.

```cpp
static void rime_example_initialize() {
  rime::SchemaDeploymentPlugin::Register(
      "example", new rime::Component<ExampleDeployment>);
}
```

Include `<rime/lever/schema_deployment.h>` and derive `ExampleDeployment` from
`rime::SchemaDeploymentPlugin`. External C++ builds can use a librime
installation configured with `INSTALL_PRIVATE_HEADERS=ON`.
A workspace update (including maintenance), a single-schema deployment and a
prebuild each construct one instance with the active `Deployer*`. A prebuild
is one batch even though it compiles schemas one at a time.

* `PrepareSchema(id, source)` can generate inputs before Rime builds that
  schema's configuration. The source is resolved after the deployer moves
  aside any obsolete user copy. The callback runs serially, including for
  dependencies the ordinary workspace deployment visits. Return false to
  fail the schema.
* `AddCompileUnits(built_schemas, graph)` runs after every built-in schema
  job has succeeded. If a configuration needs rebuilding, the built-in config
  builder must successfully load, link and save it. A failed rebuild can
  leave older files on disk, so file existence alone is insufficient.
  Inspect the deployed configurations to decide which resources to build. For
  example, an indexer can use `Service::CreateDeployedResourceResolver` to
  find two schemas' dictionary tables and read them in a single unit.
  Give the unit a plugin-specific ID, declare shared output names (without
  extensions) with `AddOutput` and return the result of `graph->AddUnit`.
  Returning false during planning discards the plugin graph. A unit that
  returns false or throws fails the deployment. Within this graph,
  `AddDependency` orders units, and successors still run after a failure.
  Steps that require one another to succeed can share one compile unit.
  To preserve an existing resource across failures, write its replacement
  to a temporary file and rename it upon success.
* `Finish(built_schemas, success)` runs once per instance after all workers
  finish, including on error. The set contains the schemas whose built-in work
  succeeded, including dictionary-free schemas. The boolean also accounts for
  plugin work. An exception in this notification is logged.

For a plugin merged into librime, list its deployment module in its
`CMakeLists.txt`. This includes it in the standard `deployer` group used by
`rime_deployer --build` and `--compile`.

```cmake
set(plugin_deployer_modules "example" PARENT_SCOPE)
```

Hosts that load their own modules can include `"deployer"` and the plugin in
`RimeTraits::modules` when calling `deployer_initialize`. When embedding
separately built librime libraries, load the library containing the plugin.
Standalone shared plugins follow the host's existing loading policy.
Schema selection, automatic change detection and the frontend's maintenance
notifications follow the existing deployer. A full deployment runs the hooks
even when only a plugin-specific input file changed.

The [deployment integration test](../test/deployment/schema_deployment_test.cc)
registers a module, generates a plugin-owned config include and builds an
index after the dictionary is available.
