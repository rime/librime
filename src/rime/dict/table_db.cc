//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2013-04-18 GONG Chen <chen.sst@gmail.com>
//
#include <boost/algorithm/string.hpp>
#include <cctype>

#include <rime/dict/table_db.h>
#include <rime/dict/user_db.h>

// Rime table entry format:
// phrase <Tab> code [ <Tab> weight ]
// for multi-syllable phrase, code is a space-separated list of syllables
// weight is a double precision float, defaulting to 0.0

namespace rime {

static bool rime_table_entry_parser(const TsvView& row,
                                    string* key,
                                    string* value) {
  if (row.size() < 2 || row[0].empty() || row[1].empty()) {
    return false;
  }
  std::string_view code = row[1];
  while (!code.empty() &&
         std::isspace(static_cast<unsigned char>(code.front())))
    code.remove_prefix(1);
  while (!code.empty() && std::isspace(static_cast<unsigned char>(code.back())))
    code.remove_suffix(1);
  key->assign(code);
  key->append(" \t");
  key->append(row[0]);
  UserDbValue v;
  if (row.size() >= 3 && !row[2].empty()) {
    try {
      v.commits = std::stoi(string(row[2]));
      const double kS = 1e8;
      v.dee = (v.commits + 1) / kS;
    } catch (...) {
      LOG(WARNING) << "invalid commit count: " << row[2];
    }
  }
  *value = v.Pack();
  return true;
}

static bool rime_table_entry_formatter(const string& key,
                                       const string& value,
                                       Tsv* tsv) {
  Tsv& row(*tsv);
  // key ::= code <space> <Tab> phrase
  boost::algorithm::split(row, key, boost::algorithm::is_any_of("\t"));
  if (row.size() != 2 || row[0].empty() || row[1].empty())
    return false;
  UserDbValue v(value);
  if (v.commits < 0)  // deleted entry
    return false;
  boost::algorithm::trim(row[0]);  // remove trailing space
  row[0].swap(row[1]);
  row.push_back(std::to_string(v.commits));
  return true;
}

const TextFormat TableDb::format = {
    rime_table_entry_parser,
    rime_table_entry_formatter,
    "Rime table",
};

TableDb::TableDb(const path& file_path, const string& db_name)
    : TextDb(file_path, db_name, "tabledb", TableDb::format) {}

StableDb::StableDb(const path& file_path, const string& db_name)
    : TableDb(file_path, db_name) {}

bool StableDb::Open() {
  if (loaded())
    return false;
  if (!Exists()) {
    LOG(INFO) << "stabledb '" << name() << "' does not exist.";
    return false;
  }
  return TableDb::OpenReadOnly();
}

template <>
string DbComponent<TableDb>::extension() const {
  return ".txt";
}

template <>
string DbComponent<StableDb>::extension() const {
  return ".txt";
}

}  // namespace rime
