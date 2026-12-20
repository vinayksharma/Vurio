#include "catalogue/catalogue.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/file.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/xattr.h>
#endif

namespace fs = std::filesystem;

namespace MediaDedup::Catalogue
{
    namespace
    {
        fs::path userHome()
        {
            const char *home = std::getenv("HOME");
            return (home && *home) ? fs::path(home) : fs::temp_directory_path();
        }

        const char *homeOverride()
        {
            const char *v = std::getenv("VURIO_APP_HOME");
            return (v && *v) ? v : nullptr;
        }

        // Time Machine skips a folder carrying this attribute (what
        // `tmutil addexclusion` writes): the binary plist of the string
        // "com.apple.backupd".
        void excludeFromBackup(const fs::path &dir)
        {
#ifdef __APPLE__
            static const unsigned char kValue[] = {
                'b', 'p', 'l', 'i', 's', 't', '0', '0', 0x5f, 0x10, 0x11,
                'c', 'o', 'm', '.', 'a', 'p', 'p', 'l', 'e', '.', 'b', 'a', 'c', 'k', 'u', 'p', 'd',
                0x08,
                0, 0, 0, 0, 0, 0, 0x01, 0x01,
                0, 0, 0, 0, 0, 0, 0, 0x01,
                0, 0, 0, 0, 0, 0, 0, 0,
                0, 0, 0, 0, 0, 0, 0, 0x1c};
            ::setxattr(dir.c_str(), "com.apple.metadata:com_apple_backup_excludeItem", kValue, sizeof(kValue), 0, 0);
#else
            (void)dir;
#endif
        }
    }

    fs::path AppHome::dir()
    {
        if (const char *v = homeOverride())
            return fs::path(v);
        return userHome() / ".vurio";
    }

    fs::path AppHome::databasePath() { return dir() / "app.db"; }
    fs::path AppHome::scratchRoot() { return dir() / "scratch"; }

    fs::path AppHome::defaultCataloguesParent()
    {
        if (homeOverride())
            return dir() / "catalogues";
        return userHome() / "Pictures" / "Vurio";
    }

    std::string Folder::nameProblem(const std::string &name)
    {
        if (name.empty())
            return "A catalogue needs a name.";
        if (name.size() > 100)
            return "That name is too long (100 characters at most).";
        if (name.front() == ' ' || name.back() == ' ')
            return "A catalogue name cannot start or end with a space.";
        if (name.front() == '.')
            return "A catalogue name cannot start with a dot.";
        for (unsigned char c : name)
            if (c == '/' || c == ':' || c == '\\' || c < 0x20 || c == 0x7f)
                return "A catalogue name cannot contain / : \\ or control characters; it is also the name of its folder.";
        return "";
    }

    std::string Folder::newId()
    {
        static const char *hex = "0123456789abcdef";
        std::random_device rd;
        std::mt19937_64 gen((static_cast<std::uint64_t>(rd()) << 32) ^ rd() ^
                            static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::string out;
        for (int i = 0; i < 32; ++i)
        {
            if (i == 8 || i == 12 || i == 16 || i == 20)
                out += '-';
            out += hex[gen() & 0xf];
        }
        return out;
    }

    std::optional<Manifest> Folder::readManifest(const fs::path &root)
    {
        std::ifstream in(Paths{root}.manifest());
        if (!in)
            return std::nullopt;
        std::stringstream text;
        text << in.rdbuf();
        nlohmann::json j = nlohmann::json::parse(text.str(), nullptr, false);
        if (!j.is_object() || j.value("format", std::string()) != Manifest::kFormat)
            return std::nullopt;
        Manifest m;
        m.id = j.value("id", std::string());
        m.name = j.value("name", std::string());
        m.version = j.value("version", 0);
        m.created_at = j.value("created_at", static_cast<std::int64_t>(0));
        if (m.id.empty() || m.version < 1)
            return std::nullopt;
        return m;
    }

    bool Folder::writeManifest(const fs::path &root, const Manifest &manifest, std::string &error)
    {
        nlohmann::json j = {{"format", Manifest::kFormat},
                            {"version", manifest.version},
                            {"id", manifest.id},
                            {"name", manifest.name},
                            {"created_at", manifest.created_at}};
        // Written whole or not at all: a half-written manifest would make
        // the folder unrecognisable.
        fs::path target = Paths{root}.manifest();
        fs::path tmp = target;
        tmp += ".tmp";
        {
            std::ofstream out(tmp, std::ios::trunc);
            out << j.dump(2) << "\n";
            if (!out)
            {
                error = "Could not write " + target.string();
                return false;
            }
        }
        std::error_code ec;
        fs::rename(tmp, target, ec);
        if (ec)
        {
            error = "Could not write " + target.string() + ": " + ec.message();
            fs::remove(tmp, ec);
            return false;
        }
        return true;
    }

    bool Folder::create(const fs::path &root, const std::string &name, Manifest &out, std::string &error)
    {
        error = nameProblem(name);
        if (!error.empty())
            return false;
        std::error_code ec;
        if (fs::exists(root, ec))
        {
            if (!fs::is_directory(root, ec))
            {
                error = root.string() + " exists and is not a folder.";
                return false;
            }
            for (const auto &entry : fs::directory_iterator(root, ec))
            {
                // Finder's own droppings do not make a folder "in use", and
                // neither do the photos a deleted catalogue of this name
                // left behind: they are taken up by the new one.
                if (entry.path().filename() == ".DS_Store" ||
                    (entry.path().filename() == "vurio" && entry.is_directory()))
                    continue;
                error = root.string() + " already exists and is not empty.";
                return false;
            }
        }
        fs::create_directories(root, ec);
        if (ec)
        {
            error = "Could not create " + root.string() + ": " + ec.message();
            return false;
        }
        Manifest m;
        m.id = newId();
        m.name = name;
        m.created_at = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
        if (!writeManifest(root, m, error))
            return false;
        if (!prepare(Paths{root}, error))
            return false;
        out = m;
        return true;
    }

    bool Folder::prepare(const Paths &paths, std::string &error)
    {
        std::error_code ec;
        for (const fs::path &dir : {paths.thumbnails(), paths.previews(), paths.fullres(), paths.imports()})
        {
            fs::create_directories(dir, ec);
            if (ec)
            {
                error = "Could not create " + dir.string() + ": " + ec.message();
                return false;
            }
        }
        excludeFromBackup(paths.cache());
        return true;
    }

    Lock::~Lock() { release(); }

    bool Lock::acquire(const fs::path &file)
    {
        release();
        int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0)
            return false;
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0)
        {
            ::close(fd);
            return false;
        }
        // Who holds it, for a person looking at the folder; the lock itself
        // is the flock, not this text.
        std::string pid = std::to_string(::getpid()) + "\n";
        if (::ftruncate(fd, 0) == 0)
            (void)!::write(fd, pid.data(), pid.size());
        fd_ = fd;
        return true;
    }

    void Lock::release()
    {
        if (fd_ < 0)
            return;
        ::flock(fd_, LOCK_UN);
        ::close(fd_);
        fd_ = -1;
    }
}
