#include "block_dispatcher.h"
#include "boot_trace_harness.h"
#include "guest_vmem.h"
#ifdef _WIN32
#include "guest_fault.h"
#endif
#include <algorithm>
#include <cstring>
#include <stdexcept>
namespace pc::cpu {
Dispatcher::Dispatcher(uint64_t addr, std::span<const uint8_t> bytes)
    : base(addr), text(bytes.size() / 4), slots(text.size()) {
  if (addr % 4 || bytes.empty() || bytes.size() % 4 ||
      bytes.size() > UINT64_MAX - addr)
    throw std::invalid_argument("invalid text");
  memcpy(text.data(), bytes.data(), bytes.size());
}
void Dispatcher::insert(uint64_t pc, std::unique_ptr<Block> b) {
  auto index = (pc - base) / 4;
  if (pc % 4 || index >= slots.size() || slots[index])
    throw std::invalid_argument("invalid block address");
  slots[index] = blocks.emplace(pc, std::move(b)).first->second->native();
}
std::unique_ptr<Dispatcher> Dispatcher::fork() const {
  std::lock_guard guard(snapshot);
  auto other = std::make_unique<Dispatcher>(
      base,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(text.data()),
                               text.size() * 4));
  for (auto b : bindings)
    other->bind(b.pc, b.service, b.id);
  return other;
}
void Dispatcher::bind(uint64_t pc, Service service, uint32_t id) {
  insert(pc, std::make_unique<Block>(pc, service, id));
  bindings.push_back({pc, service, id});
}
void Dispatcher::compile(uint64_t pc) {
  if (blocks.contains(pc))
    return;
  size_t start = (pc - base) / 4, end = start;
  if (pc % 4 || start >= text.size())
    throw std::invalid_argument("outside text");
  while (end < text.size() && end - start < 256 &&
         (end == start || (base + end * 4) % 4096) && !slots[end]) {
    auto w = text[end++];
    if ((w & 0x7c000000) == 0x14000000 || (w & 0x7c000000) == 0x34000000 ||
        w >> 24 == 0x54 || w >> 24 == 0xd6 || w >> 24 == 0xd4)
      break;
  }
  insert(pc,
         std::unique_ptr<Block>(new Block(
             pc, std::span(text).subspan(start, end - start), base, slots)));
}
Result Dispatcher::run(Arm64State &s, Memory &m, const Bridge &bridge,
                       uint64_t budget) {
#ifdef _WIN32
  GuestFaultScope diagnostics(m.vm, &s.pc);
#endif
  static const std::atomic_uint64_t fixed{0};
  Chain chain{budget,
              base,
              text.size() * 4,
              slots.data(),
              m.vm ? &m.vm->revision : &fixed,
              0};
  auto t = BootTrace::current;
  while (chain.remaining) {
    if (t && t->halted)
      return Result::unbound;
    try {
      if (m.vm) {
        std::lock_guard guard(m.lock);
        chain.expected = chain.generation->load();
        if (version != chain.expected) {
          blocks.clear();
          std::fill(slots.begin(), slots.end(), nullptr);
          version = chain.expected;
        }
        if (s.pc < base || s.pc - base >= chain.length || s.pc % 4)
          return Result::bad_pc;
        if (!blocks.contains(s.pc)) {
          size_t length = std::min<uint64_t>(4096 - s.pc % 4096,
                                             chain.length - (s.pc - base));
          auto ptr = m.map(s.pc, length, 5);
          if (!ptr)
            return Result::fault;
          std::lock_guard snapshotGuard(snapshot);
          memcpy(text.data() + (s.pc - base) / 4, ptr, length);
          for (auto b : bindings)
            if (b.pc >= s.pc && b.pc - s.pc < length && !blocks.contains(b.pc))
              insert(b.pc, std::make_unique<Block>(b.pc, b.service, b.id));
        }
      }
      compile(s.pc);
    } catch (const std::invalid_argument &) {
      if (t && s.pc >= base && s.pc - base < chain.length)
        t->stop("opcode", ",\"opcode\":" + num(text[(s.pc - base) / 4]));
      return Result::bad_pc;
    }
    auto before = chain.remaining;
    // Trace every executed block boundary, including cached native tail edges.
    bool tracing = t && t->detailed && t->out.is_open();
    if (tracing) {
      t->enter(s.pc, text[(s.pc - base) / 4]);
      chain.remaining = 1;
    }
    auto result = blocks.at(s.pc)->chained(s, m, bridge, &chain);
    if (t) {
      if (tracing)
        chain.remaining = before - 1;
      t->blocks +=
          tracing ? 1 : before - chain.remaining + (result != Result::ok);
      if (result == Result::fault || result == Result::bad_pc)
        t->stop("guest_fault");
    }
    if (result != Result::ok)
      return result;
  }
  return Result::budget;
}
} // namespace pc::cpu
