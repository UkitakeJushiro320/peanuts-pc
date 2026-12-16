#pragma once
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>
namespace pc::cpu {
struct FileEntry {
  std::string name;
  uint64_t size;
  bool directory;
};
// Providers are installed before guest startup, highest priority first.
class RomfsMount {
public:
  struct Provider {
    virtual ~Provider() = default;
    virtual std::optional<FileEntry> stat(const std::string &) const = 0;
    virtual std::vector<FileEntry> list(const std::string &) const = 0;
    virtual size_t read(const std::string &, uint64_t,
                        std::span<uint8_t>) const = 0;
  };
  void add(const std::filesystem::path &directoryOrImage);
  void direct(const std::string &spec);
  bool mounted() const { return !layers.empty(); }
  std::optional<FileEntry> stat(std::string_view path) const;
  size_t read(std::string_view path, uint64_t offset,
              std::span<uint8_t> out) const;
  std::vector<FileEntry> list(std::string_view path) const;

private:
  std::vector<std::unique_ptr<Provider>> layers;
};
} // namespace pc::cpu
