#include <gtest/gtest.h>
#include <rime/config/config_types.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/key_table.h>
#include <rime/schema.h>

using namespace rime;

namespace {

an<ConfigMap> MakeBinding(const string& when,
                          const string& accept,
                          const string& action,
                          const string& value = string()) {
  auto binding = New<ConfigMap>();
  binding->Set("when", New<ConfigValue>(when));
  binding->Set("accept", New<ConfigValue>(accept));
  binding->Set(action, New<ConfigValue>(value));
  return binding;
}

an<ConfigMap> MakeUnbind(const string& when, const string& accept) {
  auto binding = New<ConfigMap>();
  binding->Set("when", New<ConfigValue>(when));
  binding->Set("accept", New<ConfigValue>(accept));
  return binding;
}

an<ConfigList> MakeList(const vector<an<ConfigMap>>& items) {
  auto list = New<ConfigList>();
  for (const auto& item : items) {
    list->Append(item);
  }
  return list;
}

}  // namespace

class KeyBinderUnbindTest : public ::testing::Test {
 protected:
  void SetUp() override {
    engine_.reset(Engine::Create());
    auto processors = New<ConfigList>();
    processors->Append(New<ConfigValue>("key_binder"));
    engine_->schema()->config()->SetItem("engine/processors", processors);
  }

  void LoadConfig(const vector<an<ConfigMap>>& bindings,
                  const vector<an<ConfigMap>>& unbinds = {},
                  const vector<an<ConfigMap>>& overrides = {}) {
    auto* config = engine_->schema()->config();
    config->SetItem("key_binder/bindings", MakeList(bindings));
    config->SetItem("key_binder/unbind", MakeList(unbinds));
    config->SetItem("key_binder/override", MakeList(overrides));
    engine_->ApplySchema(engine_->schema());
  }

  the<Engine> engine_;
};

TEST_F(KeyBinderUnbindTest, UnbindSectionCancelsBinding) {
  LoadConfig({MakeBinding("always", "a", "send", "b")},
             {MakeUnbind("always", "a")});
  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
}

TEST_F(KeyBinderUnbindTest, UnbindSectionOnlyCancelsMatchingCondition) {
  LoadConfig(
      {
          MakeBinding("always", "a", "set_option", "always_option"),
          MakeBinding("composing", "a", "set_option", "composing_option"),
      },
      {MakeUnbind("composing", "a")});

  engine_->context()->PushInput('x');
  ASSERT_TRUE(engine_->context()->IsComposing());

  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_TRUE(engine_->context()->get_option("always_option"));
  EXPECT_FALSE(engine_->context()->get_option("composing_option"));
}

TEST_F(KeyBinderUnbindTest, OverrideSectionReplacesBinding) {
  LoadConfig({MakeBinding("always", "a", "set_option", "original_option")}, {},
             {MakeBinding("always", "a", "set_option", "replacement_option")});

  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_FALSE(engine_->context()->get_option("original_option"));
  EXPECT_TRUE(engine_->context()->get_option("replacement_option"));
}

TEST_F(KeyBinderUnbindTest, UnbindThenOverrideReplacesBinding) {
  LoadConfig({MakeBinding("always", "a", "set_option", "original_option")},
             {MakeUnbind("always", "a")},
             {MakeBinding("always", "a", "set_option", "replacement_option")});

  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_FALSE(engine_->context()->get_option("original_option"));
  EXPECT_TRUE(engine_->context()->get_option("replacement_option"));
}
