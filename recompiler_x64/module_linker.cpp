#include "module_linker.h"
#include "boot_trace_harness.h"
#include "guest_vmem.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <set>
namespace pc::cpu {
namespace {
using U = uint64_t;
const std::vector<std::string> order = {
    "rtld",    "main",    "subsdk0", "subsdk1", "subsdk2", "subsdk3", "subsdk4",
    "subsdk5", "subsdk6", "subsdk7", "subsdk8", "subsdk9", "sdk"};
void require(bool ok) {
  if (!ok)
    throw std::invalid_argument("invalid NSO dynamic metadata");
}
U align(U n) { return (n + 4095) & ~U(4095); }
struct Sym {
  uint32_t name;
  uint8_t info, other;
  uint16_t section;
  U value, size;
};
struct Rela {
  U where, info, add;
};
struct Dynamic {
  Image &image;
  U base;
  std::map<U, U> tags;
  std::vector<std::pair<Sym, std::string>> syms;
  void range(U pos, U n) {
    require(pos <= image.bytes.size() && n <= image.bytes.size() - pos);
  }
  template <class T> T read(U pos) {
    T x;
    range(pos, sizeof x);
    memcpy(&x, image.bytes.data() + pos, sizeof x);
    return x;
  }
  void write(U pos, U v, uint32_t type = 0) {
    range(pos, 8);
    memcpy(image.bytes.data() + pos, &v, 8);
    if (auto t = BootTrace::current; t && t->out.is_open())
      t->event("relocation", ",\"base\":" + num(base) +
                                 ",\"offset\":" + num(pos) +
                                 ",\"value\":" + num(v) + ",\"kind\":" +
                                 quote(type == 257    ? "R_AARCH64_ABS64"
                                       : type == 1025 ? "R_AARCH64_GLOB_DAT"
                                       : type == 1026 ? "R_AARCH64_JUMP_SLOT"
                                       : type == 1027 ? "R_AARCH64_RELATIVE"
                                                      : "RELR"));
  }
  Dynamic(Image &im, U at) : image(im), base(at) {
    U mod = read<uint32_t>(4);
    if (!mod)
      return;
    require(read<uint32_t>(mod) == 0x30444f4d);
    U pos = mod + read<int32_t>(mod + 4);
    for (;; pos += 16) {
      range(pos, 16);
      U tag = read<U>(pos);
      if (!tag)
        break;
      tags[tag] = read<U>(pos + 8);
    }
    if (!tags[6])
      return;
    auto table = tags[6], strings = tags[5];
    require(!tags[11] || tags[11] == 24);
    range(strings, tags[10]);
    range(table, 0);
    U count;
    if (tags[4]) {
      range(tags[4], 8);
      count = read<uint32_t>(tags[4] + 4);
    } else {
      require(strings >= table);
      count = (strings - table) / 24;
    }
    require(count <= image.bytes.size() / 24);
    range(table, count * 24);
    for (U j = 0; j < count; j++) {
      auto sym = read<Sym>(table + 24 * j);
      require(sym.name < tags[10]);
      auto name = (const char *)image.bytes.data() + strings + sym.name;
      auto end = (const char *)memchr(name, 0, tags[10] - sym.name);
      require(end);
      syms.emplace_back(sym, std::string(name, end));
    }
  }
  U address(Sym s) {
    if (s.section == 0xfff1)
      return s.value;
    range(s.value, 0);
    return base + s.value;
  }
  void relocate(const std::map<std::string, U> &defs) {
    require(!tags[9] || tags[9] == 24);
    require(!tags[20] || tags[20] == 7);
    for (auto [pos, len] :
         {std::pair{tags[7], tags[8]}, std::pair{tags[23], tags[2]}}) {
      range(pos, len);
      require(len % 24 == 0);
      for (U j = 0; j < len; j += 24) {
        auto rel = read<Rela>(pos + j);
        auto type = uint32_t(rel.info);
        if (!type)
          continue;
        if (type == 1027) {
          write(rel.where, base + rel.add, type);
          continue;
        }
        if (type != 257 && type != 1025 && type != 1026)
          throw std::invalid_argument("unsupported relocation " +
                                      std::to_string(type));
        auto idx = rel.info >> 32;
        require(idx < syms.size());
        auto &[sym, name] = syms[idx];
        U value = 0;
        if (sym.section && (!(sym.info >> 4) || (sym.other & 3)))
          value = address(sym);
        else if (auto found = defs.find(name); found != defs.end())
          value = found->second;
        else if (sym.section)
          value = address(sym);
        else if (idx && (sym.info >> 4) != 2)
          throw std::runtime_error("unresolved R_AARCH64_" + num(type) +
                                   " at " + num(base + rel.where) + ": " +
                                   name);
        write(rel.where, value + rel.add, type);
      }
    }
    U pos = tags[36], len = tags[35], cursor = 0;
    range(pos, len);
    require(len % 8 == 0);
    for (U j = 0; j < len; j += 8) {
      auto v = read<U>(pos + j);
      if (!(v & 1)) {
        write(v, read<U>(v) + base);
        cursor = v + 8;
      } else {
        require(cursor != 0);
        for (int bit = 1; bit < 64; bit++, cursor += 8)
          if (v & (U(1) << bit))
            write(cursor, read<U>(cursor) + base);
      }
    }
  }
};
} // namespace
Program link_modules(Memory &m, U base, std::vector<Object> objects,
                     const Overrides &hooks) {
  require(base % 4096 == 0 && !objects.empty());
  auto rank = [](auto &o) {
    return std::find(order.begin(), order.end(), o.name);
  };
  std::sort(objects.begin(), objects.end(),
            [&](auto &a, auto &b) { return rank(a) < rank(b); });
  Program p{};
  U n = 0;
  std::vector<Dynamic> modules;
  std::set<std::string> weak;
  for (auto &o : objects) {
    auto &im = o.image;
    require(rank(o) != order.end() && !p.bases.contains(o.name) && im.size &&
            im.start <= im.bytes.size() &&
            im.size <= im.bytes.size() - im.start && im.size % 4 == 0);
    require(align(im.bytes.size()) <= UINT32_MAX - n &&
            base <= UINT64_MAX - n - align(im.bytes.size()));
    p.bases[o.name] = base + n;
    if (auto t = BootTrace::current) {
      t->modules[base + n] = {o.name, im.bytes.size()};
      t->event("module",
               ",\"name\":" + quote(o.name) + ",\"base\":" + num(base + n));
    }
    auto &d = modules.emplace_back(im, base + n);
    n += align(im.bytes.size());
    for (auto &[sym, name] : d.syms) {
      auto binding = sym.info >> 4;
      if (!sym.section || name.empty() || !binding || (sym.other & 3) == 2)
        continue;
      if (!p.symbols.contains(name) || (binding == 1 && weak.contains(name))) {
        p.symbols[name] = d.address(sym);
        if (binding == 2)
          weak.insert(name);
        else
          weak.erase(name);
      }
    }
  }
  require(p.bases.contains("main"));
  // Match the exact exported names in dm/host/hle_oe.c, hle_time.c and
  // hle_account.c.
  const Overrides sdk = {
      {"_ZN2nn2fs22QueryMountRomCacheSizeEPm", {Service::fs, 4}},
      {"_ZN2nn2fs8MountRomEPKcPvm", {Service::fs, 5}},
      {"_ZN2nn2fs22QueryMountRomCacheSizeEPmi", {Service::fs, 4}},
      {"_ZN2nn2fs7UnmountEPKc", {Service::fs, 6}},
      {"_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {Service::fs, 8}},
      {"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {Service::fs, 9}},
      {"_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE",
       {Service::fs, 18}},
      {"_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", {Service::fs, 10}},
      {"_ZN2nn2fs9FlushFileENS0_10FileHandleE", {Service::fs, 19}},
      {"_ZN2nn2fs9CloseFileENS0_10FileHandleE", {Service::fs, 11}},
      {"_ZN2nn2fs10CreateFileEPKcl", {Service::fs, 16}},
      {"_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc",
       {Service::fs, 7}},
      {"_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci",
       {Service::fs, 12}},
      {"_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_"
       "15DirectoryHandleEl",
       {Service::fs, 13}},
      {"_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE", {Service::fs, 15}},
      {"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvmRKNS0_10ReadOptionE",
       {Service::fs, 17}},
      {"_ZN2nn2fs8MountRomEPKc", {Service::fs, 5}},
      {"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", {Service::fs, 17}},
      {"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvmRKNS0_10ReadOptionE",
       {Service::fs, 9}},
      {"_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE",
       {Service::fs, 14}},
      {"_ZN2nn2oe16GetOperationModeEv", {Service::am, 1}},
      {"_ZN2nn2oe18GetPerformanceModeEv", {Service::am, 2}},
      {"_ZN2nn2oe20GetCurrentFocusStateEv", {Service::am, 0}},
      {"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE",
       {Service::am, 3}},
      {"_ZN2nn4time25AdjustableUserSystemClock14GetCurrentTimeEPNS0_"
       "9PosixTimeE",
       {Service::am, 3}},
      {"_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE",
       {Service::am, 4}}};
  Overrides bindings = hooks;
  for (auto &mod : modules)
    for (auto &[sym, name] : mod.syms)
      if (sdk.contains(name))
        bindings.try_emplace(name, sdk.at(name));
  std::vector<std::pair<U, Thunk>> thunks;
  U end = n;
  for (auto &[name, h] : bindings) {
    p.symbols[name] = base + end;
    if (auto t = BootTrace::current)
      t->symbols[base + end] = name;
    thunks.emplace_back(base + end, h);
    end += 4;
  }
  if (auto t = BootTrace::current)
    for (auto name : {"nvnQueuePresentTexture", "nvnWindowPresentTexture"})
      if (p.symbols.contains(name))
        t->presents[p.symbols.at(name)] = name;
  require(end <= UINT32_MAX && base <= UINT64_MAX - align(end));
  std::vector<uint8_t> code(end);
  for (auto &d : modules) {
    d.relocate(p.symbols);
    auto &im = d.image;
    memcpy(code.data() + (d.base - base) + im.start, im.bytes.data() + im.start,
           im.size);
  }
  auto dispatch = std::make_unique<Dispatcher>(base, code);
  for (auto [pc, h] : thunks)
    dispatch->bind(pc, h.group, h.command);
  auto entry = base + objects.front().image.start;
  if (!BootTrace::current)
    dispatch->compile(entry);
  for (auto &d : modules)
    for (auto &[sym, name] : d.syms)
      if (sym.section && (sym.info & 15) == 2 && (sym.info >> 4) &&
          sym.value >= d.image.start &&
          sym.value - d.image.start < d.image.size && sym.value % 4 == 0) {
        try {
          dispatch->compile(d.base + sym.value);
        } catch (const std::invalid_argument
                     &) { /* Unsupported exports fault only when reached. */
        }
      }
  std::lock_guard g(m.lock);
  if (m.vm)
    require(m.vm->commit(base, align(end), GuestVmem::rw, GuestVmem::codeData));
  else
    require(m.map(base, end, 2));
  for (auto &d : modules) {
    auto &im = d.image;
    memcpy(m.map(d.base, im.bytes.size(), 2), im.bytes.data(), im.bytes.size());
    if (m.vm) {
      require(m.vm->protect(d.base + im.start, align(im.size), GuestVmem::rx));
      if (im.roSize && im.roOffset % 4096 == 0)
        require(m.vm->protect(d.base + im.roOffset, align(im.roSize),
                              GuestVmem::r));
    }
  }
  if (m.vm && end > n)
    require(m.vm->protect(base + n, align(end - n), GuestVmem::rx));
  ++m.epoch;
  p.module = {entry, align(end), std::move(dispatch)};
  return p;
}
Program load_directory(Memory &m, U base, const std::filesystem::path &root,
                       const Overrides &overrides,
                       const std::filesystem::path &modRoot,
                       const std::filesystem::path &profile,
                       std::atomic<int> *stage) {
  std::vector<Object> objects;
  auto dir =
      std::filesystem::is_directory(root / "exefs") ? root / "exefs" : root;
  std::vector<std::filesystem::path> roots{dir,
                                           dir.parent_path() / "exefs_patches"};
  if (!profile.empty()) {
    roots.push_back(profile / "exefs");
    roots.push_back(profile / "exefs_patches");
  }
  if (!modRoot.empty()) {
    roots.push_back(modRoot / "exefs");
    roots.push_back(modRoot / "exefs_patches");
  }
  for (auto &name : order) {
    auto path = dir / name;
    if (!std::filesystem::exists(path))
      path += ".nso";
    if (!std::filesystem::exists(path))
      continue;
    auto read = [](auto p) {
      std::ifstream f(p, std::ios::binary);
      if (!f)
        throw std::runtime_error("cannot read " + p.string());
      return std::string(std::istreambuf_iterator<char>(f), {});
    };
    auto bytes = read(path);
    LoadOptions o;
    o.patchRoots = roots;
    std::string mods, fps;
    auto mp = dir / (name + ".pchtxt"), fp = dir / (name + ".fps.pchtxt");
    for (auto &folder : roots)
      if (folder.filename() != "exefs_patches") {
        if (exists(folder / mp.filename()))
          mp = folder / mp.filename();
        if (exists(folder / fp.filename()))
          fp = folder / fp.filename();
      }
    if (exists(mp))
      o.patches = mods = read(mp);
    if (exists(fp))
      o.fpsPatches = fps = read(fp);
    objects.push_back(
        {name,
         unpack({(const uint8_t *)bytes.data(), bytes.size()}, o, 1ull << 30)});
    if (auto t = BootTrace::current) {
      for (auto &path : {mp, fp})
        if (exists(path))
          t->event("patch", ",\"path\":" + quote(path.string()));
    }
  }
  if (stage)
    *stage = 3;
  return link_modules(m, base, std::move(objects), overrides);
}
} // namespace pc::cpu
