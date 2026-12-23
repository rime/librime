//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <gtest/gtest.h>
#include <rime/config.h>
#include <rime/deployer.h>
#include <rime/lever/schema_deployment.h>
#include <rime_api.h>

namespace fs = std::filesystem;
using namespace rime;

namespace {

struct ProbeLog {
  vector<string> events;
  map<string, path> sources;
  set<string> built;
  bool success = false;
  bool fail_unit = false;
  bool fail_plan = false;
  bool throw_in_prepare = false;
  bool throw_in_finish = false;
  bool observer_finished = false;
};
ProbeLog probe;

class ProbePlugin : public SchemaDeploymentPlugin {
 public:
  explicit ProbePlugin(Deployer* deployer) : deployer_(deployer) {
    probe.events.push_back("begin");
  }

  bool PrepareSchema(const string& id, const path& source) override {
    probe.events.push_back(id);
    probe.sources[id] = source;
    if (probe.throw_in_prepare)
      throw std::runtime_error("prepare failed");
    // Generate a plugin-owned input for the ordinary config compiler.
    const auto file = deployer_->user_data_dir / ("probe_" + id + ".yaml");
    return fs::exists(source) &&
           (fs::exists(file) ||
            (std::ofstream(file.c_str()) << "settings: {active: true}\n")
                .good());
  }

  bool AddCompileUnits(const set<string>& schemas,
                       CompileGraph* graph) override {
    probe.events.push_back("plan");
    set<string> dictionaries;
    for (const auto& id : schemas) {
      the<Config> config(Config::Require("schema")->Create(id));
      bool active = false;
      if (!config->GetBool("probe/active", &active) || !active)
        return false;
      string dictionary;
      if (config->GetString("translator/dictionary", &dictionary))
        dictionaries.insert(dictionary);
    }
    CompileUnit unit("probe/index", 0, [this, dictionaries] {
      probe.events.push_back("build");
      if (probe.fail_unit)
        return false;
      for (const auto& name : dictionaries) {
        const auto file = deployer_->staging_dir / (name + ".table.bin");
        std::ifstream table(file.c_str(), std::ios::binary);
        if (table.peek() == std::ifstream::traits_type::eof())
          return false;
      }
      std::ofstream index((deployer_->staging_dir / "probe.index").c_str());
      for (const auto& name : dictionaries)
        index << name << '\n';
      return index.good();
    });
    unit.AddOutput("probe");
    return graph->AddUnit(std::move(unit)) && !probe.fail_plan;
  }

  void Finish(const set<string>& schemas, bool success) override {
    probe.events.push_back("end");
    probe.built = schemas;
    probe.success = success;
    if (probe.throw_in_finish)
      throw std::runtime_error("finish failed");
  }

 private:
  Deployer* deployer_;
};

}  // namespace

static void rime_deploy_probe_initialize() {
  SchemaDeploymentPlugin::Register("probe", new Component<ProbePlugin>);
}
static void rime_deploy_probe_finalize() {}
RIME_REGISTER_MODULE(deploy_probe)

namespace {

class SchemaDeploymentTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir = fs::current_path() /
          ("schema-deployment-" +
           std::to_string(
               std::chrono::steady_clock::now().time_since_epoch().count()));
    created = fs::create_directory(dir);
    ASSERT_TRUE(created);
    probe = {};
    Write("default.yaml",
          "config_version: '1'\nschema_list: [{schema: alpha}, {schema: "
          "alpha}]\n");
    Write("alpha.schema.yaml",
          "schema: {schema_id: alpha, version: '1', dependencies: [beta, "
          "missing]}\n"
          "translator: {dictionary: words}\n"
          "probe: {__include: 'probe_alpha:/settings?'}\n");
    Write("beta.schema.yaml",
          "schema: {schema_id: beta, version: '1'}\n"
          "probe: {__include: 'probe_beta:/settings?'}\n");
    Write("words.dict.yaml",
          "---\nname: words\nversion: '1'\nsort: by_weight\n"
          "use_preset_vocabulary: false\n...\n字\tzi\t1\n");
  }

  void Initialize(bool with_plugin = true,
                  const char* staging_dir = nullptr,
                  const char* shared_dir = nullptr) {
    RIME_STRUCT(RimeTraits, traits);
    const string root = dir.to_utf8_string();
    traits.user_data_dir = root.c_str();
    traits.shared_data_dir = shared_dir ? shared_dir : root.c_str();
    traits.staging_dir = staging_dir;
    RIME_MODULE_LIST(modules, "deployer", "deploy_probe");
    if (with_plugin)
      traits.modules = modules;
    api->deployer_initialize(&traits);
  }

  void TearDown() override {
    api->join_maintenance_thread();
    api->set_notification_handler(nullptr, nullptr);
    api->finalize();
    if (created)
      fs::remove_all(dir);
  }

  void Write(const string& name, const char* text) {
    ASSERT_TRUE((std::ofstream((dir / name).c_str()) << text).good());
  }
  RimeApi* api = rime_get_api();
  path dir;
  bool created = false;
  vector<string> notifications;
};

TEST_F(SchemaDeploymentTest, WorkspacePreparesDependenciesAndFinishesOnce) {
  Initialize();
  ASSERT_TRUE(api->deploy());
  EXPECT_EQ((vector<string>{"begin", "alpha", "beta", "plan", "build", "end"}),
            probe.events);
  EXPECT_EQ((set<string>{"alpha", "beta"}), probe.built);
  EXPECT_TRUE(probe.success);
  EXPECT_TRUE(fs::exists(dir / "build" / "probe.index"));
}

TEST_F(SchemaDeploymentTest, SingleSchemaAndPrebuildHaveSeparateBatches) {
  Initialize();
  ASSERT_TRUE(
      api->deploy_schema((dir / "alpha.schema.yaml").to_utf8_string().c_str()));
  EXPECT_EQ((set<string>{"alpha"}), probe.built);
  EXPECT_EQ((vector<string>{"begin", "alpha", "plan", "build", "end"}),
            probe.events);
  probe = {};
  ASSERT_TRUE(api->prebuild());
  EXPECT_EQ((set<string>{"alpha", "beta"}), probe.built);
  ASSERT_EQ(6u,
            probe.events.size());  // directory iteration order is unspecified
  EXPECT_EQ("begin", probe.events.front());
  EXPECT_EQ("end", probe.events.back());
}

TEST_F(SchemaDeploymentTest, PrebuiltConfigOnlySchemaCanStagePluginOutput) {
  Initialize();
  const auto source = (dir / "beta.schema.yaml").to_utf8_string();
  ASSERT_TRUE(api->deploy_schema(source.c_str()));
  api->finalize();
  const auto staging = dir / "new-build";
  Initialize(true, staging.to_utf8_string().c_str());
  ASSERT_FALSE(fs::exists(staging));
  EXPECT_TRUE(api->deploy_schema(source.c_str()));
  EXPECT_TRUE(fs::exists(staging / "probe.index"));
  EXPECT_EQ((set<string>{"beta"}), probe.built);
}

TEST_F(SchemaDeploymentTest, PreparesTheSourceUsedAfterUpgradingAUserCopy) {
  const auto shared = dir / "shared";
  ASSERT_TRUE(fs::create_directory(shared));
  Write("shared/alpha.schema.yaml",
        "schema: {schema_id: alpha, version: '2'}\n"
        "probe: {__include: 'probe_alpha:/settings?'}\n");
  Initialize(true, nullptr, shared.to_utf8_string().c_str());
  const auto old_copy = (dir / "alpha.schema.yaml").to_utf8_string();
  ASSERT_TRUE(api->deploy_schema(old_copy.c_str()));
  EXPECT_TRUE(fs::exists(dir / "trash" / "alpha.schema.yaml"));
  EXPECT_EQ(shared / "alpha.schema.yaml", probe.sources.at("alpha"));
  EXPECT_TRUE(probe.success);
}

TEST_F(SchemaDeploymentTest, FailedSchemaSkipsPluginWorkEvenWithOldArtifacts) {
  Initialize();
  ASSERT_TRUE(api->deploy());
  Write("default.custom.yaml",
        "patch: {schema_list: [{schema: alpha}, {schema: bad}]}\n");
  Write("bad.schema.yaml",
        "schema: {schema_id: bad, version: '1'}\ntranslator: {dictionary: "
        "missing}\n");
  for (auto deploy : {api->deploy, api->prebuild}) {
    probe = {};
    EXPECT_FALSE(deploy());
    EXPECT_EQ((set<string>{"alpha", "beta"}), probe.built);
    EXPECT_FALSE(probe.success);
    ASSERT_FALSE(probe.events.empty());
    EXPECT_EQ("end", probe.events.back());
    EXPECT_EQ(probe.events.end(),
              std::find(probe.events.begin(), probe.events.end(), "build"));
  }
}

TEST_F(SchemaDeploymentTest, StaleCompiledConfigCannotSatisfyPluginWork) {
  Initialize();
  ASSERT_TRUE(api->deploy());
  probe = {};
  const auto source = dir / "alpha.schema.yaml";
  const auto previous_time = fs::last_write_time(source);
  Write("alpha.schema.yaml", "schema: [\n");
  // The config compiler records source timestamps in whole seconds.
  fs::last_write_time(source, previous_time + std::chrono::seconds(2));
  ASSERT_TRUE(fs::exists(dir / "build" / "alpha.schema.yaml"));
  EXPECT_FALSE(api->deploy());
  EXPECT_EQ(0u, probe.built.count("alpha"));
  EXPECT_FALSE(probe.success);
  EXPECT_EQ(probe.events.end(),
            std::find(probe.events.begin(), probe.events.end(), "plan"));
}

TEST_F(SchemaDeploymentTest,
       ReportsPluginFailureThroughExistingHostNotifications) {
  Initialize();
  probe.fail_unit = true;
  api->set_notification_handler(
      [](void* context, RimeSessionId, const char* type, const char* value) {
        if (string(type) == "deploy")
          static_cast<vector<string>*>(context)->push_back(value);
      },
      &notifications);
  ASSERT_TRUE(api->start_maintenance(True));
  api->join_maintenance_thread();
  EXPECT_EQ((vector<string>{"start", "failure"}), notifications);
  EXPECT_EQ((set<string>{"alpha", "beta"}), probe.built);
  EXPECT_FALSE(probe.success);
  ASSERT_FALSE(probe.events.empty());
  EXPECT_EQ("end", probe.events.back());

  probe = {};
  ASSERT_TRUE(api->start_maintenance(False));
  api->join_maintenance_thread();
  EXPECT_EQ((vector<string>{"start", "failure", "start", "success"}),
            notifications);
  EXPECT_TRUE(probe.success);
}

TEST_F(SchemaDeploymentTest, IncompletePluginPlanDoesNotPublishUnits) {
  Initialize();
  probe.fail_plan = true;
  EXPECT_FALSE(api->deploy());
  EXPECT_EQ((vector<string>{"begin", "alpha", "beta", "plan", "end"}),
            probe.events);
  EXPECT_FALSE(fs::exists(dir / "build" / "probe.index"));
}

TEST_F(SchemaDeploymentTest, CompletionObserverCannotChangeTheOutcome) {
  Initialize();
  class Observer : public SchemaDeploymentPlugin {
   public:
    explicit Observer(Deployer*) {}
    void Finish(const set<string>&, bool success) override {
      probe.observer_finished = success;
    }
  };
  SchemaDeploymentPlugin::Register("second", new Component<Observer>);
  probe.throw_in_finish = true;
  EXPECT_TRUE(api->deploy());
  EXPECT_TRUE(probe.success);
  EXPECT_TRUE(probe.observer_finished);
  EXPECT_TRUE(fs::exists(dir / "build" / "probe.index"));
}

TEST_F(SchemaDeploymentTest, PreparationExceptionStillFinishes) {
  Initialize();
  probe.throw_in_prepare = true;
  EXPECT_FALSE(
      api->deploy_schema((dir / "alpha.schema.yaml").to_utf8_string().c_str()));
  EXPECT_EQ((vector<string>{"begin", "alpha", "end"}), probe.events);
  EXPECT_TRUE(probe.built.empty());
  EXPECT_FALSE(probe.success);
}

TEST_F(SchemaDeploymentTest, OrdinaryDeployerLeavesUnloadedModuleInactive) {
  Initialize(false);
  // Older plugins may already have registered unrelated components here.
  Registry::instance().Register("schema_deployment/legacy", new ComponentBase);
  EXPECT_TRUE(api->deploy());
  EXPECT_TRUE(probe.events.empty());
  EXPECT_TRUE(fs::exists(dir / "build" / "words.table.bin"));
  EXPECT_FALSE(fs::exists(dir / "build" / "probe.index"));
}

}  // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
