#include <SQLiteCpp/SQLiteCpp.h>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <windows.h>
#endif

#include <iostream>
#include <fstream>
#include <memory>
#include <vector>
#include <map>
#include <chrono>
#include <ctime>
#include <cstdint>
#include <filesystem>
#include <algorithm>
#include <cstdlib>
#include <cstdio>

namespace fs = std::filesystem;
using json = nlohmann::json;
using clk  = std::chrono::system_clock;
using std::string;

struct HistoryEntry {
    string          url;
    string          title;
    int             visit_count;
    clk::time_point last_visit;
};

class BrowserProfile {
public:
    BrowserProfile(fs::path p, string label)
        : path_(std::move(p)), label_(std::move(label)) {}
    virtual ~BrowserProfile() = default;

    string browserName() const { return label_; }
    virtual std::vector<HistoryEntry> readHistory() = 0;

protected:
    fs::path path_;
    string   label_;
};

static string pathUtf8(const fs::path& p) {
    auto u8 = p.u8string();
    return string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

static fs::path snapshot(const fs::path& src) {
    static int counter = 0;
    auto dst = fs::temp_directory_path()
             / ("histview_" + std::to_string(++counter) + ".db");

    std::error_code ec;
    fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::cerr << "snapshot: не удалось скопировать "
                  << pathUtf8(src) << ": " << ec.message() << "\n";
    }
    for (auto suffix : { "-wal", "-shm" }) {
        auto p = fs::path(src.string() + suffix);
        if (fs::exists(p))
            fs::copy_file(p, fs::path(dst.string() + suffix),
                          fs::copy_options::overwrite_existing, ec);
    }
    return dst;
}

static void wipe(const fs::path& p) {
    std::error_code ec;
    fs::remove(p, ec);
    for (auto suffix : { "-wal", "-shm" })
        fs::remove(fs::path(p.string() + suffix), ec);
}

static std::vector<HistoryEntry>
readHits(const fs::path& dbPath, const char* tag, const char* sql,
         int64_t epochOffset) {
    std::vector<HistoryEntry> out;
    auto tmp = snapshot(dbPath);
    try {
        SQLite::Database db(pathUtf8(tmp), SQLite::OPEN_READONLY);
        SQLite::Statement q(db, sql);

        while (q.executeStep()) {
            int64_t raw = q.getColumn(3).getInt64();
            out.push_back({
                q.getColumn(0).getString(),
                q.getColumn(1).getString(),
                q.getColumn(2).getInt(),
                raw ? clk::time_point(
                          std::chrono::microseconds(raw - epochOffset))
                    : clk::time_point{}
            });
        }
    } catch (const std::exception& e) {
        std::cerr << tag << ": " << e.what() << "\n";
    }
    wipe(tmp);
    return out;
}

class ChromeProfile : public BrowserProfile {
public:
    ChromeProfile(fs::path p, string label)
        : BrowserProfile(std::move(p), std::move(label)) {}

    std::vector<HistoryEntry> readHistory() override {
        if (!fs::exists(path_ / "History"))
            return {};

        return readHits(
            path_ / "History",
            label_.c_str(),
            "SELECT url, COALESCE(title,''), visit_count, last_visit_time "
            "FROM urls ORDER BY visit_count DESC",
            11644473600000000LL);
    }
};

class FirefoxProfile : public BrowserProfile {
public:
    FirefoxProfile(fs::path p, string label = "Firefox")
        : BrowserProfile(std::move(p), std::move(label)) {}

    std::vector<HistoryEntry> readHistory() override {
        if (!fs::exists(path_ / "places.sqlite"))
            return {};

        return readHits(
            path_ / "places.sqlite",
            label_.c_str(),
            "SELECT url, COALESCE(title,''), visit_count, COALESCE(last_visit_date,0) "
            "FROM moz_places ORDER BY visit_count DESC",
            0);
    }
};

static std::vector<std::unique_ptr<BrowserProfile>>
expandProfiles(const fs::path& path) {
    std::vector<std::unique_ptr<BrowserProfile>> out;
    if (!fs::exists(path))
        return out;

    if (fs::exists(path / "History")) {
        out.push_back(std::make_unique<ChromeProfile>(path, "Chrome"));
        return out;
    }

    if (fs::exists(path / "Local State") ||
        fs::exists(path / "Default" / "History")) {

        std::vector<std::pair<string, fs::path>> found;
        for (auto& e : fs::directory_iterator(path)) {
            if (!e.is_directory()) continue;
            auto name = e.path().filename().string();
            if ((name == "Default" || name.rfind("Profile ", 0) == 0)
                && fs::exists(e.path() / "History"))
                found.emplace_back(name, e.path());
        }

        std::sort(found.begin(), found.end(),
            [](auto& a, auto& b) {
                bool aDef = a.first == "Default";
                bool bDef = b.first == "Default";
                if (aDef != bDef) return aDef;
                return a.first < b.first;
            });

        for (auto& [name, p] : found)
            out.push_back(std::make_unique<ChromeProfile>(
                p, "Chrome (" + name + ")"));
        return out;
    }

    if (fs::exists(path / "places.sqlite") || fs::exists(path / "cookies.sqlite")) {
        out.push_back(std::make_unique<FirefoxProfile>(path));
        return out;
    }

    if (fs::exists(path / "profiles.ini")) {
        auto addFrom = [&](const fs::path& dir) {
            if (!fs::exists(dir)) return;
            for (auto& e : fs::directory_iterator(dir))
                if (e.is_directory() && fs::exists(e.path() / "places.sqlite"))
                    out.push_back(std::make_unique<FirefoxProfile>(
                        e.path(), "Firefox (" + e.path().filename().string() + ")"));
        };
        addFrom(path);
        addFrom(path / "Profiles");
    }

    return out;
}

static fs::path defaultChromePath() {
#ifdef _WIN32
    if (auto p = std::getenv("LOCALAPPDATA"))
        return fs::path(p) / "Google/Chrome/User Data";
#else
    if (auto p = std::getenv("HOME"))
        return fs::path(p) / ".config/google-chrome";
#endif
    return {};
}

static fs::path defaultFirefoxPath() {
#ifdef _WIN32
    if (auto p = std::getenv("APPDATA"))
        return fs::path(p) / "Mozilla/Firefox";
#else
    if (auto p = std::getenv("HOME"))
        return fs::path(p) / ".mozilla/firefox";
#endif
    return {};
}

static string formatTime(clk::time_point tp) {
    if (tp == clk::time_point{})
        return "—";
    auto t = clk::to_time_t(tp);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm);
    return buf;
}

static string hostOf(const string& url) {
    auto start = url.find("://");
    if (start == string::npos) return {};
    start += 3;
    auto end = url.find('/', start);
    string host = url.substr(start,
        end == string::npos ? string::npos : end - start);
    auto colon = host.find(':');
    if (colon != string::npos) host = host.substr(0, colon);
    if (host.rfind("www.", 0) == 0) host = host.substr(4);
    return host;
}

static std::vector<std::pair<string, int>>
topDomains(const std::vector<HistoryEntry>& h, size_t n = 10) {
    std::map<string, int> agg;
    for (auto& e : h) {
        auto host = hostOf(e.url);
        if (!host.empty())
            agg[host] += e.visit_count;
    }
    std::vector<std::pair<string, int>> v(agg.begin(), agg.end());
    std::sort(v.begin(), v.end(),
        [](auto& a, auto& b) { return a.second > b.second; });
    if (v.size() > n) v.resize(n);
    return v;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif

    string chromePath, ffPath, search, jsonFile;
    int topN = 20;
    int days = 0;
    bool showDomains = false;

    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if      (a == "--chrome"  && i + 1 < argc) chromePath = argv[++i];
        else if (a == "--firefox" && i + 1 < argc) ffPath     = argv[++i];
        else if (a == "--search"  && i + 1 < argc) search     = argv[++i];
        else if (a == "--json"    && i + 1 < argc) jsonFile   = argv[++i];
        else if (a == "--domains")                 showDomains = true;
        else if (a == "--top"     && i + 1 < argc) {
            try { topN = std::stoi(argv[++i]); }
            catch (...) { std::cerr << "--top: ожидалось число\n"; return 1; }
        }
        else if (a == "--days"    && i + 1 < argc) {
            try { days = std::stoi(argv[++i]); }
            catch (...) { std::cerr << "--days: ожидалось число\n"; return 1; }
        }
    }

    if (chromePath.empty()) chromePath = defaultChromePath().string();
    if (ffPath.empty())     ffPath     = defaultFirefoxPath().string();

    std::vector<fs::path> targets;
    if (!chromePath.empty()) targets.push_back(chromePath);
    if (!ffPath.empty())     targets.push_back(ffPath);

    json out;
    out["profiles"] = json::array();

    for (auto& path : targets) {
        auto profiles = expandProfiles(path);
        if (profiles.empty()) {
            std::cerr << "Не профиль: " << path << "\n";
            continue;
        }

        for (auto& profile : profiles) {
            auto history = profile->readHistory();

            if (!search.empty())
                history.erase(
                    std::remove_if(history.begin(), history.end(),
                        [&](auto& e) {
                            return e.url.find(search) == string::npos;
                        }),
                    history.end());

            if (days > 0) {
                auto cutoff = clk::now()
                            - std::chrono::hours(24LL * days);
                history.erase(
                    std::remove_if(history.begin(), history.end(),
                        [&](auto& e) {
                            return e.last_visit < cutoff
                                || e.last_visit == clk::time_point{};
                        }),
                    history.end());
            }

            std::cout << "[" << profile->browserName() << "] "
                      << history.size() << " записей\n";

            size_t shown = std::min<size_t>(
                topN > 0 ? static_cast<size_t>(topN) : 0,
                history.size());
            for (size_t i = 0; i < shown; ++i)
                std::printf("  %-45.45s %6d  %s\n",
                            history[i].url.c_str(),
                            history[i].visit_count,
                            formatTime(history[i].last_visit).c_str());
            std::cout << "\n";

            json pj;
            pj["browser"] = profile->browserName();
            pj["entries"] = json::array();
            for (auto& e : history)
                pj["entries"].push_back({
                    {"url", e.url},
                    {"title", e.title},
                    {"visit_count", e.visit_count},
                    {"last_visit", formatTime(e.last_visit)}
                });

            if (showDomains) {
                auto doms = topDomains(history, 10);
                std::cout << "  Топ-10 доменов:\n";
                json dj = json::array();
                for (auto& [host, cnt] : doms) {
                    std::printf("    %-30.30s %6d\n",
                                host.c_str(), cnt);
                    dj.push_back({{"domain", host}, {"visits", cnt}});
                }
                std::cout << "\n";
                pj["domains"] = dj;
            }

            out["profiles"].push_back(pj);
        }
    }

    if (!jsonFile.empty()) {
        std::ofstream ofs(jsonFile);
        if (!ofs) {
            std::cerr << "Не открыть " << jsonFile << "\n";
            return 1;
        }
        ofs << out.dump(2) << std::flush;
        if (!ofs) {
            std::cerr << "Ошибка записи " << jsonFile << "\n";
            return 1;
        }
    }

    return 0;
}