//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <gtest/gtest.h>
#include <rime/gear/grammar.h>
#include <rime/gear/poet.h>
#include <rime/setup.h>
#include <rime_api.h>
#include <algorithm>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {

bool model_loaded;
hash_set<string> model_keys;
hash_map<string, double> model_scores;
size_t exact_queries;

class TestGrammar : public GrammarWithMatch {
 public:
  bool HasModel() const override { return model_loaded; }
  double QueryWithMatch(const string& context,
                        const string& word,
                        bool is_rear,
                        const string& prefix,
                        bool& matched) override {
    ++exact_queries;
    matched = model_keys.contains(prefix + word);
    return Query(context, word, is_rear);
  }
  double Query(const string& context, const string& word, bool) override {
    if (auto score = model_scores.find(context + word);
        model_loaded && score != model_scores.end())
      return score->second;
    if (context == "逻辑" && word == "复用")
      return 10.0;
    if (context == "逻辑" && word == "服用")
      return 8.8;  // A close partial score is not a full-key hit.
    if (word == "尾") {
      if (context == "甲")
        return 15.0;
      if (context == "假")
        return 12.0;
      if (context == "钾")
        return 9.0;
    }
    if (context == "甲" && word.find("干扰") == 0)
      return 14.0;
    return -13.815510557964274;
  }
};

class TestGrammarComponent : public Grammar::Component {
 public:
  Grammar* Create(Config* /*config*/) override { return new TestGrammar; }
};

class ExactSentenceTest : public testing::Test {
 protected:
  void SetUp() override {
    LoadModules(kDeployerModules);
    ASSERT_TRUE(api_->deploy_schema("exact_sentence_test.schema.yaml"));
    if (Grammar::Require("grammar"))
      GTEST_SKIP() << "A grammar plugin is already registered";
    Registry::instance().Register("grammar", new TestGrammarComponent);
    grammar_registered_ = true;
    model_loaded = true;
    model_keys.clear();
    model_scores.clear();
    exact_queries = 0;
    session_ = api_->create_session();
    ASSERT_NE(0, session_);
    ASSERT_TRUE(api_->select_schema(session_, "exact_sentence_test"));
  }

  void TearDown() override {
    if (session_)
      api_->destroy_session(session_);
    if (grammar_registered_)
      Registry::instance().Unregister("grammar");
  }

  void Prepare(const char* input) {
    api_->clear_composition(session_);
    ASSERT_TRUE(api_->set_input(session_, input));
  }

  vector<string> Page(int number, bool* last_page = nullptr) {
    RIME_STRUCT(RimeContext, ctx);
    if (!api_->get_context(session_, &ctx))
      return {};
    EXPECT_EQ(number, ctx.menu.page_no);
    if (last_page)
      *last_page = ctx.menu.is_last_page;
    vector<string> texts;
    for (int i = 0; i < ctx.menu.num_candidates; ++i)
      texts.emplace_back(ctx.menu.candidates[i].text);
    api_->free_context(&ctx);
    return texts;
  }

  RimeApi* api_ = rime_get_api();
  RimeSessionId session_ = 0;
  bool grammar_registered_ = false;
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

TEST_F(ExactSentenceTest, ScoresTheNextDictionaryWordBeforePruning) {
  model_keys = {"亏欠了我", "亏钱了我"};
  model_scores = {{"亏欠了我", -4.0}, {"亏钱了我", -2.0}};
  Poet poet(nullptr, nullptr);
  for (int split : {2, 3}) {
    SCOPED_TRACE(split);
    WordGraph graph;
    const auto add = [&](int start, int end, const string& text,
                         double weight) {
      auto word = New<DictEntry>();
      word->text = text;
      word->weight = weight;
      graph[start][end].push_back(word);
    };
    const string suffix = split == 2 ? "" : "了";
    // With two requested sentences the six heavier prefixes fill the beam
    // before the model can score the last connection.
    for (const string text : {"亏欠", "窥倩", "盔钳", "亏前", "窥潜", "盔签"})
      add(0, split, text + suffix, 0.0);
    add(0, split, "亏钱" + suffix, -1.0);
    add(split, 4, split == 2 ? "了我" : "我", 0.0);

    const auto sentences = poet.MakeSentences(graph, 4, "", 2, 0.0, true);
    ASSERT_EQ(2u, sentences.size());
    EXPECT_EQ("亏欠了我", sentences[0]->text());
    EXPECT_EQ("亏钱了我", sentences[1]->text());
    EXPECT_GT(sentences[1]->weight(), sentences[0]->weight());
    const auto& words = sentences[1]->components();
    ASSERT_EQ(2u, words.size());
    EXPECT_EQ("亏钱" + suffix, words[0].text);
    EXPECT_EQ(split == 2 ? "了我" : "我", words[1].text);

    graph[0][split].pop_back();
    const auto without_word = poet.MakeSentences(graph, 4, "", 2, 0.0, true);
    ASSERT_EQ(1u, without_word.size());
    EXPECT_EQ("亏欠了我", without_word[0]->text());
    EXPECT_TRUE(model_keys.contains("亏钱了我"));
  }
}

TEST_F(ExactSentenceTest, RetainsThreeIndependentlyScoredModelPaths) {
  WordGraph graph;
  auto add = [&](int start, int end, const string& text) {
    auto word = New<DictEntry>();
    word->text = text;
    word->weight = 0;
    graph[start][end].push_back(word);
  };
  for (const string word : {"甲", "假", "钾"})
    add(0, 1, word);
  add(1, 2, "尾");
  for (int i = 0; i < 12; ++i)
    add(1, 2, "干扰" + std::to_string(i));
  model_keys = {"甲尾", "假尾", "钾尾"};

  Poet poet(nullptr, nullptr);
  auto sentences = poet.MakeSentences(graph, 2, "", 3, 0.0, true);
  ASSERT_EQ(3u, sentences.size());
  EXPECT_EQ("甲尾", sentences[0]->text());
  EXPECT_EQ("假尾", sentences[1]->text());
  EXPECT_EQ("钾尾", sentences[2]->text());
  EXPECT_DOUBLE_EQ(3.0, sentences[0]->weight() - sentences[1]->weight());
  EXPECT_DOUBLE_EQ(3.0, sentences[1]->weight() - sentences[2]->weight());
}

TEST_F(ExactSentenceTest, CloseScoreCannotAuthorizeUnsupportedSentence) {
  WordGraph graph;
  auto add = [&](int start, int end, const string& text, double weight) {
    auto word = New<DictEntry>();
    word->text = text;
    word->weight = weight;
    graph[start][end].push_back(word);
  };
  add(0, 2, "逻辑", -10.0);
  add(2, 4, "服用", -1.0);
  add(2, 4, "复用", -2.0);
  model_keys = {"逻辑复用", "逻辑服从", "逻辑服务", "逻辑服务器", "服用"};
  Poet poet(nullptr, nullptr);
  const auto ordinary = poet.MakeSentences(graph, 4, "", 2, 0.1);
  ASSERT_EQ(2u, ordinary.size());
  EXPECT_EQ("逻辑复用", ordinary[0]->text());
  EXPECT_EQ("逻辑服用", ordinary[1]->text());
  const auto sentences = poet.MakeSentences(graph, 4, "", 2, 0.1, true);
  ASSERT_EQ(1u, sentences.size());
  EXPECT_EQ("逻辑复用", sentences.front()->text());
}

TEST_F(ExactSentenceTest, LongSentenceNeedsEvidenceOfTheChangedSpan) {
  WordGraph graph;
  auto add = [&](int start, int end, const string& text, double weight = 0.0) {
    auto word = New<DictEntry>();
    word->text = text;
    word->weight = weight;
    graph[start][end].push_back(word);
  };
  add(0, 1, "甲");
  add(0, 1, "假", -1.0);
  add(0, 1, "贾", -2.0);
  add(1, 2, "在");
  add(2, 3, "这里");
  add(3, 4, "等你");
  model_keys = {"假在这里", "贾在", "在这里等你"};
  Poet poet(nullptr, nullptr);
  const auto sentences = poet.MakeSentences(graph, 4, "", 3, 0.0, true);
  ASSERT_EQ(2u, sentences.size());
  EXPECT_EQ("甲在这里等你", sentences[0]->text());
  EXPECT_EQ("假在这里等你", sentences[1]->text());
}

TEST_F(ExactSentenceTest, DictionaryOrderAndSentencePruning) {
  model_keys = {"逻辑复用", "逻辑服从", "逻辑服务", "逻辑服务器", "服用"};
  // There are no shorter words and no generated supplements for this input.
  // Advancing past the last dictionary candidate must exhaust the translation.
  Prepare("fuyong");
  bool last_page = false;
  EXPECT_EQ((vector<string>{"服用", "复用"}), Page(0, &last_page));
  EXPECT_TRUE(last_page);
  Prepare("luojifuyong");
  EXPECT_EQ((vector<string>{"逻辑复用", "逻辑"}), Page(0));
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
