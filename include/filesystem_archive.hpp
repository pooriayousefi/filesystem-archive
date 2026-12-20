#pragma once
// filesystem-archive | Pooria Yousefi | C++23
// Plaintext directory archives. CRC detects accidental damage only.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <map>
#include <vector>
#include <cstddef>

namespace pooriayousefi::archive
{
    namespace fs = std::filesystem;
    struct limits
    {
        std::uint64_t bytes = 64ULL << 30;
        std::uint32_t entries = 100000;
        std::uint32_t path_bytes = 4096;
        std::uint32_t depth = 64;
    };

    struct entry
    {
        std::string path;
        bool directory;
        std::uint64_t size;
        bool operator==(const entry&) const = default;
    };

    namespace detail
    {
        inline constexpr auto crc_table = []
        {
            std::array<std::uint32_t, 256> table{};
            for (std::uint32_t i = 0; i < table.size(); ++i)
            {
                auto x = i;
                for (unsigned k = 0; k < 8; ++k)
                {
                    x = (x >> 1) ^ ((x & 1) ? 0xedb88320u : 0u);
                }
                table[i] = x;
            }
            return table;
        }();

        inline void require(bool ok, const char* message)
        {
            if (!ok)
            {
                throw std::runtime_error(message);
            }
        }

        // Use exclusive creation even on standard libraries without ios::noreplace.
        class output
        {
            std::FILE* file;

        public:
            explicit output(const fs::path& path)
            {
#ifdef _WIN32
                file = _wfopen(path.c_str(), L"wbx");
#else
                file = std::fopen(path.c_str(), "wbx");
#endif
                require(file != nullptr, "cannot create a new output file");
            }
            output(const output&) = delete;
            output& operator=(const output&) = delete;
            ~output()
            {
                discard();
            }
            void discard() noexcept
            {
                if (file)
                {
                    std::fclose(file);
                }
                file = nullptr;
            }
            void write(const char* data, std::size_t n)
            {
                require(std::fwrite(data, 1, n, file) == n, "write failed");
            }
            void close()
            {
                auto f = file;
                file = nullptr;
                require(std::fclose(f) == 0, "flush or close failed");
            }
        };

        inline void read(std::istream& in, char* buf, std::size_t size)
        {
            require(bool(in.read(buf, static_cast<std::streamsize>(size))), "short read or I/O error");
        }
        inline void end(std::istream& in)
        {
            require(in.peek() == std::char_traits<char>::eof() && in.eof() && !in.bad(),
                    "extra data or I/O error");
        }

        // Share the byte order and CRC rules between the reader and the writer.
        struct stream
        {
            output* out;
            std::istream* in;
            std::uint32_t crc = 0xffffffffu;
            void transfer(char* data, std::size_t size)
            {
                if (out)
                {
                    out->write(data, size);
                }
                else
                {
                    read(*in, data, size);
                }
                for (std::size_t i = 0; i < size; ++i)
                {
                    crc = (crc >> 8) ^ crc_table[(crc ^ static_cast<unsigned char>(data[i])) & 255u];
                }
            }
            template <unsigned N>
            std::uint64_t number(std::uint64_t value = 0)
            {
                static_assert(N > 0 && N <= 8);
                std::array<unsigned char, N> buf{};
                for (unsigned i = 0; i < N; ++i)
                {
                    buf[i] = static_cast<unsigned char>(value >> (8 * i));
                }
                transfer(reinterpret_cast<char*>(buf.data()), N);
                value = 0;
                for (unsigned i = 0; i < N; ++i)
                {
                    value |= std::uint64_t(buf[i]) << (8 * i);
                }
                return value;
            }
            void header()
            {
                constexpr std::uint64_t magic = 0x01004244474e4f43ULL; // CONGDB, zero, version 1
                require(number<8>(magic) == magic, "unknown format or version");
            }
            void finish()
            {
                const auto expected = crc ^ 0xffffffffu;
                require(number<4>(expected) == expected, "CRC mismatch");
                if (in)
                {
                    end(*in);
                }
            }
            void body(std::uint64_t size, std::istream* source, output* dest)
            {
                std::array<char, 64 * 1024> buf;
                while (size)
                {
                    const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(size, buf.size()));
                    if (source)
                    {
                        read(*source, buf.data(), n);
                    }
                    transfer(buf.data(), n);
                    if (dest)
                    {
                        dest->write(buf.data(), n);
                    }
                    size -= n;
                }
            }
        };

        // Reject malformed UTF-8, overlong sequences, surrogates and out-of-range code points.
        inline bool utf8(std::string_view s)
        {
            for (std::size_t i = 0; i < s.size();)
            {
                unsigned char b = s[i++];
                if (b < 128)
                {
                    continue;
                }
                if (b < 194 || b > 244)
                {
                    return false;
                }
                unsigned count = b < 224 ? 1 : b < 240 ? 2
                                                       : 3;
                unsigned cp = b & (63u >> count);
                for (unsigned j = 0; j < count; ++j)
                {
                    if (i == s.size())
                    {
                        return false;
                    }
                    unsigned char c = s[i++];
                    if ((c & 192) != 128)
                    {
                        return false;
                    }
                    cp = (cp << 6) | (c & 63);
                }
                if ((count == 2 && cp < 2048) || (count == 3 && cp < 65536) ||
                    (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff)
                {
                    return false;
                }
            }
            return true;
        }

        inline fs::path checked_path(std::string_view s, const limits& lim)
        {
            require(!s.empty() && s.size() <= lim.path_bytes && utf8(s), "invalid archive path");
            fs::path result;
            unsigned depth = 0;
            for (;;)
            {
                auto split = s.find('/');
                auto part = s.substr(0, split);
                require(++depth <= lim.depth && !part.empty() && part.size() <= 255 &&
                            part.back() != '.' && part.back() != ' ',
                        "invalid path component");
                std::string name;
                for (unsigned char c : part)
                {
                    if (c == '.')
                    {
                        break;
                    }
                    name += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
                }
                require(part.find_first_of("\\:\"<>|?*") == std::string_view::npos &&
                            std::none_of(part.begin(), part.end(), [](unsigned char c)
                                         {
                                             return c < 32;
                                         }),
                        "unsafe character");
                while (!name.empty() && name.back() == ' ')
                {
                    name.pop_back();
                }
                if (name.starts_with("COM") || name.starts_with("LPT"))
                {
                    auto digit = name.substr(3);
                    require(digit != "\xc2\xb9" && digit != "\xc2\xb2" && digit != "\xc2\xb3",
                            "reserved device name");
                }
                require(name != "CON" && name != "AUX" && name != "PRN" && name != "NUL" &&
                            name != "CONIN$" && name != "CONOUT$" &&
                            !(name.size() == 4 && (name.starts_with("COM") || name.starts_with("LPT")) && name[3] >= '0' && name[3] <= '9'),
                        "reserved device name");
                std::u8string u(part.begin(), part.end());
                result /= fs::path(u);
                if (split == s.npos)
                {
                    return result;
                }
                s.remove_prefix(split + 1);
            }
        }
    } // namespace detail

    // Stable tree and exclusive control over both paths are required throughout.
    // Sorting metadata alone makes identical inputs byte-for-byte reproducible.
    inline void pack(const fs::path& source, const fs::path& archive, limits lim = {})
    {
        using detail::require;
        auto src = fs::absolute(source);
        while (!src.has_filename() && src != src.root_path())
        {
            src = src.parent_path();
        }
        require(fs::is_directory(fs::symlink_status(src)), "source must be a directory, no links");
        const auto root = fs::canonical(src);
        const auto parent = fs::canonical(fs::absolute(archive).parent_path());
        for (auto p = parent;; p = p.parent_path())
        {
            require(!fs::equivalent(p, root), "archive must be outside the source");
            if (p == p.root_path())
            {
                break;
            }
        }
        std::map<std::string, fs::path> paths;
        for (const auto& item : fs::recursive_directory_iterator(root))
        {
            require(paths.size() < lim.entries, "entry limit exceeded");
            auto raw = item.path().lexically_relative(root).generic_u8string();
            std::string name(raw.begin(), raw.end());
            detail::checked_path(name, lim);
            auto status = item.symlink_status();
            require(fs::is_regular_file(status) || fs::is_directory(status), "unsupported file type");
            require(paths.emplace(name, item.path()).second, "duplicate path");
        }

        detail::output file(archive);
        try
        {
            detail::stream writer{&file, nullptr};
            writer.header();
            for (const auto& [path, native] : paths)
            {
                const auto status = fs::symlink_status(native);
                const bool dir = fs::is_directory(status);
                require(dir || fs::is_regular_file(status), "source type changed");
                writer.number<1>(dir ? 1 : 2);
                writer.number<4>(path.size());
                auto bytes = path;
                writer.transfer(bytes.data(), bytes.size());
                if (dir)
                {
                    continue;
                }
                const auto size = fs::file_size(native);
                require(size <= lim.bytes, "byte limit exceeded");
                lim.bytes -= size;
                writer.number<8>(size);
                std::ifstream input(native, std::ios::binary);
                require(input.is_open(), "cannot open source file");
                writer.body(size, &input, nullptr);
                detail::end(input);
            }
            writer.number<1>(0);
            writer.finish();
            file.close();
        }
        catch (...)
        {
            file.discard();
            std::error_code ignored;
            fs::remove(archive, ignored);
            throw;
        }
    }

    namespace detail
    {
        // A single parser enforces the same constraints for verification, listing
        // and extraction. Reading the payload is necessary even when only listing.
        inline void scan(const fs::path& archive, limits lim, const fs::path* dest,
                         std::vector<entry>* entries)
        {
            require(fs::is_regular_file(fs::symlink_status(archive)), "expected a regular archive");
            std::ifstream input(archive, std::ios::binary);
            require(input.is_open(), "cannot open archive");
            stream reader{nullptr, &input};
            reader.header();
            std::map<std::string, bool> seen;
            for (;;)
            {
                const auto type = reader.number<1>();
                if (!type)
                {
                    break;
                }
                require(type <= 2 && seen.size() < lim.entries, "invalid record or entry limit exceeded");
                const auto n = reader.number<4>();
                require(n && n <= lim.path_bytes, "invalid path length");
                std::string name(n, '\0');
                reader.transfer(name.data(), n);
                const auto relative = checked_path(name, lim);
                const auto split = name.rfind('/');
                if (split != name.npos)
                {
                    const auto parent = seen.find(name.substr(0, split));
                    require(parent != seen.end() && parent->second, "missing parent directory");
                }
                const bool dir = type == 1;
                require(seen.emplace(name, dir).second, "duplicate entry");
                const auto size = dir ? 0 : reader.number<8>();
                require(size <= lim.bytes, "byte limit exceeded");
                lim.bytes -= size;
                if (entries)
                {
                    entries->push_back({name, dir, size});
                }
                if (!dest)
                {
                    if (!dir)
                    {
                        reader.body(size, nullptr, nullptr);
                    }
                }
                else if (dir)
                {
                    require(fs::create_directory(*dest / relative), "directory collision");
                }
                else
                {
                    output file(*dest / relative);
                    reader.body(size, nullptr, &file);
                    file.close();
                }
            }
            reader.finish();
        }
    } // namespace detail

    inline void verify(const fs::path& archive, limits lim = {})
    {
        detail::scan(archive, lim, nullptr, nullptr);
    }

    [[nodiscard]] inline std::vector<entry> list(const fs::path& archive, limits lim = {})
    {
        std::vector<entry> result;
        detail::scan(archive, lim, nullptr, &result);
        return result;
    }

    // Verify before creating any output. Verify again during extraction, and
    // only remove a directory that this call successfully created.
    inline void extract(const fs::path& archive, const fs::path& destination, limits lim = {})
    {
        verify(archive, lim);
        detail::require(fs::create_directory(destination), "destination must be new");
        try
        {
            detail::scan(archive, lim, &destination, nullptr);
        }
        catch (...)
        {
            std::error_code ignored;
            fs::remove_all(destination, ignored);
            throw;
        }
    }
} // namespace pooriayousefi::archive
