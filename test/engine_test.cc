//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <gtest/gtest.h>

#include <rime/common.h>
#include <rime/component.h>
#include <rime/config.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/key_table.h>
#include <rime/processor.h>
#include <rime/registry.h>
#include <rime/schema.h>

using namespace rime;

namespace {

// Reloads the schema on a chosen key, as the switcher or a `select:` key
// binding would, and records the keys it receives.
class SchemaReloader : public Processor {
 public:
  explicit SchemaReloader(const Ticket& ticket) : Processor(ticket) {}

  ProcessResult ProcessKeyEvent(const KeyEvent& key_event) override {
    received_keys.push_back(key_event.keycode());
    if (key_event.keycode() == reload_key) {
      // the other constructors of Schema are not exported from the Windows DLL.
      Config* config = Config::Require("config")->Create("default");
      engine_->ApplySchema(new Schema("test_schema", config));
    }
    return kAccepted;
  }

  static int reload_key;
  static vector<int> received_keys;
};

int SchemaReloader::reload_key = 0;
vector<int> SchemaReloader::received_keys;

// A processor may send synthetic keys to the engine. If one of them changes the
// schema, the engine replaces its processors while that one is still running.
class SchemaChangeInProcessorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Registry::instance().Register("test_schema_reloader",
                                  new Component<SchemaReloader>);
    SchemaReloader::reload_key = 0;
    SchemaReloader::received_keys.clear();
    engine_.reset(Engine::Create());
  }

  void TearDown() override {
    engine_.reset();
    Registry::instance().Unregister("test_schema_reloader");
  }

  Config* config() { return engine_->schema()->config(); }

  void SetProcessors(const vector<string>& names) {
    auto processors = New<ConfigList>();
    for (const string& name : names) {
      processors->Append(New<ConfigValue>(name));
    }
    config()->SetItem("engine/processors", processors);
  }

  void ConfigureStreamingChord() {
    config()->SetString("streaming_chord/initial_keys", "S");
    config()->SetString("streaming_chord/final_keys", "Y");
    config()->SetString("streaming_chord/key_map/s", "S");
    config()->SetString("streaming_chord/key_map/semicolon", "Y");
  }

  the<Engine> engine_;
};

}  // namespace

TEST_F(SchemaChangeInProcessorTest, KeyBinderFinishesSendingSequence) {
  auto binding = New<ConfigMap>();
  binding->Set("when", New<ConfigValue>("always"));
  binding->Set("accept", New<ConfigValue>("Control+F9"));
  binding->Set("send_sequence", New<ConfigValue>("{F4}2"));
  auto bindings = New<ConfigList>();
  bindings->Append(binding);
  config()->SetItem("key_binder/bindings", bindings);
  SetProcessors({"key_binder", "test_schema_reloader"});
  engine_->ApplySchema(engine_->schema());

  SchemaReloader::reload_key = XK_F4;
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent("Control+F9")));
  EXPECT_EQ(SchemaReloader::received_keys, (vector<int>{XK_F4, XK_2}));
}

TEST_F(SchemaChangeInProcessorTest, ChordComposerSurvivesSchemaChange) {
  config()->SetString("chord_composer/alphabet", "ab");
  SetProcessors({"chord_composer", "test_schema_reloader"});
  engine_->ApplySchema(engine_->schema());

  SchemaReloader::reload_key = XK_a;
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_b, 0)));
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_a, kReleaseMask)));
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_b, kReleaseMask)));
  ASSERT_FALSE(SchemaReloader::received_keys.empty());
  EXPECT_EQ(SchemaReloader::received_keys.front(), XK_a);
}

TEST_F(SchemaChangeInProcessorTest, StreamingChordFinishesReplayingKey) {
  ConfigureStreamingChord();
  SetProcessors({"streaming_chord_processor", "test_schema_reloader"});
  engine_->ApplySchema(engine_->schema());

  SchemaReloader::reload_key = XK_semicolon;
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_semicolon, 0)));
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_semicolon, kReleaseMask)));
  EXPECT_EQ(SchemaReloader::received_keys, (vector<int>{XK_semicolon}));
}

TEST_F(SchemaChangeInProcessorTest, KeyIsNotPassedToNewProcessors) {
  ConfigureStreamingChord();
  SetProcessors({"streaming_chord_processor", "test_schema_reloader"});
  engine_->ApplySchema(engine_->schema());
  // takes effect on reload; long enough to reallocate the list of processors.
  vector<string> names(20, "test_schema_reloader");
  names.front() = "streaming_chord_processor";
  SetProcessors(names);

  SchemaReloader::reload_key = XK_semicolon;
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_semicolon, 0)));
  // replays the pending semicolon, then drops x as the schema has changed.
  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_x, 0)));
  EXPECT_EQ(SchemaReloader::received_keys, (vector<int>{XK_semicolon}));
}
