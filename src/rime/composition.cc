//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-06-19 GONG Chen <chen.sst@gmail.com>
//
#include <boost/algorithm/string.hpp>
#include <boost/range/adaptor/reversed.hpp>

#include <rime/candidate.h>
#include <rime/composition.h>
#include <rime/menu.h>

namespace rime {

bool Composition::HasFinishedComposition() const {
  if (empty())
    return false;
  size_t k = size() - 1;
  if (k > 0 && at(k).start == at(k).end)
    --k;
  return at(k).status >= Segment::kSelected;
}

Preedit Composition::GetPreedit(const string& full_input,
                                size_t caret_pos,
                                const string& caret) const {
  Preedit preedit;
  preedit.caret_pos = string::npos;
  size_t start = 0;
  size_t end = 0;
  for (size_t i = 0; i < size(); ++i) {
    start = end;
    if (caret_pos == start) {
      preedit.caret_pos = preedit.text.length();
    }
    auto cand = at(i).GetSelectedCandidate();
    if (i < size() - 1) {  // converted
      if (cand) {
        end = cand->end();
        preedit.text += cand->text();
      } else {  // raw input
        end = at(i).end;
        if (!at(i).HasTag("phony")) {
          preedit.text.append(input_, start, end - start);
        }
      }
    } else {  // highlighted
      preedit.sel_start = preedit.text.length();
      preedit.sel_end = string::npos;
      // Fetch the candidate preedit once: it is returned by value and would
      // otherwise be built again for every use below.
      const string cand_preedit = cand ? cand->preedit() : string();
      if (!cand_preedit.empty()) {
        end = cand->end();
        auto caret_placeholder = cand_preedit.find('\t');
        if (caret_placeholder != string::npos) {
          preedit.text.append(cand_preedit, 0, caret_placeholder);
          // the part after caret is considered prompt string,
          // show it only when the caret is at the end of input.
          if (caret_pos == end && end == full_input.length()) {
            preedit.sel_end = preedit.sel_start + caret_placeholder;
            preedit.caret_pos = preedit.sel_end;
            preedit.text.append(cand_preedit, caret_placeholder + 1,
                                string::npos);
          }
        } else {
          preedit.text += cand_preedit;
        }
      } else {
        end = at(i).end;
        preedit.text.append(input_, start, end - start);
      }
      if (preedit.sel_end == string::npos) {
        preedit.sel_end = preedit.text.length();
      }
    }
  }
  if (end < input_.length()) {
    preedit.text.append(input_, end, string::npos);
    end = input_.length();
  }
  if (preedit.caret_pos == string::npos) {
    preedit.caret_pos = preedit.text.length();
  }
  if (end < full_input.length()) {
    preedit.text.append(full_input, end, string::npos);
  }
  // insert soft cursor and prompt string.
  auto prompt = caret + GetPrompt();
  if (!prompt.empty()) {
    preedit.text.insert(preedit.caret_pos, prompt);
    if (preedit.caret_pos < preedit.sel_start) {
      preedit.sel_start += prompt.length();
    }
    if (preedit.caret_pos < preedit.sel_end) {
      preedit.sel_end += prompt.length();
    }
  }
  return preedit;
}

string Composition::GetPrompt() const {
  return empty() ? string() : back().prompt;
}

string Composition::GetCommitText() const {
  string result;
  size_t end = 0;
  for (const Segment& seg : *this) {
    if (auto cand = seg.GetSelectedCandidate()) {
      end = cand->end();
      result += cand->text();
    } else {
      end = seg.end;
      if (!seg.HasTag("phony")) {
        result.append(input_, seg.start, seg.end - seg.start);
      }
    }
  }
  if (input_.length() > end) {
    result.append(input_, end, string::npos);
  }
  return result;
}

string Composition::GetScriptText(bool keep_selection) const {
  string result;
  size_t start = 0;
  size_t end = 0;
  for (const Segment& seg : *this) {
    auto cand = seg.GetSelectedCandidate();
    start = end;
    end = cand ? cand->end() : seg.end;
    if (keep_selection && cand && !cand->text().empty() &&
        seg.status >= Segment::kSelected) {
      result += cand->text();
    } else {
      // preedit() returns by value; keep one copy per segment.
      const string cand_preedit = cand ? cand->preedit() : string();
      if (!cand_preedit.empty())
        result += boost::erase_first_copy(cand_preedit, "\t");
      else if (!seg.HasTag("phony"))
        result.append(input_, start, end - start);
    }
  }
  if (input_.length() > end) {
    result.append(input_, end, string::npos);
  }
  return result;
}

string Composition::GetDebugText() const {
  string result;
  int i = 0;
  for (const Segment& seg : *this) {
    if (i++ > 0)
      result += "|";
    if (!seg.tags.empty()) {
      result += "{";
      int j = 0;
      for (const string& tag : seg.tags) {
        if (j++ > 0)
          result += ",";
        result += tag;
      }
      result += "}";
    }
    result.append(input_, seg.start, seg.end - seg.start);
    if (auto cand = seg.GetSelectedCandidate()) {
      result += "=>";
      result += cand->text();
    }
  }
  return result;
}

string Composition::GetTextBefore(size_t pos) const {
  if (empty())
    return string();
  for (const auto& seg : boost::adaptors::reverse(*this)) {
    if (seg.end <= pos) {
      if (auto cand = seg.GetSelectedCandidate()) {
        return cand->text();
      }
    }
  }
  return string();
}

Composition::CandidatePreview Composition::GetCandidatePreview(
    const string& full_input) const {
  CandidatePreview preview;
  // input_ is truncated to the caret; full_input recovers chars past it.
  const string& source = !full_input.empty() ? full_input : input_;

  if (empty()) {
    preview.selected_text = source;
    return preview;
  }

  // rime appends an empty segment at the caret; use the last non-empty one.
  size_t active = size() - 1;
  while (active > 0 && at(active).start >= at(active).end) {
    --active;
  }

  string before;
  for (size_t i = 0; i < active; i++) {
    const Segment& seg = at(i);
    if (auto cand = seg.GetSelectedCandidate()) {
      before += cand->text();
    } else {
      before.append(input_, seg.start, seg.end - seg.start);
    }
  }
  preview.text_before_selection = before;

  const Segment& current_seg = at(active);
  size_t candidate_end_pos = current_seg.end;
  string segment_text;
  if (auto candidate = current_seg.GetSelectedCandidate()) {
    if (candidate && !candidate->text().empty()) {
      segment_text = candidate->text();
      candidate_end_pos = candidate->end();
    }
  }
  if (segment_text.empty()) {
    segment_text.assign(input_, current_seg.start,
                        current_seg.end - current_seg.start);
  }
  preview.selected_text = segment_text;

  if (source.length() > candidate_end_pos) {
    preview.text_after_selection.assign(source, candidate_end_pos,
                                        string::npos);
  }
  return preview;
}

}  // namespace rime
