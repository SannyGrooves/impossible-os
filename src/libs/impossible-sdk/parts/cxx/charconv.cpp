// Floating-point std::to_chars (via pinned LLVM Ryu header) and std::__from_chars_floating_point
// (exact IEEE 754 round-to-nearest-even in O(1) stack space, zero malloc, zero errno mutation)
// for ImpossibleCxx (D09 T01 §5).
// Note: long double to_chars follows upstream LLVM 23.1.2 libcxx/src/charconv.cpp, which narrows
// long double to double before invoking _Floating_to_chars.
#include <charconv>
#include <cstdint>
#include <cstring>

#include "include/to_chars_floating_point.h"

_LIBCPP_BEGIN_NAMESPACE_STD
_LIBCPP_BEGIN_EXPLICIT_ABI_ANNOTATIONS

to_chars_result to_chars(char* __first, char* __last, float __value) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Plain>(__first, __last, __value, chars_format{}, 0);
}

to_chars_result to_chars(char* __first, char* __last, double __value) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Plain>(__first, __last, __value, chars_format{}, 0);
}

to_chars_result to_chars(char* __first, char* __last, long double __value) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Plain>(
      __first, __last, static_cast<double>(__value), chars_format{}, 0);
}

to_chars_result to_chars(char* __first, char* __last, float __value, chars_format __fmt) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Format_only>(__first, __last, __value, __fmt, 0);
}

to_chars_result to_chars(char* __first, char* __last, double __value, chars_format __fmt) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Format_only>(__first, __last, __value, __fmt, 0);
}

to_chars_result to_chars(char* __first, char* __last, long double __value, chars_format __fmt) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Format_only>(
      __first, __last, static_cast<double>(__value), __fmt, 0);
}

to_chars_result to_chars(char* __first, char* __last, float __value, chars_format __fmt, int __precision) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Format_precision>(__first, __last, __value, __fmt, __precision);
}

to_chars_result to_chars(char* __first, char* __last, double __value, chars_format __fmt, int __precision) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Format_precision>(__first, __last, __value, __fmt, __precision);
}

to_chars_result to_chars(char* __first, char* __last, long double __value, chars_format __fmt, int __precision) {
  return _Floating_to_chars<_Floating_to_chars_overload::_Format_precision>(
      __first, __last, static_cast<double>(__value), __fmt, __precision);
}

namespace {

inline bool __im_is_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline int __im_hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline char __im_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool __im_ci_prefix(const char* p, const char* last, const char* lit, size_t n) {
  if (static_cast<size_t>(last - p) < n) return false;
  for (size_t i = 0; i < n; ++i) {
    if (__im_lower(p[i]) != lit[i]) return false;
  }
  return true;
}

inline int64_t __im_sat_add(int64_t a, int64_t b) {
  constexpr int64_t kLim = 1000000000000000LL;
  if (b > 0 && a > kLim - b) return kLim;
  if (b < 0 && a < -kLim - b) return -kLim;
  int64_t s = a + b;
  if (s > kLim) return kLim;
  if (s < -kLim) return -kLim;
  return s;
}

template <class _Fp>
struct __im_fp_traits;

template <>
struct __im_fp_traits<float> {
  static constexpr int kPrec = 24;
  static constexpr int kMinExp = -126;
  static constexpr int kMaxExp = 127;
  static constexpr int kBias = 127;
  static constexpr int64_t kMinDecExp = -47;
  static constexpr int64_t kMaxDecExp = 40;
  static float make(bool neg, int exp_biased, uint64_t mant) {
    uint32_t bits = (neg ? (1u << 31) : 0u) | (static_cast<uint32_t>(exp_biased) << 23) |
                    (static_cast<uint32_t>(mant) & 0x7FFFFFu);
    float f = 0.0f;
    ::memcpy(&f, &bits, sizeof(f));
    return f;
  }
  static float inf(bool neg) { return make(neg, 0xFF, 0); }
  static float zero(bool neg) { return make(neg, 0, 0); }
};

template <>
struct __im_fp_traits<double> {
  static constexpr int kPrec = 53;
  static constexpr int kMinExp = -1022;
  static constexpr int kMaxExp = 1023;
  static constexpr int kBias = 1023;
  static constexpr int64_t kMinDecExp = -326;
  static constexpr int64_t kMaxDecExp = 310;
  static double make(bool neg, int exp_biased, uint64_t mant) {
    uint64_t bits = (neg ? (1ULL << 63) : 0ULL) | (static_cast<uint64_t>(exp_biased) << 52) |
                    (mant & 0x000FFFFFFFFFFFFFULL);
    double d = 0.0;
    ::memcpy(&d, &bits, sizeof(d));
    return d;
  }
  static double inf(bool neg) { return make(neg, 0x7FF, 0); }
  static double zero(bool neg) { return make(neg, 0, 0); }
};

struct __im_f128 {
  uint64_t hi;
  uint64_t lo;
  int e;
};

inline __im_f128 __im_f128_mul(__im_f128 a, __im_f128 b) {
  unsigned __int128 p0 = static_cast<unsigned __int128>(a.lo) * b.lo;
  unsigned __int128 p1 = static_cast<unsigned __int128>(a.lo) * b.hi;
  unsigned __int128 p2 = static_cast<unsigned __int128>(a.hi) * b.lo;
  unsigned __int128 p3 = static_cast<unsigned __int128>(a.hi) * b.hi;
  unsigned __int128 mid = (p0 >> 64) + (p1 & 0xFFFFFFFFFFFFFFFFULL) + (p2 & 0xFFFFFFFFFFFFFFFFULL);
  unsigned __int128 top = p3 + (p1 >> 64) + (p2 >> 64) + (mid >> 64);
  uint64_t hi = static_cast<uint64_t>(top >> 64);
  uint64_t lo = static_cast<uint64_t>(top);
  int e = a.e + b.e;
  if ((hi & (1ULL << 63)) == 0) {
    hi = (hi << 1) | (lo >> 63);
    lo = (lo << 1) | static_cast<uint64_t>((mid >> 63) & 1u);
    e -= 1;
  }
  return {hi, lo, e};
}

// Fixed-capacity stack big integer (4096 bits = 128 uint32_t limbs), sufficient for exact
// decimal-to-binary midpoint resolution of every IEEE 754 float and double (needs <= 2600 bits).
struct __im_bigint {
  static constexpr size_t kCap = 128;
  uint32_t w[kCap];
  size_t n;

  void set_u64(uint64_t v) {
    if (v == 0) {
      n = 0;
    } else if (v <= 0xFFFFFFFFULL) {
      w[0] = static_cast<uint32_t>(v);
      n = 1;
    } else {
      w[0] = static_cast<uint32_t>(v);
      w[1] = static_cast<uint32_t>(v >> 32);
      n = 2;
    }
  }

  void mul_u32(uint32_t m) {
    uint64_t carry = 0;
    for (size_t i = 0; i < n; ++i) {
      uint64_t prod = static_cast<uint64_t>(w[i]) * m + carry;
      w[i] = static_cast<uint32_t>(prod);
      carry = prod >> 32;
    }
    if (carry && n < kCap) w[n++] = static_cast<uint32_t>(carry);
  }

  void add_u32(uint32_t a) {
    uint64_t carry = a;
    for (size_t i = 0; i < n && carry; ++i) {
      uint64_t sum = static_cast<uint64_t>(w[i]) + carry;
      w[i] = static_cast<uint32_t>(sum);
      carry = sum >> 32;
    }
    if (carry && n < kCap) w[n++] = static_cast<uint32_t>(carry);
  }

  void mul_pow5(int p) {
    // 5^13 = 1220703125 fits in uint32_t.
    while (p >= 13) {
      mul_u32(1220703125u);
      p -= 13;
    }
    static constexpr uint32_t kP5[13] = {
        1u, 5u, 25u, 125u, 625u, 3125u, 15625u, 78125u,
        390625u, 1953125u, 9765625u, 48828125u, 244140625u};
    if (p > 0) mul_u32(kP5[p]);
  }

  void shl(int bits) {
    if (n == 0 || bits <= 0) return;
    size_t word_shift = static_cast<size_t>(bits / 32);
    int bit_shift = bits % 32;
    if (bit_shift == 0) {
      size_t new_n = (n + word_shift < kCap) ? (n + word_shift) : kCap;
      for (size_t i = new_n; i-- > word_shift;) w[i] = w[i - word_shift];
      for (size_t i = 0; i < word_shift && i < kCap; ++i) w[i] = 0;
      n = new_n;
    } else {
      uint32_t carry = 0;
      size_t old_n = n;
      for (size_t i = 0; i < old_n; ++i) {
        uint32_t next_carry = w[i] >> (32 - bit_shift);
        w[i] = (w[i] << bit_shift) | carry;
        carry = next_carry;
      }
      if (carry && n < kCap) w[n++] = carry;
      if (word_shift > 0) {
        size_t new_n = (n + word_shift < kCap) ? (n + word_shift) : kCap;
        for (size_t i = new_n; i-- > word_shift;) w[i] = w[i - word_shift];
        for (size_t i = 0; i < word_shift && i < kCap; ++i) w[i] = 0;
        n = new_n;
      }
    }
    while (n > 0 && w[n - 1] == 0) --n;
  }

  static int cmp(const __im_bigint& a, const __im_bigint& b) {
    if (a.n != b.n) return (a.n < b.n) ? -1 : 1;
    for (size_t i = a.n; i-- > 0;) {
      if (a.w[i] != b.w[i]) return (a.w[i] < b.w[i]) ? -1 : 1;
    }
    return 0;
  }
};

// Compare exact decimal value (digits[0..kept-1] * 10^exp10 + sticky*eps) against
// exact binary midpoint (2*sig + 1) * 2^(bin_exp - 1).
int __im_cmp_decimal_midpoint(const char* digits, size_t kept, bool sticky, int exp10, uint64_t sig, int bin_exp) {
  __im_bigint lhs{};
  lhs.n = 0;
  size_t i = 0;
  while (i < kept) {
    size_t chunk = (kept - i >= 9u) ? 9u : (kept - i);
    uint32_t val = 0;
    uint32_t mul = 1;
    for (size_t k = 0; k < chunk; ++k) {
      val = val * 10u + static_cast<uint32_t>(digits[i + k] - '0');
      mul *= 10u;
    }
    lhs.mul_u32(mul);
    lhs.add_u32(val);
    i += chunk;
  }
  __im_bigint rhs{};
  rhs.set_u64((sig << 1) | 1ULL);

  if (exp10 > 0) lhs.mul_pow5(exp10);
  else if (exp10 < 0) rhs.mul_pow5(-exp10);

  int p2 = exp10 - (bin_exp - 1);
  if (p2 > 0) lhs.shl(p2);
  else if (p2 < 0) rhs.shl(-p2);

  int c = __im_bigint::cmp(lhs, rhs);
  if (c == 0 && sticky) return 1;
  return c;
}

template <class _Fp>
_Fp __im_pack_ieee(bool neg, uint64_t sig, int bin_exp, int eff_prec, bool& out_of_range) {
  using T = __im_fp_traits<_Fp>;
  if (sig == 0) {
    out_of_range = true;
    return T::zero(neg);
  }
  // Value is sig * 2^bin_exp, where sig has at most eff_prec bits (or eff_prec+1 on carry).
  int msb = 63 - __builtin_clzll(sig);
  int exp_unbiased = bin_exp + msb;
  if (exp_unbiased > T::kMaxExp) {
    out_of_range = true;
    return T::inf(neg);
  }
  if (exp_unbiased < T::kMinExp) {
    // Subnormal: sig is already aligned to 2^(kMinExp - kPrec + 1).
    out_of_range = false;
    return T::make(neg, 0, sig);
  }
  // Normal: shift sig so bit (kPrec - 1) is the implicit 1.
  if (msb < T::kPrec - 1) sig <<= (T::kPrec - 1 - msb);
  else if (msb > T::kPrec - 1) sig >>= (msb - (T::kPrec - 1));
  out_of_range = false;
  return T::make(neg, exp_unbiased + T::kBias, sig);
}

template <class _Fp>
_Fp __im_convert_decimal(const char* digits, size_t kept, bool sticky, int64_t exp10, bool neg, bool& out_of_range) {
  using T = __im_fp_traits<_Fp>;
  int64_t sci_exp = exp10 + static_cast<int64_t>(kept - 1);
  if (sci_exp > T::kMaxDecExp) {
    out_of_range = true;
    return T::inf(neg);
  }
  if (sci_exp < T::kMinDecExp) {
    out_of_range = true;
    return T::zero(neg);
  }
  // Trim trailing zeros when there is no sticky tail.
  while (!sticky && kept > 1 && digits[kept - 1] == '0') {
    --kept;
    ++exp10;
  }

  static constexpr __im_f128 kP10Pos[10] = {
      {0xa000000000000000ULL, 0x0000000000000000ULL, 4},
      {0xc800000000000000ULL, 0x0000000000000000ULL, 7},
      {0x9c40000000000000ULL, 0x0000000000000000ULL, 14},
      {0xbebc200000000000ULL, 0x0000000000000000ULL, 27},
      {0x8e1bc9bf04000000ULL, 0x0000000000000000ULL, 54},
      {0x9dc5ada82b70b59dULL, 0xf020000000000000ULL, 107},
      {0xc2781f49ffcfa6d5ULL, 0x3cbf6b71c76b25fbULL, 213},
      {0x93ba47c980e98cdfULL, 0xc66f336c36b10137ULL, 426},
      {0xaa7eebfb9df9de8dULL, 0xddbb901b98feeab8ULL, 851},
      {0xe319a0aea60e91c6ULL, 0xcc655c54bc5058f9ULL, 1701},
  };
  static constexpr __im_f128 kP10Neg[10] = {
      {0xccccccccccccccccULL, 0xcccccccccccccccdULL, -3},
      {0xa3d70a3d70a3d70aULL, 0x3d70a3d70a3d70a4ULL, -6},
      {0xd1b71758e219652bULL, 0xd3c36113404ea4a9ULL, -13},
      {0xabcc77118461cefcULL, 0xfdc20d2b36ba7c3dULL, -26},
      {0xe69594bec44de15bULL, 0x4c2ebe687989a9b4ULL, -53},
      {0xcfb11ead453994baULL, 0x67de18eda5814af2ULL, -106},
      {0xa87fea27a539e9a5ULL, 0x3f2398d747b36224ULL, -212},
      {0xddd0467c64bce4a0ULL, 0xac7cb3f6d05ddbdfULL, -425},
      {0xc0314325637a1939ULL, 0xfa911155fefb5309ULL, -850},
      {0x9049ee32db23d21cULL, 0x7132d332e3f204d5ULL, -1700},
  };

  size_t fast_n = (kept < 38u) ? kept : 38u;
  unsigned __int128 mant = 0;
  for (size_t i = 0; i < fast_n; ++i) {
    mant = mant * 10u + static_cast<unsigned>(digits[i] - '0');
  }
  int fast_exp10 = static_cast<int>(exp10 + static_cast<int64_t>(kept - fast_n));

  uint64_t hi = static_cast<uint64_t>(mant >> 64);
  uint64_t lo = static_cast<uint64_t>(mant);
  int e = 128;
  if (hi == 0) {
    int sh = __builtin_clzll(lo);
    hi = lo << sh;
    lo = 0;
    e = 64 - sh;
  } else {
    int sh = __builtin_clzll(hi);
    if (sh > 0) {
      hi = (hi << sh) | (lo >> (64 - sh));
      lo <<= sh;
      e = 128 - sh;
    }
  }
  __im_f128 acc{hi, lo, e};
  const __im_f128* tab = (fast_exp10 >= 0) ? kP10Pos : kP10Neg;
  unsigned ae = static_cast<unsigned>(fast_exp10 >= 0 ? fast_exp10 : -fast_exp10);
  for (int bit = 0; bit < 10 && ae != 0; ++bit, ae >>= 1) {
    if (ae & 1u) acc = __im_f128_mul(acc, tab[bit]);
  }

  int eff_prec = T::kPrec;
  if (acc.e <= T::kMinExp) {
    eff_prec = T::kPrec - (T::kMinExp + 1 - acc.e);
  }
  if (eff_prec < -1 || (eff_prec == -1 && acc.hi < 0xFFFFFFFFFFFFFF00ULL)) {
    out_of_range = true;
    return T::zero(neg);
  }
  if (eff_prec <= 0) {
    int bin_exp = T::kMinExp - T::kPrec + 1;
    uint64_t low_bits = acc.hi & ((1ULL << 63) - 1ULL);
    bool round_up = false;
    if (eff_prec == -1 || low_bits <= 0x100ULL) {
      int c = __im_cmp_decimal_midpoint(digits, kept, sticky, static_cast<int>(exp10), 0ULL, bin_exp);
      round_up = (c > 0);
    } else {
      round_up = true;
    }
    if (!round_up) {
      out_of_range = true;
      return T::zero(neg);
    }
    out_of_range = false;
    return T::make(neg, 0, 1ULL);
  }

  int shift = 64 - eff_prec;
  uint64_t sig = acc.hi >> shift;
  uint64_t rem_hi = acc.hi & ((1ULL << shift) - 1ULL);
  uint64_t half = 1ULL << (shift - 1);
  int bin_exp = acc.e - eff_prec;

  bool round_up = false;
  uint64_t dist = (rem_hi >= half) ? (rem_hi - half) : (half - rem_hi);
  if (dist <= 8ULL) {
    // Near midpoint: resolve with exact big-integer arithmetic (zero double rounding).
    int c = __im_cmp_decimal_midpoint(digits, kept, sticky, static_cast<int>(exp10), sig, bin_exp);
    round_up = (c > 0) || (c == 0 && (sig & 1ULL));
  } else {
    round_up = (rem_hi > half);
  }
  if (round_up) {
    ++sig;
  }
  return __im_pack_ieee<_Fp>(neg, sig, bin_exp, eff_prec, out_of_range);
}

template <class _Fp>
_Fp __im_convert_hex(const char* digits, size_t kept, bool sticky, int64_t exp2, bool neg, bool& out_of_range) {
  using T = __im_fp_traits<_Fp>;
  // Build normalized 64-bit significand with MSB at bit 63, plus sticky bit.
  uint64_t hi = 0;
  int bits = 0;
  bool any_sticky = sticky;
  int64_t extra_exp = 0;
  for (size_t i = 0; i < kept; ++i) {
    uint64_t d = static_cast<uint64_t>(__im_hex_val(digits[i]));
    if (bits <= 60) {
      hi = (hi << 4) | d;
      bits += 4;
    } else {
      if (d != 0) any_sticky = true;
      extra_exp += 4;
    }
  }
  int lz = __builtin_clzll(hi);
  hi <<= lz;
  int64_t e = exp2 + extra_exp + (64 - lz);
  if (e > T::kMaxExp + 2) {
    out_of_range = true;
    return T::inf(neg);
  }
  if (e < T::kMinExp - T::kPrec - 2) {
    out_of_range = true;
    return T::zero(neg);
  }
  int eff_prec = T::kPrec;
  if (e <= T::kMinExp) {
    eff_prec = T::kPrec - (T::kMinExp + 1 - static_cast<int>(e));
  }
  if (eff_prec < 0) {
    out_of_range = true;
    return T::zero(neg);
  }
  if (eff_prec == 0) {
    bool above_half = ((hi & ((1ULL << 63) - 1ULL)) != 0ULL) || any_sticky;
    if (!above_half) {
      out_of_range = true;
      return T::zero(neg);
    }
    out_of_range = false;
    return T::make(neg, 0, 1ULL);
  }
  int shift = 64 - eff_prec;
  uint64_t sig = hi >> shift;
  uint64_t rem = hi & ((1ULL << shift) - 1ULL);
  uint64_t half = 1ULL << (shift - 1);
  if (rem > half || (rem == half && (any_sticky || (sig & 1ULL)))) {
    ++sig;
  }
  return __im_pack_ieee<_Fp>(neg, sig, static_cast<int>(e) - eff_prec, eff_prec, out_of_range);
}

} // namespace

template <class _Fp>
__from_chars_result<_Fp> __from_chars_floating_point(
    _LIBCPP_NOESCAPE const char* __first, _LIBCPP_NOESCAPE const char* __last, chars_format __fmt) {
  __from_chars_result<_Fp> __res{_Fp{}, 0, errc::invalid_argument};
  if (__first == __last) return __res;

  const char* __p = __first;
  bool __neg = false;
  if (*__p == '-') {
    __neg = true;
    ++__p;
    if (__p == __last) return __res;
  } else if (*__p == '+') {
    // C++ [charconv.from.chars] forbids a leading '+'.
    return __res;
  }

  // Case-insensitive inf / infinity / nan / nan(n-char-seq).
  if (__im_ci_prefix(__p, __last, "inf", 3)) {
    __p += 3;
    if (__im_ci_prefix(__p, __last, "inity", 5)) __p += 5;
    __res.__n = __p - __first;
    __res.__value = __im_fp_traits<_Fp>::inf(__neg);
    __res.__ec = errc{};
    return __res;
  }
  if (__im_ci_prefix(__p, __last, "nan", 3)) {
    __p += 3;
    if (__p != __last && *__p == '(') {
      const char* __q = __p + 1;
      while (__q != __last && *__q != ')') {
        char c = *__q;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')) break;
        ++__q;
      }
      if (__q != __last && *__q == ')') __p = __q + 1;
    }
    __res.__n = __p - __first;
    _Fp __q = static_cast<_Fp>(__builtin_nan(""));
    __res.__value = __neg ? -__q : __q;
    __res.__ec = errc{};
    return __res;
  }

  // Keep up to 770 significant decimal digits (lossless for every IEEE 754 double midpoint)
  // or 18 significant hex digits in O(1) stack space, preserving 64-bit exponent cancellation.
  bool __hex = (__fmt == chars_format::hex);
  const size_t __max_kept = __hex ? 18u : 770u;
  char __digits[772];
  size_t __kept = 0;
  bool __sticky = false;
  int64_t __exp_adj = 0;
  const char* __scan = __p;
  bool __any_digit = false;
  bool __seen_dot = false;
  while (__scan != __last) {
    char c = *__scan;
    if (c == '.' && !__seen_dot) {
      __seen_dot = true;
      ++__scan;
    } else if (__hex ? __im_is_hex(c) : (c >= '0' && c <= '9')) {
      __any_digit = true;
      bool __nonzero = (c != '0');
      if (__kept > 0 || __nonzero) {
        if (__kept < __max_kept) {
          __digits[__kept++] = c;
          if (__seen_dot) __exp_adj = __im_sat_add(__exp_adj, __hex ? -4LL : -1LL);
        } else {
          if (__nonzero) __sticky = true;
          if (!__seen_dot) __exp_adj = __im_sat_add(__exp_adj, __hex ? 4LL : 1LL);
        }
      } else if (__seen_dot) {
        __exp_adj = __im_sat_add(__exp_adj, __hex ? -4LL : -1LL);
      }
      ++__scan;
    } else {
      break;
    }
  }
  if (!__any_digit) return __res;

  bool __has_exp = false;
  int64_t __parsed_exp = 0;
  bool __allow_exp = __hex || (__fmt == chars_format::scientific) || (__fmt == chars_format::general);
  char __exp_lo = __hex ? 'p' : 'e';
  char __exp_hi = __hex ? 'P' : 'E';
  if (__allow_exp && __scan != __last && (*__scan == __exp_lo || *__scan == __exp_hi)) {
    const char* __ep = __scan + 1;
    bool __eneg = false;
    if (__ep != __last && (*__ep == '+' || *__ep == '-')) {
      __eneg = (*__ep == '-');
      ++__ep;
    }
    const char* __ed = __ep;
    int64_t __eacc = 0;
    while (__ed != __last && *__ed >= '0' && *__ed <= '9') {
      if (__eacc < 100000000000000LL) __eacc = __eacc * 10LL + static_cast<int64_t>(*__ed - '0');
      ++__ed;
    }
    if (__ed != __ep) {
      __has_exp = true;
      __parsed_exp = __eneg ? -__eacc : __eacc;
      __scan = __ed;
    }
  }
  if (__fmt == chars_format::scientific && !__has_exp) return __res;

  __res.__n = __scan - __first;
  if (__kept == 0) {
    __res.__value = __im_fp_traits<_Fp>::zero(__neg);
    __res.__ec = errc{};
    return __res;
  }

  int64_t __total_exp = __im_sat_add(__parsed_exp, __exp_adj);
  bool __out_of_range = false;
  _Fp __val = __hex
      ? __im_convert_hex<_Fp>(__digits, __kept, __sticky, __total_exp, __neg, __out_of_range)
      : __im_convert_decimal<_Fp>(__digits, __kept, __sticky, __total_exp, __neg, __out_of_range);

  // Match pinned libc++ 23.1.2 (__charconv/from_chars_floating_point.h:54): __value is assigned
  // for every non-invalid_argument result, including overflow (+/-inf) and underflow (+/-0).
  __res.__value = __val;
  __res.__ec = __out_of_range ? errc::result_out_of_range : errc{};
  return __res;
}

template __from_chars_result<float> __from_chars_floating_point(
    _LIBCPP_NOESCAPE const char* __first, _LIBCPP_NOESCAPE const char* __last, chars_format __fmt);

template __from_chars_result<double> __from_chars_floating_point(
    _LIBCPP_NOESCAPE const char* __first, _LIBCPP_NOESCAPE const char* __last, chars_format __fmt);

_LIBCPP_END_EXPLICIT_ABI_ANNOTATIONS
_LIBCPP_END_NAMESPACE_STD
