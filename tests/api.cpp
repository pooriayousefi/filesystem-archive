#include <filesystem_archive.hpp>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
    namespace ar = pooriayousefi::archive;
    namespace fs = std::filesystem;
    using namespace std::string_literals;

    // Unlike assert(), these checks remain active in release builds.
    void check(bool condition, std::string_view message)
    {
        if (!condition)
        {
            throw std::logic_error(std::string(message));
        }
    }

    template<typename Operation>
    void expect_rejection(std::string_view name, Operation operation)
    {
        try
        {
            operation();
        }
        catch (const std::runtime_error&)
        {
            return;
        }

        throw std::logic_error(std::string(name) + " unexpectedly succeeded");
    }

    class Workspace
    {
        fs::path root_;

    public:
        Workspace()
        {
            std::random_device random;
            const auto parent = fs::temp_directory_path();

            // Only take ownership when we created the directory ourselves.
            for (int attempt = 0; attempt < 32; ++attempt)
            {
                root_ = parent / ("fsarchive-test-" + std::to_string(random()));
                if (fs::create_directory(root_))
                {
                    return;
                }
            }

            throw std::runtime_error("Cannot reserve a temporary test directory");
        }

        Workspace(const Workspace&) = delete;
        Workspace& operator=(const Workspace&) = delete;

        ~Workspace()
        {
            std::error_code ignored;
            fs::remove_all(root_, ignored);
        }

        const fs::path& root() const noexcept
        {
            return root_;
        }
    };

    void write_bytes(const fs::path& path, std::string_view bytes)
    {
        std::ofstream file;
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.open(path, std::ios::binary);

        if (!bytes.empty())
        {
            file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }

        file.close();
    }

    std::string read_bytes(const fs::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        check(file.is_open(), "Cannot open test file");
        file.exceptions(std::ios::badbit);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }

    // Build v1 fixtures independently so the writer and reader cannot
    // silently agree on a broken encoding. This CRC uses no lookup table.
    std::string little_endian(std::uint64_t value, unsigned width)
    {
        std::string bytes;

        for (unsigned i = 0; i < width; ++i)
        {
            bytes.push_back(static_cast<char>(value & 0xffu));
            value >>= 8;
        }

        return bytes;
    }

    std::string record(std::string_view path, std::string_view data = {}, bool directory = false)
    {
        std::string result(1, directory ? '\1' : '\2');
        result += little_endian(path.size(), 4);
        result += path;

        if (!directory)
        {
            result += little_endian(data.size(), 8);
            result += data;
        }

        return result;
    }

    std::string fixture(std::string_view records)
    {
        auto bytes = "CONGDB\0\1"s;
        bytes += records;
        bytes.push_back('\0');
        std::uint32_t crc = 0xffffffffu;

        for (unsigned char byte : bytes)
        {
            crc ^= byte;

            for (unsigned bit = 0; bit < 8; ++bit)
            {
                crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
            }
        }

        return bytes + little_endian(~crc, 4);
    }

    void empty_tree(const fs::path& root)
    {
        fs::create_directory(root / "source");
        const auto file = root / "empty.fsa";
        ar::pack(root / "source", file);
        check(read_bytes(file) == fixture(""), "Unexpected empty archive encoding");
        check(ar::list(file).empty(), "Expected an empty listing");
        ar::extract(file, root / "out");
        check(fs::is_empty(root / "out"), "Expected an empty directory");
    }

    void round_trip(const fs::path& root)
    {
        const auto source = root / "source";
        const auto file = root / "example.fsa";
        const auto out = root / "out";
        const fs::path name = u8"a b/سلام.txt";
        fs::create_directories(source / "a b" / "empty");
        write_bytes(source / name, "درود");
        write_bytes(source / "zero", "");

        // Cross multiple 64 KiB block boundaries and finish with a short block.
        std::string data(256 * 10003, '\0');

        for (std::size_t i = 0; i < data.size(); ++i)
        {
            data[i] = static_cast<char>(i & 255u);
        }

        write_bytes(source / "all.bin", data);
        ar::pack(source, file);
        ar::verify(file);
        ar::extract(file, out);
        check(read_bytes(out / name) == "درود", "Unicode file mismatch");
        check(read_bytes(out / "all.bin") == data, "Binary payload mismatch");
        check(read_bytes(out / "zero").empty(), "Zero-byte file mismatch");
        check(fs::is_directory(out / "a b" / "empty"), "Missing empty directory");
        ar::pack(out, root / "copy.fsa");
        check(read_bytes(file) == read_bytes(root / "copy.fsa"), "Repacking changed the archive");
    }

    void limits_and_listing(const fs::path& root)
    {
        const auto src = root / "source";
        const auto file = root / "sample.fsa";
        const auto dest = root / "out";
        const auto partial = root / "partial";
        fs::create_directories(src / "b");
        write_bytes(src / "b" / "x", "abc");
        write_bytes(src / "a", "d");
        const ar::limits exact{4, 3, 3, 2};
        ar::pack(src, file, exact);
        ar::verify(file, exact);

        const std::vector<ar::entry> expected
        {
            {"a", false, 1},
            {"b", true, 0},
            {"b/x", false, 3}
        };

        check(ar::list(file, exact) == expected, "Incorrect listing or ordering");

        const ar::limits cases[]
        {
            {3, 3, 3, 2},
            {4, 2, 3, 2},
            {4, 3, 2, 2},
            {4, 3, 3, 1}
        };

        for (const auto& limit : cases)
        {
            expect_rejection("verify", [&]
            {
                ar::verify(file, limit);
            });
            expect_rejection("list", [&]
            {
                (void)ar::list(file, limit);
            });
            expect_rejection("extract", [&]
            {
                ar::extract(file, dest, limit);
            });
            expect_rejection("pack", [&]
            {
                ar::pack(src, partial, limit);
            });

            check(!fs::exists(dest) && !fs::exists(partial), "Limit failure left output");
        }

        ar::extract(file, dest, exact);
        check(read_bytes(dest / "b" / "x") == "abc", "Exact limit failed");
    }

    void collisions(const fs::path& root)
    {
        const auto src = root / "source";
        const auto file = root / "archive";
        fs::create_directory(src);
        write_bytes(src / "keep", "original");
        ar::pack(src, file);
        const auto saved = read_bytes(file);
        write_bytes(src / "keep", "changed");

        expect_rejection("archive overwrite", [&]
        {
            ar::pack(src, file);
        });
        expect_rejection("directory overwrite", [&]
        {
            ar::extract(file, src);
        });
        expect_rejection("recursive output", [&]
        {
            ar::pack(src, src / "inside");
        });

        check(!fs::exists(src / "inside"), "Created output inside source");
        check(read_bytes(file) == saved, "Existing archive changed");
        check(read_bytes(src / "keep") == "changed", "Existing file changed");
    }

    void links(const fs::path& root)
    {
        const auto src = root / "source";
        const auto alias = root / "alias";
        const auto file = root / "archive";
        fs::create_directory(src);
        fs::create_directory_symlink(src, alias);
        ar::pack(src, file);

        expect_rejection("source alias", [&]
        {
            ar::pack(alias, root / "copy");
        });
        expect_rejection("nested output via alias", [&]
        {
            ar::pack(src, alias / "inside");
        });
        expect_rejection("extraction over link", [&]
        {
            ar::extract(file, alias);
        });
        expect_rejection("packing over link", [&]
        {
            ar::pack(src, alias);
        });

        fs::create_symlink(file, src / "link");
        expect_rejection("embedded symlink", [&]
        {
            ar::pack(src, root / "bad");
        });

        check(fs::is_symlink(alias) && !fs::exists(src / "inside"), "Alias modified");
        check(!fs::exists(root / "bad") && !fs::exists(root / "copy"), "Unexpected output");
    }

    void reject_archive(const fs::path& root, std::string_view bytes)
    {
        const auto file = root / "bad.fsa";
        const auto out = root / "out";
        write_bytes(file, bytes);

        expect_rejection("verify", [&]
        {
            ar::verify(file);
        });
        expect_rejection("list", [&]
        {
            (void)ar::list(file);
        });
        expect_rejection("extract", [&]
        {
            ar::extract(file, out);
        });

        check(!fs::exists(out) && !fs::exists(root / "escape"), "Unexpected extracted output");
    }

    void corruption(const fs::path& root)
    {
        const auto valid = fixture(record("data", "payload"));
        write_bytes(root / "valid", valid);
        ar::verify(root / "valid");
        const std::vector<ar::entry> expected{{"data", false, 7}};
        check(ar::list(root / "valid") == expected, "Independent fixture failed");

        for (std::size_t n = 0; n < valid.size(); ++n)
        {
            reject_archive(root, std::string_view(valid).substr(0, n));
        }

        reject_archive(root, valid + "x");
        auto damaged = valid;
        damaged.at(damaged.find("payload")) ^= 1;
        reject_archive(root, damaged);
        damaged = valid;
        damaged.front() = 'X';
        reject_archive(root, damaged);
        reject_archive(root, fixture("\3"));
        reject_archive(root, fixture("\2"s + little_endian(0xffffffffu, 4)));
        reject_archive(root, fixture("\2"s + little_endian(1, 4) + "x" + std::string(8, '\xff')));
    }

    void invalid_paths(const fs::path& root)
    {
        const auto dir = record("a", "", true);
        reject_archive(root, fixture(record("x") + record("x")));
        reject_archive(root, fixture(dir + dir));
        reject_archive(root, fixture(record("x") + record("x/child")));
        reject_archive(root, fixture(dir + record("a/../escape")));
        reject_archive(root, fixture(dir + record("a/.")));

        std::string deep;

        for (int i = 0; i < 65; ++i)
        {
            deep += "a/";
        }

        const std::vector<std::string> paths
        {
            "", "../escape", "/root", "C:/x", ".", "..", "a/../x", "a//x",
            "a/x", "NUL.txt", "com1", "trailing.", "x\\y", "a\0x"s,
            "\xc0\xaf", "\xed\xa0\x80", std::string(256, 'x'), deep + "x"
        };

        for (const auto& path : paths)
        {
            reject_archive(root, fixture(record(path)));
        }
    }
}

int main()
{
    struct Test
    {
        const char* name;
        void (*run)(const fs::path&);
    };

    const Test tests[]
    {
        {"Empty directory and v1 encoding", empty_tree},
        {"Binary, Unicode and deterministic round trip", round_trip},
        {"Ordered listing and resource limits", limits_and_listing},
        {"Overwrite protection and recursive output", collisions},
        {"Symbolic links", links},
        {"Corruption and every truncated prefix", corruption},
        {"Malformed paths and duplicate entries", invalid_paths}
    };

    std::size_t passed = 0;

    for (const auto& test : tests)
    {
        try
        {
            const Workspace workspace;
            test.run(workspace.root());
            ++passed;
            std::cout << "[PASS] " << test.name << '\n';
        }
        catch (const std::exception& error)
        {
            std::cerr << "[FAIL] " << test.name << " - " << error.what() << '\n';
        }
    }

    std::cout << passed << '/' << std::size(tests) << " test groups passed\n";
    return passed == std::size(tests) ? EXIT_SUCCESS : EXIT_FAILURE;
}
