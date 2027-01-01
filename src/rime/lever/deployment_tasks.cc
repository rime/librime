//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-12-10 GONG Chen <chen.sst@gmail.com>
//

#include <rime/build_config.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <memory>

#include <boost/algorithm/string.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <rime/algo/fs.h>
#include <rime/algo/utilities.h>
#include <rime/common.h>
#include <rime/lever/compile_unit.h>
#include <rime/lever/deployment_tasks.h>
#include <rime/lever/schema_deployment.h>
#include <rime/lever/user_dict_manager.h>
#include <rime/resource.h>
#include <rime/schema.h>
#include <rime/service.h>
#include <rime/setup.h>

namespace fs = std::filesystem;

namespace rime {

static bool MaybeCreateDirectory(path dir);

namespace {

constexpr char kSchemaDeploymentPrefix[] = "schema_deployment/";

template <class F>
bool CallPlugin(const string& name, const char* phase, F call) {
  try {
    if (call())
      return true;
    LOG(ERROR) << name << " failed during " << phase;
  } catch (const std::exception& ex) {
    LOG(ERROR) << name << " threw during " << phase << ": " << ex.what();
  } catch (...) {
    LOG(ERROR) << name << " threw during " << phase;
  }
  return false;
}

class SchemaDeploymentBatch {
 public:
  explicit SchemaDeploymentBatch(Deployer* deployer) : deployer_(deployer) {
    for (const auto& name :
         Registry::instance().FindNamesWithPrefix(kSchemaDeploymentPrefix)) {
      auto* factory = SchemaDeploymentPlugin::Require(name);
      if (!factory)
        continue;
      if (!CallPlugin(name, "initialization", [&] {
            the<SchemaDeploymentPlugin> plugin(factory->Create(deployer));
            if (!plugin)
              return false;
            plugins_.emplace_back(name, std::move(plugin));
            return true;
          }))
        initialized_ = false;
    }
  }

  ~SchemaDeploymentBatch() {
    const bool success = success_ && std::uncaught_exceptions() == 0;
    ForEach("finish", [&](SchemaDeploymentPlugin& plugin) {
      plugin.Finish(built_schemas_, success);
      return true;
    });
  }

  bool UpdateSchemaConfig(const string& schema_id) {
    ConfigFileUpdate update(schema_id + ".schema.yaml", "schema/version");
    if (!has_plugins())
      return update.Run(deployer_);
    return update.Run(deployer_, true, [&](const path& source) {
      return ForEach("schema preparation", [&](SchemaDeploymentPlugin& plugin) {
        return plugin.PrepareSchema(schema_id, source);
      });
    });
  }

  set<string>* built_schemas() {
    return plugins_.empty() ? nullptr : &built_schemas_;
  }

  bool has_plugins() const { return !plugins_.empty() || !initialized_; }

  void SchemaBuilt(const string& schema_id) {
    if (!plugins_.empty())
      built_schemas_.insert(schema_id);
  }

  bool Complete(bool schemas_ok) {
    if (!schemas_ok || !initialized_)
      return false;
    if (!plugins_.empty()) {
      CompileGraph graph;
      if (!ForEach("compile planning", [&](SchemaDeploymentPlugin& plugin) {
            return plugin.AddCompileUnits(built_schemas_, &graph);
          }))
        return false;
      if (graph.size() && !MaybeCreateDirectory(deployer_->staging_dir))
        return false;
      const auto result = CompileScheduler().Run(graph);
      if (!result || result->failure)
        return false;
    }
    success_ = true;
    return true;
  }

 private:
  template <class F>
  bool ForEach(const char* phase, F call) {
    bool ok = true;
    for (auto& [name, plugin] : plugins_) {
      if (!CallPlugin(name, phase, [&] { return call(*plugin); }))
        ok = false;
    }
    return ok;
  }

  Deployer* deployer_;
  vector<pair<string, the<SchemaDeploymentPlugin>>> plugins_;
  set<string> built_schemas_;
  bool initialized_ = true;
  bool success_ = false;
};

}  // namespace

void SchemaDeploymentPlugin::Register(const string& name,
                                      Component* component) {
  Registry::instance().Register(kSchemaDeploymentPrefix + name, component);
}

DetectModifications::DetectModifications(TaskInitializer arg) {
  try {
    data_dirs_ = std::any_cast<vector<path>>(arg);
  } catch (const std::bad_any_cast&) {
    LOG(ERROR) << "DetectModifications: invalid arguments.";
  }
}

bool DetectModifications::Run(Deployer* /*deployer*/) {
  time_t last_modified = 0;
  try {
    for (const auto& dir : data_dirs_) {
      path p = fs::canonical(dir);
      last_modified = (std::max)(last_modified,
                                 filesystem::to_time_t(fs::last_write_time(p)));
      if (fs::is_directory(p)) {
        for (fs::directory_iterator iter(p), end; iter != end; ++iter) {
          path entry(iter->path());
          if (fs::is_regular_file(fs::canonical(entry)) &&
              entry.extension().to_utf8_string() == ".yaml" &&
              entry.filename().to_utf8_string() != "user.yaml") {
            last_modified =
                (std::max)(last_modified,
                           filesystem::to_time_t(fs::last_write_time(entry)));
          }
        }
      }
    }
  } catch (const fs::filesystem_error& ex) {
    LOG(ERROR) << "Error reading file information: " << ex.what();
    return true;
  }

  // TODO: store as 64-bit number to avoid the year 2038 problem
  int last_build_time = 0;
  {
    the<Config> user_config(Config::Require("user_config")->Create("user"));
    user_config->GetInt("var/last_build_time", &last_build_time);
  }
  if (last_modified > (time_t)last_build_time) {
    LOG(INFO) << "modifications detected. workspace needs update.";
    return true;
  }
  return false;
}

bool InstallationUpdate::Run(Deployer* deployer) {
  LOG(INFO) << "updating rime installation info.";
  const path& user_data_path(deployer->user_data_dir);
  if (!fs::exists(user_data_path)) {
    LOG(INFO) << "creating user data dir: " << user_data_path;
    std::error_code ec;
    if (!fs::create_directories(user_data_path, ec)) {
      LOG(ERROR) << "Error creating user data dir: " << user_data_path;
    }
  }
  path installation_info(user_data_path / "installation.yaml");
  Config config;
  string installation_id;
  string last_distro_code_name;
  string last_distro_version;
  string last_rime_version;
  if (config.LoadFromFile(installation_info) && config.IsMap("")) {
    if (config.GetString("installation_id", &installation_id)) {
      LOG(INFO) << "installation info exists. installation id: "
                << installation_id;
      // for now:
      deployer->user_id = installation_id;
    }
    string sync_dir;
    if (config.GetString("sync_dir", &sync_dir)) {
      deployer->sync_dir = path(sync_dir);
    } else {
      deployer->sync_dir = user_data_path / "sync";
    }
    LOG(INFO) << "sync dir: " << deployer->sync_dir;
    bool backup_config_files;
    if (config.GetBool("backup_config_files", &backup_config_files)) {
      deployer->backup_config_files = backup_config_files;
    }
    if (config.GetString("distribution_code_name", &last_distro_code_name)) {
      LOG(INFO) << "previous distribution: " << last_distro_code_name;
    }
    if (config.GetString("distribution_version", &last_distro_version)) {
      LOG(INFO) << "previous distribution version: " << last_distro_version;
    }
    if (config.GetString("rime_version", &last_rime_version)) {
      LOG(INFO) << "previous Rime version: " << last_rime_version;
    }
  } else {
    deployer->sync_dir = user_data_path / "sync";
  }
  if (!installation_id.empty() &&
      last_distro_code_name == deployer->distribution_code_name &&
      last_distro_version == deployer->distribution_version &&
      last_rime_version == RIME_VERSION) {
    return true;
  }
  LOG(INFO) << "creating installation info.";
  if (!config.IsMap("")) {
    config = Config();
  }
  time_t now = time(nullptr);
  string time_str(ctime(&now));
  boost::trim(time_str);
  if (installation_id.empty()) {
    installation_id =
        boost::uuids::to_string(boost::uuids::random_generator()());
    LOG(INFO) << "generated installation id: " << installation_id;
    // for now:
    deployer->user_id = installation_id;
    config.SetString("installation_id", installation_id);
    config.SetString("install_time", time_str);
  } else {
    config.SetString("update_time", time_str);
  }
  if (!deployer->distribution_name.empty()) {
    config.SetString("distribution_name", deployer->distribution_name);
    LOG(INFO) << "distribution: " << deployer->distribution_name;
  }
  if (!deployer->distribution_code_name.empty()) {
    config.SetString("distribution_code_name",
                     deployer->distribution_code_name);
    LOG(INFO) << "distribution code name: " << deployer->distribution_code_name;
  }
  if (!deployer->distribution_version.empty()) {
    config.SetString("distribution_version", deployer->distribution_version);
    LOG(INFO) << "distribution version: " << deployer->distribution_version;
  }
  config.SetString("sync_dir", deployer->sync_dir.to_utf8_string());
  config.SetBool("backup_config_files", deployer->backup_config_files);
  config.SetString("rime_version", RIME_VERSION);
  LOG(INFO) << "Rime version: " << RIME_VERSION;
  return config.SaveToFile(installation_info);
}

bool WorkspaceUpdate::Run(Deployer* deployer) {
  SchemaDeploymentBatch batch(deployer);
  LOG(INFO) << "updating workspace.";
  {
    ConfigFileUpdate defaults("default.yaml", "config_version");
    // A plugin must not build against a stale schema list after a bad edit.
    // Otherwise preserve the workspace's best-effort default config update.
    const bool defaults_ok = defaults.Run(deployer, batch.has_plugins());
    if (!defaults_ok && batch.has_plugins())
      return false;
    SymlinkingPrebuiltDictionaries().Run(deployer);
  }

  the<Config> config(Config::Require("config")->Create("default"));
  if (!config) {
    LOG(ERROR) << "Error loading default config.";
    return false;
  }
  auto schema_list = config->GetList("schema_list");
  if (!schema_list) {
    LOG(WARNING) << "schema list not defined.";
    return false;
  }

  LOG(INFO) << "updating schemas.";
  int success = 0;
  int failure = 0;

  the<ResourceResolver> resolver(Service::instance().CreateResourceResolver(
      {"schema_source_file", "", ".schema.yaml"}));
  auto* schema_component = Config::Require("schema");

  // Phase 1 (serial): update schema config files and collect compile units.
  // All accesses to the shared, non-thread-safe component caches happen in
  // this phase.
  CompileGraph graph;
  map<string, path> schemas;
  auto process_schema = [&](const string& schema_id, bool as_dependency) {
    if (schemas.find(schema_id) != schemas.end())  // already processed
      return;
    LOG(INFO) << "schema: " << schema_id;
    path schema_path = resolver->ResolvePath(schema_id);
    schemas[schema_id] = schema_path;
    if (schema_path.empty() || !fs::exists(schema_path)) {
      if (as_dependency) {
        LOG(WARNING) << "missing input schema; skipped unsatisfied dependency: "
                     << schema_id;
      } else {
        LOG(ERROR) << "missing input schema: " << schema_id;
        ++failure;
      }
      return;
    }
    if (!batch.UpdateSchemaConfig(schema_id)) {
      ++failure;
      return;
    }
    the<Config> schema_config(schema_component->Create(schema_id));
    if (!schema_config) {
      ++failure;
      return;
    }
    CompileUnit unit;
    switch (CreateDictionaryCompileUnit(schema_id, std::move(schema_config),
                                        false, &unit)) {
      case CompileUnitResult::kTrivial:
        batch.SchemaBuilt(schema_id);
        ++success;  // not requiring a dictionary
        return;
      case CompileUnitResult::kError:
        ++failure;
        return;
      case CompileUnitResult::kCreated:
        if (!graph.AddUnit(std::move(unit))) {
          LOG(ERROR) << "failed to add compile unit for schema '" << schema_id
                     << "'.";
          ++failure;
        }
        return;
    }
  };
  for (auto& it : *schema_list) {
    auto item = As<ConfigMap>(it);
    if (!item)
      continue;
    auto schema_property = item->GetValue("schema");
    if (!schema_property)
      continue;
    const string& schema_id = schema_property->str();
    process_schema(schema_id, false);
    // the schema's own dictionary is compiled before its direct dependencies,
    // matching the upstream serial build order (only one level; dependencies
    // of dependencies are not compiled)
    the<Config> schema_config(schema_component->Create(schema_id));
    if (!schema_config)
      continue;
    if (auto dependencies = schema_config->GetList("schema/dependencies")) {
      for (auto& d : *dependencies) {
        auto dependency = As<ConfigValue>(d);
        if (!dependency)
          continue;
        process_schema(dependency->str(), true);
        if (!graph.AddDependency(schema_id, dependency->str())) {
          LOG(INFO) << "dependency '" << dependency->str()
                    << "' has no compile unit; ordering ignored.";
        }
      }
    }
  }

  // Phase 2: execute the constructed graph of compile units; independent
  // units may be compiled in parallel.
  if (!MaybeCreateDirectory(deployer->staging_dir)) {
    return false;
  }
  CompileScheduler scheduler;
  auto compile_result = scheduler.Run(graph, batch.built_schemas());
  if (!compile_result) {
    LOG(ERROR) << "error in compile graph.";
    return false;
  }
  success += compile_result->success;
  failure += compile_result->failure;
  LOG(INFO) << "finished updating schemas: " << success << " success, "
            << failure << " failure.";

  const bool ok = batch.Complete(failure == 0);
  // Leave the previous build time in place if plugin work needs to be retried.
  if (!ok && batch.has_plugins())
    return false;
  the<Config> user_config(Config::Require("user_config")->Create("user"));
  // TODO: store as 64-bit number to avoid the year 2038 problem
  user_config->SetInt("var/last_build_time", (int)time(nullptr));

  return ok;
}

SchemaUpdate::SchemaUpdate(TaskInitializer arg) : verbose_(false) {
  try {
    source_path_ = std::any_cast<path>(arg);
  } catch (const std::bad_any_cast&) {
    LOG(ERROR) << "SchemaUpdate: invalid arguments.";
  }
}

static bool MaybeCreateDirectory(path dir) {
  std::error_code ec;
  if (fs::create_directories(dir, ec)) {
    return true;
  }
  if (!ec) {
    return true;
  }
  LOG(ERROR) << "error creating directory '" << dir << "'.";
  return false;
}

static bool RemoveVersionSuffix(string* version, const string& suffix) {
  size_t suffix_pos = version->find(suffix);
  if (suffix_pos != string::npos) {
    version->erase(suffix_pos);
    return true;
  }
  return false;
}

static bool TrashDeprecatedUserCopy(const path& shared_copy,
                                    const path& user_copy,
                                    const string& version_key,
                                    const path& trash) {
  if (!fs::exists(shared_copy) || !fs::exists(user_copy) ||
      fs::equivalent(shared_copy, user_copy)) {
    return false;
  }
  string shared_copy_version;
  string user_copy_version;
  Config shared_config;
  if (shared_config.LoadFromFile(shared_copy)) {
    shared_config.GetString(version_key, &shared_copy_version);
    // treat "X.Y.minimal" as equal to (not greater than) "X.Y"
    // to avoid trashing the user installed full version
    RemoveVersionSuffix(&shared_copy_version, ".minimal");
  }
  Config user_config;
  bool is_customized_user_copy =
      user_config.LoadFromFile(user_copy) &&
      user_config.GetString(version_key, &user_copy_version) &&
      RemoveVersionSuffix(&user_copy_version, ".custom.");
  int cmp = CompareVersionString(shared_copy_version, user_copy_version);
  // rime-installed user copy of the same version should be kept for integrity.
  // also it could have been manually edited by user.
  if (cmp > 0 || (cmp == 0 && is_customized_user_copy)) {
    if (!MaybeCreateDirectory(trash)) {
      return false;
    }
    path backup = trash / user_copy.filename();
    std::error_code ec;
    fs::rename(user_copy, backup, ec);
    if (ec) {
      LOG(ERROR) << "error trashing file " << user_copy;
      return false;
    }
    return true;
  }
  return false;
}

static bool UpdateSchema(Deployer* deployer,
                         const path& source_path,
                         bool verbose,
                         SchemaDeploymentBatch& batch) {
  if (!fs::exists(source_path)) {
    LOG(ERROR) << "Error updating schema: nonexistent file '" << source_path
               << "'.";
    return false;
  }
  string schema_id;
  the<Config> config = std::make_unique<Config>();
  if (!config->LoadFromFile(source_path) ||
      !config->GetString("schema/schema_id", &schema_id) || schema_id.empty()) {
    LOG(ERROR) << "invalid schema definition in '" << source_path << "'.";
    return false;
  }

  if (!batch.UpdateSchemaConfig(schema_id)) {
    return false;
  }
  // reload compiled config
  config.reset(Config::Require("schema")->Create(schema_id));
  string dict_name;
  if (!config->GetString("translator/dictionary", &dict_name)) {
    // not requiring a dictionary
    batch.SchemaBuilt(schema_id);
    return true;
  }
  LOG(INFO) << "preparing dictionary '" << dict_name << "'.";
  if (!MaybeCreateDirectory(deployer->staging_dir)) {
    return false;
  }
  CompileUnit unit;
  switch (CreateDictionaryCompileUnit(schema_id, std::move(config), verbose,
                                      &unit)) {
    case CompileUnitResult::kTrivial:
      batch.SchemaBuilt(schema_id);
      return true;
    case CompileUnitResult::kError:
      return false;
    case CompileUnitResult::kCreated:
      break;
  }
  CompileGraph graph;
  if (!graph.AddUnit(std::move(unit))) {
    LOG(ERROR) << "failed to add compile unit for schema '" << schema_id
               << "'.";
    return false;
  }
  CompileScheduler scheduler;
  auto result = scheduler.Run(graph, batch.built_schemas());
  if (!result) {
    LOG(ERROR) << "error in compile graph.";
    return false;
  }
  return result->failure == 0;
}

bool SchemaUpdate::Run(Deployer* deployer) {
  SchemaDeploymentBatch batch(deployer);
  return batch.Complete(UpdateSchema(deployer, source_path_, verbose_, batch));
}

ConfigFileUpdate::ConfigFileUpdate(TaskInitializer arg) {
  try {
    auto p = std::any_cast<pair<string, string>>(arg);
    file_name_ = p.first;
    version_key_ = p.second;
  } catch (const std::bad_any_cast&) {
    LOG(ERROR) << "ConfigFileUpdate: invalid arguments.";
  }
}

static bool ConfigNeedsUpdate(Config* config) {
  auto build_info = (*config)["__build_info"];
  if (!build_info.IsMap()) {
    LOG(INFO) << "missing build info";
    return true;
  }
  auto timestamps = build_info["timestamps"];
  if (!timestamps.IsMap()) {
    LOG(INFO) << "missing timestamps";
    return true;
  }
  the<ResourceResolver> resolver(Service::instance().CreateResourceResolver(
      {"config_source_file", "", ".yaml"}));
  for (const auto& entry : *timestamps.AsMap()) {
    auto value = As<ConfigValue>(entry.second);
    string recorded_time;
    if (!value || !value->GetString(&recorded_time)) {
      LOG(WARNING) << "invalid timestamp for " << entry.first;
      return true;
    }
    const path source_file = resolver->ResolvePath(entry.first);
    const bool was_missing = recorded_time == filesystem::kMissingFileTimestamp;
    if (!fs::exists(source_file)) {
      if (!was_missing) {
        LOG(INFO) << "source file no longer exists: " << source_file;
        return true;
      }
      continue;
    }
    if (recorded_time !=
        filesystem::file_timestamp(fs::last_write_time(source_file))) {
      LOG(INFO) << "source file " << (was_missing ? "added: " : "changed: ")
                << source_file;
      return true;
    }
  }
  return false;
}

bool ConfigFileUpdate::Run(Deployer* deployer) {
  return Run(deployer, false);
}

bool ConfigFileUpdate::Run(Deployer* deployer,
                           bool require_build_success,
                           const function<bool(const path&)>& prepare) {
  const path shared_data_path(deployer->shared_data_dir);
  const path user_data_path(deployer->user_data_dir);
  // trash deprecated user copy created by an older version of Rime
  path source_config_path(shared_data_path / file_name_);
  path dest_config_path(user_data_path / file_name_);
  path trash = user_data_path / "trash";
  if (TrashDeprecatedUserCopy(source_config_path, dest_config_path,
                              version_key_, trash)) {
    LOG(WARNING) << "deprecated user copy of '" << file_name_
                 << "' is moved to " << trash;
  }
  if (prepare) {
    // Resolve the same source as the config compiler after replacing an
    // obsolete user copy, including when --compile was given another path.
    the<ResourceResolver> resolver(
        ConfigResourceProvider::CreateResourceResolver(
            ConfigResourceProvider::kDefaultResourceType));
    if (!prepare(resolver->ResolvePath(resolver->ToResourceId(file_name_))))
      return false;
  }
  // build the config file if needs update
  the<Config> config(Config::Require("config")->Create(file_name_));
  if (ConfigNeedsUpdate(config.get())) {
    if (!MaybeCreateDirectory(deployer->staging_dir)) {
      return false;
    }
    auto* factory = Config::Require("config_builder");
    if (!factory)
      return false;
    if (require_build_success) {
      if (auto* builder = dynamic_cast<ConfigBuilderComponent*>(factory))
        return builder->BuildFile(file_name_);
    }
    config.reset(factory->Create(file_name_));
    if (require_build_success && !config)
      return false;
  }
  return true;
}

bool PrebuildAllSchemas::Run(Deployer* deployer) {
  SchemaDeploymentBatch batch(deployer);
  const path shared_data_path(deployer->shared_data_dir);
  if (!fs::exists(shared_data_path) || !fs::is_directory(shared_data_path))
    return false;
  bool success = true;
  for (fs::directory_iterator iter(shared_data_path), end; iter != end;
       ++iter) {
    path entry(iter->path());
    if (boost::ends_with(entry.filename().to_utf8_string(), ".schema.yaml")) {
      if (!UpdateSchema(deployer, entry, false, batch))
        success = false;
    }
  }
  return batch.Complete(success);
}

bool SymlinkingPrebuiltDictionaries::Run(Deployer* deployer) {
  const path shared_data_path(deployer->shared_data_dir);
  const path user_data_path(deployer->user_data_dir);
  if (!fs::exists(shared_data_path) || !fs::is_directory(shared_data_path) ||
      !fs::exists(user_data_path) || !fs::is_directory(user_data_path) ||
      fs::equivalent(shared_data_path, user_data_path))
    return false;
  bool success = false;
  // remove symlinks to shared data files created by previous version
  for (fs::directory_iterator test(user_data_path), end; test != end; ++test) {
    path entry(test->path());
    if (fs::is_symlink(entry)) {
      try {
        // a symlink becomes dangling if the target file is no longer provided
        std::error_code ec;
        auto target_path = fs::canonical(entry, ec);
        bool bad_link = bool(ec);
        bool linked_to_shared_data =
            !bad_link && target_path.has_parent_path() &&
            fs::equivalent(shared_data_path, target_path.parent_path());
        if (bad_link || linked_to_shared_data) {
          LOG(INFO) << "removing symlink: " << entry.filename();
          fs::remove(entry);
        }
      } catch (const fs::filesystem_error& ex) {
        LOG(ERROR) << entry << ": " << ex.what();
        success = false;
      }
    }
  }
  return success;
}

bool UserDictUpgrade::Run(Deployer* deployer) {
  LoadModules(kLegacyModules);
  auto* legacy_userdb_component = UserDb::Require("legacy_userdb");
  if (!legacy_userdb_component) {
    return true;  // nothing to upgrade
  }
  UserDictManager manager(deployer);
  UserDictList dicts;
  manager.GetUserDictList(&dicts, legacy_userdb_component);
  bool ok = true;
  for (const auto& dict : dicts) {
    if (!manager.UpgradeUserDict(dict))
      ok = false;
  }
  return ok;
}

bool UserDictSync::Run(Deployer* deployer) {
  UserDictManager mgr(deployer);
  return mgr.SynchronizeAll();
}

static bool IsCustomizedCopy(const path& file_path) {
  auto file_name = file_path.filename().to_utf8_string();
  if (boost::ends_with(file_name, ".yaml") &&
      !boost::ends_with(file_name, ".custom.yaml")) {
    Config config;
    string checksum;
    if (config.LoadFromFile(file_path) &&
        config.GetString("customization", &checksum)) {
      return true;
    }
  }
  return false;
}

bool BackupConfigFiles::Run(Deployer* deployer) {
  if (!deployer->backup_config_files) {
    LOG(INFO) << "skip backing up config files because it's disabled.";
    return true;
  }
  LOG(INFO) << "backing up config files.";
  const path user_data_path(deployer->user_data_dir);
  if (!fs::exists(user_data_path))
    return false;
  path backup_dir(deployer->user_data_sync_dir());
  if (!MaybeCreateDirectory(backup_dir)) {
    return false;
  }
  int success = 0;
  int failure = 0;
  int latest = 0;
  int skipped = 0;
  for (fs::directory_iterator iter(user_data_path), end; iter != end; ++iter) {
    path entry(iter->path());
    if (!fs::is_regular_file(entry))
      continue;
    auto file_extension = entry.extension().to_utf8_string();
    bool is_yaml_file = file_extension == ".yaml";
    bool is_text_file = file_extension == ".txt";
    if (!is_yaml_file && !is_text_file)
      continue;
    path backup = backup_dir / entry.filename();
    if (fs::exists(backup) && Checksum(backup) == Checksum(entry)) {
      ++latest;  // already up-to-date
      continue;
    }
    if (is_yaml_file && IsCustomizedCopy(entry)) {
      ++skipped;  // customized copy
      continue;
    }
    std::error_code ec;
    fs::copy_file(entry, backup, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      LOG(ERROR) << "error backing up file " << backup;
      ++failure;
    } else {
      ++success;
    }
  }
  LOG(INFO) << "backed up " << success << " config files to " << backup_dir
            << ", " << failure << " failed, " << latest << " up-to-date, "
            << skipped << " skipped.";
  return !failure;
}

bool CleanupTrash::Run(Deployer* deployer) {
  LOG(INFO) << "clean up trash.";
  const path user_data_path(deployer->user_data_dir);
  if (!fs::exists(user_data_path))
    return false;
  path trash = user_data_path / "trash";
  int success = 0;
  int failure = 0;
  for (fs::directory_iterator iter(user_data_path), end; iter != end; ++iter) {
    path entry(iter->path());
    if (!fs::is_regular_file(entry))
      continue;
    auto file_name = entry.filename().to_utf8_string();
    if (file_name == "rime.log" || boost::ends_with(file_name, ".bin") ||
        boost::ends_with(file_name, ".reverse.kct") ||
        boost::ends_with(file_name, ".userdb.kct.old") ||
        boost::ends_with(file_name, ".userdb.kct.snapshot")) {
      if (!success && !MaybeCreateDirectory(trash)) {
        return false;
      }
      path backup = trash / entry.filename();
      std::error_code ec;
      fs::rename(entry, backup, ec);
      if (ec) {
        LOG(ERROR) << "error clean up file " << entry;
        ++failure;
      } else {
        ++success;
      }
    }
  }
  if (success) {
    LOG(INFO) << "moved " << success << " files to " << trash;
  }
  return !failure;
}

bool CleanOldLogFiles::Run(Deployer* deployer) {
  bool success = true;
#ifdef RIME_ENABLE_LOGGING
  if (IsLogToStderr()) {
    return success;
  }

  char ymd[12] = {0};
  time_t now = time(nullptr);
  strftime(ymd, sizeof(ymd), ".%Y%m%d", localtime(&now));
  string today(ymd);
  DLOG(INFO) << "today: " << today;

  vector<string> dirs(GetLoggingDirectories());

  DLOG(INFO) << "scanning " << dirs.size() << " temp directory for log files.";

  int removed = 0;
  const string& app_name = deployer->app_name;
  for (const auto& dir : dirs) {
    // avoid iteration on non-existing directory, which may cause error
    if (!fs::exists(fs::path(dir)))
      continue;
    vector<path> files_to_remove;
    set<path> files_in_use;
    DLOG(INFO) << "temp directory: " << dir;
    try {
      // preparing files
      for (const auto& entry : fs::directory_iterator(dir)) {
        const string& file_name(path(entry.path().filename()).to_utf8_string());
        if (entry.is_regular_file() && !entry.is_symlink() &&
            boost::starts_with(file_name, app_name) &&
            boost::ends_with(file_name, ".log") &&
            !boost::contains(file_name, today)) {
          files_to_remove.push_back(entry.path());
        } else if (entry.is_symlink()) {
          auto target = fs::read_symlink(entry.path());
          const string& target_file_name(
              path(target.filename()).to_utf8_string());
          if (boost::starts_with(target_file_name, app_name) &&
              boost::ends_with(target_file_name, ".log")) {
            files_in_use.insert(target);
          }
        }
      }
    } catch (const fs::filesystem_error& ex) {
      // Catch error to skip up when we have no sufficient permissions.
      // E.g. on Android, there's no read permission on the cwd.
      LOG(WARNING) << "couldn't list directory '" << dir << "': " << ex.what();
      continue;
    }
    // remove files
    for (const auto& file : files_to_remove) {
      if (files_in_use.find(file.filename()) != files_in_use.end())
        continue;
      try {
        DLOG(INFO) << "removing log file '" << file.filename() << "'.";
        // ensure write permission
        fs::permissions(file, fs::perms::owner_write);
        fs::remove(file);
        ++removed;
      } catch (const fs::filesystem_error& ex) {
        LOG(ERROR) << ex.what();
        success = false;
      }
    }
  }
  if (removed != 0) {
    LOG(INFO) << "cleaned " << removed << " log files.";
  }
#endif  // RIME_ENABLE_LOGGING
  return success;
}

}  // namespace rime
