#include "aot_emitter_x64.h"
#include <cstring>
#include <sstream>
#include <vector>
namespace pc::cpu {
void restore_gates(std::span<uint8_t> image, size_t offset,
                   std::istream &gates) {
  // patch_nso.py redirects SVC sites to ARM-only KGATE stubs. Recover the
  // original service number at the call site instead of executing the stub.
  std::string line;
  while (std::getline(gates, line)) {
    std::istringstream row(line);
    uint64_t ret, orig;
    std::string kind, arg;
    if (!(row >> std::hex >> ret >> kind >> arg >> orig))
      throw std::invalid_argument("bad gates.tsv");
    if (kind != "svc" || orig < offset || orig - offset >= image.size())
      continue;
    if (orig % 4 || image.size() - (orig - offset) < 4)
      throw std::invalid_argument("unaligned gate");
    uint32_t word;
    memcpy(&word, image.data() + (orig - offset), 4);
    if ((word & 0xfc000000) != 0x14000000)
      continue;
    auto svc = std::stoul(arg, nullptr, 0);
    if (orig % 4 || svc > 127 || !svc)
      throw std::invalid_argument("bad svc gate");
    word = 0xd4000001u | (uint32_t(svc) << 5);
    memcpy(image.data() + (orig - offset), &word, 4);
  }
  if (!gates.eof())
    throw std::runtime_error("cannot read gates.tsv");
}
Block rewritten(uint64_t base, std::span<const uint8_t> image, size_t offset,
                size_t count, std::istream &gates) {
  if (offset % 4 || offset > image.size() ||
      count > (image.size() - offset) / 4 || !count ||
      base > UINT64_MAX - offset)
    throw std::invalid_argument("bad module range");
  std::vector<uint32_t> words(count);
  memcpy(words.data(), image.data() + offset, count * 4);
  restore_gates({reinterpret_cast<uint8_t *>(words.data()), count * 4}, offset,
                gates);
  return Block(base + offset, words);
}
} // namespace pc::cpu
