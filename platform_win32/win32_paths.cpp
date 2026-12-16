#include "platform.hpp"
namespace pc {
std::filesystem::path data_directory() {
    auto root = std::filesystem::current_path() / L"PeanutsData";
    std::filesystem::create_directories(root);
    return root;
}
}
