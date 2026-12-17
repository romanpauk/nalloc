//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

// A translation unit for the compiler workload that is heavy on templates:
// recursive variadic instantiation, constexpr evaluation, std::variant visits,
// tuples and the algorithms over many element types, compiled with
// optimization, so the compiler builds and folds many large trees.
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <numeric>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

template <std::size_t N> struct Fib {
  static constexpr unsigned long long value = Fib<N - 1>::value + Fib<N - 2>::value;
};
template <> struct Fib<0> { static constexpr unsigned long long value = 0; };
template <> struct Fib<1> { static constexpr unsigned long long value = 1; };

template <class... Ts> struct TypeList {};
template <class L, class T> struct Push;
template <class... Ts, class T> struct Push<TypeList<Ts...>, T> {
  using type = TypeList<Ts..., T>;
};
template <std::size_t N, class L = TypeList<>> struct Build {
  using type = typename Build<N - 1, typename Push<L, std::array<int, N>>::type>::type;
};
template <class L> struct Build<0, L> { using type = L; };

template <class L> struct ToTuple;
template <class... Ts> struct ToTuple<TypeList<Ts...>> {
  using type = std::tuple<Ts...>;
};

template <class T> constexpr T power(T base, unsigned n) {
  return n == 0 ? T(1) : base * power(base, n - 1);
}

template <std::size_t... Is> constexpr auto table(std::index_sequence<Is...>) {
  return std::array<unsigned long long, sizeof...(Is)>{
      (Fib<Is % 40>::value + power<unsigned long long>(Is % 7, 5))...};
}

template <class T, std::size_t I> struct Tagged {
  T value;
  static constexpr std::size_t index = I;
};

template <class T, std::size_t... Is>
auto make_variant_vector(std::index_sequence<Is...>) {
  using V = std::variant<Tagged<T, Is>...>;
  std::vector<V> out;
  (out.push_back(V(std::in_place_index<Is>, Tagged<T, Is>{T(Is)})), ...);
  return out;
}

template <class T, std::size_t N> T fold_variants() {
  auto items = make_variant_vector<T>(std::make_index_sequence<N>{});
  T sum{};
  for (auto &item : items) {
    sum += std::visit([](auto &tagged) { return T(tagged.value + tagged.index); },
                      item);
  }
  return sum;
}

template <class... Ts> auto apply_all(const std::tuple<Ts...> &t) {
  return std::apply([](const auto &...xs) { return (std::size(xs) + ...); }, t);
}

template <class T, std::size_t N> struct Pipeline {
  static T run(std::vector<T> data) {
    std::sort(data.begin(), data.end());
    std::vector<T> out(data.size());
    std::partial_sum(data.begin(), data.end(), out.begin());
    std::map<T, std::size_t> counts;
    for (auto &x : out) {
      ++counts[T(static_cast<long>(x) % static_cast<long>(N + 1))];
    }
    T best{};
    for (auto &[k, v] : counts) {
      best = std::max<T>(best, T(k + v));
    }
    return best + Pipeline<T, N - 1>::run(std::move(data));
  }
};
template <class T> struct Pipeline<T, 0> {
  static T run(std::vector<T> data) {
    return std::accumulate(data.begin(), data.end(), T{});
  }
};

template <class... Ts> auto sum_folds() {
  return (fold_variants<Ts, 40>() + ...);
}

constexpr auto big_table = table(std::make_index_sequence<200>{});

int entry(int argc) {
  using List = Build<40>::type;
  typename ToTuple<List>::type tuple{};
  auto a = apply_all(tuple);
  auto b = sum_folds<int, long, long long, unsigned, float, double, short>();
  std::vector<int> v(argc + 100, 3);
  std::vector<long> w(argc + 100, 5);
  std::vector<double> x(argc + 100, 1.5);
  auto c = Pipeline<int, 24>::run(v) + Pipeline<long, 24>::run(w) +
           static_cast<long>(Pipeline<double, 24>::run(x));
  return static_cast<int>(a + b + c + big_table[argc % 200] + Fib<45>::value);
}
