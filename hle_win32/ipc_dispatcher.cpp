#include "ipc_dispatcher.h"
#include "boot_trace_harness.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>
#include <stdexcept>
namespace pc::cpu {
namespace {
using W = uint32_t;
using U = uint64_t;
bool systemService(const std::string &name) {
  static const std::set<std::string> system = {
      "apm", "set", "set:sys", "time:u", "lm", "pctl", "acc:u0"};
  return system.contains(name);
}
void check(bool ok) {
  if (!ok)
    throw std::invalid_argument("invalid IPC message");
}
const std::map<std::string, Service> services = {
    {"hid", Service::hid},        {"fsp-srv", Service::fs},
    {"nvdrv", Service::nvdrv},    {"vi:u", Service::vi},
    {"vi:m", Service::vi},        {"vi:s", Service::vi},
    {"audout:u", Service::audio}, {"audren:u", Service::audio},
    {"am", Service::am},          {"bsd:u", Service::socket}};
} // namespace
Message Message::parse(std::span<const W> words, bool domain) {
  size_t p = 0;
  auto take = [&]() {
    check(p < words.size());
    return words[p++];
  };
  W h = take(), meta = take();
  Message msg{};
  msg.type = h & 65535;
  msg.tipc = msg.type >= 16;
  if (meta >> 31) {
    auto handles = take();
    p += 2 * (handles & 1) + ((handles >> 1) & 15) + ((handles >> 5) & 15);
  }
  for (unsigned n = h >> 16 & 15; n; n--) {
    auto f = take(), addr = take();
    msg.buffers.push_back(
        {'X', addr | (U(f >> 12 & 15) << 32) | (U(f >> 6 & 7) << 36), f >> 16});
  }
  for (char type : std::string("ABW")) {
    for (unsigned n = h >> 20 & 15; n; n--) {
      auto size = take(), addr = take(), flags = take();
      msg.buffers.push_back(
          {type, addr | (U(flags >> 28) << 32) | (U(flags >> 2 & 7) << 36),
           size | (U(flags >> 24 & 15) << 32)});
    }
    h >>= 4;
  }
  size_t end = p + (meta & 1023);
  check(end <= words.size());
  if (msg.tipc)
    msg.command = msg.type - 16;
  else {
    check(msg.type == 4 || msg.type == 5 || msg.type == 6 || msg.type == 7);
    p = (p + 3) & ~size_t(3);
    if (domain && (msg.type == 4 || msg.type == 6)) {
      msg.domainOp = take() & 255;
      msg.object = take();
      p += 2;
      check(msg.domainOp == 1 || msg.domainOp == 2);
    }
    if (msg.domainOp != 2) {
      check(take() == 0x49434653);
      take();
      msg.command = take();
      take();
    }
  }
  check(p <= end);
  msg.payload.assign(words.begin() + p, words.begin() + end);
  p = end;
  unsigned mode = meta >> 10 & 15;
  for (unsigned n = mode < 2 ? 0 : mode == 2 ? 1 : mode - 2; n; n--) {
    auto addr = take(), flags = take();
    msg.buffers.push_back({'C', addr | (U(flags & 65535) << 32), flags >> 16});
  }
  return msg;
}
uint32_t Ipc::connect(std::string name) {
  std::lock_guard guard(mutex);
  if (name != "sm:" && !services.contains(name) && !systemService(name))
    return 0;
  auto handle = next++;
  sessions.emplace(handle, Session{name});
  return handle;
}
bool Ipc::close(W handle) {
  std::lock_guard guard(mutex);
  return sessions.erase(handle) != 0;
}
Result Ipc::request(Arm64State &s, Memory &m, const Bridge &bridge) {
  std::unique_lock guard(mutex);
  auto it = sessions.find(W(s.x[0]));
  if (it == sessions.end())
    return Result::fault;
  auto &session = it->second;
  std::array<W, 64> data{};
  U tls = s.tpidrro_el0 ? s.tpidrro_el0 : s.tpidr_el0;
  {
    std::lock_guard g(m.lock);
    auto p = m.map(tls, sizeof data, 3);
    if (!p)
      return Result::fault;
    memcpy(data.data(), p, sizeof data);
  }
  if ((data[0] & 65535) == 2) {
    sessions.erase(it);
    s.x[0] = 0;
    return Result::ok;
  }
  bool domain = !session.objects.empty();
  auto msg = Message::parse(data, domain);
  auto name = session.name;
  W handle = 0, status = 0, object = 0;
  U value = 0;
  if (msg.object) {
    if (!session.objects.contains(msg.object))
      return Result::fault;
    name = session.objects.at(msg.object);
  }
  auto t = BootTrace::current;
  auto identity = ",\"service\":" + quote(name) +
                  ",\"command\":" + num(msg.command) +
                  ",\"session\":" + num(s.x[0]);
  if (t && t->out.is_open()) {
    auto fields =
        identity + ",\"object\":" + num(msg.object) + ",\"buffers\":[";
    for (auto b : msg.buffers) {
      if (fields.back() != '[')
        fields += ',';
      fields += "{\"type\":" + quote(std::string(1, b.type)) +
                ",\"address\":" + num(b.address) + ",\"size\":" + num(b.size) +
                "}";
    }
    fields += "],\"payload\":[";
    for (auto w : msg.payload) {
      if (fields.back() != '[')
        fields += ',';
      fields += num(w);
    }
    t->event("ipc", fields + "]");
  }
  if (msg.domainOp == 2)
    session.objects.erase(msg.object);
  else if (msg.type == 5 || msg.type == 7) {
    if (msg.command == 0) {
      session.objects[1] = name;
      value = 1;
    } else if (msg.command == 3)
      value = 0x500;
    else if (msg.command == 2 || msg.command == 4) {
      handle = next++;
      sessions.emplace(handle, session);
    } else
      status = 0xf601;
  } else if (name == "sm:") {
    if (msg.command == 1) {
      check(msg.payload.size() >= 2);
      char text[9]{};
      memcpy(text, msg.payload.data(), 8);
      if (t)
        t->event("sm:GetService", ",\"interface\":" + quote(text));
      identity += ",\"interface\":" + quote(text);
      if (!services.contains(text) && !systemService(text))
        status = 0x415;
      else if (domain) {
        object = session.next++;
        session.objects[object] = text;
      } else {
        handle = next++;
        sessions.emplace(handle, Session{text});
      }
    } else if (msg.command != 0)
      status = 0xf601;
  } else if (systemService(name) || name.starts_with("@")) {
    auto child = [&](std::string kind) {
      if (domain) {
        object = session.next++;
        session.objects[object] = kind;
      } else {
        handle = next++;
        sessions.emplace(handle, Session{kind});
      }
    };
    if (name == "set" && msg.command == 0)
      memcpy(&value, "en-US", 5);
    else if (name == "set" && msg.command == 1)
      value = 1;
    else if (name == "set:sys" && msg.command == 0)
      value = 0; // retail platform: not a development kit
    else if (name == "apm" && msg.command == 1)
      value = 1;
    else if (name == "time:u" && msg.command == 0)
      child("@clock");
    else if (name == "@clock" && msg.command == 0)
      value = std::chrono::duration_cast<std::chrono::seconds>(
                  std::chrono::system_clock::now().time_since_epoch())
                  .count();
    else if (name == "acc:u0" && msg.command == 0)
      value = 1;
    else if (name == "acc:u0" && msg.command == 1)
      value = !msg.payload.empty() && msg.payload[0] == 1;
    else if (name == "lm" && msg.command == 0)
      child("@logger");
    else if (name == "@logger" && msg.command == 0 && !msg.buffers.empty()) {
      auto d = msg.buffers.front();
      std::lock_guard lock(m.lock);
      check(m.map(d.address, d.size));
    } else if (name == "pctl" && msg.command == 0)
      child("@parental");
    else if (name == "@parental" && msg.command == 1001)
      value = 0;
    else
      status = 0xf601;
  } else {
    auto group = services.at(name);
    guard.unlock();
    Arm64State call{};
    if (!msg.payload.empty())
      memcpy(call.x, msg.payload.data(),
             std::min<size_t>(64, msg.payload.size() * 4));
    for (auto desc : msg.buffers) {
      if (!desc.size)
        continue;
      unsigned mode = desc.type == 'W'                       ? 3
                      : desc.type == 'B' || desc.type == 'C' ? 2
                                                             : 1;
      check(m.map(desc.address, desc.size, mode));
    }
    if (!msg.buffers.empty()) {
      auto b = msg.buffers.front();
      call.x[0] = b.address;
      call.x[1] = b.size;
    }
    auto result = bridge.invoke(call, m, unsigned(group) + 1, msg.command);
    if (result != Result::ok) {
      if (t) {
        ++t->missing;
        t->event("ipc_failure", identity);
        t->stop("ipc", identity);
      }
      return result;
    } else
      value = call.x[0];
  }
  if (status) {
    if (t)
      ++t->missing;
    bool stub = t && t->allow && status == 0xf601 &&
                (name == "apm" || name == "set:sys") && msg.buffers.empty() &&
                !msg.domainOp && msg.type == 4 && msg.command == 2;
    if (!stub) {
      if (t)
        t->stop("ipc", identity + ",\"status\":" + num(status));
      return Result::unbound;
    }
    ++t->stubbed;
    t->event("ipc_stub", identity);
    status = 0;
  } else if (t)
    ++t->handled;
  if (t)
    t->event("ipc_return", identity + ",\"handle\":" + num(handle) +
                               ",\"value\":" + num(value));
  data.fill(0);
  size_t p = 2;
  if (handle) {
    data[1] = 1u << 31;
    data[p++] = 1u << 5;
    data[p++] = handle;
  }
  auto first = p;
  if (!msg.tipc) {
    p = (p + 3) & ~size_t(3);
    if (msg.domainOp) {
      data[p] = object ? 1 : 0;
      p += 4;
    }
    data[p] = 0x4f434653;
    p += 2;
    data[p] = status;
    p += 2;
  } else
    data[p++] = status;
  data[p++] = W(value);
  data[p++] = W(value >> 32);
  if (object)
    data[p++] = object;
  data[1] |= W(p - first);
  std::lock_guard g(m.lock);
  auto ptr = m.map(tls, sizeof data, 2);
  if (!ptr)
    return Result::fault;
  memcpy(ptr, data.data(), sizeof data);
  ++m.epoch;
  s.x[0] = 0;
  return Result::ok;
}
} // namespace pc::cpu
