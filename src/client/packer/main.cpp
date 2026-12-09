#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "shared/mpak.hpp"
#include "shared/utils.hpp"

namespace fs = std::filesystem;

namespace
{
    std::string PathToUtf8(const fs::path& p)
    {
        const auto u8 = p.generic_u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }

    fs::path Utf8ToPath(const std::string& s)
    {
        return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
    }

    void PauseIfInteractive(bool no_pause)
    {
        if (no_pause)
            return;
        std::cout << "\nPress Enter to exit...";
        std::cin.get();
    }

    bool ReadFileBytes(const fs::path& path, std::vector<uint8_t>& out)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file.is_open())
            return false;

        const std::streamoff size = file.tellg();
        if (size < 0)
            return false;

        file.seekg(0, std::ios::beg);
        out.resize(static_cast<size_t>(size));
        if (size > 0 && !file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size)))
            return false;

        return true;
    }

    bool WriteFileBytes(const fs::path& path, const std::vector<uint8_t>& data)
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file.is_open())
            return false;

        if (!data.empty())
        {
            file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        }
        file.flush();
        return file.good();
    }

    std::vector<uint8_t> ParseKeyString(std::string raw)
    {
        while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n'))
            raw.pop_back();
        while (!raw.empty() && (raw.front() == '\r' || raw.front() == '\n'))
            raw.erase(raw.begin());

        return std::vector<uint8_t>(raw.begin(), raw.end());
    }

    bool ReadKeyFile(const fs::path& key_path, std::vector<uint8_t>& out_key)
    {
        std::ifstream file(key_path, std::ios::binary);
        if (!file.is_open())
            return false;

        std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        out_key = ParseKeyString(std::move(content));
        return true;
    }

    void PrintUsage()
    {
        std::cout
            << "Usage: bundle_packer.exe [options]\n"
            << "  --input <dir>       Source directory containing CEF subdirs (default: current dir)\n"
            << "  --output <file>     Output .pak file path (default: <input>/bundle.pak)\n"
            << "  --key <string>      Encryption key (16..64 chars, must match server.cfg)\n"
            << "  --key-file <file>   Path to key file (default: <input>/secret.key)\n"
            << "  --no-pause          Do not wait for Enter before exiting\n";
    }
}

int main(int argc, char* argv[])
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    if (!EnsureSodiumInitialized())
    {
        std::cerr << "[ERROR] Failed to initialize libsodium.\n";
        return 1;
    }

    bool no_pause = false;
    fs::path input_dir;
    fs::path output_file;
    fs::path key_file;
    std::string cli_key;
    bool has_cli_key = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h")
        {
            PrintUsage();
            return 0;
        }
        else if (arg == "--no-pause")
        {
            no_pause = true;
        }
        else if (arg == "--input" && i + 1 < argc)
        {
            input_dir = fs::path(argv[++i]);
        }
        else if (arg == "--output" && i + 1 < argc)
        {
            output_file = fs::path(argv[++i]);
        }
        else if (arg == "--key" && i + 1 < argc)
        {
            cli_key = argv[++i];
            has_cli_key = true;
        }
        else if (arg == "--key-file" && i + 1 < argc)
        {
            key_file = fs::path(argv[++i]);
        }
        else
        {
            std::cerr << "[ERROR] Unknown or incomplete argument: " << arg << "\n";
            PrintUsage();
            return 1;
        }
    }

    if (argc > 1)
    {
        // When called from CLI/script with args, default to no-pause unless interactive.
        no_pause = true;
    }

    if (input_dir.empty())
    {
        input_dir = fs::current_path();
#ifdef _WIN32
        if (!fs::exists(input_dir / "secret.key"))
        {
            wchar_t exe_buf[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0)
            {
                fs::path exe_dir = fs::path(exe_buf).parent_path();
                if (fs::exists(exe_dir / "secret.key"))
                {
                    input_dir = exe_dir;
                }
            }
        }
#endif
    }

    if (output_file.empty())
        output_file = input_dir / "bundle.pak";

    if (key_file.empty())
        key_file = input_dir / "secret.key";

    std::cout << "========================================================\n";
    std::cout << "  OMP-CEF Encrypted Packer (MPAK v1 / XChaCha20-Poly1305)\n";
    std::cout << "========================================================\n\n";

    if (!fs::is_directory(input_dir))
    {
        std::cerr << "[ERROR] Input directory not found: " << PathToUtf8(input_dir) << "\n";
        PauseIfInteractive(no_pause);
        return 1;
    }

    std::vector<uint8_t> master_key;
    if (has_cli_key)
    {
        master_key = ParseKeyString(cli_key);
    }
    else
    {
        if (!ReadKeyFile(key_file, master_key))
        {
            std::cerr << "[ERROR] Key file not found: " << PathToUtf8(key_file) << "\n";
            std::cerr << "        Create secret.key with the exact key from server.cfg (cef_master_resource_key).\n";
            PauseIfInteractive(no_pause);
            return 1;
        }
    }

    if (master_key.size() < 16 || master_key.size() > 64)
    {
        mpak_detail::SecureClear(master_key);
        std::cerr << "[ERROR] Key length must be between 16 and 64 bytes (got " << master_key.size() << ").\n";
        std::cerr << "        Make sure secret.key matches cef_master_resource_key in server.cfg.\n";
        PauseIfInteractive(no_pause);
        return 1;
    }

    std::vector<std::string> resource_dirs;
    for (const auto& entry : fs::directory_iterator(input_dir))
    {
        if (!entry.is_directory())
            continue;

        const std::string name = PathToUtf8(entry.path().filename());
        if (name.empty() || name[0] == '.' || name == "__pycache__")
            continue;

        resource_dirs.push_back(name);
    }
    std::sort(resource_dirs.begin(), resource_dirs.end());

    if (resource_dirs.empty())
    {
        mpak_detail::SecureClear(master_key);
        std::cerr << "[ERROR] No CEF resource subdirectories found in: " << PathToUtf8(input_dir) << "\n";
        PauseIfInteractive(no_pause);
        return 1;
    }

    std::cout << "[PACKER] Source dir: " << PathToUtf8(input_dir) << "\n";
    std::cout << "[PACKER] Resources:  ";
    for (size_t i = 0; i < resource_dirs.size(); ++i)
    {
        std::cout << resource_dirs[i] << (i + 1 < resource_dirs.size() ? ", " : "\n");
    }
    std::cout << "[PACKER] Output:     " << PathToUtf8(output_file) << "\n\n";

    std::vector<MpakEntry> entries;
    uint64_t total_raw_bytes = 0;

    for (const auto& res : resource_dirs)
    {
        const fs::path res_dir = input_dir / Utf8ToPath(res);
        std::vector<fs::path> file_paths;

        for (const auto& it : fs::recursive_directory_iterator(res_dir))
        {
            if (it.is_regular_file())
            {
                file_paths.push_back(it.path());
            }
        }
        std::sort(file_paths.begin(), file_paths.end());

        for (const auto& fp : file_paths)
        {
            const std::string rel = PathToUtf8(fs::relative(fp, res_dir));
            const std::string entry_path = res + "/" + rel;

            MpakEntry entry;
            entry.path = entry_path;
            if (!ReadFileBytes(fp, entry.data))
            {
                mpak_detail::SecureClear(master_key);
                std::cerr << "[ERROR] Failed to read file: " << PathToUtf8(fp) << "\n";
                PauseIfInteractive(no_pause);
                return 1;
            }

            total_raw_bytes += entry.data.size();
            entries.push_back(std::move(entry));
        }
    }

    if (entries.empty())
    {
        mpak_detail::SecureClear(master_key);
        std::cerr << "[ERROR] No files found inside resource directories.\n";
        PauseIfInteractive(no_pause);
        return 1;
    }

    std::vector<uint8_t> archive;
    if (!EncodeMpakArchive(entries, master_key, archive))
    {
        mpak_detail::SecureClear(master_key);
        std::cerr << "[ERROR] Failed to compress/encrypt MPAK archive.\n";
        PauseIfInteractive(no_pause);
        return 1;
    }

    const fs::path temp_file = fs::path(output_file.native() + fs::path(".tmp").native());
    if (!WriteFileBytes(temp_file, archive))
    {
        mpak_detail::SecureClear(master_key);
        std::cerr << "[ERROR] Failed to write output file: " << PathToUtf8(temp_file) << "\n";
        PauseIfInteractive(no_pause);
        return 1;
    }

    std::error_code ec;
    fs::rename(temp_file, output_file, ec);
    if (ec)
    {
        fs::remove(output_file, ec);
        ec.clear();
        fs::rename(temp_file, output_file, ec);
        if (ec)
        {
            mpak_detail::SecureClear(master_key);
            std::cerr << "[ERROR] Failed to replace output file: " << ec.message() << "\n";
            PauseIfInteractive(no_pause);
            return 1;
        }
    }

    // Self-verify round-trip decryption from disk
    std::vector<uint8_t> verify_raw;
    std::vector<MpakEntry> verify_entries;
    const bool verified = ReadFileBytes(output_file, verify_raw) &&
        DecodeMpakArchive(verify_raw, master_key, verify_entries) &&
        verify_entries.size() == entries.size();

    const std::string sha256 = CalculateSHA256FromData(verify_raw);
    mpak_detail::SecureClear(verify_raw);
    mpak_detail::SecureClear(master_key);

    if (!verified)
    {
        std::cerr << "[ERROR] Verification failed after writing bundle.pak!\n";
        PauseIfInteractive(no_pause);
        return 1;
    }

    std::cout << "[OK] Packed & encrypted: " << entries.size() << " files\n";
    std::cout << "[OK] Raw size:           " << FormatBytes(total_raw_bytes) << "\n";
    std::cout << "[OK] Encrypted MPAK:     " << FormatBytes(archive.size()) << "\n";
    std::cout << "[OK] SHA-256:            " << sha256 << "\n";
    std::cout << "[OK] Verification:       PASSED (MPAK v1 / XChaCha20-Poly1305)\n\n";
    std::cout << "Copy bundle.pak to: <Game_Folder>\\cef\\bundle.pak\n";
    std::cout << "IMPORTANT: NEVER ship secret.key to players!\n";

    PauseIfInteractive(no_pause);
    return 0;
}
