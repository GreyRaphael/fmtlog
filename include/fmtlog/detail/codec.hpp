#pragma once

#include "fmtlog/config.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace fmtlog::detail {

template <typename T>
concept NamedArg = fmt::detail::is_named_arg<std::remove_cvref_t<T>>::value;

template <typename T>
struct UnNamedHelper
{
  using type = std::remove_cvref_t<T>;
};

template <NamedArg T>
struct UnNamedHelper<T>
{
  using type = std::remove_cvref_t<decltype(std::declval<std::remove_cvref_t<T>>().value)>;
};

template <typename T>
using UnNamedType = typename UnNamedHelper<T>::type;

template <typename T>
struct SmartPtrPointee
{
  static constexpr bool value = false;
  using type = void;
};

template <typename T>
struct SmartPtrPointee<std::shared_ptr<T>>
{
  static constexpr bool value = true;
  using type = T;
};

template <typename T, typename D>
struct SmartPtrPointee<std::unique_ptr<T, D>>
{
  static constexpr bool value = true;
  using type = T;
};

template <typename T>
concept CStringArg =
  std::same_as<std::decay_t<UnNamedType<T>>, char*> ||
  std::same_as<std::decay_t<UnNamedType<T>>, const char*>;

template <typename T>
concept VoidPtrArg =
  std::same_as<std::decay_t<UnNamedType<T>>, void*> ||
  std::same_as<std::decay_t<UnNamedType<T>>, const void*> ||
  std::same_as<std::decay_t<UnNamedType<T>>, std::nullptr_t>;

template <typename T>
concept StringLikeArg =
  !CStringArg<T> &&
  !VoidPtrArg<T> &&
  (fmt::detail::mapped_type_constant<UnNamedType<T>, char>::value == fmt::detail::type::string_type);

template <typename T>
concept SmartPtrArg = SmartPtrPointee<UnNamedType<T>>::value;

template <typename T>
concept ObjectPtrArg =
  std::is_pointer_v<UnNamedType<T>> &&
  !CStringArg<T> &&
  !VoidPtrArg<T> &&
  !std::is_function_v<std::remove_pointer_t<UnNamedType<T>>>;

template <typename T>
concept DerefPtrArg = SmartPtrArg<T> || ObjectPtrArg<T>;

template <typename T>
struct NullableRef
{
  const T* ptr;
};

template <DerefPtrArg T>
struct PointeeHelper;

template <SmartPtrArg T>
struct PointeeHelper<T>
{
  using type = typename SmartPtrPointee<UnNamedType<T>>::type;
};

template <ObjectPtrArg T>
struct PointeeHelper<T>
{
  using type = std::remove_pointer_t<UnNamedType<T>>;
};

template <typename T>
struct FormatArgTypeImpl
{
  using type = UnNamedType<T>;
};

template <CStringArg T>
  requires (!NamedArg<T>)
struct FormatArgTypeImpl<T>
{
  using type = const char*;
};

template <VoidPtrArg T>
  requires (!NamedArg<T>)
struct FormatArgTypeImpl<T>
{
  using type = const void*;
};

template <StringLikeArg T>
  requires (!NamedArg<T>)
struct FormatArgTypeImpl<T>
{
  using type = fmt::string_view;
};

template <DerefPtrArg T>
  requires (!NamedArg<T>)
struct FormatArgTypeImpl<T>
{
  using type = NullableRef<typename PointeeHelper<T>::type>;
};

template <typename Inner, typename Char>
struct FormatArgTypeImpl<fmt::detail::named_arg<Inner, Char>>
{
  using type =
    fmt::detail::named_arg<typename FormatArgTypeImpl<std::remove_cvref_t<Inner>>::type, Char>;
};

#if FMT_USE_NONTYPE_TEMPLATE_ARGS
template <typename Inner, typename Char, std::size_t N, fmt::detail::fixed_string<Char, N> Str>
struct FormatArgTypeImpl<fmt::detail::static_named_arg<Inner, Char, N, Str>>
{
  using type = fmt::detail::static_named_arg<
    typename FormatArgTypeImpl<std::remove_cvref_t<Inner>>::type, Char, N, Str>;
};
#endif

template <typename T>
using FormatArgType = typename FormatArgTypeImpl<std::remove_cvref_t<T>>::type;

template <typename T>
consteval bool need_call_dtor() noexcept {
  using Raw = UnNamedType<T>;
  if constexpr (CStringArg<Raw> || StringLikeArg<Raw> || VoidPtrArg<Raw>) {
    return false;
  }
  else {
    return !std::is_trivially_destructible_v<Raw>;
  }
}

template <typename T>
consteval bool is_trivially_serialized() noexcept {
  using Raw = UnNamedType<T>;
  return std::is_trivially_copyable_v<Raw>;
}

template <std::size_t Align>
FMTLOG_ALWAYS_INLINE char* align_ptr_mut(char* p) noexcept {
  if constexpr (Align <= 1) {
    return p;
  }
  else {
    auto addr = reinterpret_cast<std::uintptr_t>(p);
    addr = (addr + Align - 1) & ~(Align - 1);
    return reinterpret_cast<char*>(addr);
  }
}

template <std::size_t Align>
FMTLOG_ALWAYS_INLINE const char* align_ptr_const(const char* p) noexcept {
  if constexpr (Align <= 1) {
    return p;
  }
  else {
    auto addr = reinterpret_cast<std::uintptr_t>(p);
    addr = (addr + Align - 1) & ~(Align - 1);
    return reinterpret_cast<const char*>(addr);
  }
}

inline constexpr uint32_t kNullCStringLen = (std::numeric_limits<uint32_t>::max)();

template <typename Arg>
FMTLOG_ALWAYS_INLINE const auto& unwrap_arg(const Arg& arg) noexcept {
  if constexpr (NamedArg<Arg>) {
    return arg.value;
  }
  else {
    return arg;
  }
}

template <typename Arg>
FMTLOG_ALWAYS_INLINE decltype(auto) forward_unwrapped(Arg&& arg) noexcept {
  if constexpr (NamedArg<Arg>) {
    return arg.value;
  }
  else {
    return std::forward<Arg>(arg);
  }
}

template <std::size_t CstringIdx>
FMTLOG_ALWAYS_INLINE std::size_t measure_args(std::size_t*) noexcept {
  return 0;
}

template <std::size_t CstringIdx, typename Arg, typename... Args>
FMTLOG_ALWAYS_INLINE std::size_t measure_args(std::size_t* cstring_sizes, const Arg& arg,
                                              const Args&... args) noexcept {
  using Raw = UnNamedType<Arg>;
  const auto& val = unwrap_arg(arg);
  if constexpr (CStringArg<Raw>) {
    std::size_t len = 0;
    if constexpr (std::is_pointer_v<Raw>) {
      len = (val == nullptr) ? kNullCStringLen : std::strlen(val);
    }
    else {
      len = std::strlen(val);
    }
    cstring_sizes[CstringIdx] = len;
    std::size_t payload = (len == kNullCStringLen) ? 0 : len;
    return sizeof(uint32_t) + payload + measure_args<CstringIdx + 1>(cstring_sizes, args...);
  }
  else if constexpr (StringLikeArg<Raw>) {
    fmt::string_view sv = fmt::detail::to_string_view(val);
    return sizeof(uint32_t) + sv.size() + measure_args<CstringIdx>(cstring_sizes, args...);
  }
  else if constexpr (VoidPtrArg<Raw>) {
    return sizeof(const void*) + measure_args<CstringIdx>(cstring_sizes, args...);
  }
  else if constexpr (std::is_trivially_copyable_v<Raw>) {
    return sizeof(Raw) + measure_args<CstringIdx>(cstring_sizes, args...);
  }
  else {
    constexpr std::size_t pad = (alignof(Raw) > 1) ? (alignof(Raw) - 1) : 0;
    return pad + sizeof(Raw) + measure_args<CstringIdx>(cstring_sizes, args...);
  }
}

template <typename T>
struct DestroyGuard
{
  T* ptr{nullptr};
  DestroyGuard() = default;
  explicit DestroyGuard(T* p) noexcept : ptr(p) {}
  DestroyGuard(const DestroyGuard&) = delete;
  DestroyGuard& operator=(const DestroyGuard&) = delete;
  ~DestroyGuard() noexcept {
    if (ptr != nullptr) {
      std::destroy_at(ptr);
    }
  }
};

template <std::size_t CstringIdx>
FMTLOG_ALWAYS_INLINE char* encode_args(const std::size_t*, char* out) noexcept {
  return out;
}

template <std::size_t CstringIdx, typename Arg, typename... Args>
FMTLOG_ALWAYS_INLINE char* encode_args(const std::size_t* cstring_sizes, char* out, Arg&& arg,
                                       Args&&... args) {
  using Raw = UnNamedType<Arg>;
  if constexpr (CStringArg<Raw>) {
    const char* s = unwrap_arg(arg);
    std::size_t len = cstring_sizes[CstringIdx];
    auto ulen = static_cast<uint32_t>(len);
    std::memcpy(out, &ulen, sizeof(uint32_t));
    out += sizeof(uint32_t);
    if (len != kNullCStringLen && len > 0) {
      std::memcpy(out, s, len);
      out += len;
    }
    return encode_args<CstringIdx + 1>(cstring_sizes, out, std::forward<Args>(args)...);
  }
  else if constexpr (StringLikeArg<Raw>) {
    fmt::string_view sv = fmt::detail::to_string_view(unwrap_arg(arg));
    auto ulen = static_cast<uint32_t>(sv.size());
    std::memcpy(out, &ulen, sizeof(uint32_t));
    out += sizeof(uint32_t);
    if (ulen > 0) {
      std::memcpy(out, sv.data(), ulen);
      out += ulen;
    }
    return encode_args<CstringIdx>(cstring_sizes, out, std::forward<Args>(args)...);
  }
  else if constexpr (VoidPtrArg<Raw>) {
    const void* ptr = static_cast<const void*>(unwrap_arg(arg));
    std::memcpy(out, &ptr, sizeof(const void*));
    return encode_args<CstringIdx>(cstring_sizes, out + sizeof(const void*),
                                   std::forward<Args>(args)...);
  }
  else if constexpr (std::is_trivially_copyable_v<Raw>) {
    const Raw& val = unwrap_arg(arg);
    std::memcpy(out, &val, sizeof(Raw));
    return encode_args<CstringIdx>(cstring_sizes, out + sizeof(Raw), std::forward<Args>(args)...);
  }
  else {
    char* aligned = align_ptr_mut<alignof(Raw)>(out);
    Raw* obj = std::construct_at(reinterpret_cast<Raw*>(aligned),
                                 forward_unwrapped(std::forward<Arg>(arg)));
    // If any subsequent argument throws during encoding, destroy obj cleanly.
    if constexpr (sizeof...(Args) > 0 &&
                  (!std::is_nothrow_constructible_v<
                     UnNamedType<Args>, decltype(forward_unwrapped(std::declval<Args>()))> ||
                   ...)) {
      DestroyGuard<Raw> guard(obj);
      char* ret =
        encode_args<CstringIdx>(cstring_sizes, aligned + sizeof(Raw), std::forward<Args>(args)...);
      guard.ptr = nullptr;
      return ret;
    }
    else {
      return encode_args<CstringIdx>(cstring_sizes, aligned + sizeof(Raw),
                                     std::forward<Args>(args)...);
    }
  }
}

using MemoryBuffer = fmt::basic_memory_buffer<char, 10000>;

template <typename... Args>
consteval bool has_named_args() noexcept {
  return (NamedArg<Args> || ...);
}

inline const char* format_to_plain_text(fmt::string_view fmt_str, const char* data,
                                          MemoryBuffer& out) {
  out.append(fmt_str.data(), fmt_str.data() + fmt_str.size());
  return data;
}

#if FMTLOG_ENABLE_COMPILE
template <typename CompiledStr>
struct CompiledFormatterFinish
{
  template <typename... DecodedArgs>
  FMTLOG_ALWAYS_INLINE void operator()(MemoryBuffer& out, DecodedArgs&... decoded) const {
    constexpr auto compiled = fmt::detail::compile<DecodedArgs...>(CompiledStr());
    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(compiled)>,
                                 fmt::detail::unknown_format>) {
      constexpr fmt::string_view sv = static_cast<fmt::string_view>(CompiledStr());
      fmt::vformat_to(fmt::appender(out), sv, fmt::make_format_args(decoded...));
    }
    else {
      fmt::format_to(fmt::appender(out), compiled, decoded...);
    }
  }
};
#endif

template <bool IsCompiled, typename CompiledOrVoid, typename Arg, typename... RestArgs,
          typename... DecodedArgs>
const char* decode_and_format_step(const char* in, MemoryBuffer& out, fmt::string_view fmt_str,
                                   DecodedArgs&... decoded) {
  auto forward_step = [&](const char* next_in, auto& val) -> const char* {
    if constexpr (sizeof...(RestArgs) == 0) {
      if constexpr (IsCompiled) {
#if FMTLOG_ENABLE_COMPILE
        CompiledFormatterFinish<CompiledOrVoid>{}(out, decoded..., val);
#endif
      }
      else {
        fmt::vformat_to(fmt::appender(out), fmt_str, fmt::make_format_args(decoded..., val));
      }
      return next_in;
    }
    else {
      return decode_and_format_step<IsCompiled, CompiledOrVoid, RestArgs...>(
        next_in, out, fmt_str, decoded..., val);
    }
  };

  using Raw = UnNamedType<Arg>;
  if constexpr (CStringArg<Raw>) {
    uint32_t ulen = 0;
    std::memcpy(&ulen, in, sizeof(uint32_t));
    in += sizeof(uint32_t);
    if (ulen == kNullCStringLen) {
      fmt::string_view val("(null)");
      return forward_step(in, val);
    }
    fmt::string_view val(in, ulen);
    return forward_step(in + ulen, val);
  }
  else if constexpr (StringLikeArg<Raw>) {
    uint32_t ulen = 0;
    std::memcpy(&ulen, in, sizeof(uint32_t));
    in += sizeof(uint32_t);
    fmt::string_view val(in, ulen);
    return forward_step(in + ulen, val);
  }
  else if constexpr (VoidPtrArg<Raw>) {
    const void* val = nullptr;
    std::memcpy(&val, in, sizeof(const void*));
    return forward_step(in + sizeof(const void*), val);
  }
  else if constexpr (std::is_trivially_copyable_v<Raw>) {
    Raw val;
    std::memcpy(&val, in, sizeof(Raw));
    if constexpr (ObjectPtrArg<Raw>) {
      NullableRef<std::remove_pointer_t<Raw>> ref{val};
      return forward_step(in + sizeof(Raw), ref);
    }
    else {
      return forward_step(in + sizeof(Raw), val);
    }
  }
  else {
    const char* aligned = align_ptr_const<alignof(Raw)>(in);
    auto* obj = const_cast<Raw*>(reinterpret_cast<const Raw*>(aligned));
    DestroyGuard<Raw> guard(need_call_dtor<Raw>() ? obj : nullptr);
    const char* next = aligned + sizeof(Raw);
    if constexpr (SmartPtrArg<Raw>) {
      NullableRef<typename SmartPtrPointee<Raw>::type> ref{obj->get()};
      return forward_step(next, ref);
    }
    else {
      return forward_step(next, *obj);
    }
  }
}

template <typename... Args>
const char* format_to_buffer(fmt::string_view fmt_str, const char* data, MemoryBuffer& out) {
  if constexpr (sizeof...(Args) == 0) {
    fmt::vformat_to(fmt::appender(out), fmt_str, fmt::make_format_args());
    return data;
  }
  else {
    return decode_and_format_step<false, void, Args...>(data, out, fmt_str);
  }
}

#if FMTLOG_ENABLE_COMPILE
template <typename CompiledStr, typename... Args>
const char* format_to_buffer_compiled(fmt::string_view, const char* data, MemoryBuffer& out) {
  if constexpr (sizeof...(Args) == 0) {
    CompiledFormatterFinish<CompiledStr>{}(out);
    return data;
  }
  else {
    return decode_and_format_step<true, CompiledStr, Args...>(data, out, fmt::string_view{});
  }
}
#endif

template <std::size_t Idx, std::size_t NamedIdx>
constexpr void collect_named_args(fmt::detail::named_arg_info<char>*) noexcept {}

template <std::size_t Idx, std::size_t NamedIdx, typename Arg, typename... Args>
constexpr void collect_named_args(fmt::detail::named_arg_info<char>* store, const Arg& arg,
                                  const Args&... args) noexcept {
  if constexpr (NamedArg<Arg>) {
    store[NamedIdx] = {arg.name, static_cast<int>(Idx)};
    collect_named_args<Idx + 1, NamedIdx + 1>(store, args...);
  }
  else {
    collect_named_args<Idx + 1, NamedIdx>(store, args...);
  }
}

template <typename... Args>
std::string unname_format(fmt::string_view in, const Args&... args) {
  constexpr std::size_t kNumNamed = fmt::detail::count<(NamedArg<Args>)...>();
  if constexpr (kNumNamed == 0) {
    return std::string(in.data(), in.size());
  }
  else {
    fmt::detail::named_arg_info<char> named_args[kNumNamed]{};
    collect_named_args<0, 0>(named_args, args...);

    std::string out;
    out.reserve(in.size() + kNumNamed * 4);

    const char* data = in.data();
    const std::size_t n = in.size();
    std::size_t i = 0;

    while (i < n) {
      char c = data[i];
      if (c == '}') {
        out.push_back('}');
        if (i + 1 < n && data[i + 1] == '}') {
          out.push_back('}');
          i += 2;
        }
        else {
          ++i;
        }
        continue;
      }
      if (c != '{') {
        out.push_back(c);
        ++i;
        continue;
      }
      // Handle '{'
      if (i + 1 >= n) {
        fmt::report_error("invalid format string");
      }
      if (data[i + 1] == '{') {
        out.append("{{");
        i += 2;
        continue;
      }
      out.push_back('{');
      ++i;
      if (fmt::detail::is_name_start(data[i])) {
        std::size_t start = i;
        while (i < n && (fmt::detail::is_name_start(data[i]) ||
                         ('0' <= data[i] && data[i] <= '9'))) {
          ++i;
        }
        fmt::string_view name(data + start, i - start);
        int id = -1;
        for (std::size_t k = 0; k < kNumNamed; ++k) {
          if (named_args[k].name == name) {
            id = named_args[k].id;
            break;
          }
        }
        if (id < 0) {
          fmt::report_error("argument not found");
        }
        fmt::format_to(std::back_inserter(out), "{}", id);
      }
    }
    return out;
  }
}

template <typename... Args>
constexpr bool can_encode_nothrow() noexcept {
  return ((CStringArg<Args> || StringLikeArg<Args> || VoidPtrArg<Args> ||
           std::is_trivially_copyable_v<UnNamedType<Args>> ||
           std::is_nothrow_constructible_v<
             UnNamedType<Args>, decltype(forward_unwrapped(std::declval<Args>()))>) &&
          ...);
}

} // namespace fmtlog::detail

namespace fmt {

template <typename T>
struct formatter<fmtlog::detail::NullableRef<T>, char>
{
  using BaseType =
    std::conditional_t<std::is_array_v<T>, std::decay_t<const T>, std::remove_cv_t<T>>;
  formatter<BaseType, char> underlying_;

  constexpr auto parse(format_parse_context& ctx) { return underlying_.parse(ctx); }

  template <typename FormatContext>
  auto format(const fmtlog::detail::NullableRef<T>& ref, FormatContext& ctx) const {
    if (ref.ptr == nullptr) {
      return fmt::format_to(ctx.out(), "(null)");
    }
    return underlying_.format(*ref.ptr, ctx);
  }
};

} // namespace fmt
