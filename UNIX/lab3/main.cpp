#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

constexpr std::size_t buffer_size = 64 * 1024;
using Buffer = std::array<char, buffer_size>;
using FileInfo = struct stat;

FileInfo file_info(const fs::path& path) {
    FileInfo info{};
    if (::lstat(path.c_str(), &info) == -1) {
        const std::error_code error(errno, std::generic_category());
        throw fs::filesystem_error("lstat", path, error);
    }
    if (!S_ISREG(info.st_mode)) {
        throw std::runtime_error("Ожидался обычный файл");
    }
    return info;
}

bool same_inode(const FileInfo& first, const FileInfo& second) {
    return first.st_dev == second.st_dev && first.st_ino == second.st_ino;
}

void check_unchanged(const fs::path& path, const FileInfo& before) {
    const auto now = file_info(path);
    if (!same_inode(now, before) || now.st_size != before.st_size ||
        now.st_mtim.tv_sec != before.st_mtim.tv_sec ||
        now.st_mtim.tv_nsec != before.st_mtim.tv_nsec) {
        throw std::runtime_error("Файл изменился во время обработки: " + path.string());
    }
}

std::vector<fs::path> collect_files(const fs::path& directory) {
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(directory)) {
        if (fs::is_regular_file(entry.symlink_status())) {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::ifstream open_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Не удалось открыть файл: " + path.string());
    }
    return input;
}

std::streamsize read_block(std::ifstream& input, Buffer& buffer, const fs::path& path) {
    input.read(buffer.data(), buffer.size());
    if (input.bad() || (input.fail() && !input.eof())) {
        throw std::runtime_error("Ошибка чтения: " + path.string());
    }
    return input.gcount();
}

std::uint64_t hash_file(const fs::path& path) {
    auto input = open_file(path);
    Buffer buffer;
    std::uint64_t hash = 14695981039346656037ULL;
    while (const auto count = read_block(input, buffer, path)) {
        for (std::streamsize i = 0; i < count; ++i) {
            hash ^= static_cast<unsigned char>(buffer[i]);
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

bool equal_contents(const fs::path& first, const fs::path& second) {
    auto first_input = open_file(first);
    auto second_input = open_file(second);
    Buffer first_buffer;
    Buffer second_buffer;
    while (true) {
        const auto first_count = read_block(first_input, first_buffer, first);
        const auto second_count = read_block(second_input, second_buffer, second);
        if (first_count != second_count ||
            std::memcmp(first_buffer.data(), second_buffer.data(),
                        static_cast<std::size_t>(first_count)) != 0) {
            return false;
        }
        if (first_count == 0) {
            return true;
        }
    }
}

void replace_with_link(const fs::path& original, const FileInfo& original_info,
                       const fs::path& duplicate, const FileInfo& duplicate_info) {
    std::string directory = (duplicate.parent_path() / ".dedup-XXXXXX").string();
    if (::mkdtemp(directory.data()) == nullptr) {
        const std::error_code error(errno, std::generic_category());
        throw fs::filesystem_error("mkdtemp", duplicate.parent_path(), error);
    }
    const fs::path temp_directory(directory);
    const auto temp_link = temp_directory / "link";

    try {
        fs::create_hard_link(original, temp_link);
        check_unchanged(temp_link, original_info);
        check_unchanged(original, original_info);
        check_unchanged(duplicate, duplicate_info);

        // Старый файл остаётся на месте, пока жёсткая ссылка не готова.
        fs::rename(temp_link, duplicate);
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp_link, ignored);
        fs::remove(temp_directory, ignored);
        throw;
    }
    fs::remove(temp_directory);
}

int deduplicate(const std::vector<fs::path>& files) {
    std::map<std::pair<dev_t, std::uint64_t>, std::vector<fs::path>> groups;
    std::size_t replaced = 0;
    std::size_t already_linked = 0;
    std::size_t errors = 0;

    for (const auto& file : files) {
        try {
            const auto info = file_info(file);
            const auto hash = hash_file(file);
            check_unchanged(file, info);
            auto& originals = groups[{info.st_dev, hash}];
            bool matched = false;

            for (const auto& original : originals) {
                const auto original_info = file_info(original);
                if (same_inode(info, original_info)) {
                    ++already_linked;
                    matched = true;
                    break;
                }
                if (info.st_size == original_info.st_size && equal_contents(original, file)) {
                    replace_with_link(original, original_info, file, info);
                    ++replaced;
                    matched = true;
                    std::cout << file << " -> " << original << '\n';
                    break;
                }
            }
            if (!matched) {
                originals.push_back(file);
            }
        } catch (const std::exception& error) {
            std::cerr << file << ": " << error.what() << '\n';
            ++errors;
        }
    }

    std::cout << "Проверено файлов: " << files.size()
              << ". Заменено: " << replaced
              << ". Уже были ссылками: " << already_linked
              << ". Ошибок: " << errors << '\n';
    return errors == 0 ? 0 : 1;
}

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Использование: " << argv[0] << " <каталог>\n";
        return 2;
    }

    try {
        const auto directory = fs::canonical(argv[1]);
        return deduplicate(collect_files(directory));
    } catch (const std::exception& error) {
        std::cerr << "Ошибка: " << error.what() << '\n';
        return 1;
    }
}
