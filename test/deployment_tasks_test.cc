//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <gtest/gtest.h>

#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <rime/component.h>
#include <rime/deployer.h>
#include <rime/lever/deployment_tasks.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

#include <rime/algo/fs.h>
#include <rime_api.h>
#include "rime/config/config_component.h"
#include "rime/registry.h"

namespace fs = std::filesystem;
using namespace rime;

class RimeDeploymentTasksTest : public ::testing::Test {
 protected:
  RimeDeploymentTasksTest() = default;

  void CleanUp() {
    std::error_code ec;
    fs::remove("installation.yaml", ec);
  }
  void SetUp() override { CleanUp(); }
  void TearDown() override { CleanUp(); }
};

TEST_F(RimeDeploymentTasksTest, InstallationUpdate) {
  Registry& r = Registry::instance();
  r.Register("installation_update", new Component<InstallationUpdate>);
  // initialization
  string sync_dir;
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "1.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["distribution_code_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_version"].ToString(), "1.0.0");
    EXPECT_TRUE(config.HasKey("backup_config_files"));
    EXPECT_TRUE(config.HasKey("install_time"));
    EXPECT_TRUE(config.HasKey("installation_id"));
    EXPECT_TRUE(config.HasKey("rime_version"));
    EXPECT_TRUE(config.HasKey("sync_dir"));
    sync_dir = config["sync_dir"].ToString();
    EXPECT_EQ(path(sync_dir), path(".") / "sync");
    EXPECT_FALSE(config.HasKey("update_time"));
  }
  // update
  string update_time;
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "2.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["distribution_code_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_version"].ToString(), "2.0.0");
    EXPECT_TRUE(config.HasKey("backup_config_files"));
    EXPECT_TRUE(config.HasKey("install_time"));
    EXPECT_TRUE(config.HasKey("installation_id"));
    EXPECT_TRUE(config.HasKey("rime_version"));
    EXPECT_TRUE(config.HasKey("sync_dir"));
    EXPECT_EQ(config["sync_dir"].ToString(), sync_dir);
    EXPECT_TRUE(config.HasKey("update_time"));
    update_time = config["update_time"].ToString();
    EXPECT_TRUE(!update_time.empty());
  }
  // no update
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "2.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["update_time"].ToString(), update_time);
    EXPECT_TRUE(config.HasKey("sync_dir"));
    EXPECT_EQ(config["sync_dir"].ToString(), sync_dir);
  }
}

TEST_F(RimeDeploymentTasksTest, InstallationUpdateRecover) {
  Registry& r = Registry::instance();
  r.Register("installation_update", new Component<InstallationUpdate>);
  // write a corrupted installation.yaml
  {
    std::ofstream fout("installation.yaml");
    fout << "|\n  abc";  // root node is a scalar
    fout.close();
    Config config;
    config.LoadFromFile(path("installation.yaml"));
    EXPECT_TRUE(config.IsValue(""));
  }
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "2.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["distribution_code_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_version"].ToString(), "2.0.0");
    EXPECT_TRUE(config.HasKey("backup_config_files"));
    EXPECT_TRUE(config.HasKey("install_time"));
    EXPECT_TRUE(config.HasKey("installation_id"));
    EXPECT_TRUE(config.HasKey("rime_version"));
    EXPECT_TRUE(config.HasKey("sync_dir"));
    EXPECT_FALSE(config.HasKey("update_time"));  // as if it is newly installed
  }
}

namespace {

// Use the actual deployment API, with separate source and staging directories.
// Restore the global test runtime even when an assertion exits the test early.
class RimeConfigTimestampTest : public testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            boost::uuids::to_string(boost::uuids::random_generator()());
    created_ = fs::create_directory(root_);
    ASSERT_TRUE(created_);
    ASSERT_TRUE(fs::create_directory(root_ / "shared"));
    ASSERT_TRUE(fs::create_directory(root_ / "user"));
    const auto shared_dir = (root_ / "shared").u8string();
    const auto user_dir = (root_ / "user").u8string();
    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = shared_dir.c_str();
    traits.user_data_dir = user_dir.c_str();
    api_->finalize();
    switched_ = true;
    api_->deployer_initialize(&traits);
  }

  void TearDown() override {
    if (switched_) {
      api_->finalize();
      RIME_STRUCT(RimeTraits, traits);
      traits.shared_data_dir = traits.user_data_dir = traits.prebuilt_data_dir =
          traits.staging_dir = ".";
      traits.app_name = "rime.test";
      api_->initialize(&traits);
    }
    if (created_) {
      std::error_code ec;
      fs::remove_all(root_, ec);
      EXPECT_FALSE(ec);
    }
  }

  void Write(const fs::path& file, const char* text) {
    std::ofstream out(file);
    out << text;
    out.close();
    EXPECT_TRUE(out.good());
  }

  bool Deploy() {
    return api_->deploy_config_file("frontend.yaml", "config_version") != False;
  }

  void ExpectStyle(int font_point, const char* layout) {
    Config config;
    ASSERT_TRUE(config.LoadFromFile(path(root_ / "user/build/frontend.yaml")));
    EXPECT_EQ(config["style"]["font_point"].ToInt(), font_point);
    EXPECT_EQ(config["style"]["layout"].ToString(), layout);
  }

  RimeApi* const api_ = rime_get_api();
  fs::path root_;
  bool created_ = false;
  bool switched_ = false;
};

TEST_F(RimeConfigTimestampTest, InvalidatesSameSecondEditsAndReusesCache) {
  using namespace std::chrono;
  const auto source = root_ / "shared/frontend.yaml";
  const auto patch = root_ / "user/frontend.custom.yaml";
  const auto built = root_ / "user/build/frontend.yaml";
  Write(
      source,
      "config_version: '1.0'\nstyle:\n  font_point: 12\n  layout: vertical\n");
  ASSERT_TRUE(Deploy());
  ExpectStyle(12, "vertical");
  {
    Config config;
    ASSERT_TRUE(config.LoadFromFile(path(built)));
    if (!config.IsMap("__build_info/timestamps"))
      GTEST_SKIP() << "Built without configuration timestamps";
  }

  // Deterministically simulate two saves inside one second.
  const auto second =
      time_point_cast<seconds>(fs::file_time_type::clock::now()) - seconds(20);
  const auto first_time = second + milliseconds(200);
  const auto second_time = second + milliseconds(400);
  Write(patch, "patch:\n  style/font_point: 20\n  style/layout: horizontal\n");
  fs::last_write_time(patch, first_time);
  const auto first_actual = fs::last_write_time(patch);
  ASSERT_TRUE(Deploy());
  ExpectStyle(20, "horizontal");

  // Mark the built file without changing its contents; a cache hit must not
  // rewrite it or trigger a false-positive invalidation.
  fs::last_write_time(built, second - seconds(60));
  const auto cached_time = fs::last_write_time(built);
  ASSERT_TRUE(Deploy());
  EXPECT_EQ(cached_time, fs::last_write_time(built));

  Write(patch, "patch:\n  style/layout: horizontal\n");
  fs::last_write_time(patch, second_time);
  const auto second_actual = fs::last_write_time(patch);
  if (first_actual == second_actual ||
      time_point_cast<seconds>(first_actual) !=
          time_point_cast<seconds>(second_actual))
    GTEST_SKIP() << "Filesystem does not preserve distinct subsecond times";
  ASSERT_TRUE(Deploy());
  ExpectStyle(12, "horizontal");

  // Older builds saved integer seconds. Updating must migrate them once.
  {
    Config config;
    ASSERT_TRUE(config.LoadFromFile(path(built)));
    ASSERT_TRUE(config.SetInt("__build_info/timestamps/frontend", 123));
    ASSERT_TRUE(config.SaveToFile(path(built)));
  }
  ASSERT_TRUE(Deploy());
  {
    Config config;
    ASSERT_TRUE(config.LoadFromFile(path(built)));
    EXPECT_EQ(config["__build_info"]["timestamps"]["frontend"].ToString(),
              filesystem::file_timestamp(fs::last_write_time(source)));
  }

  ASSERT_TRUE(fs::remove(patch));
  ASSERT_TRUE(Deploy());
  ExpectStyle(12, "vertical");
  fs::last_write_time(built, second - seconds(60));
  const auto missing_cached_time = fs::last_write_time(built);
  ASSERT_TRUE(Deploy());
  EXPECT_EQ(missing_cached_time, fs::last_write_time(built));
}

}  // namespace
