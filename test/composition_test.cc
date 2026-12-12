//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <gtest/gtest.h>
#include <rime/candidate.h>
#include <rime/common.h>
#include <rime/composition.h>
#include <rime/menu.h>
#include <rime/translation.h>

// Composition is internal to the library, so these tests only build when it is
// linked statically. Match the other tests that exercise private APIs.
#if !defined(_WIN32) || !defined(RIME_IMPORTS)

using namespace rime;

namespace {

an<Menu> MenuWith(const an<Candidate>& candidate) {
  auto menu = New<Menu>();
  auto translation = New<FifoTranslation>();
  translation->Append(candidate);
  menu->AddTranslation(translation);
  return menu;
}

Segment SelectedSegment(size_t start,
                        size_t end,
                        const an<Candidate>& candidate) {
  Segment segment(start, end);
  segment.menu = MenuWith(candidate);
  segment.status = Segment::kSelected;
  return segment;
}

}  // namespace

TEST(CompositionTest, CommitTextJoinsCandidatesAndRawInput) {
  Composition comp;
  comp.Reset("nihao");
  comp.push_back(
      SelectedSegment(0, 2, New<SimpleCandidate>("test", 0, 2, "你")));
  comp.push_back(Segment(2, 5));

  EXPECT_EQ("你hao", comp.GetCommitText());
}

TEST(CompositionTest, CommitTextSkipsPhonySegments) {
  Composition comp;
  comp.Reset("ni");
  Segment phony(0, 1);
  phony.tags.insert("phony");
  comp.push_back(phony);
  comp.push_back(Segment(1, 2));

  EXPECT_EQ("i", comp.GetCommitText());
}

TEST(CompositionTest, PreeditMarksCaretInsideInput) {
  Composition comp;
  comp.Reset("nihao");
  comp.push_back(
      SelectedSegment(0, 2, New<SimpleCandidate>("test", 0, 2, "你")));
  comp.push_back(Segment(2, 3));
  comp.push_back(Segment(3, 5));

  Preedit preedit = comp.GetPreedit("nihao", 3, "|");
  // "你" (3 bytes) + "h" precede the caret; "ao" follows it.
  EXPECT_EQ("你h|ao", preedit.text);
  EXPECT_EQ(4u, preedit.caret_pos);
  EXPECT_EQ(4u, preedit.sel_start);
  EXPECT_EQ(7u, preedit.sel_end);
}

TEST(CompositionTest, PreeditShowsPromptAfterCaretAtEndOfInput) {
  Composition comp;
  comp.Reset("ni");
  // A tab in the candidate preedit marks the caret; the part after it is a
  // prompt that is only shown when the caret is at the end of the input.
  auto candidate = New<SimpleCandidate>("test", 0, 2, "你");
  candidate->set_preedit("ni\ta");
  comp.push_back(SelectedSegment(0, 2, candidate));

  Preedit preedit = comp.GetPreedit("ni", 2, "|");
  EXPECT_EQ("ni|a", preedit.text);
  EXPECT_EQ(2u, preedit.caret_pos);
}

TEST(CompositionTest, ScriptTextHonoursSelectionAndCandidatePreedit) {
  Composition comp;
  comp.Reset("ni");
  comp.push_back(
      SelectedSegment(0, 2, New<SimpleCandidate>("test", 0, 2, "你")));

  EXPECT_EQ("你", comp.GetScriptText(true));
  // Without keeping the selection the committed text is replaced by the
  // candidate preedit.
  EXPECT_EQ("ni", comp.GetScriptText(false));
}

TEST(CompositionTest, CandidatePreviewUsesInputPastTheCaret) {
  Composition comp;
  // input_ stops at the caret; full_input recovers the rest.
  comp.Reset("ni");
  comp.push_back(
      SelectedSegment(0, 2, New<SimpleCandidate>("test", 0, 2, "你")));

  auto preview = comp.GetCandidatePreview("nihao");
  EXPECT_EQ("", preview.text_before_selection);
  EXPECT_EQ("你", preview.selected_text);
  EXPECT_EQ("hao", preview.text_after_selection);
}

#endif  // !defined(_WIN32) || !defined(RIME_IMPORTS)
