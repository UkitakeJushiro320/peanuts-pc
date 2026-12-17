#include "runtime.h"
#include "../dm/host/fps_pace.h"
#include "boot_trace_harness.h"
#include "guest_vmem.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <thread>
#ifdef _WIN32
#include "../platform_win32/platform.hpp"
#endif
namespace pc::cpu {
struct Runtime::Event {
#ifdef _WIN32
  LONG word = 0;
  void set(bool value) { pc::publish(word, value); }
  bool wait(int64_t ns) {
    if (InterlockedCompareExchange(&word, 0, 0))
      return true;
    pc::wait_word(word, 0,
                  ns < 0
                      ? INFINITE
                      : DWORD(std::min<int64_t>(
                            ns / 1000000 + (ns % 1000000 != 0), INFINITE - 1)));
    return InterlockedCompareExchange(&word, 0, 0) != 0;
  }
#else
  std::mutex lock;
  std::condition_variable cv;
  bool ready = false;
  void set(bool value) {
    std::lock_guard g(lock);
    ready = value;
    if (value)
      cv.notify_all();
  }
  bool wait(int64_t ns) {
    std::unique_lock g(lock);
    if (ns < 0) {
      cv.wait(g, [&] { return ready; });
      return true;
    }
    return cv.wait_for(g, std::chrono::nanoseconds(ns), [&] { return ready; });
  }
#endif
};
Runtime::~Runtime() {
  std::unordered_map<uint32_t, std::unique_ptr<Thread>> pending;
  {
    std::lock_guard g(kernel);
    active = false;
    changed.notify_all();
    pending.swap(threads);
    for (auto &[id, e] : events)
      e->set(true);
    for (auto &[address, q] : mutexes)
      for (auto &w : q)
        w.ready->set(true);
  }
  for (auto &[id, t] : pending)
    t->worker.request_stop();
  pending.clear();
}
Result Runtime::control(Arm64State &s, Memory &m, uint32_t id) {
  std::unique_lock lock(kernel);
  auto x = s.x;
  if (!active)
    return Result::stopped;
  if (id == 1) {
    if (!heapBase || x[1] > heapLimit || (!m.vm && !m.map(heapBase, heapLimit)))
      return Result::fault;
    if (m.vm) {
      auto need = (x[1] + 4095) & ~uint64_t(4095);
      if (need > heapCommitted) {
        if (!m.vm->commit(heapBase + heapCommitted, need - heapCommitted))
          return Result::fault;
        heapCommitted = need;
      }
    }
    x[1] = heapBase;
  } else if (id == 8) {
    if (!execute || threads.size() >= 64)
      return Result::unbound;
    auto t = std::make_unique<Thread>();
    t->state.pc = x[1];
    t->state.x[0] = x[2];
    t->state.sp = x[3];
    if (m.vm) {
      auto tls = tlsBase + uint64_t(threads.size()) * 4096;
      if (!m.vm->commit(tls, 4096, GuestVmem::rw, GuestVmem::tls))
        return Result::fault;
      t->state.tpidrro_el0 = t->state.tpidr_el0 = tls;
    }
    x[1] = nextHandle++;
    threads.emplace(uint32_t(x[1]), std::move(t));
    events.emplace(uint32_t(x[1]), std::make_shared<Event>());
  } else if (id == 9) {
    auto it = threads.find(uint32_t(x[0]));
    if (it == threads.end() || it->second->worker.joinable())
      return Result::fault;
    auto t = it->second.get();
    t->worker = std::jthread(
        [this, t, done = events.at(uint32_t(x[0]))](std::stop_token stop) {
          try {
            execute(t->state, stop);
          } catch (...) {
            active = false;
          }
          std::lock_guard guard(kernel);
          done->set(true);
          changed.notify_all();
        });
  } else if (id == 0x1a || id == 0x1b) {
    constexpr uint32_t waiting = 0x40000000;
    auto addr = id == 0x1a ? x[1] : x[0];
    std::unique_lock memoryLock(m.lock);
    auto word = m.map(addr, 4, 3);
    if (!word || addr % 4)
      return Result::fault;
    uint32_t owner;
    memcpy(&owner, word, 4);
    if (id == 0x1a) {
      if (owner == (uint32_t(x[0]) | waiting)) {
        auto event = std::make_shared<Event>();
        mutexes[addr].push_back({uint32_t(x[2]), event});
        memoryLock.unlock();
        lock.unlock();
        event->wait(-1);
      }
    } else {
      uint32_t next = 0;
      auto it = mutexes.find(addr);
      std::shared_ptr<Event> event;
      if (it != mutexes.end()) {
        auto &q = it->second;
        next = q.front().tag;
        event = q.front().ready;
        q.pop_front();
        if (q.empty())
          mutexes.erase(it);
        else
          next |= waiting;
      }
      memcpy(word, &next, 4);
      ++m.epoch;
      if (event)
        event->set(true);
    }
  } else if (id == 0x45) {
    if (events.size() >= 1024)
      return Result::fault;
    auto event = std::make_shared<Event>();
    x[1] = nextHandle++;
    x[2] = nextHandle++;
    events.emplace(uint32_t(x[1]), event);
    events.emplace(uint32_t(x[2]), event);
  } else if (id == 0x18) {
    if (!x[2] || x[2] > 64)
      return Result::fault;
    std::vector<std::shared_ptr<Event>> wait;
    {
      std::lock_guard guard(m.lock);
      auto ptr = m.map(x[1], 4 * x[2]);
      if (!ptr)
        return Result::fault;
      for (unsigned i = 0; i < x[2]; i++) {
        uint32_t h;
        memcpy(&h, ptr + 4 * i, 4);
        if (!events.contains(h))
          return Result::fault;
        wait.push_back(events.at(h));
      }
    }
    auto ready = [&] {
      for (size_t j = 0; j < wait.size(); j++)
        if (wait[j]->wait(0)) {
          x[1] = j;
          return true;
        }
      return !active;
    };
    if (int64_t(x[3]) < 0) {
      changed.wait(lock, ready);
      x[0] = 0;
    } else
      x[0] = changed.wait_for(lock, std::chrono::nanoseconds(x[3]), ready)
                 ? 0
                 : 0xea01;
    return Result::ok;
  } else if (id == 0x16) {
    if (!events.erase(uint32_t(x[0])))
      return Result::fault;
  } else {
    auto it = events.find(uint32_t(x[0]));
    if (it == events.end())
      return Result::fault;
    it->second->set(id == 0x11);
    changed.notify_all();
  }
  x[0] = 0;
  return Result::ok;
}
Runtime::Runtime(std::filesystem::path dir) : root(std::move(dir)) {
  std::filesystem::create_directories(root / "save");
  std::filesystem::create_directories(root / "romfs");
  files.saveRoot(root / "save");
  bridge.user = this;
  for (auto id : {1,    2,    4,    5, 6, 0x1f, 0x21, 7,    8,  9,    10,  11,
                  0x11, 0x12, 0x16, 0x17, 0x18, 0x1a, 0x1b, 30, 0x29, 0x45})
    bridge.svc[id] = svc;
  bridge.hle = {call<Service::fs>,     call<Service::hid>,
                call<Service::nvdrv>,  call<Service::audio>,
                call<Service::socket>, call<Service::am>,
                call<Service::vi>};
}
Result PC_ABI Runtime::svc(Arm64State &s, Memory &m, uint32_t id,
                           void *ptr) noexcept {
  using namespace std::chrono;
  if (id == 7 || id == 10)
    return Result::stopped;
  if (id == 11) {
    if (int64_t(s.x[0]) <= 0)
      std::this_thread::yield();
    else {
      auto &runtime = *static_cast<Runtime *>(ptr);
      std::unique_lock lock(runtime.kernel);
      runtime.changed.wait_for(lock, nanoseconds(s.x[0]),
                               [&] { return !runtime.active; });
    }
    return Result::ok;
  }
  if (id == 30) {
    s.x[1] = duration_cast<duration<uint64_t, std::ratio<1, 19200000>>>(
                 steady_clock::now().time_since_epoch())
                 .count();
    s.x[0] = 0;
    return Result::ok;
  }
  try {
    return static_cast<Runtime *>(ptr)->kernelCall(s, m, id);
  } catch (...) {
    return Result::fault;
  }
}
template <Service S>
Result PC_ABI Runtime::call(Arm64State &s, Memory &m, uint32_t cmd,
                            void *ptr) noexcept {
  auto &r = *static_cast<Runtime *>(ptr);
  auto x = s.x;
  try {
    if constexpr (S == Service::fs) {
      // Mount, read ROM/save, or write save. Numeric IDs keep paths within the
      // mount.
      if (cmd > 3)
        return r.files.invoke(s, m, cmd);
      if (cmd) {
        if (x[1] > 0x1000000)
          return Result::fault;
        std::lock_guard lock(m.lock);
        auto p = m.map(x[0], x[1], cmd == 3 ? 1 : 2);
        if (!p)
          return Result::fault;
        auto path =
            r.root / (cmd == 1 ? "romfs" : "save") / std::to_string(x[2]);
        if (cmd == 3) {
          std::ofstream out(path, std::ios::binary);
          if (!out.write((char *)p, x[1]).flush())
            return Result::fault;
        } else {
          std::ifstream in(path, std::ios::binary);
          if (!in)
            return Result::fault;
          in.read((char *)p, x[1]);
          x[1] = in.gcount();
          ++m.epoch;
        }
      }
      x[0] = 0;
      return Result::ok;
    }
    if constexpr (S == Service::nvdrv) {
      if (cmd > 1)
        return r.channel.submit(s, m, r.bridge, cmd);
      if (cmd == 1 && r.shader) {
        std::lock_guard guard(r.display);
        r.shader(x[0], int(x[1]));
        x[0] = 0;
        return Result::ok;
      }
    }
    if constexpr (S == Service::socket) {
      if (!r.local || cmd > 1)
        return Result::unbound;
      std::lock_guard guard(m.lock);
      auto bytes = m.map(x[0], x[1], cmd ? 2 : 1);
      if (!bytes || x[1] > 65507)
        return Result::fault;
      x[0] = r.local({bytes, x[1]}, cmd == 1);
      if (cmd == 1)
        ++m.epoch;
      return Result::ok;
    }
    if constexpr (S == Service::am) {
      if (cmd == 1 || cmd == 2) {
        x[0] = r.operationMode;
        return Result::ok;
      }
      if (cmd == 3 || cmd == 4) {
        std::lock_guard guard(m.lock);
        auto dest = m.map(x[0], cmd == 3 ? 8 : 1, 2);
        if (!dest)
          return Result::fault;
        if (cmd == 3) {
          int64_t seconds =
              std::chrono::duration_cast<std::chrono::seconds>(
                  std::chrono::system_clock::now().time_since_epoch())
                  .count();
          memcpy(dest, &seconds, 8);
        } else
          *dest = 0;
        ++m.epoch;
        x[0] = 0;
        return Result::ok;
      }
    }
    if (cmd)
      return Result::unbound;
    if constexpr (S == Service::hid) {
      x[0] = r.buttons.load();
      return Result::ok;
    }
    if constexpr (S == Service::am) {
      x[0] = r.active.load();
      return Result::ok;
    }
    if constexpr (S == Service::nvdrv) {
      if (!x[1] || !x[2] || x[1] > 8192 || x[2] > 8192)
        return Result::fault;
      std::scoped_lock guard(m.lock, r.display);
      auto size = x[1] * x[2];
      auto p = m.map(x[0], size * 4);
      if (!p)
        return Result::fault;
      r.frame.resize(size);
      memcpy(r.frame.data(), p, size * 4);
      r.width = uint32_t(x[1]);
      r.height = uint32_t(x[2]);
      x[0] = 0;
      return Result::ok;
    }
    if constexpr (S == Service::vi) {
      std::lock_guard lock(r.display);
      if (!r.present || r.frame.empty())
        return Result::fault;
      if (r.fpsLimit) {
        using namespace std::chrono;
        auto now =
            duration_cast<nanoseconds>(steady_clock::now().time_since_epoch())
                .count();
        auto wake =
            fps_pace_next(&r.nextFrame, now, 1000000000ull / r.fpsLimit);
        if (wake > uint64_t(now))
          std::this_thread::sleep_for(nanoseconds(wake - now));
      }
      r.present(r.frame, r.width, r.height);
      if (auto t = BootTrace::current) {
        ++t->frames;
        t->event("vi_present",
                 ",\"width\":" + num(r.width) + ",\"height\":" + num(r.height));
      }
      x[0] = 0;
      return Result::ok;
    }
    if constexpr (S == Service::audio) {
      if (!r.audio)
        return Result::unbound;
      std::lock_guard guard(m.lock);
      auto p = m.map(x[0], x[1]);
      if (!p)
        return Result::fault;
      r.audio({p, x[1]});
      x[0] = 0;
      return Result::ok;
    }
    return Result::unbound;
  } catch (...) {
    return Result::fault;
  }
}
} // namespace pc::cpu
