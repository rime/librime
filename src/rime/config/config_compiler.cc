#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <boost/algorithm/string.hpp>
#include <rime/common.h>
#include <rime/resource.h>
#include <rime/config/config_compiler.h>
#include <rime/config/config_compiler_impl.h>
#include <rime/config/config_data.h>
#include <rime/config/config_types.h>
#include <rime/config/plugins.h>

namespace rime {

std::ostream& operator<<(std::ostream& stream, const Reference& reference) {
  return stream << reference.repr();
}

std::ostream& operator<<(std::ostream& stream, const Dependency& dependency) {
  return stream << dependency.repr();
}

struct PostPatch {
  string resource_id;
  string local_path;
  an<ConfigMap> patch;
};

static PostPatch MakePostPatch(const string& target_path, an<ConfigMap> patch) {
  auto separator = target_path.find(':');
  PostPatch post_patch;
  post_patch.resource_id = target_path.substr(0, separator);
  post_patch.local_path =
      separator == string::npos ? string() : target_path.substr(separator + 1);
  post_patch.patch = patch;
  return post_patch;
}

struct ConfigDependencyGraph {
  map<string, of<ConfigResource>> resources;
  vector<of<ConfigItemRef>> node_stack;
  vector<string> key_stack;
  map<string, vector<of<Dependency>>> deps;
  // paths for checking circular dependencies
  vector<string> resolve_chain;
  // patches from a sibling `post_patch` list, applied after all resources are
  // reviewed
  vector<PostPatch> post_patches;

  void Add(an<Dependency> dependency);

  void Push(an<ConfigItemRef> item, const string& key) {
    node_stack.push_back(item);
    key_stack.push_back(key);
  }

  void Pop() {
    node_stack.pop_back();
    key_stack.pop_back();
  }

  string current_resource_id() const;
};

string ConfigDependencyGraph::current_resource_id() const {
  return key_stack.empty() ? string()
                           : boost::trim_right_copy_if(key_stack.front(),
                                                       boost::is_any_of(":"));
}

string Reference::repr() const {
  return resource_id + ":" + local_path + (optional ? " <optional>" : "");
}

bool PendingChild::Resolve(ConfigCompiler* compiler) {
  return compiler->ResolveDependencies(child_path);
}

static an<ConfigItem> ResolveReference(ConfigCompiler* compiler,
                                       const Reference& reference);

enum class RemoveMode { kIgnore, kApply };

static bool MergeTree(an<ConfigItemRef> target,
                      an<ConfigMap> map,
                      RemoveMode remove_mode);

inline static bool IsRemoving(const string& key) {
  return key == ConfigCompiler::REMOVE_DIRECTIVE ||
         boost::ends_with(key, string("/") + ConfigCompiler::REMOVE_DIRECTIVE);
}

bool IncludeReference::Resolve(ConfigCompiler* compiler) {
  DLOG(INFO) << "IncludeReference::Resolve(reference = " << reference << ")";
  auto included = ResolveReference(compiler, reference);
  if (!included) {
    return reference.optional;
  }
  // merge literal key-values into the included map
  auto overrides = As<ConfigMap>(**target);
  *target = included;
  if (overrides && !overrides->empty() &&
      !MergeTree(target, overrides, RemoveMode::kIgnore)) {
    LOG(ERROR) << "failed to merge tree: " << reference;
    return false;
  }
  return true;
}

static bool HasPathIncludingNull(an<ConfigItem> item, const string& path) {
  if (path.empty() || path == "/") {
    return true;
  }
  for (const auto& key : ConfigData::SplitPath(path)) {
    if (auto map = As<ConfigMap>(item)) {
      auto found = std::find_if(
          map->begin(), map->end(),
          [&key](const auto& entry) { return entry.first == key; });
      if (found == map->end()) {
        return false;
      }
      item = found->second;
    } else if (auto list = As<ConfigList>(item)) {
      if (!ConfigData::IsListItemReference(key)) {
        return false;
      }
      size_t index = ConfigData::ResolveListIndex(item, key, true);
      if (index >= list->size()) {
        return false;
      }
      item = list->GetAt(index);
    } else {
      return false;
    }
  }
  return true;
}

static void RegisterPostPatchItem(ConfigCompiler* compiler,
                                  const Reference& reference,
                                  const string& target_path,
                                  const an<ConfigItem>& item) {
  if (auto patch = As<ConfigMap>(item)) {
    compiler->RegisterPostPatch(target_path, patch);
    return;
  }

  auto patch_path = As<ConfigValue>(item);
  auto resource = compiler->GetCompiledResource(reference.resource_id);
  if (!patch_path || !resource) {
    LOG(WARNING) << "ignoring invalid item in post_patch at " << reference;
    return;
  }
  compiler->Push(resource);
  auto patch_reference = compiler->CreateReference(patch_path->str());
  compiler->Pop();
  auto referenced_patch = ResolveReference(compiler, patch_reference);
  auto patch = As<ConfigMap>(referenced_patch);
  if (!patch) {
    LOG(WARNING) << "ignoring non-map post_patch reference " << patch_reference;
    return;
  }
  compiler->RegisterPostPatch(target_path, patch);
}

static void RegisterPostPatches(ConfigCompiler* compiler,
                                const Reference& reference,
                                const string& target_path,
                                const an<ConfigItem>& item) {
  auto patches = As<ConfigList>(item);
  if (patches) {
    for (const auto& patch : *patches) {
      RegisterPostPatchItem(compiler, reference, target_path, patch);
    }
    return;
  }
  if (item) {
    LOG(WARNING) << "ignoring post_patch at " << reference
                 << ": expected a list";
    return;
  }

  auto resource = compiler->GetCompiledResource(reference.resource_id);
  if (!resource ||
      !HasPathIncludingNull(resource->data->root, reference.local_path)) {
    return;
  }
  LOG(WARNING) << "ignoring post_patch at " << reference << ": expected a list";
}

bool PatchReference::Resolve(ConfigCompiler* compiler) {
  DLOG(INFO) << "PatchReference::Resolve(reference = " << reference << ")";
  auto item = ResolveReference(compiler, reference);
  if (kind == Kind::kPostPatch) {
    RegisterPostPatches(compiler, reference, target_path, item);
    return true;
  }
  if (!item) {
    return reference.optional;
  }
  if (!Is<ConfigMap>(item)) {
    LOG(ERROR) << "invalid patch at " << reference;
    return false;
  }
  PatchLiteral patch{As<ConfigMap>(item)};
  return patch.TargetedAt(target).Resolve(compiler);
}

static bool AppendToString(an<ConfigItemRef> target, an<ConfigValue> value) {
  if (!value)
    return false;
  auto existing_value = As<ConfigValue>(**target);
  if (!existing_value) {
    LOG(ERROR) << "trying to append string to non scalar";
    return false;
  }
  *target = existing_value->str() + value->str();
  return true;
}

static bool AppendToList(an<ConfigItemRef> target,
                         an<ConfigList> list,
                         std::optional<size_t> insert_pos = std::nullopt) {
  if (!list)
    return false;
  auto existing_list = As<ConfigList>(**target);
  if (!existing_list) {
    if (!(**target)->empty()) {
      LOG(ERROR) << "trying to append list to incompatible node type";
      return false;
    }
    // convert empty node (usually map with only compiler directives) to list;
    // refer to test case RimeConfigMergeTest.CreateListWithInplacePatch
    existing_list = target->AsList();
  }
  if (list->empty())
    return true;
  auto copy = New<ConfigList>(*existing_list);
  if (insert_pos && *insert_pos > copy->size()) {
    LOG(ERROR) << "list insert position out of range: " << *insert_pos;
    return false;
  }
  size_t current_index = insert_pos.value_or(copy->size());
  for (ConfigList::Iterator iter = list->begin(); iter != list->end(); ++iter) {
    if (insert_pos) {
      if (!copy->Insert(current_index, *iter))
        return false;
      ++current_index;
    } else {
      if (!copy->Append(*iter))
        return false;
    }
  }
  *target = copy;
  return true;
}

static bool EditNode(an<ConfigItemRef> target,
                     const string& key,
                     const an<ConfigItem>& value,
                     bool merge_tree,
                     RemoveMode remove_mode);

static bool MergeTree(an<ConfigItemRef> target,
                      an<ConfigMap> map,
                      RemoveMode remove_mode) {
  if (!map)
    return false;
  // NOTE: the referenced content of target can be any type
  for (ConfigMap::Iterator iter = map->begin(); iter != map->end(); ++iter) {
    const auto& key = iter->first;
    const auto& value = iter->second;
    if (!EditNode(target, key, value, true, remove_mode)) {
      LOG(ERROR) << "error merging branch " << key;
      return false;
    }
  }
  return true;
}

static constexpr const char* ADD_SUFFIX_OPERATOR = "/+";
static constexpr const char* EQU_SUFFIX_OPERATOR = "/=";

static std::optional<size_t> ParseIndexedAppend(const string& key) {
  if (key.empty() || key.back() != '+')
    return std::nullopt;
  size_t plus_pos = key.size() - 1;
  size_t digit_begin = plus_pos;
  while (digit_begin > 0 &&
         std::isdigit(static_cast<unsigned char>(key[digit_begin - 1]))) {
    --digit_begin;
  }
  if (digit_begin == plus_pos)
    return std::nullopt;
  if (digit_begin > 0 && key[digit_begin - 1] != '/')
    return std::nullopt;
  string index_part = key.substr(digit_begin, plus_pos - digit_begin);
  if (index_part.empty())
    return std::nullopt;
  return static_cast<size_t>(std::strtoull(index_part.c_str(), nullptr, 10));
}

inline static bool IsAppending(const string& key,
                               const std::optional<size_t>& indexed_append) {
  return key == ConfigCompiler::APPEND_DIRECTIVE ||
         boost::ends_with(key, ADD_SUFFIX_OPERATOR) ||
         indexed_append.has_value();
}
inline static bool IsMerging(const string& key,
                             const an<ConfigItem>& value,
                             bool merge_tree,
                             const std::optional<size_t>& indexed_append) {
  bool has_plain_add_suffix =
      boost::ends_with(key, ADD_SUFFIX_OPERATOR) && !indexed_append.has_value();
  return key == ConfigCompiler::MERGE_DIRECTIVE || has_plain_add_suffix ||
         (merge_tree && (!value || Is<ConfigMap>(value)) &&
          !boost::ends_with(key, EQU_SUFFIX_OPERATOR));
}

inline static string StripOperator(
    const string& key,
    bool adding,
    const std::optional<size_t>& indexed_append) {
  if (key == ConfigCompiler::APPEND_DIRECTIVE ||
      key == ConfigCompiler::MERGE_DIRECTIVE) {
    return "";
  }
  if (indexed_append) {
    auto suffix_with_slash =
        string("/") + std::to_string(*indexed_append) + "+";
    if (boost::ends_with(key, suffix_with_slash)) {
      return key.substr(0, key.size() - suffix_with_slash.size());
    }
    auto suffix_plain = std::to_string(*indexed_append) + "+";
    if (boost::ends_with(key, suffix_plain)) {
      return key.substr(0, key.size() - suffix_plain.size());
    }
  }
  return boost::erase_last_copy(
      key, adding ? ADD_SUFFIX_OPERATOR : EQU_SUFFIX_OPERATOR);
}

inline static string StripRemoveOperator(const string& key) {
  string directive = ConfigCompiler::REMOVE_DIRECTIVE;
  if (key == directive) {
    return "";
  }
  string suffix = "/" + directive;
  return key.substr(0, key.size() - suffix.size());
}

// Matches an actual node against a removal pattern. Scalars and lists must
// match exactly, while maps allow a subset of keys to be specified.
static bool MatchItem(const an<ConfigItem>& actual,
                      const an<ConfigItem>& expected) {
  if (!expected) {
    return !actual;
  }
  if (auto expected_map = As<ConfigMap>(expected)) {
    auto actual_map = As<ConfigMap>(actual);
    if (!actual_map) {
      return false;
    }
    for (const auto& entry : *expected_map) {
      auto actual_value = actual_map->Get(entry.first);
      if (!actual_value || !MatchItem(actual_value, entry.second)) {
        return false;
      }
    }
    return true;
  }
  if (auto expected_list = As<ConfigList>(expected)) {
    auto actual_list = As<ConfigList>(actual);
    if (!actual_list || actual_list->size() != expected_list->size()) {
      return false;
    }
    auto actual_iter = actual_list->begin();
    for (const auto& expected_item : *expected_list) {
      if (!MatchItem(*actual_iter, expected_item)) {
        return false;
      }
      ++actual_iter;
    }
    return true;
  }
  auto actual_value = As<ConfigValue>(actual);
  auto expected_value = As<ConfigValue>(expected);
  return actual_value && expected_value &&
         actual_value->str() == expected_value->str();
}

// Removes list elements matching any of the patterns and removes map keys
// whose values match the given patterns.
static bool RemoveEntries(an<ConfigItemRef> target,
                          const an<ConfigItem>& spec) {
  auto node = **target;
  if (auto list = As<ConfigList>(node)) {
    auto patterns = As<ConfigList>(spec);
    if (!patterns) {
      return false;
    }
    auto filtered = New<ConfigList>();
    bool removed = false;
    for (const auto& element : *list) {
      bool matched = false;
      for (const auto& pattern : *patterns) {
        if (MatchItem(element, pattern)) {
          matched = true;
          break;
        }
      }
      if (matched) {
        removed = true;
      } else {
        filtered->Append(element);
      }
    }
    if (removed) {
      *target = filtered;
    }
    return true;
  }
  if (auto map = As<ConfigMap>(node)) {
    auto patterns = As<ConfigMap>(spec);
    if (!patterns) {
      return false;
    }
    auto copy = New<ConfigMap>(*map);
    bool removed = false;
    for (const auto& entry : *patterns) {
      auto actual_value = copy->Get(entry.first);
      if (actual_value && MatchItem(actual_value, entry.second)) {
        copy->Erase(entry.first);
        removed = true;
      }
    }
    if (removed) {
      *target = copy;
    }
    return true;
  }
  return false;
}

// defined in config_data.cc
an<ConfigItemRef> TypeCheckedCopyOnWrite(an<ConfigItemRef> parent,
                                         const string& key);
an<ConfigItemRef> TraverseCopyOnWrite(an<ConfigItemRef> head,
                                      const string& path);

static bool EditNode(an<ConfigItemRef> head,
                     const string& key,
                     const an<ConfigItem>& value,
                     bool merge_tree,
                     RemoveMode remove_mode) {
  DLOG(INFO) << "edit node: " << key << ", merge_tree: " << merge_tree
             << ", remove_mode: "
             << (remove_mode == RemoveMode::kApply ? "apply" : "ignore");
  auto indexed_append = ParseIndexedAppend(key);
  bool removing = IsRemoving(key);
  bool appending = !removing && IsAppending(key, indexed_append);
  bool merging = !removing && IsMerging(key, value, merge_tree, indexed_append);
  string path = removing
                    ? StripRemoveOperator(key)
                    : StripOperator(key, appending || merging, indexed_append);
  DLOG(INFO) << "removing: " << removing << ", appending: " << appending
             << ", merging: " << merging << ", path: " << path;
  if (removing && remove_mode == RemoveMode::kIgnore) {
    LOG(WARNING) << "ignoring __remove outside post_patch: " << key;
    return true;
  }
  auto find_target_node =
      merge_tree ? &TypeCheckedCopyOnWrite : &TraverseCopyOnWrite;
  auto target = find_target_node(head, path);
  if (!target) {
    // error finding target node; cannot write
    return false;
  }
  if (removing) {
    return RemoveEntries(target, value);
  }
  if ((appending || merging) && **target) {
    DLOG(INFO) << "writer: editing node";
    return !value ||  // no-op
           (appending &&
            (AppendToString(target, As<ConfigValue>(value)) ||
             AppendToList(target, As<ConfigList>(value), indexed_append))) ||
           (merging && MergeTree(target, As<ConfigMap>(value), remove_mode));
  } else {
    DLOG(INFO) << "writer: overwriting node";
    *target = value;
    return true;
  }
}

bool PatchLiteral::Resolve(ConfigCompiler*) {
  DLOG(INFO) << "PatchLiteral::Resolve()";
  bool success = true;
  for (const auto& entry : *patch) {
    const auto& key = entry.first;
    const auto& value = entry.second;
    LOG(INFO) << "patching " << key;
    if (!EditNode(target, key, value, false, RemoveMode::kIgnore)) {
      LOG(ERROR) << "error applying patch to " << key;
      success = false;
    }
  }
  return success;
}

static void InsertByPriority(vector<of<Dependency>>& list,
                             const an<Dependency>& value) {
  auto upper = std::upper_bound(
      list.begin(), list.end(), value,
      [](const an<Dependency>& lhs, const an<Dependency>& rhs) {
        return lhs->priority() < rhs->priority();
      });
  list.insert(upper, value);
}

void ConfigDependencyGraph::Add(an<Dependency> dependency) {
  DLOG(INFO) << "ConfigDependencyGraph::Add(), node_stack.size() = "
             << node_stack.size();
  if (node_stack.empty())
    return;
  const auto& target = node_stack.back();
  dependency->TargetedAt(target);
  auto target_path = ConfigData::JoinPath(key_stack);
  if (auto patch = dynamic_cast<PatchReference*>(dependency.get())) {
    patch->target_path = target_path;
  }
  auto& target_deps = deps[target_path];
  bool target_was_pending = !target_deps.empty();
  InsertByPriority(target_deps, dependency);
  DLOG(INFO) << "target_path = " << target_path
             << ", #deps = " << target_deps.size();
  if (target_was_pending ||     // so was all ancestors
      key_stack.size() == 1) {  // this is the progenitor
    return;
  }
  // The current pending node becomes a prioritized non-blocking dependency of
  // its parent node; spread the pending state to its non-pending ancestors
  auto keys = key_stack;
  for (auto child = node_stack.rbegin(); child != node_stack.rend(); ++child) {
    auto last_key = keys.back();
    keys.pop_back();
    auto parent_path = ConfigData::JoinPath(keys);
    auto& parent_deps = deps[parent_path];
    bool parent_was_pending = !parent_deps.empty();
    // Pending children should be resolved before applying __include or __patch
    InsertByPriority(parent_deps,
                     New<PendingChild>(parent_path + "/" + last_key, *child));
    DLOG(INFO) << "parent_path = " << parent_path
               << ", #deps = " << parent_deps.size();
    if (parent_was_pending ||  // so was all ancestors
        keys.size() == 1) {    // this parent is the progenitor
      return;
    }
  }
}

ConfigCompiler::ConfigCompiler(ResourceResolver* resource_resolver,
                               ConfigCompilerPlugin* plugin)
    : resource_resolver_(resource_resolver),
      plugin_(plugin),
      graph_(new ConfigDependencyGraph) {}

ConfigCompiler::~ConfigCompiler() {}

Reference ConfigCompiler::CreateReference(const string& qualified_path) {
  auto end = qualified_path.find_last_of("?");
  bool optional = end != string::npos;
  auto separator = qualified_path.find_first_of(":");
  string resource_id = resource_resolver_->ToResourceId(
      (separator == string::npos || separator == 0)
          ? graph_->current_resource_id()
          : qualified_path.substr(0, separator));
  string local_path =
      (separator == string::npos)
          ? qualified_path.substr(0, end)
          : qualified_path.substr(separator + 1,
                                  optional ? end - separator - 1 : end);
  return Reference{resource_id, local_path, optional};
}

void ConfigCompiler::AddDependency(an<Dependency> dependency) {
  graph_->Add(dependency);
}

void ConfigCompiler::Push(an<ConfigResource> resource) {
  graph_->Push(resource, resource->resource_id + ":");
}

void ConfigCompiler::Push(an<ConfigList> config_list, size_t index) {
  graph_->Push(New<ConfigListEntryRef>(nullptr, config_list, index),
               ConfigData::FormatListIndex(index));
}

void ConfigCompiler::Push(an<ConfigMap> config_map, const string& key) {
  graph_->Push(New<ConfigMapEntryRef>(nullptr, config_map, key), key);
}

void ConfigCompiler::Pop() {
  graph_->Pop();
}

void ConfigCompiler::EnumerateResources(
    function<void(an<ConfigResource> resource)> process_resource) {
  for (const auto& r : graph_->resources) {
    process_resource(r.second);
  }
}

an<ConfigResource> ConfigCompiler::GetCompiledResource(
    const string& resource_id) const {
  return graph_->resources[resource_id];
}

void ConfigCompiler::RegisterPostPatch(const string& target_path,
                                       an<ConfigMap> patch) {
  graph_->post_patches.push_back(MakePostPatch(target_path, patch));
}

void ConfigCompiler::ApplyPostPatches() {
  if (graph_->post_patches.empty()) {
    return;
  }
  vector<PostPatch> patches;
  patches.swap(graph_->post_patches);
  for (const auto& post_patch : patches) {
    auto resource = GetCompiledResource(post_patch.resource_id);
    if (!resource) {
      LOG(ERROR) << "resource not found for post_patch: "
                 << post_patch.resource_id;
      continue;
    }
    auto target = TraverseCopyOnWrite(resource, post_patch.local_path);
    if (!target) {
      LOG(ERROR) << "failed to find target for post_patch: "
                 << post_patch.resource_id << ":" << post_patch.local_path;
      continue;
    }
    for (const auto& entry : *post_patch.patch) {
      if (!EditNode(target, entry.first, entry.second, false,
                    RemoveMode::kApply)) {
        LOG(ERROR) << "error applying post_patch to " << entry.first;
      }
    }
  }
}

an<ConfigResource> ConfigCompiler::Compile(const string& file_name) {
  auto resource_id = resource_resolver_->ToResourceId(file_name);
  auto resource = New<ConfigResource>(resource_id, New<ConfigData>());
  graph_->resources[resource_id] = resource;
  Push(resource);
  resource->loaded = resource->data->LoadFromFile(
      resource_resolver_->ResolvePath(resource_id), this);
  Pop();
  if (plugin_)
    plugin_->ReviewCompileOutput(this, resource);
  return resource;
}

static bool ResolveBlockingDependencies(ConfigCompiler* compiler,
                                        const string& path) {
  if (!compiler->blocking(path)) {
    return true;
  }
  DLOG(INFO) << "blocking node: " << path;
  if (compiler->ResolveDependencies(path)) {
    DLOG(INFO) << "resolved blocking node:" << path;
    return true;
  }
  return false;
}

static an<ConfigItem> GetResolvedItem(ConfigCompiler* compiler,
                                      an<ConfigResource> resource,
                                      const string& path) {
  DLOG(INFO) << "GetResolvedItem(" << resource->resource_id << ":" << path
             << ")";
  string node_path = resource->resource_id + ":";
  an<ConfigItemRef> node = resource;
  if (path.empty() || path == "/") {
    return compiler->ResolveDependencies(node_path) ? **node : nullptr;
  }
  vector<string> keys = ConfigData::SplitPath(path);
  for (const auto& key : keys) {
    if (!ResolveBlockingDependencies(compiler, node_path)) {
      LOG(WARNING) << "accessing blocking node with unresolved dependencies: "
                   << node_path;
      // CAVEAT: continuing accessing subtree with this failure may result in
      // referencing outdated data - sometimes an expected behavior.
      // relaxing this requires checking for circular dependencies.
      // return nullptr;
    }
    an<ConfigItem> item = **node;
    if (Is<ConfigList>(item)) {
      if (ConfigData::IsListItemReference(key)) {
        size_t index = ConfigData::ResolveListIndex(item, key, true);
        (node_path += "/") += ConfigData::FormatListIndex(index);
        node = New<ConfigListEntryRef>(nullptr, As<ConfigList>(item), index);
      } else {
        node.reset();
      }
    } else if (Is<ConfigMap>(item)) {
      DLOG(INFO) << "advance with key: " << key;
      (node_path += "/") += key;
      node = New<ConfigMapEntryRef>(nullptr, As<ConfigMap>(item), key);
    } else {
      node.reset();
    }
    if (!node) {
      LOG(WARNING) << "inaccessible node: " << node_path << "/" << key;
      return nullptr;
    }
  }
  return compiler->ResolveDependencies(node_path) ? **node : nullptr;
}

bool ConfigCompiler::blocking(const string& full_path) const {
  auto found = graph_->deps.find(full_path);
  return found != graph_->deps.end() && !found->second.empty() &&
         found->second.back()->blocking();
}

bool ConfigCompiler::pending(const string& full_path) const {
  return !resolved(full_path);
}

bool ConfigCompiler::resolved(const string& full_path) const {
  auto found = graph_->deps.find(full_path);
  return found == graph_->deps.end() || found->second.empty();
}

vector<of<Dependency>> ConfigCompiler::GetDependencies(const string& path) {
  auto found = graph_->deps.find(path);
  return found == graph_->deps.end() ? vector<of<Dependency>>() : found->second;
}

static an<ConfigItem> ResolveReference(ConfigCompiler* compiler,
                                       const Reference& reference) {
  auto resource = compiler->GetCompiledResource(reference.resource_id);
  if (!resource) {
    DLOG(INFO) << "resource not loaded, compiling: " << reference.resource_id;
    resource = compiler->Compile(reference.resource_id);
    if (!resource->loaded) {
      if (reference.optional) {
        LOG(INFO) << "optional resource not loaded: " << reference.resource_id;
      } else {
        LOG(ERROR) << "resource could not be loaded: " << reference.resource_id;
      }
      return nullptr;
    }
  }
  return GetResolvedItem(compiler, resource, reference.local_path);
}

// Includes contents of nodes at specified paths.
// __include: path/to/local/node
// __include: filename[.yaml]:/path/to/external/node
static bool ParseInclude(ConfigCompiler* compiler, const an<ConfigItem>& item) {
  if (Is<ConfigValue>(item)) {
    auto path = As<ConfigValue>(item)->str();
    DLOG(INFO) << "ParseInclude(" << path << ")";
    compiler->AddDependency(
        New<IncludeReference>(compiler->CreateReference(path)));
    return true;
  }
  return false;
}

// Applies `parser` to every list element if `item` is a list.
// __patch: [ first/patch, filename:/second/patch ]
// __patch: [{list/@next: 1}, {list/@next: 2}]
static bool ParseList(bool (*parser)(ConfigCompiler*, const an<ConfigItem>&),
                      ConfigCompiler* compiler,
                      const an<ConfigItem>& item) {
  if (Is<ConfigList>(item)) {
    for (auto list_item : *As<ConfigList>(item)) {
      if (!parser(compiler, list_item)) {
        return false;
      }
    }
    return true;
  }
  // not a list
  return parser(compiler, item);
}

// Modifies subnodes or list elements at specified paths.
// __patch: path/to/node
// __patch: filename[.yaml]:/path/to/node
// __patch: { key/alpha: value, key/beta: value }
static bool ParsePatch(ConfigCompiler* compiler, const an<ConfigItem>& item) {
  if (Is<ConfigValue>(item)) {
    auto path = As<ConfigValue>(item)->str();
    DLOG(INFO) << "ParsePatch(" << path << ")";
    compiler->AddDependency(
        New<PatchReference>(compiler->CreateReference(path)));
    return true;
  }
  if (Is<ConfigMap>(item)) {
    DLOG(INFO) << "ParsePatch(<literal>)";
    compiler->AddDependency(New<PatchLiteral>(As<ConfigMap>(item)));
    return true;
  }
  return false;
}

static bool IsPostPatchContext(const ConfigDependencyGraph& graph) {
  const auto& keys = graph.key_stack;
  // The post_patch path is a prefix for all nested items in its list.
  return keys.size() > 1 && keys[1] == "post_patch" &&
         boost::ends_with(keys.front(), ".custom:");
}

bool ConfigCompiler::SkipDirective(const string& key) const {
  if (key == PATCH_DIRECTIVE && IsPostPatchContext(*graph_)) {
    LOG(WARNING) << "ignoring __patch inside post_patch; use another list item";
    return true;
  }
  return false;
}

bool ConfigCompiler::Parse(const string& key, const an<ConfigItem>& item) {
  DLOG(INFO) << "ConfigCompiler::Parse(" << key << ")";
  if (SkipDirective(key)) {
    return true;
  }
  if (key == INCLUDE_DIRECTIVE) {
    return ParseInclude(this, item);
  }
  if (key == PATCH_DIRECTIVE) {
    return ParseList(ParsePatch, this, item);
  }
  return false;
}

bool ConfigCompiler::Link(an<ConfigResource> target) {
  DLOG(INFO) << "Link(" << target->resource_id << ")";
  auto found = graph_->resources.find(target->resource_id);
  if (found == graph_->resources.end()) {
    LOG(ERROR) << "resource not found: " << target->resource_id;
    return false;
  }
  return ResolveDependencies(found->first + ":") &&
         (plugin_ ? plugin_->ReviewLinkOutput(this, target) : true);
}

static bool HasCircularDependencies(ConfigDependencyGraph* graph,
                                    const string& path) {
  for (const auto& x : graph->resolve_chain) {
    if (boost::starts_with(x, path) &&
        (x.length() == path.length() || x[path.length()] == '/'))
      return true;
  }
  return false;
}

bool ConfigCompiler::ResolveDependencies(const string& path) {
  DLOG(INFO) << "ResolveDependencies(" << path << ")";
  auto found = graph_->deps.find(path);
  if (found == graph_->deps.end()) {
    return true;
  }
  if (HasCircularDependencies(graph_.get(), path)) {
    LOG(WARNING) << "circular dependencies detected in " << path;
    return false;
  }
  graph_->resolve_chain.push_back(path);
  auto& deps = found->second;
  for (auto iter = deps.begin(); iter != deps.end();) {
    if (!(*iter)->Resolve(this)) {
      LOG(ERROR) << "unresolved dependency: " << **iter;
      return false;
    }
    LOG(INFO) << "resolved: " << **iter;
    iter = deps.erase(iter);
  }
  graph_->resolve_chain.pop_back();
  DLOG(INFO) << "all dependencies resolved.";
  return true;
}

}  // namespace rime
