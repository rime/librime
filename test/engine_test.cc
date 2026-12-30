#include <gtest/gtest.h>

#include <rime/config/config_types.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/key_table.h>
#include <rime/processor.h>
#include <rime/registry.h>
#include <rime/schema.h>

using namespace rime;

namespace {

struct ReinitTestState {
  bool destroyed = false;
  bool alive_after_reinit = false;
  int trailing_calls = 0;
  int trailing_a_calls = 0;
  ProcessResult result_to_return = kAccepted;
  bool send_followup_synthetic_key = false;
};

ReinitTestState* g_state = nullptr;

void SetTrailingProcessors(Config* config, size_t count) {
  auto list = New<ConfigList>();
  for (size_t i = 0; i < count; ++i) {
    list->Append(New<ConfigValue>("test_trailing_processor"));
  }
  config->SetItem("engine/processors", list);
}

class TrailingProcessor : public Processor {
 public:
  explicit TrailingProcessor(const Ticket& ticket) : Processor(ticket) {}

  ProcessResult ProcessKeyEvent(const KeyEvent& key_event) override {
    if (g_state) {
      ++g_state->trailing_calls;
      if (key_event.keycode() == XK_a) {
        ++g_state->trailing_a_calls;
      }
    }
    return kNoop;
  }
};

class DirectReinitProcessor : public Processor {
 public:
  explicit DirectReinitProcessor(const Ticket& ticket) : Processor(ticket) {}
  ~DirectReinitProcessor() override {
    if (g_state) {
      g_state->destroyed = true;
    }
  }

  ProcessResult ProcessKeyEvent(const KeyEvent& key_event) override {
    if (key_event.keycode() != XK_a) {
      return kNoop;
    }
    // Grow engine/processors so vector reallocation frees the old buffer.
    SetTrailingProcessors(engine_->schema()->config(), 8);
    engine_->ApplySchema(engine_->schema());

    // Access member state after ApplySchema cleared ConcreteEngine::processors_
    // to catch any use-after-free under ASan.
    member_sentinel_ = 0x12345678;
    if (g_state) {
      g_state->alive_after_reinit =
          !g_state->destroyed && member_sentinel_ == 0x12345678;
    }
    return g_state ? g_state->result_to_return : kAccepted;
  }

 private:
  int member_sentinel_ = 0;
};

class SyntheticTriggerProcessor : public Processor {
 public:
  explicit SyntheticTriggerProcessor(const Ticket& ticket)
      : Processor(ticket) {}

  ProcessResult ProcessKeyEvent(const KeyEvent& key_event) override {
    if (key_event.keycode() == XK_b) {
      SetTrailingProcessors(engine_->schema()->config(), 8);
      engine_->ApplySchema(engine_->schema());
      return kAccepted;
    }
    return kNoop;
  }
};

class NestedSyntheticProcessor : public Processor {
 public:
  explicit NestedSyntheticProcessor(const Ticket& ticket) : Processor(ticket) {}
  ~NestedSyntheticProcessor() override {
    if (g_state) {
      g_state->destroyed = true;
    }
  }

  ProcessResult ProcessKeyEvent(const KeyEvent& key_event) override {
    if (key_event.keycode() != XK_a) {
      return kNoop;
    }
    // First synthetic key triggers ApplySchema -> InitializeComponents.
    engine_->ProcessSyntheticKey(KeyEvent(XK_b, 0));
    // Optional second synthetic key does NOT reinitialize components; a simple
    // boolean flag reset at ProcessKey entry would lose the reinit signal.
    if (g_state && g_state->send_followup_synthetic_key) {
      engine_->ProcessSyntheticKey(KeyEvent(XK_c, 0));
    }
    member_sentinel_ = 0x2468ace0;
    if (g_state) {
      g_state->alive_after_reinit =
          !g_state->destroyed && member_sentinel_ == 0x2468ace0;
    }
    return g_state ? g_state->result_to_return : kNoop;
  }

 private:
  int member_sentinel_ = 0;
};

class EngineReinitTest : public ::testing::Test {
 protected:
  void SetUp() override {
    state_ = ReinitTestState{};
    g_state = &state_;
    Registry::instance().Register("test_trailing_processor",
                                  new Component<TrailingProcessor>);
    Registry::instance().Register("test_direct_reinit_processor",
                                  new Component<DirectReinitProcessor>);
    Registry::instance().Register("test_synthetic_trigger_processor",
                                  new Component<SyntheticTriggerProcessor>);
    Registry::instance().Register("test_nested_synthetic_processor",
                                  new Component<NestedSyntheticProcessor>);
    engine_.reset(Engine::Create());
  }

  void TearDown() override {
    engine_.reset();
    g_state = nullptr;
    Registry::instance().Unregister("test_trailing_processor");
    Registry::instance().Unregister("test_direct_reinit_processor");
    Registry::instance().Unregister("test_synthetic_trigger_processor");
    Registry::instance().Unregister("test_nested_synthetic_processor");
  }

  void InstallProcessors(const vector<string>& names) {
    auto list = New<ConfigList>();
    for (const auto& name : names) {
      list->Append(New<ConfigValue>(name));
    }
    engine_->schema()->config()->SetItem("engine/processors", list);
    engine_->ApplySchema(engine_->schema());
  }

  ReinitTestState state_;
  the<Engine> engine_;
};

}  // namespace

TEST_F(EngineReinitTest, ActiveProcessorSurvivesApplySchemaReturningAccepted) {
  state_.result_to_return = kAccepted;
  InstallProcessors(
      {"test_direct_reinit_processor", "test_trailing_processor"});

  EXPECT_TRUE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_TRUE(state_.alive_after_reinit);
  EXPECT_TRUE(state_.destroyed);
  EXPECT_EQ(state_.trailing_calls, 0);
}

TEST_F(EngineReinitTest, LoopStopsAfterApplySchemaReturningNoop) {
  state_.result_to_return = kNoop;
  InstallProcessors(
      {"test_direct_reinit_processor", "test_trailing_processor"});

  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_TRUE(state_.alive_after_reinit);
  EXPECT_TRUE(state_.destroyed);
  EXPECT_EQ(state_.trailing_calls, 0);
}

TEST_F(EngineReinitTest, LoopStopsAfterApplySchemaReturningRejected) {
  state_.result_to_return = kRejected;
  InstallProcessors(
      {"test_direct_reinit_processor", "test_trailing_processor"});

  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_TRUE(state_.alive_after_reinit);
  EXPECT_TRUE(state_.destroyed);
  EXPECT_EQ(state_.trailing_calls, 0);
}

TEST_F(EngineReinitTest, NestedSyntheticKeyReinitSurvivesSubsequentSynthetic) {
  state_.result_to_return = kNoop;
  state_.send_followup_synthetic_key = true;
  InstallProcessors({"test_nested_synthetic_processor",
                     "test_synthetic_trigger_processor",
                     "test_trailing_processor"});

  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_a, 0)));
  EXPECT_TRUE(state_.alive_after_reinit);
  EXPECT_TRUE(state_.destroyed);
  // The follow-up synthetic key 'c' runs through the 8 new trailing processors,
  // but the outer 'a' loop must NOT continue after reinitialization.
  EXPECT_EQ(state_.trailing_calls, 8);
  EXPECT_EQ(state_.trailing_a_calls, 0);
}
