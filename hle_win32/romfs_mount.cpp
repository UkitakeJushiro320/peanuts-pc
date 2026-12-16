#include "romfs_mount.h"
#define DM_ROMFS_INDEX_ONLY
#include "../dm/host/romfs_image.h"
#include "../dm/peanuts/import/nximport.h"
#include "win32_compat.h"
#include <algorithm>
#include <fstream>
#include <map>
#include <stdexcept>
#ifndef _WIN32
#include <dlfcn.h>
#endif
namespace pc::cpu {
namespace fs = std::filesystem;
namespace {
void require(bool ok) {
  if (!ok)
    throw std::runtime_error("invalid or inaccessible RomFS data");
}
std::string relativeName(std::string_view path) {
  require(path.starts_with("rom:/") && path.size() <= 0x1000);
  path.remove_prefix(5);
  std::string result;
  while (!path.empty()) {
    auto end = path.find('/');
    auto piece = path.substr(0, end);
    require(!piece.empty() && piece.size() <= 0x300 && piece.back() != '.' &&
            piece.back() != ' ' && piece.find_first_of(":\\") == piece.npos &&
            piece.find('\0') == piece.npos);
    if (!result.empty())
      result += '/';
    result += piece;
    if (end == path.npos)
      break;
    path.remove_prefix(end + 1);
  }
  return result;
}
std::string utf8(const fs::path &p) {
  auto s = p.u8string();
  return {reinterpret_cast<const char *>(s.data()), s.size()};
}
void fetch(std::ifstream &f, uint64_t offset, void *data, size_t bytes) {
  if (!bytes)
    return;
  require(bool(f.seekg(offset).read(static_cast<char *>(data), bytes)));
}
struct Directory : RomfsMount::Provider {
  fs::path root;
  explicit Directory(const fs::path &dir) : root(fs::canonical(dir)) {}
  fs::path resolve(const std::string &name) const {
    auto path = root;
    for (auto &component : fs::u8path(name)) {
      path /= component;
      require(!fs::is_symlink(fs::symlink_status(path)));
#ifdef _WIN32
      auto flags = GetFileAttributesW(path.c_str());
      require(flags == INVALID_FILE_ATTRIBUTES ||
              !(flags & FILE_ATTRIBUTE_REPARSE_POINT));
#endif
    }
    return path;
  }
  std::optional<FileEntry> stat(const std::string &name) const override {
    auto path = resolve(name);
    if (fs::is_directory(path))
      return FileEntry{utf8(path.filename()), 0, true};
    if (!fs::is_regular_file(path))
      return {};
    return FileEntry{utf8(path.filename()), fs::file_size(path), false};
  }
  std::vector<FileEntry> list(const std::string &name) const override {
    std::vector<FileEntry> entries;
    for (auto &e : fs::directory_iterator(resolve(name))) {
      auto leaf = utf8(e.path().filename());
      if (e.is_symlink())
        continue;
      auto entry = stat(name.empty() ? leaf : name + "/" + leaf);
      if (entry)
        entries.push_back(*entry);
    }
    return entries;
  }
  size_t read(const std::string &name, uint64_t offset,
              std::span<uint8_t> dest) const override {
    std::ifstream input(resolve(name), std::ios::binary);
    require(bool(input));
    fetch(input, offset, dest.data(), dest.size());
    return dest.size();
  }
};
struct ImageProvider : RomfsMount::Provider {
  fs::path file;
  std::vector<img_ent> entries;
  std::string pool;
  explicit ImageProvider(const fs::path &path) : file(path) {
    std::ifstream in(path, std::ios::binary);
    uint64_t h[4];
    fetch(in, 0, h, sizeof h);
    auto length = fs::file_size(path);
    auto offset = h[1], size = h[2], n = h[3];
    require(!memcmp(h, "DMROMFS1", 8) && offset >= 32 && offset <= length &&
            size == length - offset && n && n <= UINT32_MAX &&
            n <= size / sizeof(img_ent));
    entries.resize(n);
    size_t table = n * sizeof(img_ent);
    pool.resize(size - table);
    fetch(in, offset, entries.data(), table);
    fetch(in, offset + table, pool.data(), pool.size());
    romfs_img index{};
    index.n = n;
    index.e = entries.data();
    index.names = pool.data();
    require(romfs_index_valid(&index, size, offset));
  }
  std::string_view leaf(const img_ent &e) const {
    return {pool.data() + e.name, e.nlen};
  }
  const img_ent *lookup(std::string_view name) const {
    auto entry = entries.data();
    while (!name.empty()) {
      if (entry->type)
        return nullptr;
      auto end = name.find('/');
      auto part = name.substr(0, end);
      auto first = entries.data() + entry->a, last = first + entry->b;
      entry = std::lower_bound(first, last, part,
                               [&](auto &e, auto p) { return leaf(e) < p; });
      if (entry == last || leaf(*entry) != part)
        return nullptr;
      if (end == name.npos)
        break;
      name.remove_prefix(end + 1);
    }
    return entry;
  }
  FileEntry meta(const img_ent &e) const {
    return {std::string(leaf(e)), e.type ? e.b : 0, !e.type};
  }
  std::optional<FileEntry> stat(const std::string &name) const override {
    if (auto e = lookup(name))
      return meta(*e);
    return {};
  }
  std::vector<FileEntry> list(const std::string &name) const override {
    auto d = lookup(name);
    require(d && !d->type);
    std::vector<FileEntry> result;
    for (size_t j = 0; j < d->b; j++)
      result.push_back(meta(entries[d->a + j]));
    return result;
  }
  size_t read(const std::string &name, uint64_t offset,
              std::span<uint8_t> dest) const override {
    auto e = lookup(name);
    require(e && e->type && !e->flags);
    std::ifstream f(file, std::ios::binary);
    fetch(f, e->a + offset, dest.data(), dest.size());
    return dest.size();
  }
};
// Keep libnximport optional for extracted games. Resolve the C ABI beside the
// player, never from an untrusted title directory or the current directory.
struct Library {
#ifdef _WIN32
  HMODULE module{};
  Library() {
    wchar_t exe[32768];
    auto n = GetModuleFileNameW(nullptr, exe, 32768);
    require(n && n < 32768);
    auto root = fs::path(exe).parent_path();
    for (auto name : {L"nximport.dll", L"libnximport.dll"}) {
      module = LoadLibraryExW((root / name).c_str(), nullptr,
                              LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                  LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (module)
        break;
    }
  }
  ~Library() {
    if (module)
      FreeLibrary(module);
  }
  template <class F> F symbol(const char *name) {
    auto p = module ? GetProcAddress(module, name) : nullptr;
#else
  void *module =
      dlopen((fs::canonical("/proc/self/exe").parent_path() / "libnximport.so")
                 .c_str(),
             RTLD_NOW | RTLD_LOCAL);
  ~Library() {
    if (module)
      dlclose(module);
  }
  template <class F> F symbol(const char *name) {
    auto p = module ? dlsym(module, name) : nullptr;
#endif
    if (!p)
      throw std::runtime_error(
          std::string("Missing libnximport beside player or missing export: ") +
          name);
    return reinterpret_cast<F>(p);
  }
};
struct Direct : RomfsMount::Provider {
  Library lib;
#define NX_API(name)                                                           \
  decltype(&nximport_romfs_##name) name =                                      \
      lib.symbol<decltype(&nximport_romfs_##name)>("nximport_romfs_" #name)
  NX_API(open);
  NX_API(close);
  NX_API(count);
  NX_API(entries);
  NX_API(names);
  NX_API(find);
  decltype(&nximport_romfs_read) readBytes =
      lib.symbol<decltype(&nximport_romfs_read)>("nximport_romfs_read");
#undef NX_API
  std::unique_ptr<NxRomfs, decltype(close)> rom;
  explicit Direct(const std::string &spec) : rom(open(spec.c_str()), close) {
    if (!rom)
      throw std::runtime_error("nximport could not mount RomFS; check dump and "
                               "importer configuration");
  }
  FileEntry meta(uint64_t i) const {
    require(i < count(rom.get()));
    auto e = entries(rom.get())[i];
    uint64_t len;
    auto pool = names(rom.get(), &len);
    require(uint64_t(e.name_off) + e.name_len <= len);
    return {std::string(pool + e.name_off, e.name_len), e.is_dir ? 0 : e.size,
            bool(e.is_dir)};
  }
  std::optional<FileEntry> stat(const std::string &name) const override {
    auto i = find(rom.get(), name.c_str());
    if (i < 0)
      return {};
    return meta(i);
  }
  std::vector<FileEntry> list(const std::string &name) const override {
    auto i = find(rom.get(), name.c_str());
    require(i >= 0);
    auto e = entries(rom.get())[i];
    require(e.is_dir);
    std::vector<FileEntry> out;
    for (uint64_t j = 0; j < e.size; j++)
      out.push_back(meta(e.first + j));
    return out;
  }
  size_t read(const std::string &name, uint64_t off,
              std::span<uint8_t> dest) const override {
    auto i = find(rom.get(), name.c_str());
    require(i >= 0);
    auto n = readBytes(rom.get(), i, off, dest.data(), dest.size());
    require(n >= 0 && uint64_t(n) <= dest.size());
    return size_t(n);
  }
};
} // namespace
void RomfsMount::add(const fs::path &path) {
  if (fs::is_directory(path))
    layers.push_back(std::make_unique<Directory>(path));
  else
    layers.push_back(std::make_unique<ImageProvider>(path));
}
void RomfsMount::direct(const std::string &spec) {
  layers.push_back(std::make_unique<Direct>(spec));
}
std::optional<FileEntry> RomfsMount::stat(std::string_view path) const {
  auto name = relativeName(path);
  for (auto &p : layers)
    if (auto e = p->stat(name))
      return e;
  return {};
}
size_t RomfsMount::read(std::string_view path, uint64_t offset,
                        std::span<uint8_t> out) const {
  auto name = relativeName(path);
  for (auto &p : layers)
    if (auto e = p->stat(name)) {
      require(!e->directory);
      if (offset >= e->size)
        return 0;
      return p->read(
          name, offset,
          out.first(std::min<uint64_t>(out.size(), e->size - offset)));
    }
  throw std::runtime_error("RomFS path not found");
}
std::vector<FileEntry> RomfsMount::list(std::string_view path) const {
  auto name = relativeName(path);
  std::map<std::string, FileEntry> merged;
  for (auto &p : layers)
    if (auto e = p->stat(name)) {
      if (!e->directory)
        break;
      for (auto &child : p->list(name))
        merged.try_emplace(child.name, child);
    }
  std::vector<FileEntry> out;
  for (auto &[key, value] : merged)
    out.push_back(value);
  return out;
}
} // namespace pc::cpu
