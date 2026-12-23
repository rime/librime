#ifndef RIME_GRAMMAR_H_
#define RIME_GRAMMAR_H_

#define RIME_HAS_GRAMMAR_WITH_MATCH

#include <rime/common.h>
#include <rime/component.h>

namespace rime {

class Config;

class Grammar : public Class<Grammar, Config*> {
 public:
  virtual ~Grammar() = default;
  virtual double Query(const string& context,
                       const string& word,
                       bool is_rear) = 0;

  inline static double Evaluate(const string& context,
                                const string& entry_text,
                                double entry_weight,
                                bool is_rear,
                                Grammar* grammar) {
    // log(1e-6) ≈ -13.81
    const double kPenalty = -13.815510557964274;
    return entry_weight +
           (grammar ? grammar->Query(context, entry_text, is_rear) : kPenalty);
  }
};

// Optional scoring capability: also report whether the full candidate key
// (prefix + word) exists, without changing the normal context score.
class GrammarWithMatch : public Grammar {
 public:
  virtual bool HasModel() const = 0;
  virtual double QueryWithMatch(const string& context,
                                const string& word,
                                bool is_rear,
                                const string& prefix,
                                bool& matched) = 0;
};

}  // namespace rime

#endif  // RIME_GRAMMAR_H_
