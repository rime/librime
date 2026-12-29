#include <gtest/gtest.h>

#include <rime/config.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/schema.h>
#include <rime/setup.h>

using namespace rime;

class ChordComposerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    SetupLogging("rime.test");
    engine_.reset(Engine::Create());
    auto* schema = engine_->schema();
    auto* config = schema->config();
    auto processors = New<ConfigList>();
    processors->Append(New<ConfigValue>("chord_composer"));
    config->SetItem("engine/processors", processors);
    config->SetString("chord_composer/alphabet", "qwertyui");
    config->SetString("chord_composer/bindings/F2", "commit_raw_input");
    auto algebra = New<ConfigList>();
    for (const char* rule : {
             "xform/^qw$/{KP_Space}/",
             "xform/^qe$/{BackSpace}/",
             "xform/^qr$/{Return}{Left}{KP_Enter}/",
             "xform/^qt$/{Control+a}{Alt+b}{Super+c}{Control+KP_1}/",
             "xform/^qy$/a{Shift+A}{space}{asciitilde}/",
             "xform/^qu$/{KP_0}{KP_1}{KP_2}{KP_3}{KP_4}{KP_5}{KP_6}{KP_7}"
             "{KP_8}{KP_9}{KP_Decimal}{KP_Add}{KP_Subtract}{KP_Multiply}"
             "{KP_Divide}{KP_Equal}{KP_Separator}/",
             "xform/^qi$/{F2}/",
         }) {
      algebra->Append(New<ConfigValue>(rule));
    }
    config->SetItem("chord_composer/algebra", algebra);
    engine_->ApplySchema(schema);
    engine_->sink().connect([this](const string& text) { output_ += text; });
  }

  void Chord(char second) {
    ASSERT_TRUE(engine_->ProcessKey(KeyEvent('q', 0)));
    ASSERT_TRUE(engine_->ProcessKey(KeyEvent(second, 0)));
    ASSERT_TRUE(engine_->ProcessKey(KeyEvent('q', kReleaseMask)));
    ASSERT_TRUE(engine_->ProcessKey(KeyEvent(second, kReleaseMask)));
  }

  string output_;
  the<Engine> engine_;
};

TEST_F(ChordComposerTest, KeypadSpace) {
  Chord('w');
  EXPECT_EQ(" ", output_);
}

TEST_F(ChordComposerTest, BackSpace) {
  Chord('e');
  EXPECT_EQ("", output_);
}

TEST_F(ChordComposerTest, KeypadCharacters) {
  Chord('u');
  EXPECT_EQ("0123456789.+-*/=,", output_);
}

TEST_F(ChordComposerTest, PrintableAscii) {
  Chord('y');
  EXPECT_EQ("aA ~", output_);
}

TEST_F(ChordComposerTest, Shortcuts) {
  Chord('t');
  EXPECT_EQ("", output_);
}

TEST_F(ChordComposerTest, FunctionKeysDoNotLeakIntoRawInput) {
  Chord('r');
  EXPECT_EQ("", output_);
  Chord('i');
  EXPECT_EQ("qi", output_);
}
