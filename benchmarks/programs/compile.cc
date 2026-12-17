//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

// A translation unit for the compiler workload: the standard headers and a few
// templates instantiated over several types, compiled with optimization.
#include <algorithm>
#include <map>
#include <memory>
#include <numeric>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

template <class K, class V> struct Table {
  std::map<K, std::vector<V>> rows;
  std::unordered_map<K, std::set<V>> index;
  void add(const K &key, const V &value) {
    rows[key].push_back(value);
    index[key].insert(value);
  }
  std::vector<V> sorted(const K &key) const {
    auto found = rows.find(key);
    if (found == rows.end()) {
      return {};
    }
    std::vector<V> out = found->second;
    std::sort(out.begin(), out.end());
    return out;
  }
};

using Value = std::variant<long, double, std::string>;

std::string render(const Value &value) {
  return std::visit(
      [](const auto &v) {
        std::ostringstream stream;
        stream << v;
        return stream.str();
      },
      value);
}

template <class T> T total(const Table<std::string, T> &table) {
  T sum{};
  for (const auto &[key, values] : table.rows) {
    sum = std::accumulate(values.begin(), values.end(), sum);
  }
  return sum;
}

std::vector<std::string> words(const std::string &text) {
  static const std::regex word("[A-Za-z]+");
  std::vector<std::string> out;
  for (auto it = std::sregex_iterator(text.begin(), text.end(), word);
       it != std::sregex_iterator(); ++it) {
    out.push_back(it->str());
  }
  return out;
}

long run(const std::string &text) {
  Table<std::string, long> longs;
  Table<std::string, double> doubles;
  Table<std::string, std::string> strings;
  auto list = words(text);
  for (size_t i = 0; i < list.size(); ++i) {
    longs.add(list[i], static_cast<long>(i));
    doubles.add(list[i], static_cast<double>(i) / 3);
    strings.add(list[i], render(Value(static_cast<long>(i))));
  }
  auto shared = std::make_shared<Table<std::string, long>>(longs);
  return total(longs) + static_cast<long>(total(doubles)) +
         static_cast<long>(strings.sorted(list.empty() ? "" : list[0]).size()) +
         static_cast<long>(shared->rows.size());
}
