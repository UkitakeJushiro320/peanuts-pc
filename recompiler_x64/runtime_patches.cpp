#include "runtime_patches.h"
#include "boot_trace_harness.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string_view>
namespace pc::cpu {
namespace fs = std::filesystem;
namespace {
std::string lower(std::string s) {
  for (auto &c : s)
    c = char(std::tolower((unsigned char)c));
  return s;
}
bool matches(const fs::path &path, const std::string &id) {
  auto ext = lower(path.extension().string());
  if (ext != ".ips" && ext != ".ips32")
    return false;
  auto stem = lower(path.stem().string());
  return stem.size() >= 16 && stem.size() % 2 == 0 && id.starts_with(stem) &&
         (stem.size() == 16 ||
          id.find_first_not_of('0', stem.size()) == std::string::npos);
}
struct Record {
  size_t offset, count;
  std::span<const uint8_t> literal;
  uint8_t value;
};
} // namespace
static std::vector<Record> parse(size_t limit, std::span<const uint8_t> bytes) {
  auto take = [&](size_t n) {
    if (n > bytes.size())
      throw std::invalid_argument("truncated IPS record");
    auto part = bytes.first(n);
    bytes = bytes.subspan(n);
    return part;
  };
  auto number = [&](unsigned width) {
    uint32_t x = 0;
    for (auto b : take(width))
      x = (x << 8) | b;
    return x;
  };
  auto magic = std::string_view((const char *)take(5).data(), 5);
  bool wide = magic == "IPS32";
  if (!wide && magic != "PATCH")
    throw std::invalid_argument("invalid IPS magic");
  std::vector<Record> records;
  // Validate the complete stream before applying writes, including RLE ranges.
  for (;;) {
    uint64_t from = number(wide ? 4 : 3);
    if (from == (wide ? 0x45454f46u : 0x454f46u))
      break;
    size_t count = number(2);
    std::span<const uint8_t> literal;
    uint8_t value = 0;
    if (count)
      literal = take(count);
    else {
      count = number(2);
      value = uint8_t(number(1));
      if (!count)
        throw std::invalid_argument("empty IPS run");
    }
    size_t skip = from < 0x100 ? 0x100 - from : 0;
    if (skip >= count)
      continue;
    size_t offset = from + skip - 0x100;
    count -= skip;
    if (offset > limit || count > limit - offset)
      throw std::invalid_argument("IPS outside initialized NSO image");
    records.push_back({offset, count,
                       literal.empty() ? literal : literal.subspan(skip),
                       value});
  }
  return records;
}
static void writeRecords(std::span<uint8_t> image,
                         const std::vector<Record> &records) {
  for (auto &r : records) {
    auto dest = image.subspan(r.offset, r.count);
    if (r.literal.empty())
      std::fill(dest.begin(), dest.end(), r.value);
    else
      std::copy(r.literal.begin(), r.literal.end(), dest.begin());
  }
}
void apply_ips(std::span<uint8_t> image, std::span<const uint8_t> bytes) {
  writeRecords(image, parse(image.size(), bytes));
}
void apply_build_patches(std::span<uint8_t> image,
                         std::span<const uint8_t> build,
                         std::span<const fs::path> roots) {
  if (build.size() != 32 ||
      std::all_of(build.begin(), build.end(), [](auto v) { return v == 0; }))
    return;
  constexpr char hex[] = "0123456789abcdef";
  std::string id;
  for (auto b : build) {
    id += hex[b >> 4];
    id += hex[b & 15];
  }
  std::map<size_t, size_t> covered;
  for (auto &root : roots) {
    if (!fs::is_directory(root))
      continue;
    std::vector<fs::path> files;
    auto collect = [&](const fs::directory_entry &e) {
      if (!e.is_symlink() && e.is_regular_file() && matches(e.path(), id))
        files.push_back(e.path());
    };
    for (auto &e : fs::directory_iterator(root)) {
      collect(e);
      if (root.filename() == "exefs_patches" && !e.is_symlink() &&
          e.is_directory())
        for (auto &child : fs::directory_iterator(e.path()))
          collect(child);
    }
    std::sort(files.begin(), files.end());
    for (auto &p : files) {
      std::ifstream f(p, std::ios::binary);
      if (!f)
        throw std::runtime_error("cannot read " + p.string());
      std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(f), {});
      try {
        auto records = parse(image.size(), bytes);
        // Later records win, as in dm/tools/ips.py. Report overlaps once per
        // file.
        bool conflict = false;
        for (auto &rec : records) {
          auto first = rec.offset, last = first + rec.count;
          auto it = covered.lower_bound(first);
          if (it != covered.begin() && std::prev(it)->second > first)
            --it;
          while (it != covered.end() && it->first < last) {
            conflict = true;
            first = std::min(first, it->first);
            last = std::max(last, it->second);
            it = covered.erase(it);
          }
          covered.emplace(first, last);
        }
        if (conflict)
          std::clog << "IPS overlap (last write wins): " << p << '\n';
        writeRecords(image, records);
        if (auto t = BootTrace::current)
          t->event("patch", ",\"path\":" + quote(p.string()) +
                                ",\"records\":" + num(records.size()));
      } catch (const std::invalid_argument &e) {
        throw std::invalid_argument(p.string() + ": " + e.what());
      }
    }
  }
}
} // namespace pc::cpu
