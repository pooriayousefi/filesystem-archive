#include <filesystem_archive.hpp>
#include <iostream>

int main(int argc, char** argv)
{
    namespace ar = pooriayousefi::archive;
    const std::string_view cmd = argc > 1 ? argv[1] : "";
    try
    {
        if (argc == 4 && cmd == "pack")
        {
            ar::pack(argv[2], argv[3]);
        }
        else if (argc == 4 && cmd == "extract")
        {
            ar::extract(argv[2], argv[3]);
        }
        else if (argc == 3 && cmd == "verify")
        {
            ar::verify(argv[2]);
            std::cout << "OK\n";
        }
        else if (argc == 3 && cmd == "list")
        {
            for (const auto& e : ar::list(argv[2]))
            {
                std::cout << (e.directory ? "dir" : "file") << '\t'
                          << e.size << '\t' << e.path << '\n';
            }
        }
        else
        {
            std::cerr << "Usage: fsarchive pack DIR NEW_ARCHIVE\n"
                         "       fsarchive extract ARCHIVE NEW_DIR\n"
                         "       fsarchive list|verify ARCHIVE\n";
            return 2;
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "fsarchive: " << e.what() << '\n';
        return 1;
    }
    return std::cout.flush() ? 0 : 1;
}
