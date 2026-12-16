#include "aot_emitter_x64.h"
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <immintrin.h>
#include <limits>
#include <stdexcept>
#include <vector>
#ifdef _WIN32
#include "../platform_win32/platform.hpp"
#else
#include <sys/mman.h>
#endif
namespace pc::cpu {
namespace {
using U = uint64_t;
using W = uint32_t;
struct Frame {
  Arm64State *state;
  Memory *memory;
  const Bridge *bridge;
  Chain *chain;
};
struct Ins {
  W w, d, n, m, a, bits;
  U mask;
  explicit Ins(W v)
      : w(v), d(v & 31), n(v >> 5 & 31), m(v >> 16 & 31), a(v >> 10 & 31),
        bits(v >> 31 ? 64 : 32), mask(bits == 64 ? ~U{} : UINT32_MAX) {}
  bool is(W mask_, W value) const { return (w & mask_) == value; }
};
U low(unsigned n) { return n == 64 ? ~U{} : (U(1) << n) - 1; }
U sx(U x, unsigned n) {
  U sign = U(1) << (n - 1);
  return ((x & low(n)) ^ sign) - sign;
}
U shift(U x, unsigned type, unsigned amount, unsigned width) {
  x &= low(width);
  amount %= width;
  if (!amount)
    return x;
  switch (type) {
  case 0:
    return (x << amount) & low(width);
  case 1:
    return x >> amount;
  case 2:
    return U(int64_t(sx(x, width)) >> amount) & low(width);
  default:
    return ((x >> amount) | (x << (width - amount))) & low(width);
  }
}
bool cond(W flags, W cc) {
  bool n = flags >> 31, z = flags >> 30 & 1, c = flags >> 29 & 1,
       v = flags >> 28 & 1;
  bool test[] = {z, c, n, v, c && !z, n == v, !z && n == v, true};
  return test[(cc >> 1) & 7] ^ ((cc & 1) && ((cc & 15) != 15));
}
U reg(const Arm64State &s, unsigned r) { return r == 31 ? 0 : s.x[r]; }
void put(Arm64State &s, unsigned r, U x) {
  if (r != 31)
    s.x[r] = x;
}
U &base(Arm64State &s, unsigned r) { return r == 31 ? s.sp : s.x[r]; }
enum Op {
  wide,
  add,
  logical,
  bitfield,
  mul,
  divide,
  varshift,
  adr,
  compare,
  select,
  svc,
  tls,
  nop
};
using Step = Result(PC_ABI *)(Frame *, W) noexcept;
Result memory(Frame *, W) noexcept;
Result atom(Frame *, W) noexcept;
Result floating(Frame *, W) noexcept;
template <Op op> Result PC_ABI step(Frame *f, W w) noexcept {
  auto &s = *f->state;
  Ins i(w);
  auto [word, d, n, m, a, bits, mask] = i;
  U x = reg(s, n) & mask, y = reg(s, m) & mask, r = 0, pc = s.pc;
  bool sp = false;
  auto flags = [&](bool carry, bool overflow) {
    s.nzcv = W(((r >> (bits - 1)) << 31) | (U(!r) << 30) | (U(carry) << 29) |
               (U(overflow) << 28));
  };
  if constexpr (op == wide) {
    unsigned sh = (w >> 21 & 3) * 16;
    r = U(w >> 5 & 65535) << sh;
    if (!(w >> 29 & 3))
      r = ~r;
    else if ((w >> 29 & 3) == 3)
      r |= reg(s, d) & ~(U(65535) << sh);
  } else if constexpr (op == add || op == compare) {
    bool sub = w >> 30 & 1, set = w >> 29 & 1;
    if constexpr (op == compare) {
      if (!cond(s.nzcv, w >> 12)) {
        s.nzcv = w << 28;
        s.pc += 4;
        return Result::ok;
      }
      if (w & 2048)
        y = m;
    } else if (w & (1 << 28)) {
      x = base(s, n) & mask;
      y = U(w >> 10 & 4095) << ((w >> 22 & 1) * 12);
      sp = !set;
    } else
      y = shift(y, w >> 22 & 3, w >> 10 & 63, bits);
    r = (sub ? x - y : x + y) & mask;
    if (set)
      flags(sub ? x >= y : r < x,
            (((sub ? x ^ y : ~(x ^ y)) & (x ^ r)) >> (bits - 1)) & 1);
    if constexpr (op == compare) {
      s.pc += 4;
      return Result::ok;
    }
  } else if constexpr (op == logical) {
    unsigned kind = w >> 29 & 3;
    if (w & (1 << 28)) {
      unsigned imm = w >> 10 & 63,
               len = std::bit_width(((w >> 22 & 1) << 6) | (~imm & 63)) - 1,
               size = 1u << len;
      U pattern = shift(low((imm & (size - 1)) + 1), 3, w >> 16 & 63, size);
      y = 0;
      for (unsigned k = 0; k < bits; k += size)
        y |= pattern << k;
      sp = kind != 3;
    } else {
      y = shift(y, w >> 22 & 3, w >> 10 & 63, bits);
      if (w >> 21 & 1)
        y ^= mask;
    }
    r = kind == 1 ? x | y : kind == 2 ? x ^ y : x & y;
    if (kind == 3)
      flags(false, false);
  } else if constexpr (op == bitfield) {
    unsigned R = w >> 16 & 63, S = w >> 10 & 63, kind = w >> 29 & 3;
    unsigned start = S < R ? bits - R : 0, len = S < R ? S + 1 : S - R + 1;
    r = ((x >> (S < R ? 0 : R)) & low(len)) << start;
    if (kind == 1)
      r |= reg(s, d) & ~(low(len) << start);
    if (!kind)
      r = sx(r, start + len);
  } else if constexpr (op == mul)
    r = x * y;
  else if constexpr (op == divide) {
    if (y) {
      if (w & 1024) {
        auto p = int64_t(sx(x, bits)), q = int64_t(sx(y, bits));
        r = p == INT64_MIN && q == -1 ? x : U(p / q);
      } else
        r = x / y;
    }
  } else if constexpr (op == varshift)
    r = shift(x, w >> 10 & 3, unsigned(y), bits);
  else if constexpr (op == adr) {
    U off = sx(((w >> 5 & 0x7ffff) << 2) | (w >> 29 & 3), 21);
    r = w >> 31 ? (pc & ~U(4095)) + (off << 12) : pc + off;
    mask = ~U{};
  } else if constexpr (op == select) {
    r = x;
    if (!cond(s.nzcv, w >> 12))
      r = ((w >> 30 & 1) ? ~y : y) + (w >> 10 & 1);
  } else if constexpr (op == svc) {
    auto result = f->bridge->invoke(s, *f->memory, 0, w >> 5 & 65535);
    if (result == Result::ok && s.pc == pc)
      s.pc += 4;
    return result;
  } else if constexpr (op == tls) {
    if (w >> 21 & 1) {
      r = s.tpidr_el0;
      mask = ~U{};
    } else {
      s.tpidr_el0 = reg(s, d);
      s.pc += 4;
      return Result::ok;
    }
  } else if constexpr (op == nop) {
    s.pc += 4;
    return Result::ok;
  }
  if (sp)
    base(s, d) = r & mask;
  else
    put(s, d, r & mask);
  s.pc += 4;
  return Result::ok;
}
Result memory(Frame *f, W w) noexcept {
  auto &s = *f->state;
  auto &mem = *f->memory;
  Ins i(w);
  bool pair = i.is(0x3a000000, 0x28000000), ld1 = i.is(0xbf007000, 0x0c007000),
       vec = w >> 26 & 1, load = w >> 22 & 1;
  // LDRSW uses opc=10: bit 22 alone would misclassify it as a store.
  const bool signedWord = i.is(0xffe02c00, 0xb8a02800);
  load |= signedWord;
  unsigned size = w >> 30, mode = 0;
  U off = 0;
  if (ld1) {
    size = (w >> 30 & 1) + 3;
    if (w >> 23 & 1) {
      mode = 1;
      off = i.m == 31 ? 1u << size : reg(s, i.m);
    }
  } else if (pair) {
    size = vec ? size + 2 : (size ? 3 : 2);
    mode = w >> 23 & 3;
    off = sx(w >> 15, 7) << size;
  } else {
    if (vec && (w >> 23 & 1))
      size = 4;
    if (w >> 24 & 1)
      off = U(w >> 10 & 4095) << size;
    else if (w >> 21 & 1) {
      off = reg(s, i.m);
      if (!(w >> 13 & 1))
        off = (w >> 15 & 1) ? sx(off, 32) : W(off);
      if (w >> 12 & 1)
        off <<= size;
    } else {
      mode = w >> 10 & 3;
      off = sx(w >> 12, 9);
    }
  }
  auto &addr = base(s, i.n);
  U end = addr + off;
  unsigned bytes = 1u << size;
  std::lock_guard guard(mem.lock);
  auto p =
      mem.map(mode == 1 ? addr : end, bytes * (pair ? 2 : 1), load ? 1 : 2);
  if (!p)
    return Result::fault;
  for (unsigned k = 0; k < (pair ? 2u : 1u); k++, p += bytes) {
    unsigned t = k ? i.a : i.d;
    if (vec) {
      if (load) {
        memset(s.q[t], 0, 16);
        memcpy(s.q[t], p, bytes);
      } else
        memcpy(p, s.q[t], bytes);
    } else {
      U z = reg(s, t);
      if (load) {
        z = 0;
        memcpy(&z, p, bytes);
        put(s, t, signedWord ? sx(z, 32) : z);
      } else
        memcpy(p, &z, bytes);
    }
  }
  if (!load)
    ++mem.epoch;
  if (mode == 1 || mode == 3)
    addr = end;
  s.pc += 4;
  return Result::ok;
}
// Backing storage can be byte-aligned. Serialize ordinary and exclusive
// accesses together; reserve only until the next guest write (conservative).
template <class T> Result atomicWidth(Frame *f, Ins i) {
  auto &s = *f->state;
  auto &mem = *f->memory;
  U addr = base(s, i.n);
  std::lock_guard guard(mem.lock);
  auto p = mem.map(addr, sizeof(T), i.is(0x3fff7c00, 0x085f7c00) ? 1 : 3);
  if (!p || addr % sizeof(T) ||
      reinterpret_cast<uintptr_t>(p) % std::atomic_ref<T>::required_alignment)
    return Result::fault;
  auto value = std::atomic_ref<T>(*reinterpret_cast<T *>(p));
  T old = T(reg(s, i.m));
  bool written = false;
  if (i.is(0x3f200000, 0x38200000)) {
    put(s, i.d, value.fetch_add(old));
    written = true;
  } else if (i.w >> 23 & 1) {
    written = value.compare_exchange_strong(old, T(reg(s, i.d)));
    put(s, i.m, old);
  } else if (i.w >> 22 & 1) {
    s.exclusive_address = addr;
    s.exclusive_size = sizeof(T);
    s.exclusive_epoch = mem.epoch;
    s.exclusive_value = value.load();
    put(s, i.d, s.exclusive_value);
  } else {
    old = T(s.exclusive_value);
    written = s.exclusive_size == sizeof(T) && s.exclusive_address == addr &&
              s.exclusive_epoch == mem.epoch &&
              value.compare_exchange_strong(old, T(reg(s, i.d)));
    put(s, i.m, !written);
    s.exclusive_size = 0;
  }
  if (written)
    ++mem.epoch;
  s.pc += 4;
  return Result::ok;
}
Result atom(Frame *f, W w) noexcept {
  Ins i(w);
  switch (w >> 30) {
  case 0:
    return atomicWidth<uint8_t>(f, i);
  case 1:
    return atomicWidth<uint16_t>(f, i);
  case 2:
    return atomicWidth<W>(f, i);
  default:
    return atomicWidth<U>(f, i);
  }
}
template <class T> T lane(const uint8_t *p) {
  T v;
  memcpy(&v, p, sizeof v);
  return v;
}
Result floating(Frame *f, W w) noexcept {
  auto &s = *f->state;
  Ins i(w);
  auto q = s.q;
  auto p = q[i.n], b = q[i.m], dst = q[i.d];
  bool dbl = w >> 22 & 1, vector = !(w >> 28 & 1);
  unsigned len = vector ? (w >> 30 & 1 ? 16 : 8) : (dbl ? 8 : 4);
  alignas(16) uint8_t out[16]{};
  if (i.is(0xfffffc00, 0x1e22c000)) {
    double v = lane<float>(p);
    memcpy(out, &v, 8);
    len = 8;
  } else if (i.is(0xfffffc00, 0x1e624000)) {
    float v = float(lane<double>(p));
    memcpy(out, &v, 4);
    len = 4;
  } else if (w >> 24 == 0x1f) {
    if (dbl) {
      auto v = std::fma(lane<double>(p), lane<double>(b), lane<double>(q[i.a]));
      memcpy(out, &v, 8);
    } else {
      auto v = std::fma(lane<float>(p), lane<float>(b), lane<float>(q[i.a]));
      memcpy(out, &v, 4);
    }
  } else {
    unsigned op =
        vector ? ((w >> 29 & 1) ? ((w >> 13 & 1) ? 1 : 0) : 2 + (w >> 23 & 1))
               : (w >> 12 & 3);
    if (dbl) {
      auto x = lane<__m128d>(p), y = lane<__m128d>(b);
      auto r = vector ? (op == 0   ? _mm_mul_pd(x, y)
                         : op == 1 ? _mm_div_pd(x, y)
                         : op == 2 ? _mm_add_pd(x, y)
                                   : _mm_sub_pd(x, y))
                      : (op == 0   ? _mm_mul_sd(x, y)
                         : op == 1 ? _mm_div_sd(x, y)
                         : op == 2 ? _mm_add_sd(x, y)
                                   : _mm_sub_sd(x, y));
      memcpy(out, &r, 16);
    } else {
      auto x = lane<__m128>(p), y = lane<__m128>(b);
      if (len == 8) {
        x = _mm_movelh_ps(x, _mm_setzero_ps());
        y = _mm_movelh_ps(y, _mm_set1_ps(1));
      }
      auto r = vector ? (op == 0   ? _mm_mul_ps(x, y)
                         : op == 1 ? _mm_div_ps(x, y)
                         : op == 2 ? _mm_add_ps(x, y)
                                   : _mm_sub_ps(x, y))
                      : (op == 0   ? _mm_mul_ss(x, y)
                         : op == 1 ? _mm_div_ss(x, y)
                         : op == 2 ? _mm_add_ss(x, y)
                                   : _mm_sub_ss(x, y));
      memcpy(out, &r, 16);
    }
  }
  memset(dst, 0, 16);
  memcpy(dst, out, len);
  s.pc += 4;
  return Result::ok;
}
Result special(Frame *f, W w) noexcept {
  Ins i(w);
  auto &s = *f->state;
  auto x = reg(s, i.n) & i.mask, y = reg(s, i.m) & i.mask;
  U v = 0;
  if (w >> 24 == 0xd5) {
    switch (w & ~31u) {
    case 0xd53bd060:
      v = s.tpidrro_el0;
      break;
    case 0xd53be000:
      v = 19200000;
      break;
    case 0xd53be040: {
      using namespace std::chrono;
      v = duration_cast<duration<U, std::ratio<1, 19200000>>>(
              steady_clock::now().time_since_epoch())
              .count();
      break;
    }
    case 0xd53b4400:
      v = s.fpcr;
      break;
    case 0xd53b4420:
      v = s.fpsr;
      break;
    case 0xd51b4400:
      s.fpcr = W(reg(s, i.d));
      break;
    case 0xd51b4420:
      s.fpsr = W(reg(s, i.d));
      break;
    default:
      std::atomic_thread_fence(std::memory_order_seq_cst);
      break;
    }
    if (w >> 21 & 1)
      put(s, i.d, v);
  } else {
    if (i.is(0x7fff0000, 0x5ac00000)) {
      unsigned op = w >> 10 & 63;
      if (op >= 4) {
        if (op == 5 && (x >> (i.bits - 1)))
          x ^= i.mask;
        v = std::countl_zero(x) - (64 - i.bits) - (op == 5);
      } else if (!op) {
        for (unsigned j = 0; j < i.bits; j++)
          v = (v << 1) | ((x >> j) & 1);
      } else {
        auto group = 1u << op;
        for (unsigned j = 0; j < i.bits / 8; j++)
          v |= ((x >> (8 * j)) & 255) << (8 * (j ^ (group - 1)));
      }
    } else if (i.is(0x7fa00000, 0x13800000)) {
      unsigned n = w >> 10 & 63;
      v = n ? (y >> n) | (x << (i.bits - n)) : y;
    } else if ((w >> 21 & 3) == 2) {
      // High half of a 64x64 product via four 32-bit limbs (also MSVC).
      U a = x >> 32, b = W(x), c = y >> 32, d = W(y);
      U cross = a * d + ((b * d) >> 32);
      v = a * c + (cross >> 32) + ((b * c + W(cross)) >> 32);
      if (!(w >> 23 & 1))
        v -= (x >> 63 ? y : 0) + (y >> 63 ? x : 0);
    } else {
      if (w >> 21 & 1) {
        x = w >> 23 & 1 ? W(x) : sx(x, 32);
        y = w >> 23 & 1 ? W(y) : sx(y, 32);
      }
      v = reg(s, i.a) + ((w >> 15 & 1) ? -x * y : x * y);
    }
    put(s, i.d, v & i.mask);
  }
  s.pc += 4;
  return Result::ok;
}
Result structures(Frame *f, W w) noexcept {
  Ins i(w);
  auto &s = *f->state;
  auto &mem = *f->memory;
  bool load = w >> 22 & 1, post = w >> 23 & 1, single = w >> 24 & 1;
  unsigned size = w >> 10 & 3, len = (w >> 30 & 1) ? 16 : 8, elem = 1u << size,
           op = w >> 12 & 15, count = 0, groups = 1, index = 0;
  bool replicate = false;
  if (single) {
    count = 1 + ((w >> 21) & 1) + ((w >> 12) & 2);
    unsigned scale = w >> 14 & 3;
    index = ((w >> 30 & 1) << 3) | (op & 1) << 2 | size;
    if (scale == 3) {
      if (!load || (op & 1))
        return Result::fault;
      replicate = true;
    } else {
      if (scale == 2 && (size & 1))
        scale = 3;
      elem = 1u << scale;
      if ((index & (elem - 1)) != (scale == 3 ? 1u : 0u))
        return Result::fault;
      index /= elem;
    }
  } else {
    switch (op) {
    case 0:
      count = 4;
      break;
    case 4:
      count = 3;
      break;
    case 8:
      count = 2;
      break;
    case 2:
    case 6:
    case 7:
    case 10:
      count = 1;
      groups = op == 2 ? 4 : op == 6 ? 3 : op == 10 ? 2 : 1;
      break;
    default:
      return Result::fault;
    }
  }
  unsigned lanes = single ? 1 : len / elem,
           total = groups * count * lanes * elem;
  auto &addr = base(s, i.n);
  U increment = i.m == 31 ? total : reg(s, i.m);
  std::lock_guard lock(mem.lock);
  auto ptr = mem.map(addr, total, load ? 1 : 2);
  if (!ptr)
    return Result::fault;
  for (unsigned g = 0; g < groups; g++)
    for (unsigned j = 0; j < lanes; j++)
      for (unsigned k = 0; k < count; k++, ptr += elem) {
        auto q = s.q[(i.d + g * count + k) % 32];
        auto lane = q + (single && !replicate ? index : j) * elem;
        if (!load)
          memcpy(ptr, lane, elem);
        else {
          if ((!single || replicate) && len == 8)
            memset(q + 8, 0, 8);
          if (replicate) {
            for (unsigned b = 0; b < len; b += elem)
              memcpy(q + b, ptr, elem);
          } else
            memcpy(lane, ptr, elem);
        }
      }
  if (!load)
    ++mem.epoch;
  if (post)
    addr += increment;
  s.pc += 4;
  return Result::ok;
}
Result simd(Frame *f, W w) noexcept {
  auto &s = *f->state;
  Ins i(w);
  auto a = s.q[i.n], b = s.q[i.m], d = s.q[i.d];
  uint8_t out[16]{};
  unsigned len = (w >> 30 & 1) ? 16 : 8, elem = 1u << (w >> 22 & 3),
           op = w >> 11 & 15;
  bool high = w >> 14 & 1;
  if (i.is(0xbf208400, 0x2e000000)) {
    auto offset = (w >> 11) & 15;
    if (offset >= len)
      return Result::fault;
    for (unsigned j = 0; j < len; j++)
      out[j] = j + offset < len ? a[j + offset] : b[j + offset - len];
  } else if (i.is(0xbf208c00, 0x0e000000)) {
    unsigned tables = 1 + (w >> 13 & 3);
    for (unsigned j = 0; j < len; j++) {
      unsigned idx = b[j];
      out[j] = idx < tables * 16 ? s.q[(i.n + idx / 16) % 32][idx % 16]
               : w & 4096        ? d[j]
                                 : 0;
    }
  } else if (i.is(0xbf20bc00, 0x0e003800) || i.is(0xbf20bc00, 0x0e001800)) {
    unsigned n = len / elem;
    if (n < 2)
      return Result::fault;
    bool zip = w & 0x2000;
    for (unsigned j = 0; j < n; j++) {
      auto src = (zip ? j % 2 : j >= n / 2) ? b : a;
      unsigned k = zip ? j / 2 + high * n / 2 : (j * 2) % n + high;
      memcpy(out + j * elem, src + k * elem, elem);
    }
  } else if (i.is(0x9fe08400, 0x0e000400)) {
    unsigned shift = std::countr_zero(i.m);
    if (shift > 3)
      return Result::fault;
    elem = 1u << shift;
    unsigned offset = (i.m >> (shift + 1)) * elem;
    U value = 0;
    if (w >> 29 & 1) {
      memcpy(out, d, 16);
      memcpy(out + offset, a + ((op >> shift) * elem), elem);
      len = 16;
    } else if (op == 0 || op == 1) {
      if (op)
        value = reg(s, i.n);
      else
        memcpy(&value, a + offset, elem);
      for (unsigned j = 0; j < len; j += elem)
        memcpy(out + j, &value, elem);
    } else if (op == 3) {
      memcpy(out, d, 16);
      value = reg(s, i.n);
      memcpy(out + offset, &value, elem);
      len = 16;
    } else if (op == 5 || op == 7) {
      memcpy(&value, a + offset, elem);
      if (op == 5)
        value = sx(value, 8 * elem);
      put(s, i.d, len == 8 ? W(value) : value);
      s.pc += 4;
      return Result::ok;
    } else
      return Result::fault;
  } else if (i.is(0xbf20fc00, 0x2e201c00)) {
    auto x = lane<__m128i>(a), y = lane<__m128i>(b), z = lane<__m128i>(d);
    if (elem == 1)
      return Result::fault;
    auto mask = elem == 2 ? z : y;
    auto yes = elem == 8 ? z : x, no = elem == 2 ? y : elem == 4 ? z : x;
    auto result =
        _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no));
    memcpy(out, &result, 16);
  } else if (i.is(0xbf20fc00, 0x2e208c00) || i.is(0xbf20f400, 0x0e203400)) {
    for (unsigned j = 0; j < len; j += elem) {
      U x = 0, y = 0;
      memcpy(&x, a + j, elem);
      memcpy(&y, b + j, elem);
      bool gt = int64_t(sx(x, elem * 8)) > int64_t(sx(y, elem * 8));
      bool ok = (w >> 29 & 1) ? x == y : gt || ((w & 2048) && x == y);
      memset(out + j, ok ? 255 : 0, elem);
    }
  } else {
    auto math = [&]<class T, class I>() {
      for (unsigned j = 0; j < len; j += sizeof(T)) {
        T x = lane<T>(a + j), y = lane<T>(b + j), z = lane<T>(d + j), v;
        if (i.is(0xbfbffc00, 0x0ea1b800)) {
          I val = std::isnan(x) ? 0
                  : x >= T(std::numeric_limits<I>::max())
                      ? std::numeric_limits<I>::max()
                  : x <= T(std::numeric_limits<I>::min())
                      ? std::numeric_limits<I>::min()
                      : I(x);
          memcpy(out + j, &val, sizeof val);
          continue;
        }
        if (i.is(0x9fbffc00, 0x0e21d800))
          v = (w >> 29 & 1) ? T(lane<std::make_unsigned_t<I>>(a + j))
                            : T(lane<I>(a + j));
        else if (w & 8192)
          v = std::isnan(x) || std::isnan(y) ? x + y
              : (w >> 23 & 1)                ? std::fmin(x, y)
                                             : std::fmax(x, y);
        else
          v = std::fma((w >> 23 & 1) ? -x : x, y, z);
        memcpy(out + j, &v, sizeof v);
      }
    };
    if (w >> 22 & 1)
      math.template operator()<double, int64_t>();
    else
      math.template operator()<float, int32_t>();
  }
  memcpy(d, out, len);
  if (len == 8)
    memset(d + 8, 0, 8);
  s.pc += 4;
  return Result::ok;
}

Step decode(W w) {
  Ins i(w);
  auto is = [&](W mask, W v) { return i.is(mask, v); };
  switch (w & ~31u) {
  case 0xd53bd060:
  case 0xd53be000:
  case 0xd53be040:
  case 0xd53b4400:
  case 0xd53b4420:
  case 0xd51b4400:
  case 0xd51b4420:
    return special;
  }
  if (is(0xfffff0ff, 0xd503309f) || is(0xfffff0ff, 0xd50330bf) ||
      w == 0xd5033fdf)
    return special;
  if ((is(0x7fff0000, 0x5ac00000) && (w >> 10 & 63) < 6) ||
      (is(0x7fa00000, 0x13800000) && (w >> 22 & 1) == w >> 31 &&
       (w >> 10 & 63) < i.bits))
    return special;
  if (is(0xbe000000, 0x0c000000))
    return structures;
  if (is(0xbf208400, 0x2e000000) || is(0xbf208c00, 0x0e000000) ||
      is(0xbf20bc00, 0x0e003800) || is(0xbf20bc00, 0x0e001800) ||
      is(0x9fe08400, 0x0e000400) || is(0xbf20fc00, 0x2e201c00) ||
      is(0xbf20fc00, 0x2e208c00) || is(0xbf20f400, 0x0e203400) ||
      is(0xbf20fc00, 0x0e20cc00) || is(0xbf20fc00, 0x0e20f400) ||
      is(0xbfbffc00, 0x0ea1b800) || is(0x9fbffc00, 0x0e21d800))
    return simd;
  if (w == 0xd503201f)
    return step<nop>;
  if (is(0x7c000000, 0x14000000) || is(0xff000010, 0x54000000) ||
      is(0x7e000000, 0x34000000) || is(0x7e000000, 0x36000000) ||
      is(0xfffffc1f, 0xd61f0000) || is(0xfffffc1f, 0xd63f0000) ||
      is(0xfffffc1f, 0xd65f0000))
    return nullptr; // Always emitted inline by branchCode.
  if (is(0xffe0001f, 0xd4000001))
    return step<svc>;
  if (is(0xffdfffe0, 0xd51bd040))
    return step<tls>;
  if (is(0x1f800000, 0x12800000) && (w >> 29 & 3) != 1 &&
      (i.bits == 64 || !(w >> 22 & 1)))
    return step<wide>;
  if (is(0x1f800000, 0x11000000) ||
      (is(0x1f200000, 0x0b000000) && (w >> 22 & 3) != 3 &&
       (w >> 10 & 63) < i.bits))
    return step<add>;
  if (is(0x1f000000, 0x0a000000) && (w >> 10 & 63) < i.bits)
    return step<logical>;
  if (is(0x1f800000, 0x12000000)) {
    unsigned S = w >> 10 & 63,
             k = std::bit_floor(((w >> 22 & 1) << 6) | (~S & 63));
    if (k >= 2 && k <= i.bits && (S & (k - 1)) != k - 1)
      return step<logical>;
  }
  if (is(0x1f800000, 0x13000000) && (w >> 29 & 3) != 3 &&
      (w >> 22 & 1) == w >> 31 && (w >> 16 & 63) < i.bits &&
      (w >> 10 & 63) < i.bits)
    return step<bitfield>;
  if (is(0x7fe0fc00, 0x1b007c00))
    return step<mul>;
  if (is(0x7fe00000, 0x1b000000) || is(0xff600000, 0x9b200000) ||
      is(0xff60fc00, 0x9b407c00))
    return special;
  if (is(0x7fe0f800, 0x1ac00800))
    return step<divide>;
  if (is(0x7fe0f000, 0x1ac02000))
    return step<varshift>;
  if (is(0x1f000000, 0x10000000))
    return step<adr>;
  if (is(0x3fe00410, 0x3a400000))
    return step<compare>;
  if (is(0x3fe00800, 0x1a800000))
    return step<select>;
  if (is(0x3ffffc00 & ~0x8000u, 0x085f7c00) || is(0x3fe07c00, 0x08007c00) ||
      is(0x3fa07c00, 0x08a07c00) || is(0x3f20fc00, 0x38200000))
    return atom;
  bool vec = w >> 26 & 1;
  if (is(0x3a000000, 0x28000000) && (vec ? w >> 30 != 3 : !(w >> 30 & 1)))
    return memory;
  if (is(0xffe02c00, 0xb8a02800)) // LDRSW (register offset)
    return memory;
  if ((is(0x3b000000, 0x39000000) || is(0x3b200000, 0x38000000) ||
       is(0x3b202c00, 0x38202800)) &&
      (!(w >> 23 & 1) || (vec && !(w >> 30))))
    return memory;
  if (is(0xffa0cc00, 0x1e200800) || is(0xffa08000, 0x1f000000) ||
      is(0xfffffc00, 0x1e22c000) || is(0xfffffc00, 0x1e624000))
    return floating;
  if ((!(w >> 22 & 1) || (w >> 30 & 1)) &&
      (is(0xbf20fc00, 0x0e20d400) || is(0xbfa0fc00, 0x2e20dc00) ||
       is(0xbfa0fc00, 0x2e20fc00)))
    return floating;
  throw std::invalid_argument("unsupported ARM64 instruction: " +
                              std::to_string(w));
}
template <unsigned group> Result PC_ABI service(Frame *f, W id) noexcept {
  auto &s = *f->state;
  auto pc = s.pc;
  auto status = f->bridge->invoke(s, *f->memory, group, id);
  if (status == Result::ok && s.pc == pc)
    s.pc = s.x[30];
  return status;
}
// Native block ABI: RBX holds Frame across calls. Keep the stack aligned,
// reserve Win64 home space and branch to a common exit on any failed step.
struct Emitter {
  std::vector<uint8_t> bytes;
  std::vector<size_t> exits;
  void emit(std::initializer_list<uint8_t> src) {
    for (auto byte : src)
      bytes.push_back(byte);
  }
  template <class T> void scalar(T v) {
    auto p = reinterpret_cast<const uint8_t *>(&v);
    bytes.insert(bytes.end(), p, p + sizeof v);
  }
  Emitter() {
    emit({0xf3, 0x0f, 0x1e, 0xfa, 0x53});
#ifdef _WIN32
    emit({0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb});
#else
    emit({0x48, 0x89, 0xfb});
#endif
  }
  // Inline common ALU instructions. RDX=state, RAX=left, RCX=right.
  // Frame and register offsets are compile-time constants, never guest
  // pointers.
  bool linked = false;
  void branchCode(Ins i, U pc, U base, std::span<void *> slots) {
    // Slot addresses stay stable for the lifetime of a Dispatcher. Publishing
    // the first compiled destination links all incoming edges without RWX.
    auto linkSlot = [&](U target, U fallthrough, uint8_t cmov) {
      auto index = (target - base) / 4, other = (fallthrough - base) / 4;
      if (index >= slots.size() || (cmov && other >= slots.size()))
        return;
      linked = true;
      if (cmov) {
        emit({0x49, 0xb8});
        scalar(reinterpret_cast<U>(&slots[other]));
        emit({0x49, 0xb9});
        scalar(reinterpret_cast<U>(&slots[index]));
        emit({0x4d, 0x0f, cmov, 0xc1}); // cmovcc r8,r9 reuses the branch flags
      } else {
        emit({0x49, 0xb8});
        scalar(reinterpret_cast<U>(&slots[index]));
      }
    };
    W w = i.w;
    emit({0x48, 0x8b, 0x13}); // rdx = state
    auto constant = [&](U v) {
      emit({0x48, 0xb8});
      scalar(v);
    };
    auto store = [&](W offset) {
      emit({0x48, 0x89, 0x82});
      scalar(offset);
    };
    bool link = false;
    if (i.is(0x7c000000, 0x14000000)) {
      auto target = pc + sx(w, 26) * 4;
      constant(target);
      linkSlot(target, 0, 0);
      link = w >> 31;
    } else if (w >> 24 == 0xd6) {
      if (i.n == 31)
        constant(0);
      else {
        emit({0x48, 0x8b, 0x82});
        scalar(W(i.n * 8));
      }
      link = (w >> 21 & 3) == 1;
    } else {
      bool test = i.is(0x7e000000, 0x36000000);
      U target = pc + sx(w >> 5, test ? 14 : 19) * 4;
      uint8_t cmov;
      if (w >> 24 == 0x54) {
        // Precompute all sixteen NZCV outcomes. BT selects the condition in CF.
        W truth = 0;
        for (W flags = 0; flags < 16; flags++)
          if (cond(flags << 28, i.d))
            truth |= 1u << flags;
        emit({0x8b, 0x8a});
        scalar(W(offsetof(Arm64State, nzcv)));
        emit({0xc1, 0xe9, 28, 0xb8});
        scalar(truth);
        emit({0x0f, 0xa3, 0xc8});
        cmov = 0x42;
      } else {
        if (i.d == 31)
          emit({0x31, 0xc9});
        else {
          emit({0x48, 0x8b, 0x8a});
          scalar(W(i.d * 8));
        }
        bool nonzero = w >> 24 & 1;
        if (test) {
          emit({0x48, 0x0f, 0xba, 0xe1,
                uint8_t((w >> 31) * 32 + (w >> 19 & 31))});
          cmov = nonzero ? 0x42 : 0x43;
        } else {
          if (w >> 31)
            emit({0x48});
          emit({0x85, 0xc9});
          cmov = nonzero ? 0x45 : 0x44;
        }
      }
      constant(pc + 4);
      emit({0x48, 0xb9});
      scalar(target);
      emit({0x48, 0x0f, cmov, 0xc1});
      linkSlot(target, pc + 4, cmov);
    }
    store(W(offsetof(Arm64State, pc)));
    if (link) {
      constant(pc + 4);
      store(30 * 8);
    }
    emit({0x31, 0xc0});
  }
  bool direct(Step fn, Ins i) {
    static_assert(offsetof(Frame, state) == 0 && offsetof(Arm64State, x) == 0);
    W w = i.w, kind = w >> 29 & 3;
    bool imm = fn == step<add> && (w >> 28 & 1);
    if (fn == step<wide>) {
      if (kind == 3)
        return false;
    } else if (fn == step<add>) {
      if (w >> 29 & 1 || (!imm && (w >> 10 & 63)))
        return false;
    } else if (fn == step<logical>) {
      if (kind == 3 || (w >> 28 & 1) || (w >> 21 & 1) || (w >> 10 & 63))
        return false;
    } else if (fn != step<mul>)
      return false;
    emit({0x48, 0x8b, 0x13});
    if (fn == step<wide>) {
      U val = U(w >> 5 & 65535) << ((w >> 21 & 3) * 16);
      emit({0x48, 0xb8});
      scalar((kind ? val : ~val) & i.mask);
    } else {
      if (i.n == 31 && !imm)
        emit({0x31, 0xc0});
      else {
        emit({0x48, 0x8b, 0x82});
        scalar(W(i.n == 31 ? offsetof(Arm64State, sp) : 8 * i.n));
      }
      if (imm) {
        emit({0xb9});
        scalar(W((w >> 10 & 4095) << ((w >> 22 & 1) * 12)));
      } else if (i.m == 31)
        emit({0x31, 0xc9});
      else {
        emit({0x48, 0x8b, 0x8a});
        scalar(W(8 * i.m));
      }
      if (i.bits == 64)
        emit({0x48});
      if (fn == step<mul>)
        emit({0x0f, 0xaf, 0xc1});
      else if (fn == step<add>)
        emit({uint8_t(w >> 30 & 1 ? 0x29 : 0x01), 0xc8});
      else
        emit({uint8_t(kind == 0 ? 0x21 : kind == 1 ? 0x09 : 0x31), 0xc8});
    }
    if (i.d != 31 || imm) {
      emit({0x48, 0x89, 0x82});
      scalar(W(i.d == 31 ? offsetof(Arm64State, sp) : 8 * i.d));
    }
    emit({0x48, 0x83, 0x82});
    scalar(W(offsetof(Arm64State, pc)));
    emit({4, 0x31, 0xc0});
    return true;
  }
  void operation(Step fn, W word) {
#ifdef _WIN32
    emit({0x48, 0x89, 0xd9, 0xba});
#else
    emit({0x48, 0x89, 0xdf, 0xbe});
#endif
    scalar(word);
    emit({0x48, 0xb8});
    scalar(reinterpret_cast<U>(fn));
    emit({0xff, 0xd0, 0x85, 0xc0, 0x0f, 0x85});
    exits.push_back(bytes.size());
    scalar(W(0));
  }
  void finish() {
    // On success tail-jump to a cached block, preserving the original caller's
    // stack. Misses, unaligned PCs and exhausted budgets exit to the
    // dispatcher.
    static_assert(offsetof(Frame, chain) == 24 && offsetof(Chain, slots) == 24);
    auto exitIf = [&](uint8_t cc) {
      emit({0x0f, cc});
      exits.push_back(bytes.size());
      scalar(W(0));
    };
    emit({0x48, 0x8b, 0x53, 24, 0x48, 0x85, 0xd2});
    exitIf(0x84); // rdx=chain
    emit({0x48, 0xff, 0x0a});
    exitIf(0x84); // --remaining
    static_assert(offsetof(Chain, generation) == 32 &&
                  offsetof(Chain, expected) == 40);
    // Drop out at a block boundary before following any stale edge.
    emit({0x48, 0x8b, 0x4a, 32, 0x48, 0x8b, 0x09, 0x48, 0x3b, 0x4a, 40});
    exitIf(0x85);
    if (linked) {
      emit({0x49, 0x8b, 0x10});
    } else {
      emit({0x48, 0x8b, 0x0b, 0x48, 0x8b, 0x89});
      scalar(W(offsetof(Arm64State, pc)));
      emit({0x48, 0x2b, 0x4a, 8, 0xf6, 0xc1, 3});
      exitIf(0x85);
      emit({0x48, 0x3b, 0x4a, 16});
      exitIf(0x83);
      emit({0x48, 0x8b, 0x52, 24, 0x48, 0x8b, 0x14, 0x4a});
    }
    emit({0x48, 0x85, 0xd2});
    exitIf(0x84);
#ifdef _WIN32
    emit({0x48, 0x89, 0xd9, 0x48, 0x83, 0xc4, 0x20});
#else
    emit({0x48, 0x89, 0xdf});
#endif
    emit({0x5b, 0xff, 0xe2});
    for (auto off : exits) {
      W delta = W(bytes.size() - off - 4);
      memcpy(bytes.data() + off, &delta, 4);
    }
#ifdef _WIN32
    emit({0x48, 0x83, 0xc4, 0x20});
#endif
    emit({0x5b, 0xc3});
  }
};
} // namespace
struct Block::Code {
  U pc;
  size_t size;
#ifdef _WIN32
  pc::Region region;
  Code(U start, Emitter &e) : pc(start), size(e.bytes.size()), region(size) {
    memcpy(region.data, e.bytes.data(), size);
    region.seal(size);
  }
  void *address() const { return region.data; }
#else
  void *data;
  Code(U start, Emitter &e)
      : pc(start), size(e.bytes.size()),
        data(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) {
    if (data == MAP_FAILED)
      throw std::bad_alloc();
    memcpy(data, e.bytes.data(), size);
    if (mprotect(data, size, PROT_READ | PROT_EXEC)) {
      munmap(data, size);
      throw std::runtime_error("mprotect");
    }
  }
  ~Code() { munmap(data, size); }
  void *address() const { return data; }
#endif
};
Block::Block(U start, std::span<const W> words) : Block(start, words, 0, {}) {}
Block::Block(U start, std::span<const W> words, U base,
             std::span<void *> slots) {
  if (start % 4 || words.empty() || words.size() > 65536)
    throw std::invalid_argument("bad block");
  Emitter e;
  for (size_t j = 0; j < words.size(); ++j) {
    Step fn;
    try {
      fn = decode(words[j]);
    } catch (const std::invalid_argument &) {
      // Execute the valid prefix before reporting the faulting instruction.
      if (!j || slots.empty())
        throw;
      break;
    }
    if ((!fn || fn == step<svc>) && j + 1 != words.size())
      throw std::invalid_argument("split block at control transfer");
    if (!fn)
      e.branchCode(Ins(words[j]), start + j * 4, base, slots);
    else if (!e.direct(fn, Ins(words[j])))
      e.operation(fn, words[j]);
  }
  e.finish();
  code = std::make_unique<Code>(start, e);
}
Block::Block(U start, Service group, W id) {
  constexpr Step handlers[] = {service<1>, service<2>, service<3>, service<4>,
                               service<5>, service<6>, service<7>};
  if (unsigned(group) >= 7 || start % 4)
    throw std::invalid_argument("invalid HLE");
  Emitter e;
  e.operation(handlers[unsigned(group)], id);
  e.finish();
  code = std::make_unique<Code>(start, e);
}
Block::~Block() = default;
Result Block::run(Arm64State &s, Memory &m, const Bridge &bridge) const {
  if (s.pc != code->pc)
    return Result::bad_pc;
  return chained(s, m, bridge, nullptr);
}
void *Block::native() const { return code->address(); }
Result Block::chained(Arm64State &s, Memory &m, const Bridge &bridge,
                      Chain *chain) const {
  Frame f{&s, &m, &bridge, chain};
  using Entry = Result(PC_ABI *)(Frame *);
  return reinterpret_cast<Entry>(code->address())(&f);
}
} // namespace pc::cpu
