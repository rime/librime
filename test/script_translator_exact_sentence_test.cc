//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <algorithm>
#include <gtest/gtest.h>
#include <rime_api.h>
#include <rime/gear/octagram_api.h>
#include <rime/module.h>
#include <rime/setup.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {

bool model_loaded;
hash_set<string> model_keys;
size_t exact_queries;

RimeCustomApi* TestOctagramApi() {
  static RimeOctagramApi api = [] {
    RIME_STRUCT(RimeOctagramApi, result);
    result.query_exact = [](const char* language, const char* text,
                            size_t length, double*) {
      if (!model_loaded || string(language) != "exact_sentence_test")
        return kRimeOctagramModelUnavailable;
      if (length)
        ++exact_queries;
      return model_keys.count(string(text, length)) ? kRimeOctagramMatch
                                                    : kRimeOctagramNoMatch;
    };
    return result;
  }();
  return reinterpret_cast<RimeCustomApi*>(&api);
}

class ExactSentenceTest : public testing::Test {
 protected:
  void SetUp() override {
    LoadModules(kDeployerModules);
    ASSERT_TRUE(api_->deploy_schema("exact_sentence_test.schema.yaml"));
    original_module_ = RimeFindModule("octagram");
    RIME_STRUCT_INIT(RimeModule, module_);
    module_.module_name = "octagram";
    module_.get_api = TestOctagramApi;
    ASSERT_TRUE(RimeRegisterModule(&module_));
    module_registered_ = true;
    model_loaded = true;
    model_keys.clear();
    exact_queries = 0;
    session_ = api_->create_session();
    ASSERT_NE(0, session_);
    ASSERT_TRUE(api_->select_schema(session_, "exact_sentence_test"));
  }

  void TearDown() override {
    if (session_)
      api_->destroy_session(session_);
    if (module_registered_)
      ModuleManager::instance().Register("octagram", original_module_);
  }

  void Prepare(const char* input) {
    api_->clear_composition(session_);
    ASSERT_TRUE(api_->set_input(session_, input));
  }

  vector<string> Page(int number) {
    RIME_STRUCT(RimeContext, ctx);
    if (!api_->get_context(session_, &ctx))
      return {};
    EXPECT_EQ(number, ctx.menu.page_no);
    vector<string> texts;
    for (int i = 0; i < ctx.menu.num_candidates; ++i)
      texts.emplace_back(ctx.menu.candidates[i].text);
    api_->free_context(&ctx);
    return texts;
  }

  RimeApi* api_ = rime_get_api();
  RimeSessionId session_ = 0;
  RimeModule module_{};
  RimeModule* original_module_ = nullptr;
  bool module_registered_ = false;
};

TEST_F(ExactSentenceTest, KeepsFirstAndRequiresTheWholeKey) {
  model_keys = {"亏欠了我", "钱了我"};
  Prepare("kuiqianlewo");
  EXPECT_EQ((vector<string>{"亏欠了我", "亏欠"}), Page(0));

  model_keys.insert("亏钱了我");
  Prepare("kuicianlewo");
  EXPECT_EQ((vector<string>{"亏欠了我", "亏钱了我"}), Page(0));

  Prepare("kuijianlewo");
  const auto other_reading = Page(0);
  EXPECT_EQ(other_reading.end(),
            std::find(other_reading.begin(), other_reading.end(), "亏钱了我"));

  model_loaded = false;
  Prepare("kuiqianlewo");
  EXPECT_EQ((vector<string>{"亏欠了我", "亏钱了我"}), Page(0));
}

TEST_F(ExactSentenceTest, FollowsFullPhrasesAndSkipsDuplicatesAcrossPages) {
  model_keys = {"你在哪里", "你在那里"};
  Prepare("nizainali");
  EXPECT_EQ((vector<string>{"你在哪里", "你在那理"}), Page(0));
  EXPECT_EQ(0u, exact_queries);
  ASSERT_TRUE(api_->change_page(session_, False));
  EXPECT_EQ((vector<string>{"你再哪里", "你在那里"}), Page(1));
  EXPECT_GT(exact_queries, 0u);
  ASSERT_TRUE(api_->change_page(session_, True));
  EXPECT_EQ((vector<string>{"你在哪里", "你在那理"}), Page(0));
}

}  // namespace
}  // namespace rime
#endif
