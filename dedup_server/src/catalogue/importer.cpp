#include "catalogue/importer.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sys/stat.h>
#ifdef __APPLE__
#include <copyfile.h>
#endif

namespace fs = std::filesystem;

namespace MediaDedup::Catalogue
{
    namespace
    {
        std::string extensionOf(const fs::path &p)
        {
            std::string ext = p.extension().string();
            if (!ext.empty() && ext[0] == '.')
                ext.erase(0, 1);
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
            return ext;
        }

        bool hidden(const fs::path &p)
        {
            const std::string name = p.filename().string();
            return !name.empty() && name[0] == '.';
        }

        bool inside(const fs::path &file, const fs::path &dir)
        {
            std::error_code ec;
            const std::string f = fs::weakly_canonical(file, ec).string();
            const std::string d = fs::weakly_canonical(dir, ec).string();
            return f.size() > d.size() && f.compare(0, d.size(), d) == 0 && f[d.size()] == '/';
        }

        // Every file a drop names: the files themselves and, for a folder,
        // everything under it. Hidden files and folders are left out.
        void expand(const fs::path &item, std::vector<fs::path> &out, std::vector<std::string> &failed)
        {
            std::error_code ec;
            if (fs::is_directory(item, ec))
            {
                std::vector<fs::path> found;
                for (fs::recursive_directory_iterator it(item, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec))
                {
                    if (hidden(it->path()))
                    {
                        if (it->is_directory(ec))
                            it.disable_recursion_pending();
                        continue;
                    }
                    if (it->is_regular_file(ec))
                        found.push_back(it->path());
                }
                std::sort(found.begin(), found.end());
                out.insert(out.end(), found.begin(), found.end());
            }
            else if (fs::is_regular_file(item, ec))
                out.push_back(item);
            else
                failed.push_back(item.string() + ": not found");
        }

        bool sameContent(const fs::path &a, const fs::path &b)
        {
            std::error_code ec;
            const auto sa = fs::file_size(a, ec);
            if (ec)
                return false;
            const auto sb = fs::file_size(b, ec);
            if (ec || sa != sb)
                return false;
            std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
            std::vector<char> ba(1 << 16), bb(1 << 16);
            while (fa && fb)
            {
                fa.read(ba.data(), static_cast<std::streamsize>(ba.size()));
                fb.read(bb.data(), static_cast<std::streamsize>(bb.size()));
                if (fa.gcount() != fb.gcount() || !std::equal(ba.begin(), ba.begin() + fa.gcount(), bb.begin()))
                    return false;
            }
            return fa.eof() && fb.eof();
        }

        // "name.jpg", then "name (2).jpg", "name (3).jpg", …
        fs::path candidate(const fs::path &dir, const fs::path &name, int n)
        {
            if (n <= 1)
                return dir / name;
            return dir / (name.stem().string() + " (" + std::to_string(n) + ")" + name.extension().string());
        }

        // A copy that is whole or not there: written beside its place under
        // another name and moved in when complete. Dates and attributes come
        // along; on APFS the copy shares the original's blocks.
        bool copyWhole(const fs::path &from, const fs::path &to, std::string &error)
        {
            fs::path partial = to.parent_path() / ("." + to.filename().string() + ".importing");
            std::error_code ec;
            fs::remove(partial, ec);
#ifdef __APPLE__
            if (::copyfile(from.c_str(), partial.c_str(), nullptr, COPYFILE_ALL | COPYFILE_CLONE) != 0)
            {
                error = std::strerror(errno);
                fs::remove(partial, ec);
                return false;
            }
#else
            fs::copy_file(from, partial, ec);
            if (ec)
            {
                error = ec.message();
                fs::remove(partial, ec);
                return false;
            }
            fs::last_write_time(partial, fs::last_write_time(from, ec), ec);
#endif
            if (fs::file_size(partial, ec) != fs::file_size(from, ec))
            {
                error = "the copy is incomplete";
                fs::remove(partial, ec);
                return false;
            }
            fs::rename(partial, to, ec);
            if (ec)
            {
                error = ec.message();
                fs::remove(partial, ec);
                return false;
            }
            return true;
        }
    }

    std::string Importer::dayFromExif(const std::string &t)
    {
        // "YYYY:MM:DD HH:MM:SS", also seen with '-' between the date's parts.
        if (t.size() < 10)
            return "";
        for (int i : {0, 1, 2, 3, 5, 6, 8, 9})
            if (!std::isdigit(static_cast<unsigned char>(t[i])))
                return "";
        if ((t[4] != ':' && t[4] != '-') || (t[7] != ':' && t[7] != '-'))
            return "";
        const int y = std::stoi(t.substr(0, 4)), m = std::stoi(t.substr(5, 2)), d = std::stoi(t.substr(8, 2));
        // A camera with no clock set writes zeros.
        if (y < 1900 || m < 1 || m > 12 || d < 1 || d > 31)
            return "";
        return t.substr(0, 4) + "-" + t.substr(5, 2) + "-" + t.substr(8, 2);
    }

    std::string Importer::dayFromFile(const fs::path &file)
    {
        struct stat st;
        if (::stat(file.c_str(), &st) != 0)
            return "";
#ifdef __APPLE__
        std::time_t when = st.st_birthtimespec.tv_sec;
        if (when <= 0)
            when = st.st_mtimespec.tv_sec;
#else
        std::time_t when = st.st_mtime;
#endif
        std::tm local{};
        ::localtime_r(&when, &local);
        char buf[16];
        std::strftime(buf, sizeof(buf), "%Y-%m-%d", &local);
        return buf;
    }

    AddResult Importer::import(const Paths &paths, const std::vector<std::string> &dropped, const AddOptions &options)
    {
        AddResult r;
        std::vector<fs::path> files;
        for (const auto &item : dropped)
            expand(item, files, r.failed);

        for (const fs::path &file : files)
        {
            if (!options.extensions.count(extensionOf(file)))
            {
                r.skipped.push_back(file.string());
                continue;
            }
            // Dropped from the catalogue's own folder: it is in already.
            if (inside(file, paths.imports()))
            {
                ++r.already;
                continue;
            }
            std::string day = options.capture_day ? options.capture_day(file.string()) : "";
            if (day.empty())
                day = dayFromFile(file);
            if (day.empty())
            {
                r.failed.push_back(file.string() + ": could not be read");
                continue;
            }
            const fs::path dir = paths.imports() / day;
            std::error_code ec;
            fs::create_directories(dir, ec);
            if (ec)
            {
                r.failed.push_back(file.string() + ": " + ec.message());
                continue;
            }
            // The first free name; a taken one holding this very photo
            // means it was imported before.
            bool present = false;
            fs::path to;
            for (int n = 1;; ++n)
            {
                to = candidate(dir, file.filename(), n);
                if (!fs::exists(fs::symlink_status(to, ec)))
                    break;
                if (sameContent(file, to))
                {
                    present = true;
                    break;
                }
            }
            if (present)
            {
                ++r.already;
                continue;
            }
            std::string error;
            if (copyWhole(file, to, error))
                ++r.imported;
            else
                r.failed.push_back(file.string() + ": " + error);
        }
        return r;
    }

    AddResult Importer::link(const Paths &paths, const std::vector<std::string> &dropped, const AddOptions &options)
    {
        AddResult r;
        std::error_code ec;
        for (const auto &item : dropped)
        {
            fs::path source = fs::absolute(item, ec);
            if (fs::is_directory(source, ec))
            {
                // The catalogue's own folders are in it already.
                if (source == paths.root || inside(source, paths.root))
                    ++r.already;
                else
                    r.folders.push_back(source.lexically_normal().string());
                continue;
            }
            if (!fs::is_regular_file(source, ec))
            {
                r.failed.push_back(item + ": not found");
                continue;
            }
            if (!options.extensions.count(extensionOf(source)))
            {
                r.skipped.push_back(source.string());
                continue;
            }
            if (inside(source, paths.root))
            {
                ++r.already;
                continue;
            }
            fs::create_directories(paths.linked(), ec);
            if (ec)
            {
                r.failed.push_back(source.string() + ": " + ec.message());
                continue;
            }
            bool present = false;
            fs::path to;
            for (int n = 1;; ++n)
            {
                to = candidate(paths.linked(), source.filename(), n);
                if (!fs::exists(fs::symlink_status(to, ec)))
                    break;
                if (fs::is_symlink(fs::symlink_status(to, ec)) && fs::read_symlink(to, ec) == source)
                {
                    present = true;
                    break;
                }
            }
            if (present)
            {
                ++r.already;
                continue;
            }
            fs::create_symlink(source, to, ec);
            if (ec)
                r.failed.push_back(source.string() + ": " + ec.message());
            else
                ++r.linked;
        }
        return r;
    }
}
