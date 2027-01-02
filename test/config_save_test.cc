#include <gtest/gtest.h>
#include <rime/config.h>
#include <rime_api.h>
#include <filesystem>

TEST(RimeConfigSaveTest, SavesModifiedConfigImmediately) {
  std::filesystem::remove("config_save_test.yaml");

  RimeApi* api = rime_get_api();
  ASSERT_NE(api, nullptr);
  ASSERT_TRUE(RIME_API_AVAILABLE(api, config_save));

  RimeConfig config = {};
  ASSERT_TRUE(api->user_config_open("config_save_test", &config));
  EXPECT_FALSE(api->config_save(&config));

  ASSERT_TRUE(api->config_set_bool(&config, "var/option/ascii_mode", True));
  EXPECT_TRUE(api->config_save(&config));

  rime::Config saved;
  ASSERT_TRUE(saved.LoadFromFile(rime::path("config_save_test.yaml")));
  bool value = false;
  ASSERT_TRUE(saved.GetBool("var/option/ascii_mode", &value));
  EXPECT_TRUE(value);

  EXPECT_FALSE(api->config_save(&config));
  EXPECT_TRUE(api->config_close(&config));
  std::filesystem::remove("config_save_test.yaml");
}
