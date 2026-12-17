#include "guest_loader.h"
#include "runtime_patches.h"
#include <algorithm>
#include <charconv>
#include <climits>
#include <cstring>
#include <sstream>
extern "C" int LZ4_decompress_safe(const char *, char *, int, int);
namespace pc::cpu {
namespace {
void check(bool ok) {
  if (!ok)
    throw std::invalid_argument("invalid guest image or patch");
}
uint32_t read32(std::span<const uint8_t> data, size_t off) {
  check(off <= data.size() && data.size() - off >= 4);
  uint32_t v;
  memcpy(&v, data.data() + off, 4);
  return v;
}
unsigned hex(std::string_view str) {
  unsigned v;
  const char *last = str.data() + str.size();
  auto [p, e] = std::from_chars(str.data(), last, v, 16);
  check(e == std::errc{} && p == last);
  return v;
}
// KIP1 BLZ streams decode from the end of the segment towards its prefix.
void blz(std::span<const uint8_t> src, std::span<uint8_t> dst) {
  size_t n = src.size();
  check(n >= 12 && n <= dst.size());
  size_t packed = read32(src, n - 12), header = read32(src, n - 8),
         extra = read32(src, n - 4);
  check(packed <= n && header >= 12 && header <= packed &&
        n + extra == dst.size());
  size_t start = n - packed, in = n - header, out = dst.size();
  memcpy(dst.data(), src.data(), start);
  while (out > start) {
    check(in > start);
    unsigned flags = src[--in];
    for (int bit = 7; bit >= 0 && out > start; --bit) {
      if (flags & (1 << bit)) {
        check(in >= start + 2);
        in -= 2;
        unsigned pair = src[in] | (src[in + 1] << 8);
        size_t distance = (pair & 4095) + 3, length = (pair >> 12) + 3;
        check(distance <= dst.size() - out && length <= out - start);
        while (length--) {
          --out;
          dst[out] = dst[out + distance];
        }
      } else {
        check(in > start);
        dst[--out] = src[--in];
      }
    }
  }
}
void patch(std::span<uint8_t> data, std::string_view src,
           std::span<const uint8_t> id) {
  std::istringstream rows{std::string(src)};
  std::string line;
  bool enabled = false;
  int64_t shift = 0;
  while (std::getline(rows, line)) {
    std::istringstream fields(line.substr(0, line.find("//")));
    std::string a, b;
    if (!(fields >> a))
      continue;
    if (a == "@enabled") {
      enabled = true;
      continue;
    }
    if (a == "@disabled") {
      enabled = false;
      continue;
    }
    if (a == "@stop")
      break;
    if (a == "@nsobid" || a.starts_with("@nsobid-")) {
      if (a == "@nsobid")
        fields >> b;
      else
        b = a.substr(8);
      check(!b.empty() && b.size() % 2 == 0 && b.size() / 2 <= id.size());
      for (size_t i = 0; i < b.size(); i += 2)
        check(hex(b.substr(i, 2)) == id[i / 2]);
      continue;
    }
    if (a == "@flag") {
      fields >> b;
      check(b == "offset_shift");
      std::string val;
      fields >> val;
      shift = std::stoll(val, nullptr, 0);
      check(shift >= INT32_MIN && shift <= INT32_MAX);
      continue;
    }
    if (!enabled)
      continue;
    fields >> b;
    auto off = int64_t(hex(a)) + shift;
    check(off >= 0 && !b.empty() && b.size() % 2 == 0 &&
          size_t(off) <= data.size() && b.size() / 2 <= data.size() - off);
    for (size_t j = 0; j < b.size(); j += 2)
      data[off + j / 2] = uint8_t(hex(b.substr(j, 2)));
  }
}
} // namespace
Image unpack(std::span<const uint8_t> file, const LoadOptions &o,
             size_t limit) {
  auto word = [&](size_t off) { return read32(file, off); };
  bool raw = o.rawTextSize != 0, nso = !raw && word(0) == 0x304f534e,
       kip = !raw && word(0) == 0x3150494b,
       nro = !raw && !nso && !kip && word(16) == 0x304f524e;
  check(raw || nso || kip || nro);
  size_t ro = 0, roSize = 0, end = 0, start = 0, textSize = o.rawTextSize,
         cursor = 256;
  std::vector<uint8_t> image;
  auto resize = [&](size_t n) {
    check(n && n <= limit);
    image.resize(n);
  };
  if (raw) {
    check(textSize <= file.size());
    resize(file.size());
    memcpy(image.data(), file.data(), file.size());
  } else {
    for (unsigned i = 0; i < 3; i++) {
      size_t header = kip ? 0x20 + i * 16 : nso ? 0x10 + i * 16 : 0x20 + i * 8;
      size_t dest = word(header + (nso ? 4 : 0)),
             src = kip ? cursor : word(header),
             len = word(header + (nro ? 4 : 8));
      if (kip)
        len = word(header + 4);
      bool compressed = nso && (word(12) & (1 << i));
      size_t stored = compressed ? word(0x60 + i * 4)
                      : kip      ? word(header + 8)
                                 : len;
      check(dest >= end && src <= file.size() && stored <= file.size() - src &&
            len <= INT_MAX && stored <= INT_MAX);
      if (!i) {
        start = dest;
        textSize = len;
        check(len > 0);
      }
      if (i == 1) {
        ro = dest;
        roSize = len;
      }
      end = dest + len;
      resize(end);
      cursor += stored;
      if (compressed)
        check(LZ4_decompress_safe((const char *)file.data() + src,
                                  (char *)image.data() + dest, int(stored),
                                  int(len)) == int(len));
      else if (kip && (file[31] & (1 << i)))
        blz(file.subspan(src, stored), std::span(image).subspan(dest, len));
      else {
        check(stored == len);
        memcpy(image.data() + dest, file.data() + src, len);
      }
    }
    if (kip) {
      check(word(0x50) >= end);
      resize(size_t(word(0x50)) + word(0x54));
    } else
      resize(end + word(nro ? 0x38 : 0x3c));
  }
  std::span<const uint8_t> id;
  if (nso || nro) {
    check(file.size() >= 0x60);
    id = file.subspan(0x40, 32);
  }
  if (nso)
    apply_build_patches(std::span(image).first(end), id, o.patchRoots);
  if (o.gates)
    restore_gates(image, 0, *o.gates);
  patch(image, o.patches, id);
  patch(image, o.fpsPatches, id);
  return {std::move(image), start, textSize, ro, roSize};
}
Module load(Memory &m, uint64_t base, std::span<const uint8_t> file,
            const LoadOptions &o) {
  auto [image, start, textSize, ro, roSize] =
      unpack(file, o, m.vm ? UINT32_MAX : m.bytes.size());
  check(m.map(base, image.size(), 2) != nullptr);
  auto d = std::make_unique<Dispatcher>(
      base + start, std::span(image).subspan(start, textSize));
  for (auto imp : o.imports) {
    check(imp.offset < image.size());
    d->bind(base + imp.offset, imp.service, imp.command);
  }
  check(o.entry < image.size());
  d->compile(base + o.entry);
  for (auto off : o.exports) {
    check(off < image.size());
    d->compile(base + off);
  }
  std::lock_guard guard(m.lock);
  memcpy(m.map(base, image.size()), image.data(), image.size());
  ++m.epoch;
  return {base + o.entry, image.size(), std::move(d)};
}
} // namespace pc::cpu
