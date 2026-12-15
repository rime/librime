//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-11-27 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string_view>

#include <rime/algo/algebra.h>
#include <rime/algo/utilities.h>
#include <rime/dict/corrector.h>
#include <rime/dict/dict_compiler.h>
#include <rime/dict/dict_settings.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/entry_collector.h>
#include <rime/dict/preset_vocabulary.h>
#include <rime/dict/prism.h>
#include <rime/dict/reverse_lookup_dictionary.h>
#include <rime/dict/table.h>
#include <rime/resource.h>
#include <rime/service.h>

namespace rime {

namespace {

// Receives the vocabulary before the table build releases it.
using OnVocabularyReady = std::function<bool(const CompactVocabulary&)>;

void BuildSyllableIdMap(const Syllabary& syllabary,
                        map<string, SyllableId, std::less<>>* syllable_to_id) {
  SyllableId syllable_id = 0;
  for (const auto& syllable : syllabary) {
    (*syllable_to_id)[syllable] = syllable_id++;
  }
}

bool GetSyllableId(const map<string, SyllableId, std::less<>>& syllable_to_id,
                   std::string_view syllable,
                   SyllableId* id) {
  auto it = syllable_to_id.find(syllable);
  if (it == syllable_to_id.end()) {
    LOG(ERROR) << "invalid syllable in dictionary entry: " << syllable;
    return false;
  }
  *id = it->second;
  return true;
}

double GetCompactWeight(double weight) {
  return log(weight > 0 ? weight : DBL_EPSILON);
}

bool FillCompactVocabulary(
    EntryCollector& collector,
    const map<string, SyllableId, std::less<>>& syllable_to_id,
    CompactVocabulary* compact) {
  compact->text.reserve(collector.total_text_bytes);
  compact->entries.reserve(collector.entries.size());
  size_t code_count = 0;
  for (const auto& entry : collector.entries)
    code_count += 1 + std::count(entry.code.begin(), entry.code.end(), ' ');
  compact->codes.reserve(code_count);

  // Consume collected entries from the front so the deque can release its
  // memory while the compact vocabulary grows.
  vector<SyllableId> code;
  while (!collector.entries.empty()) {
    auto& entry = collector.entries.front();
    code.clear();
    std::string_view syllable;
    for (SyllableIterator it(entry.code); it.Next(&syllable);) {
      SyllableId syllable_id = 0;
      if (!GetSyllableId(syllable_to_id, syllable, &syllable_id))
        return false;
      code.push_back(syllable_id);
    }
    if (!AppendCompactEntry(entry.text, code.data(), code.size(),
                            GetCompactWeight(entry.weight), compact)) {
      return false;
    }
    collector.entries.pop_front();
  }
  return true;
}

void SortCompactVocabulary(DictSettings* settings, CompactVocabulary* compact) {
  const bool sort_by_weight = settings->sort_order() != "original";
  std::stable_sort(
      compact->entries.begin(), compact->entries.end(),
      [&, sort_by_weight](const CompactEntry& a, const CompactEntry& b) {
        const SyllableId* a_code = compact->code_of(a);
        const SyllableId* b_code = compact->code_of(b);
        const size_t a_prefix =
            std::min<size_t>(a.code_length, Code::kIndexCodeMaxLength);
        const size_t b_prefix =
            std::min<size_t>(b.code_length, Code::kIndexCodeMaxLength);
        if (std::lexicographical_compare(a_code, a_code + a_prefix, b_code,
                                         b_code + b_prefix))
          return true;
        if (std::lexicographical_compare(b_code, b_code + b_prefix, a_code,
                                         a_code + a_prefix))
          return false;
        // Keep the exact index-length entries before the longer tail entries.
        // Within each node, preserve the collected entry order.
        const bool a_exact = a.code_length == a_prefix;
        const bool b_exact = b.code_length == b_prefix;
        if (a_exact != b_exact)
          return a_exact;
        if (sort_by_weight && a.weight != b.weight)
          return a.weight > b.weight;
        return false;
      });
}

// Builds the table from the collected entries, letting the caller use the
// vocabulary before the table build releases it.
bool BuildCompactTable(Table* table,
                       EntryCollector& collector,
                       DictSettings* settings,
                       uint32_t dict_file_checksum,
                       const OnVocabularyReady& on_vocabulary_ready) {
  map<string, SyllableId, std::less<>> syllable_to_id;
  BuildSyllableIdMap(collector.syllabary, &syllable_to_id);
  CompactVocabulary vocabulary;
  if (!FillCompactVocabulary(collector, syllable_to_id, &vocabulary))
    return false;
  SortCompactVocabulary(settings, &vocabulary);
  // The table build releases the vocabulary before building the string table,
  // so anything else that needs the entries runs first.
  if (on_vocabulary_ready && !on_vocabulary_ready(vocabulary))
    return false;
  table->Remove();
  if (!table->Build(collector.syllabary, vocabulary, collector.num_entries,
                    dict_file_checksum)) {
    return false;
  }
  // Save() builds the string table, the memory peak of a compile, so release
  // the vocabulary now.
  vocabulary = CompactVocabulary{};
  return table->Save();
}

}  // namespace

DictCompiler::DictCompiler(Dictionary* dictionary)
    : dict_name_(dictionary->name()),
      packs_(dictionary->packs()),
      prism_(dictionary->prism()),
      tables_(dictionary->tables()),
      source_resolver_(
          Service::instance().CreateResourceResolver({"source_file", "", ""})),
      target_resolver_(Service::instance().CreateStagingResourceResolver(
          {"target_file", "", ""})) {}

DictCompiler::~DictCompiler() = default;

static bool load_dict_settings_from_file(DictSettings* settings,
                                         const path& dict_file) {
  std::ifstream fin(dict_file.c_str());
  bool success = settings->LoadDictHeader(fin);
  fin.close();
  return success;
}

static bool get_dict_files_from_settings(vector<path>* dict_files,
                                         DictSettings& settings,
                                         ResourceResolver* source_resolver) {
  if (auto tables = settings.GetTables()) {
    for (auto& it : *tables) {
      string dict_name = As<ConfigValue>(it)->str();
      auto dict_file = source_resolver->ResolvePath(dict_name + ".dict.yaml");
      if (!std::filesystem::exists(dict_file)) {
        LOG(ERROR) << "source file '" << dict_file << "' does not exist.";
        return false;
      }
      dict_files->push_back(dict_file);
    }
  }
  return true;
}

static uint32_t compute_dict_file_checksum(uint32_t initial_checksum,
                                           const vector<path>& dict_files,
                                           DictSettings& settings) {
  if (dict_files.empty()) {
    return initial_checksum;
  }
  ChecksumComputer cc(initial_checksum);
  for (const auto& file_path : dict_files) {
    cc.ProcessFile(file_path);
  }
  if (settings.use_preset_vocabulary()) {
    cc.ProcessFile(PresetVocabulary::DictFilePath(settings.vocabulary()));
  }
  return cc.Checksum();
}

bool DictCompiler::Compile(const path& schema_file) {
  LOG(INFO) << "compiling dictionary for " << schema_file;
  bool build_table_from_source = true;
  DictSettings settings;
  auto dict_file = source_resolver_->ResolvePath(dict_name_ + ".dict.yaml");
  if (!std::filesystem::exists(dict_file)) {
    LOG(ERROR) << "source file '" << dict_file << "' does not exist.";
    build_table_from_source = false;
  } else if (!load_dict_settings_from_file(&settings, dict_file)) {
    LOG(ERROR) << "failed to load settings from '" << dict_file << "'.";
    return false;
  }
  vector<path> dict_files;
  if (!get_dict_files_from_settings(&dict_files, settings,
                                    source_resolver_.get())) {
    return false;
  }
  uint32_t dict_file_checksum =
      compute_dict_file_checksum(0, dict_files, settings);
  uint32_t schema_file_checksum =
      schema_file.empty() ? 0 : Checksum(schema_file);
  bool rebuild_table = false;
  bool rebuild_prism = false;
  const auto& primary_table = tables_[0];
  if (primary_table->Exists() && primary_table->Load()) {
    if (build_table_from_source) {
      rebuild_table =
          primary_table->dict_file_checksum() != dict_file_checksum ||
          !primary_table->IsStringTableAligned();
    } else {
      dict_file_checksum = primary_table->dict_file_checksum();
      LOG(INFO) << "reuse existing table: " << primary_table->file_path();
    }
    primary_table->Close();
  } else if (build_table_from_source) {
    rebuild_table = true;
  } else {
    LOG(ERROR) << "neither " << dict_name_ << ".dict.yaml nor " << dict_name_
               << ".table.bin exists.";
    return false;
  }
  if (prism_->Exists() && prism_->Load()) {
    rebuild_prism = prism_->dict_file_checksum() != dict_file_checksum ||
                    prism_->schema_file_checksum() != schema_file_checksum;
    prism_->Close();
  } else {
    rebuild_prism = true;
  }
  LOG(INFO) << dict_file << "[" << dict_files.size() << " file(s)]"
            << " (" << dict_file_checksum << ")";
  LOG(INFO) << schema_file << " (" << schema_file_checksum << ")";
  {
    the<ResourceResolver> resolver(
        Service::instance().CreateDeployedResourceResolver(
            {"find_reverse_db", "", ".reverse.bin"}));
    ReverseDb reverse_db(resolver->ResolvePath(dict_name_));
    if (!reverse_db.Exists() || !reverse_db.Load() ||
        reverse_db.dict_file_checksum() != dict_file_checksum ||
        (build_table_from_source && !reverse_db.IsStringTableAligned())) {
      rebuild_table = true;
    }
  }
  if (build_table_from_source && (options_ & kRebuildTable)) {
    rebuild_table = true;
  }
  if (options_ & kRebuildPrism) {
    rebuild_prism = true;
  }
  Syllabary syllabary;
  if (rebuild_table) {
    EntryCollector collector;
    if (!BuildTable(0, collector, &settings, dict_files, dict_file_checksum)) {
      return false;
    }
    syllabary = std::move(collector.syllabary);
  } else if (!packs_.empty()) {
    if (primary_table->Load() && primary_table->GetSyllabary(&syllabary))
      primary_table->Close();
    else
      LOG(WARNING) << "couldn't load syllabary from '" << schema_file << "'";
  }
  if (rebuild_prism && !BuildPrism(schema_file, dict_file_checksum,
                                   schema_file_checksum, syllabary)) {
    return false;
  }
  for (size_t table_index = 1; table_index < tables_.size(); ++table_index) {
    const auto& pack_name = packs_[table_index - 1];
    auto pack_table = tables_[table_index];
    DictSettings settings;
    auto dict_file = source_resolver_->ResolvePath(pack_name + ".dict.yaml");
    if (!std::filesystem::exists(dict_file)) {
      if (pack_table->Exists())
        LOG(INFO) << "pack source file '" << dict_file
                  << "' does not exist, using prebuilt table '"
                  << pack_table->file_path() << "'";
      else
        LOG(ERROR) << "neither pack source file '" << dict_file
                   << "' nor a prebuilt table exists";
      continue;
    }
    if (!load_dict_settings_from_file(&settings, dict_file)) {
      LOG(ERROR) << "failed to load settings from '" << dict_file << "'.";
      continue;
    }
    vector<path> dict_files;
    if (!get_dict_files_from_settings(&dict_files, settings,
                                      source_resolver_.get())) {
      continue;
    }
    // Build the collector only after the early exits so `syllabary` stays
    // available for the next pack when this one is skipped.
    EntryCollector collector(std::move(syllabary));
    uint32_t pack_file_checksum =
        compute_dict_file_checksum(dict_file_checksum, dict_files, settings);
    bool rebuild_pack = true;
    if (pack_table->Exists() && pack_table->Load()) {
      rebuild_pack = pack_table->dict_file_checksum() != pack_file_checksum ||
                     !pack_table->IsStringTableAligned();
    }
    if (rebuild_pack) {
      LOG(INFO) << "rebuilding pack '" << pack_name << "'";
      if (!BuildTable(table_index, collector, &settings, dict_files,
                      pack_file_checksum)) {
        LOG(ERROR) << "failed to build pack: " << pack_name;
      }
    } else {
      LOG(INFO) << "pack '" << pack_name << "' reuses up-to-date table '"
                << pack_table->file_path() << "'";
    }
    syllabary = std::move(collector.syllabary);
    pack_table->Close();
  }
  // done!
  return true;
}

static path relocate_target(const path& source_path,
                            ResourceResolver* target_resolver) {
  auto resource_id = source_path.filename().to_utf8_string();
  return target_resolver->ResolvePath(resource_id);
}

bool DictCompiler::BuildTable(int table_index,
                              EntryCollector& collector,
                              DictSettings* settings,
                              const vector<path>& dict_files,
                              uint32_t dict_file_checksum) {
  auto& table = tables_[table_index];
  auto target_path =
      relocate_target(table->file_path(), target_resolver_.get());
  LOG(INFO) << "building table: " << target_path;
  table = New<Table>(target_path);

  collector.Configure(settings);
  collector.Collect(dict_files);
  if (options_ & kDump) {
    path dump_path(table->file_path());
    dump_path.replace_extension(".txt");
    collector.Dump(dump_path);
  }

  const bool primary_table = (table_index == 0);
  OnVocabularyReady on_vocabulary_ready;
  if (primary_table) {
    on_vocabulary_ready = [&](const CompactVocabulary& vocabulary) {
      return BuildReverseDb(settings, collector.syllabary, vocabulary,
                            collector.stems, dict_file_checksum);
    };
  }
  return BuildCompactTable(table.get(), collector, settings, dict_file_checksum,
                           on_vocabulary_ready);
}

bool DictCompiler::BuildReverseDb(DictSettings* settings,
                                  const Syllabary& syllabary,
                                  const CompactVocabulary& vocabulary,
                                  const ReverseLookupTable& stems,
                                  uint32_t dict_file_checksum) {
  // build .reverse.bin
  auto target_path = target_resolver_->ResolvePath(dict_name_ + ".reverse.bin");
  ReverseDb reverse_db(target_path);
  if (!reverse_db.Build(settings, syllabary, vocabulary, stems,
                        dict_file_checksum) ||
      !reverse_db.Save()) {
    LOG(ERROR) << "error building reversedb.";
    return false;
  }
  return true;
}

bool DictCompiler::BuildPrism(const path& schema_file,
                              uint32_t dict_file_checksum,
                              uint32_t schema_file_checksum,
                              const Syllabary& syllabary) {
  LOG(INFO) << "building prism...";
  auto target_path =
      relocate_target(prism_->file_path(), target_resolver_.get());
  prism_ = New<Prism>(target_path);

  // reuse the in-memory syllabary when available; otherwise load it from the
  // primary table, which may not have been rebuilt
  Syllabary loaded_syllabary;
  const Syllabary* syllables = &syllabary;
  if (syllables->empty()) {
    const auto& primary_table = tables_[0];
    if (!primary_table->Load() ||
        !primary_table->GetSyllabary(&loaded_syllabary) ||
        loaded_syllabary.empty())
      return false;
    syllables = &loaded_syllabary;
  }
  // apply spelling algebra and prepare corrections (if enabled)
  Script script;
  if (!schema_file.empty()) {
    Config config;
    if (!config.LoadFromFile(schema_file)) {
      LOG(ERROR) << "error loading prism definition from " << schema_file;
      return false;
    }
    Projection p;
    auto algebra = config.GetList("speller/algebra");
    if (algebra && p.Load(algebra)) {
      for (const auto& x : *syllables) {
        script.AddSyllable(x);
      }
      if (!p.Apply(&script)) {
        script.clear();
      }
    }

#if 0
    // build corrector
    bool enable_correction = false; // Avoid if initializer to comfort compilers
    if (config.GetBool("translator/enable_correction", &enable_correction) &&
        enable_correction) {
      path corrector_path(prism_->file_path());
      corrector_path.replace_extension("");
      corrector_path.replace_extension(".correction.bin");
      auto target_path = relocate_target(corrector_path,
                                         target_resolver_.get());
      correction_ = New<EditDistanceCorrector>(target_path);
      if (correction_->Exists()) {
        correction_->Remove();
      }
      if (!correction_->Build(*syllables, &script,
                         dict_file_checksum, schema_file_checksum) ||
          !correction_->Save()) {
        return false;
      }
    }
#endif
  }
  if ((options_ & kDump) && !script.empty()) {
    path dump_path(prism_->file_path());
    dump_path.replace_extension(".txt");
    script.Dump(dump_path);
  }
  // build .prism.bin
  {
    prism_->Remove();
    if (!prism_->Build(*syllables, script.empty() ? nullptr : &script,
                       dict_file_checksum, schema_file_checksum) ||
        !prism_->Save()) {
      return false;
    }
  }

  return true;
}

}  // namespace rime
