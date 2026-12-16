#include "filesystem_service.h"
#include "boot_trace_harness.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <stdexcept>
namespace pc::cpu {
namespace fs = std::filesystem;
namespace {
using U = uint64_t;
struct Entry {
  char name[0x304];
  uint8_t type, pad[3];
  int64_t size;
};
static_assert(sizeof(Entry) == 0x310 && offsetof(Entry, size) == 0x308);
struct BadAddress {};
constexpr uint32_t missing = 0x202, exists = 0x402, failed = 0xf601;
} // namespace
void FilesystemService::saveRoot(fs::path dir) {
  fs::create_directories(dir);
  saves = fs::canonical(dir);
}
Result FilesystemService::invoke(Arm64State &s, Memory &m, uint32_t cmd) {
  std::lock_guard lock(m.lock);
  auto x = s.x;
  auto finish = [&](uint32_t result) {
    x[0] = result;
    return Result::ok;
  };
  auto mem = [&](U address, size_t n, bool write) {
    auto p = m.map(address, n, write ? 2 : 1);
    if (!p)
      throw BadAddress{};
    if (write)
      ++m.epoch;
    return p;
  };
  auto store = [&](U address, auto value) {
    memcpy(mem(address, sizeof value, true), &value, sizeof value);
  };
  auto string = [&](U address) {
    std::string name;
    for (unsigned i = 0; i < 0x1000; i++) {
      if (address > UINT64_MAX - i)
        throw BadAddress{};
      auto c = *mem(address + i, 1, false);
      if (!c)
        return name;
      name += char(c);
    }
    throw BadAddress{};
  };
  auto savePath = [&](std::string_view path) {
    if (saves.empty() || !path.starts_with("save:/"))
      throw std::invalid_argument("not a save file");
    auto p = saves;
    path.remove_prefix(6);
    while (!path.empty()) {
      auto sep = path.find('/');
      auto part = path.substr(0, sep);
      if (part.empty() || part.back() == '.' || part.back() == ' ' ||
          part.find_first_of(":\\") != part.npos)
        throw std::invalid_argument("invalid path");
      p /= fs::u8path(part);
      if (fs::is_symlink(p))
        throw std::invalid_argument("save link");
      auto rel = fs::weakly_canonical(p).lexically_relative(saves);
      if (rel.empty() || *rel.begin() == "..")
        throw std::invalid_argument("save escape");
      if (sep == path.npos)
        break;
      path.remove_prefix(sep + 1);
    }
    return p;
  };
  try {
    if (cmd == 4) {
      store(x[0], U(4096));
      return finish(0);
    }
    if (cmd == 5 || cmd == 6) {
      if (string(x[0]) != "rom" || !rom.mounted())
        return finish(missing);
      mounted = cmd == 5;
      return finish(0);
    }
    if (cmd == 16) {
      auto file = savePath(string(x[0]));
      if (fs::exists(file))
        return finish(exists);
      if (x[1] > INT64_MAX)
        return finish(failed);
      std::ofstream stream(file, std::ios::binary);
      if (!stream)
        return finish(failed);
      stream.close();
      fs::resize_file(file, x[1]);
      return finish(0);
    }
    if (cmd == 7 || cmd == 8 || cmd == 12) {
      auto path = string(x[1]);
      if (auto t = BootTrace::current)
        t->event("fs_path",
                 ",\"command\":" + num(cmd) + ",\"path\":" + quote(path));
      bool save = path.starts_with("save:/");
      std::optional<FileEntry> entry;
      if (save) {
        auto p = savePath(path);
        if (fs::is_regular_file(p))
          entry = FileEntry{"", fs::file_size(p), false};
      } else if (mounted)
        entry = rom.stat(path);
      if (!entry)
        return finish(missing);
      if (cmd == 7) {
        store(x[0], uint32_t(!entry->directory));
        return finish(0);
      }
      if (entry->directory != (cmd == 12) || !x[2] ||
          (cmd == 8 && !save && x[2] != 1))
        return finish(failed);
      Handle handle{path, entry->size, uint32_t(x[2]), entry->directory, {}};
      if (handle.directory) {
        handle.entries = rom.list(path);
        std::erase_if(handle.entries, [&](auto &e) {
          return !(handle.mode & (e.directory ? 1 : 2));
        });
      }
      store(x[0], next);
      handles.emplace(next++, std::move(handle));
      return finish(0);
    }
    if (cmd == 11 || cmd == 15) {
      if (!handles.erase(x[0]))
        return finish(failed);
      return finish(0);
    }
    if (cmd != 9 && cmd != 10 && cmd != 13 && cmd != 14 && cmd != 17 &&
        cmd != 18 && cmd != 19)
      return Result::unbound;
    auto it = handles.find(x[cmd == 13                              ? 2
                             : (cmd == 9 || cmd == 10 || cmd == 14) ? 1
                                                                    : 0]);
    if (it == handles.end())
      return finish(failed);
    auto &h = it->second;
    if (h.directory) {
      if (cmd == 14) {
        store(x[0], U(h.entries.size()));
        return finish(0);
      }
      if (cmd != 13)
        return finish(failed);
      auto n = std::min<U>(x[3], h.entries.size() - h.cursor);
      if (n > SIZE_MAX / sizeof(Entry))
        return finish(failed);
      if (n) {
        auto out = mem(x[1], n * sizeof(Entry), true);
        for (size_t j = 0; j < n; j++) {
          auto &e = h.entries[h.cursor + j];
          Entry row{};
          if (e.name.size() > 0x300)
            return finish(failed);
          memcpy(row.name, e.name.data(), e.name.size());
          row.type = !e.directory;
          row.size = e.size;
          memcpy(out + j * sizeof row, &row, sizeof row);
        }
      }
      store(x[0], n);
      h.cursor += n;
      return finish(0);
    }
    if (cmd == 10) {
      store(x[0], h.size);
      return finish(0);
    }
    if (cmd == 19)
      return finish(0); // Saves are closed after each write.
    if (cmd == 18) {
      if (!(h.mode & 2) || !h.path.starts_with("save:/") || x[1] > INT64_MAX ||
          x[3] > 0x1000000)
        return finish(failed);
      std::fstream out(savePath(h.path),
                       std::ios::binary | std::ios::in | std::ios::out);
      if (!out.seekp(x[1]))
        return finish(failed);
      if (x[3] &&
          !out.write((const char *)mem(x[2], x[3], false), x[3]).flush())
        return finish(failed);
      h.size = std::max(h.size, x[1] + x[3]);
      return finish(0);
    }
    if ((cmd != 9 && cmd != 17) || !(h.mode & 1))
      return finish(failed);
    auto args = x + (cmd == 9 ? 1 : 0);
    auto off = args[1], amount = args[3];
    if (amount > 0x1000000 || off > INT64_MAX)
      return finish(failed);
    U got = 0;
    if (amount) {
      std::span<uint8_t> dest(mem(args[2], amount, true), amount);
      if (h.path.starts_with("save:/")) {
        std::ifstream in(savePath(h.path), std::ios::binary);
        if (!in.seekg(off))
          return finish(failed);
        in.read((char *)dest.data(), amount);
        got = in.gcount();
      } else
        got = rom.read(h.path, off, dest);
    }
    if (cmd == 9)
      store(x[0], got);
    else if (got != amount)
      return finish(failed);
    return finish(0);
  } catch (BadAddress &) {
    return Result::fault;
  } catch (const std::exception &) {
    return finish(failed);
  }
}
} // namespace pc::cpu
