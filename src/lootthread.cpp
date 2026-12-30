#pragma comment(lib, "winhttp.lib")

#include "lootthread.h"
#include "game_settings.h"
#include "version.h"
#include <codecvt>
#include <fstream>
#include <windows.h>
#include <winhttp.h>

// using namespace loot;
namespace fs = std::filesystem;

using std::lock_guard;
using std::recursive_mutex;

namespace lootcli
{
static const std::set<std::string>
    oldDefaultBranches({"master", "v0.7", "v0.8", "v0.10", "v0.13", "v0.14", "v0.15",
                        "v0.17", "v0.18", "v0.21", "v0.26"});
static const std::regex GITHUB_REPO_URL_REGEX =
    std::regex(R"(^https://github\.com/([^/]+)/([^/]+?)(?:\.git)?/?$)",
               std::regex::ECMAScript | std::regex::icase);

std::string toString(loot::MessageType type)
{
  switch (type) {
  case loot::MessageType::say:
    return "info";
  case loot::MessageType::warn:
    return "warn";
  case loot::MessageType::error:
    return "error";
  default:
    return "unknown";
  }
}

LOOTWorker::LOOTWorker()
    : m_GameId(loot::GameId::tes5), m_GameName("Skyrim"),
      m_LogLevel(loot::LogLevel::info)
{}

std::string ToLower(std::string text)
{
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });

  return text;
}

void LOOTWorker::setGame(const std::string& gameName)
{
  static std::map<std::string, loot::GameId> gameMap = {
      {"morrowind", loot::GameId::tes3},
      {"oblivion", loot::GameId::tes4},
      {"fallout3", loot::GameId::fo3},
      {"fallout4", loot::GameId::fo4},
      {"fallout4vr", loot::GameId::fo4vr},
      {"falloutnv", loot::GameId::fonv},
      {"skyrim", loot::GameId::tes5},
      {"skyrimse", loot::GameId::tes5se},
      {"skyrimvr", loot::GameId::tes5vr},
      {"nehrim", loot::GameId::nehrim},
      {"enderal", loot::GameId::enderal},
      {"enderalse", loot::GameId::enderalse},
      {"starfield", loot::GameId::starfield},
      {"oblivionremastered", loot::GameId::oblivionRemastered}};

  auto iter = gameMap.find(ToLower(gameName));

  if (iter != gameMap.end()) {
    m_GameId   = iter->second;
    m_GameName = loot::ToString(m_GameId);
  } else {
    throw std::runtime_error("invalid game name \"" + gameName + "\"");
  }
}

void LOOTWorker::setGamePath(const std::string& gamePath)
{
  m_GamePath = gamePath;
}

void LOOTWorker::setReportOutputPath(const std::string& reportOutputPath)
{
  m_ReportOutputPath = reportOutputPath;
}

void LOOTWorker::setUpdateMasterlist(bool update)
{
  m_UpdateMasterlist = update;
}

void LOOTWorker::setPluginListPath(const std::string& pluginListPath)
{
  m_PluginListPath = pluginListPath;
}

void LOOTWorker::setSortedPluginListOutputPath(
    const std::string& sortedPluginListOutputPath)
{
  m_SortedPluginListOutputPath = sortedPluginListOutputPath;
}

void LOOTWorker::setLanguageCode(const std::string& languageCode)
{
  m_Language = languageCode;
}

void LOOTWorker::setLogLevel(loot::LogLevel level)
{
  m_LogLevel = level;
}

fs::path GetLOOTAppData()
{
  TCHAR path[MAX_PATH];

  HRESULT res = ::SHGetFolderPath(nullptr, CSIDL_LOCAL_APPDATA, nullptr,
                                  SHGFP_TYPE_CURRENT, path);

  if (res == S_OK) {
    return fs::path(path) / "LOOT";
  } else {
    return fs::path("");
  }
}

fs::path LOOTWorker::gamePath() const
{
  return GetLOOTAppData() / "games" / m_GameSettings.FolderName();
}

fs::path LOOTWorker::masterlistPath() const
{
  return gamePath() / "masterlist.yaml";
}

fs::path LOOTWorker::userlistPath() const
{
  return gamePath() / "userlist.yaml";
}
fs::path LOOTWorker::settingsPath() const
{
  return GetLOOTAppData() / "settings.toml";
}

fs::path LOOTWorker::l10nPath() const
{
  return GetLOOTAppData() / "resources" / "l10n";
}

fs::path LOOTWorker::dataPath() const
{
  return m_GameSettings.DataPath();
}

void LOOTWorker::getSettings(const fs::path& file)
{
  lock_guard<recursive_mutex> guard(mutex_);
  // Don't use cpptoml::parse_file() as it just uses a std stream,
  // which don't support UTF-8 paths on Windows.
  std::ifstream in(file);
  if (!in.is_open())
    throw std::runtime_error(file.string() + " could not be opened for parsing");

  const auto settings = toml::parse(in, file.string());
  const auto games    = settings["games"];
  if (games.is_array_of_tables()) {
    for (const auto& game : *games.as_array()) {
      try {
        if (!game.is_table()) {
          throw std::runtime_error("games array element is not a table");
        }
        auto gameTable = *game.as_table();

        using loot::GameId;
        using loot::GameSettings;

        auto id = gameTable["gameId"].value<std::string>();
        if (!id) {
          throw std::runtime_error(
              "'gameId' and 'type' keys both missing from game settings table");
        }
        const auto gameType = *id;
        GameId gameId;

        if (gameType == "Morrowind") {
          gameId = GameId::tes3;
        } else if (gameType == "Oblivion") {
          // The Oblivion game type is shared between Oblivon and Nehrim.
          gameId = IsNehrim(gameTable) ? GameId::nehrim : GameId::tes4;
        } else if (gameType == "Skyrim") {
          // The Skyrim game type is shared between Skyrim and Enderal.
          gameId = IsEnderal(gameTable) ? GameId::enderal : GameId::tes5;
        } else if (gameType == "SkyrimSE" || gameType == "Skyrim Special Edition") {
          // The Skyrim SE game type is shared between Skyrim SE and Enderal SE.
          gameId = IsEnderalSE(gameTable) ? GameId::enderalse : GameId::tes5se;
        } else if (gameType == "Skyrim VR") {
          gameId = GameId::tes5vr;
        } else if (gameType == "Fallout3") {
          gameId = GameId::fo3;
        } else if (gameType == "FalloutNV") {
          gameId = GameId::fonv;
        } else if (gameType == "Fallout4") {
          gameId = GameId::fo4;
        } else if (gameType == "Fallout4VR") {
          gameId = GameId::fo4vr;
        } else if (gameType == "Starfield") {
          gameId = GameId::starfield;
        } else if (gameType == "OpenMW") {
          gameId = GameId::openmw;
        } else if (gameType == "Oblivion Remastered") {
          gameId = GameId::oblivionRemastered;
        } else {
          throw std::runtime_error(
              "invalid value for 'type' key in game settings table");
        }

        auto folder = gameTable["folder"].value<std::string>();
        if (!folder) {
          throw std::runtime_error("'folder' key missing from game settings table");
        }

        const auto type = gameTable["type"].value<std::string>();

        // SkyrimSE was a previous serialised value for GameType::tes5se,
        // and the game folder name LOOT created for that game type.
        if (type && *type == "SkyrimSE" && *folder == *type) {
          folder = "Skyrim Special Edition";
        }

        GameSettings newSettings(gameId, folder.value());

        if (newSettings.Type() == m_GameSettings.Type()) {

          auto name = gameTable["name"].value<std::string>();
          if (name) {
            newSettings.SetName(*name);
          }

          auto master = gameTable["master"].value<std::string>();
          if (master) {
            newSettings.SetMaster(*master);
          }

          const auto minimumHeaderVersion =
              gameTable["minimumHeaderVersion"].value<double>();
          if (minimumHeaderVersion) {
            newSettings.SetMinimumHeaderVersion((float)*minimumHeaderVersion);
          }

          auto source = gameTable["masterlistSource"].value<std::string>();
          if (source) {
            newSettings.SetMasterlistSource(migrateMasterlistSource(*source));
          } else {
            auto url            = gameTable["repo"].value<std::string>();
            auto branch         = gameTable["branch"].value<std::string>();
            auto migratedSource = migrateMasterlistRepoSettings(*url, *branch);
            if (migratedSource.has_value()) {
              newSettings.SetMasterlistSource(
                  migrateMasterlistSource(migratedSource.value()));
            }
          }

          auto path = gameTable["path"].value<std::string>();
          if (path) {
            newSettings.SetGamePath(std::filesystem::path(*path));
          }

          auto localPath   = gameTable["local_path"].value<std::string>();
          auto localFolder = gameTable["local_folder"].value<std::string>();
          if (localPath && localFolder) {
            throw std::runtime_error(
                "Game settings have local_path and local_folder set, use only one.");
          } else if (localPath) {
            newSettings.SetGameLocalPath(std::filesystem::path(*localPath));
          } else if (localFolder) {
            newSettings.SetGameLocalFolder(*localFolder);
          }

          m_GameSettings = newSettings;
          break;
        }
      } catch (...) {
        // Skip invalid games.
      }
    }
  }

  if (m_Language.empty()) {
    m_Language = settings["language"].value_or(loot::MessageContent::DEFAULT_LANGUAGE);
  }
}

std::optional<std::string> LOOTWorker::GetLocalFolder(const toml::table& table)
{
  const auto localPath   = table["local_path"].value<std::string>();
  const auto localFolder = table["local_folder"].value<std::string>();

  if (localFolder.has_value()) {
    return localFolder;
  }

  if (localPath.has_value()) {
    return std::filesystem::path(*localPath).filename().string();
  }

  return std::nullopt;
}

bool LOOTWorker::IsNehrim(const toml::table& table)
{
  const auto installPath = table["path"].value<std::string>();

  if (installPath.has_value() && !installPath.value().empty()) {
    const auto path = std::filesystem::path(installPath.value());
    if (std::filesystem::exists(path)) {
      return std::filesystem::exists(path / "NehrimLauncher.exe");
    }
  }

  // Fall back to using heuristics based on the existing settings.
  // Return true if any of these heuristics return a positive match.
  const auto gameName           = table["name"].value<std::string>();
  const auto masterFilename     = table["master"].value<std::string>();
  const auto isBaseGameInstance = table["isBaseGameInstance"].value<bool>();
  const auto folder             = table["folder"].value<std::string>();

  return
      // Nehrim uses a different main master file from Oblivion.
      (masterFilename.has_value() &&
       masterFilename.value() == loot::GetMasterFilename(loot::GameId::nehrim)) ||
      // Game name probably includes "nehrim".
      (gameName.has_value() && boost::icontains(gameName.value(), "nehrim")) ||
      // LOOT folder name probably includes "nehrim".
      (folder.has_value() && boost::icontains(folder.value(), "nehrim")) ||
      // Between 0.18.1 and 0.19.0 inclusive, LOOT had an isBaseGameInstance
      // game setting that was false for Nehrim, Enderal and Enderal SE.
      (isBaseGameInstance.has_value() && !isBaseGameInstance.value());
}

bool LOOTWorker::IsEnderal(const toml::table& table,
                           const std::string& expectedLocalFolder)
{
  const auto installPath = table["path"].value<std::string>();

  if (installPath.has_value() && !installPath.value().empty()) {
    const auto path = std::filesystem::path(installPath.value());
    if (std::filesystem::exists(path)) {
      return std::filesystem::exists(path / "Enderal Launcher.exe");
    }
  }

  // Fall back to using heuristics based on the existing settings.
  // Return true if any of these heuristics return a positive match.
  const auto gameName           = table["name"].value<std::string>();
  const auto isBaseGameInstance = table["isBaseGameInstance"].value<bool>();
  const auto localFolder        = GetLocalFolder(table);
  const auto folder             = table["folder"].value<std::string>();

  return
      // Enderal and Enderal SE use different local folders than their base
      // games.
      (localFolder.has_value() && localFolder.value() == expectedLocalFolder) ||
      // Game name probably includes "enderal".
      (gameName.has_value() && boost::icontains(gameName.value(), "enderal")) ||
      // LOOT folder name probably includes "enderal".
      (folder.has_value() && boost::icontains(folder.value(), "enderal")) ||
      // Between 0.18.1 and 0.19.0 inclusive, LOOT had an isBaseGameInstance
      // game setting that was false for Nehrim, Enderal and Enderal SE.
      (isBaseGameInstance.has_value() && !isBaseGameInstance.value());
}

bool LOOTWorker::IsEnderal(const toml::table& table)
{
  return IsEnderal(table, "enderal");
}

bool LOOTWorker::IsEnderalSE(const toml::table& table)
{
  return IsEnderal(table, "Enderal Special Edition");
}

std::string LOOTWorker::getOldDefaultRepoUrl(loot::GameId GameId)
{
  switch (GameId) {
  case loot::GameId::tes3:
    return "https://github.com/loot/morrowind.git";
  case loot::GameId::tes4:
    return "https://github.com/loot/oblivion.git";
  case loot::GameId::tes5:
    return "https://github.com/loot/skyrim.git";
  case loot::GameId::tes5se:
    return "https://github.com/loot/skyrimse.git";
  case loot::GameId::tes5vr:
    return "https://github.com/loot/skyrimvr.git";
  case loot::GameId::fo3:
    return "https://github.com/loot/fallout3.git";
  case loot::GameId::fonv:
    return "https://github.com/loot/falloutnv.git";
  case loot::GameId::fo4:
    return "https://github.com/loot/fallout4.git";
  case loot::GameId::fo4vr:
    return "https://github.com/loot/fallout4vr.git";
  default:
    throw std::runtime_error(
        "Unrecognised game type: " +
        std::to_string(static_cast<std::underlying_type_t<loot::GameId>>(GameId)));
  }
}

bool LOOTWorker::isLocalPath(const std::string& location, const std::string& filename)
{
  if (boost::starts_with(location, "http://") ||
      boost::starts_with(location, "https://")) {
    return false;
  }

  // Could be a local path. Only return true if it points to a non-bare
  // Git repository that currently has the given branch checked out and
  // the given filename exists in the repo root.
  auto locationPath = std::filesystem::path(location);

  auto filePath = locationPath / std::filesystem::path(filename);

  if (!std::filesystem::is_regular_file(filePath)) {
    return false;
  }

  auto headFilePath = locationPath / ".git" / "HEAD";

  return std::filesystem::is_regular_file(headFilePath);
}

bool LOOTWorker::isBranchCheckedOut(const std::filesystem::path& localGitRepo,
                                    const std::string& branch)
{
  auto headFilePath = localGitRepo / ".git" / "HEAD";

  std::ifstream in(headFilePath);
  if (!in.is_open()) {
    return false;
  }

  std::string line;
  std::getline(in, line);
  in.close();

  return line == "ref: refs/heads/" + branch;
}

std::optional<std::string> LOOTWorker::migrateMasterlistRepoSettings(std::string url,
                                                                     std::string branch)
{

  if (oldDefaultBranches.count(branch) == 1) {
    // Update to the latest masterlist branch.
    log(loot::LogLevel::info, "Updating masterlist repository branch from " + branch +
                                  " to " + loot::DEFAULT_MASTERLIST_BRANCH);
    branch = loot::DEFAULT_MASTERLIST_BRANCH;
  }

  auto filename = "masterlist.yaml";
  if (isLocalPath(url, filename)) {
    auto localRepoPath = std::filesystem::path(url);
    if (!isBranchCheckedOut(localRepoPath, branch)) {
      log(loot::LogLevel::warning,
          "The URL " + url +
              " is a local Git repository path but the configured branch " + branch +
              " is not checked out. LOOT will use the path as the masterlist "
              "source, but there may be unexpected differences in the loaded "
              "metadata if the " +
              branch +
              " branch is not manually checked out before the "
              "next time the masterlist is updated.");
    }

    return (localRepoPath / filename).string();
  }

  std::smatch regexMatches;
  std::regex_match(url, regexMatches, GITHUB_REPO_URL_REGEX);
  if (regexMatches.size() != 3) {
    log(loot::LogLevel::warning,
        "Cannot migrate masterlist repository settings as the URL does not "
        "point to a repository on GitHub.");
    return std::nullopt;
  }

  auto githubOwner = regexMatches.str(1);
  auto githubRepo  = regexMatches.str(2);

  return "https://raw.githubusercontent.com/" + githubOwner + "/" + githubRepo + "/" +
         branch + "/masterlist.yaml";
}

std::string LOOTWorker::migrateMasterlistSource(const std::string& source)
{
  static const std::vector<std::string> officialMasterlistRepos = {
      "morrowind",  "oblivion", "skyrim",    "skyrimse",
      "skyrimvr",   "fallout3", "falloutnv", "fallout4",
      "fallout4vr", "enderal",  "starfield", "oblivion-remastered"};

  // the repositories of the VR games are archived, LOOT now uses the masterlists of the
  // base games for them
  static const std::map<std::string, std::string> archivedRepos = {
      {"skyrimvr", "skyrimse"}, {"fallout4vr", "fallout4"}};

  for (const auto& repo : officialMasterlistRepos) {
    const auto archived = archivedRepos.find(repo);

    auto branches = oldDefaultBranches;
    if (archived != archivedRepos.end()) {
      // the current branch does not exist in these repositories
      branches.insert(loot::DEFAULT_MASTERLIST_BRANCH);
    }

    for (const auto& branch : branches) {
      const auto url = "https://raw.githubusercontent.com/loot/" + repo + "/" + branch +
                       "/masterlist.yaml";

      if (source == url) {
        const auto newSource = loot::GetDefaultMasterlistUrl(
            archived != archivedRepos.end() ? archived->second : repo);

        log(loot::LogLevel::info,
            "Migrating masterlist source from " + source + " to " + newSource);

        return newSource;
      }
    }
  }

  return source;
}

namespace
{

  struct WinHttpCloser
  {
    void operator()(HINTERNET h) const { WinHttpCloseHandle(h); }
  };

  using WinHttpHandle = std::unique_ptr<void, WinHttpCloser>;

  // the system message for the error, with its number
  std::string errorMessage(DWORD e)
  {
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                  FORMAT_MESSAGE_IGNORE_INSERTS;

    // WinHTTP errors are not in the system table
    HMODULE module = nullptr;
    if (e >= WINHTTP_ERROR_BASE && e <= WINHTTP_ERROR_LAST) {
      module = GetModuleHandleW(L"winhttp.dll");
      if (module) {
        flags |= FORMAT_MESSAGE_FROM_HMODULE;
      }
    }

    wchar_t* buffer = nullptr;
    const DWORD length =
        FormatMessageW(flags, module, e, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                       reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);

    std::wstring text;
    if (length > 0 && buffer) {
      text.assign(buffer, length);
    }
    if (buffer) {
      LocalFree(buffer);
    }

    while (!text.empty() && iswspace(text.back())) {
      text.pop_back();
    }

    std::string s = "error " + std::to_string(e);
    if (!text.empty()) {
      std::wstring_convert<std::codecvt_utf8_utf16<wchar_t>> converter;
      s += ", " + converter.to_bytes(text);
    }

    return s;
  }

  bool isWine()
  {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
  }

  // whether the masterlist can be used for sorting; older versions of lootcli could
  // replace it with an error page, and "404: Not Found" is valid YAML
  bool hasPluginMetadata(const fs::path& masterlist)
  {
    std::ifstream in(masterlist);
    std::string line;

    while (std::getline(in, line)) {
      if (line.starts_with("plugins:")) {
        return true;
      }
    }

    return false;
  }

  // downloads the url to the file, which is only replaced by a complete download;
  // returns why it failed, or an empty string
  std::string downloadFile(const std::wstring& url, const fs::path& file)
  {
    // with null pointers and these lengths, the components point into url
    URL_COMPONENTS components{};
    components.dwStructSize      = sizeof(components);
    components.dwHostNameLength  = static_cast<DWORD>(-1);
    components.dwUrlPathLength   = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &components)) {
      return "invalid URL, " + errorMessage(GetLastError());
    }

    const std::wstring host(components.lpszHostName, components.dwHostNameLength);
    std::wstring path(components.lpszUrlPath,
                      components.dwUrlPathLength + components.dwExtraInfoLength);

    // the extra info is the query and the fragment, which is not for the server
    path = path.substr(0, path.find(L'#'));

    // the automatic proxy uses the proxy settings of Windows; Wine ignores it and would
    // connect directly, its default proxy uses http_proxy
    const DWORD proxy = isWine() ? WINHTTP_ACCESS_TYPE_DEFAULT_PROXY
                                 : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    const WinHttpHandle session(WinHttpOpen(L"lootcli/" LOOTCLI_VERSION_STRING, proxy,
                                            WINHTTP_NO_PROXY_NAME,
                                            WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
      return "could not start WinHTTP, " + errorMessage(GetLastError());
    }

    // by default, an unreachable server blocks for about 20 seconds per address, and
    // GitHub has four; the receive timeout is for each read, so a slow download still
    // works
    if (!WinHttpSetTimeouts(session.get(), 10'000, 10'000, 10'000, 30'000)) {
      return "could not set the timeouts, " + errorMessage(GetLastError());
    }

    const WinHttpHandle connection(
        WinHttpConnect(session.get(), host.c_str(), components.nPort, 0));
    if (!connection) {
      return "could not connect, " + errorMessage(GetLastError());
    }

    const DWORD secure =
        components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    const WinHttpHandle request(
        WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure));
    if (!request) {
      return "could not create the request, " + errorMessage(GetLastError());
    }

    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
      return "the request failed, " + errorMessage(GetLastError());
    }

    DWORD status     = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(),
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                             WINHTTP_NO_HEADER_INDEX)) {
      return "could not read the response, " + errorMessage(GetLastError());
    }

    // an error page must not replace the file
    if (status != HTTP_STATUS_OK) {
      return "the server answered with HTTP status " + std::to_string(status);
    }

    // not every response has the length
    DWORD expected       = 0;
    DWORD expectedSize   = sizeof(expected);
    const bool hasLength = WinHttpQueryHeaders(
        request.get(), WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &expected, &expectedSize,
        WINHTTP_NO_HEADER_INDEX);

    // download next to the file first, so a failed download keeps the old one
    auto partial = file;
    partial += ".download";

    std::uint64_t total = 0;
    std::string error;

    {
      std::ofstream out(partial, std::ios::binary | std::ios::trunc);
      if (!out) {
        return "could not create " + partial.string();
      }

      std::vector<char> buffer(64 * 1024);
      for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(),
                             static_cast<DWORD>(buffer.size()), &read)) {
          error = "the download was interrupted, " + errorMessage(GetLastError());
          break;
        }

        if (read == 0) {
          break;
        }

        out.write(buffer.data(), read);
        if (!out) {
          error = "could not write to " + partial.string();
          break;
        }

        total += read;
      }

      out.close();
      if (error.empty() && !out) {
        error = "could not write to " + partial.string();
      }
    }

    // WinHTTP doesn't report an error when the server closes the connection too early
    if (error.empty() && hasLength && total != expected) {
      error = "the download was interrupted after " + std::to_string(total) + " of " +
              std::to_string(expected) + " bytes";
    }

    if (error.empty() && total == 0) {
      error = "the server sent an empty file";
    }

    if (error.empty() &&
        !MoveFileExW(partial.c_str(), file.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      error =
          "could not replace " + file.string() + ", " + errorMessage(GetLastError());
    }

    if (!error.empty()) {
      std::error_code ec;
      fs::remove(partial, ec);
    }

    return error;
  }

}  // namespace

std::string escape(const std::string& s)
{
  return boost::replace_all_copy(s, "\"", "\\\"");
}

int LOOTWorker::run()
{
  m_startTime = std::chrono::high_resolution_clock::now();

  {
    // Do some preliminary locale / UTF-8 support setup here, in case the settings file
    // reading requires it.
    // Boost.Locale initialisation: Specify location of language dictionaries.
    boost::locale::generator gen;
    gen.add_messages_path(l10nPath().string());
    gen.add_messages_domain("loot");

    // Boost.Locale initialisation: Generate and imbue locales.
    std::locale::global(gen("en.UTF-8"));
  }

  loot::SetLoggingCallback([&](loot::LogLevel level, std::string_view message) {
    log(level, message);
  });

  try {
    fs::path profile(m_PluginListPath);
    profile = profile.parent_path();

    m_GameSettings = loot::GameSettings(m_GameId, loot::ToString(m_GameId));

    fs::path settings = settingsPath();

    if (fs::exists(settings))
      getSettings(settings);

    m_GameSettings.SetGamePath(m_GamePath);

    std::unique_ptr<loot::GameInterface> gameHandle = CreateGameHandle(
        m_GameSettings.Type(), m_GameSettings.GamePath(), profile.string());

    if (!GetLOOTAppData().empty()) {
      // Make sure that the LOOT game path exists.
      auto lootGamePath = gamePath();
      if (!fs::is_directory(lootGamePath)) {
        if (fs::exists(lootGamePath)) {
          throw std::runtime_error(
              "Could not create LOOT folder for game, the path exists but is not "
              "a directory");
        }

        std::vector<fs::path> legacyGamePaths{GetLOOTAppData() /
                                              fs::path(m_GameSettings.FolderName())};

        if (m_GameSettings.Id() == loot::GameId::tes5se) {
          // LOOT v0.10.0 used SkyrimSE as its folder name for Skyrim SE, so
          // migrate from that if it's present.
          legacyGamePaths.insert(legacyGamePaths.begin(),
                                 GetLOOTAppData() / "SkyrimSE");
        }

        for (const auto& legacyGamePath : legacyGamePaths) {
          if (fs::is_directory(legacyGamePath)) {
            log(loot::LogLevel::info,
                "Found a folder for this game in the LOOT data folder, "
                "assuming "
                "that it's a legacy game folder and moving into the correct "
                "subdirectory...");

            fs::create_directories(lootGamePath.parent_path());
            fs::rename(legacyGamePath, lootGamePath);
            break;
          }
        }

        fs::create_directories(lootGamePath);
      }
    }

    if (m_Language != loot::MessageContent::DEFAULT_LANGUAGE) {
      log(loot::LogLevel::debug, "initialising language settings");
      log(loot::LogLevel::debug, "selected language: " + m_Language);

      // Boost.Locale initialisation: Generate and imbue locales.
      boost::locale::generator gen;
      std::locale::global(gen(m_Language + ".UTF-8"));
    }

    progress(Progress::CheckingMasterlistExistence);
    if (!fs::exists(masterlistPath())) {
      if (!m_UpdateMasterlist) {
        log(loot::LogLevel::error,
            "Masterlist not found at: " + masterlistPath().string());
        return 1;
      }
      fs::create_directories(masterlistPath().parent_path());
    }

    if (m_UpdateMasterlist) {
      progress(Progress::UpdatingMasterlist);
      std::wstring_convert<std::codecvt_utf8_utf16<wchar_t>> converter;
      std::wstring masterlistSource =
          converter.from_bytes(m_GameSettings.MasterlistSource());

      log(loot::LogLevel::info, "Downloading latest masterlist file from " +
                                    m_GameSettings.MasterlistSource() + " to " +
                                    masterlistPath().string());
      auto error = downloadFile(masterlistSource, masterlistPath());
      if (!error.empty()) {
        // GitHub is sometimes unavailable for a moment
        log(loot::LogLevel::info,
            "Could not download the masterlist, trying again: " + error);
        std::this_thread::sleep_for(std::chrono::seconds(3));
        error = downloadFile(masterlistSource, masterlistPath());
      }

      if (error.empty()) {
        m_MasterlistUpdated = true;
      } else {
        if (!hasPluginMetadata(masterlistPath())) {
          log(loot::LogLevel::error, "Error downloading masterlist: " + error);
          return 1;
        }

        log(loot::LogLevel::warning,
            "Could not update the masterlist, using the one downloaded before: " +
                error);
      }
    }

    progress(Progress::LoadingLists);

    gameHandle->GetDatabase().LoadMasterlist(masterlistPath().string());
    fs::path userlist = userlistPath();
    if (fs::exists(userlist))
      gameHandle->GetDatabase().LoadUserlist(userlist.string());

    progress(Progress::ReadingPlugins);
    gameHandle->LoadCurrentLoadOrderState();
    auto loadOrder = gameHandle->GetLoadOrder();
    std::vector<std::filesystem::path> pluginsList;
    for (auto plugin : gameHandle->GetLoadOrder()) {
      std::filesystem::path pluginPath(plugin);
      pluginsList.push_back(pluginPath);
    }
    gameHandle->LoadPlugins(pluginsList, false);

    progress(Progress::SortingPlugins);
    std::vector<std::string> sortedPlugins = gameHandle->SortPlugins(loadOrder);

    progress(Progress::WritingLoadorder);

    std::ofstream outf(m_SortedPluginListOutputPath);
    if (!outf) {
      log(loot::LogLevel::error,
          "failed to open " + m_SortedPluginListOutputPath + " to rewrite it");
      return 1;
    }
    outf << "# This file was automatically generated by Mod Organizer." << std::endl;
    for (const std::string& plugin : sortedPlugins) {
      outf << plugin << std::endl;
    }
    outf.close();

    progress(Progress::ParsingLootMessages);
    std::ofstream(m_ReportOutputPath) << createJsonReport(*gameHandle, sortedPlugins);
  } catch (std::system_error& e) {
    log(loot::LogLevel::error, e.what());
    return 1;
  } catch (const std::exception& e) {
    log(loot::LogLevel::error, e.what());
    return 1;
  }

  progress(Progress::Done);

  return 0;
}

void set(QJsonObject& o, const char* e, const QJsonValue& v)
{
  if (v.isObject() && v.toObject().isEmpty()) {
    return;
  }

  if (v.isArray() && v.toArray().isEmpty()) {
    return;
  }

  if (v.isString() && v.toString().isEmpty()) {
    return;
  }

  o[e] = v;
}

std::string
LOOTWorker::createJsonReport(loot::GameInterface& game,
                             const std::vector<std::string>& sortedPlugins) const
{
  QJsonObject root;

  set(root, "messages",
      createMessages(game.GetDatabase().GetGeneralMessages(true, true)));
  set(root, "plugins", createPlugins(game, sortedPlugins));

  const auto end = std::chrono::high_resolution_clock::now();

  set(root, "stats",
      QJsonObject{{"time", std::chrono::duration_cast<std::chrono::milliseconds>(
                               end - m_startTime)
                               .count()},
                  {"lootcliVersion", LOOTCLI_VERSION_STRING},
                  {"lootVersion", QString::fromStdString(loot::GetLiblootVersion())},
                  {"masterlistUpdated", m_MasterlistUpdated}});

  QJsonDocument doc(root);
  return doc.toJson(QJsonDocument::Indented).toStdString();
}

template <class Container>
QJsonArray createStringArray(const Container& c)
{
  QJsonArray array;

  for (auto&& e : c) {
    array.push_back(QString::fromStdString(e));
  }

  return array;
}

QJsonArray
LOOTWorker::createPlugins(loot::GameInterface& game,
                          const std::vector<std::string>& sortedPlugins) const
{
  QJsonArray plugins;

  for (auto&& pluginName : sortedPlugins) {

    auto plugin = game.GetPlugin(pluginName);

    QJsonObject o;
    o["name"] = QString::fromStdString(pluginName);

    if (auto metaData = game.GetDatabase().GetPluginMetadata(pluginName, true, true)) {
      set(o, "incompatibilities",
          createIncompatibilities(game, metaData->GetIncompatibilities()));
      set(o, "messages", createMessages(metaData->GetMessages()));
      set(o, "dirty", createDirty(metaData->GetDirtyInfo()));
      set(o, "clean", createClean(metaData->GetCleanInfo()));
    }

    set(o, "missingMasters", createMissingMasters(game, pluginName));

    if (plugin->LoadsArchive()) {
      o["loadsArchive"] = true;
    }

    if (plugin->IsMaster()) {
      o["isMaster"] = true;
    }

    if (plugin->IsLightPlugin()) {
      o["isLightMaster"] = true;
    }

    // don't add if the name is the only thing in there
    if (o.size() > 1) {
      plugins.push_back(o);
    }
  }

  return plugins;
}

QJsonValue LOOTWorker::createMessages(const std::vector<loot::Message>& list) const
{
  QJsonArray messages;

  for (loot::Message m : list) {
    auto simpleMessage = loot::SelectMessageContent(m.GetContent(), m_Language);
    if (simpleMessage.has_value()) {
      messages.push_back(QJsonObject{
          {"type", QString::fromStdString(toString(m.GetType()))},
          {"text", QString::fromStdString(simpleMessage.value().GetText())}});
    }
  }

  return messages;
}

QJsonValue
LOOTWorker::createDirty(const std::vector<loot::PluginCleaningData>& data) const
{
  QJsonArray array;

  for (const auto& d : data) {
    QJsonObject o{
        {"crc", static_cast<qint64>(d.GetCRC())},
        {"itm", static_cast<qint64>(d.GetITMCount())},
        {"deletedReferences", static_cast<qint64>(d.GetDeletedReferenceCount())},
        {"deletedNavmesh", static_cast<qint64>(d.GetDeletedNavmeshCount())},
    };

    set(o, "cleaningUtility", QString::fromStdString(d.GetCleaningUtility()));
    auto simpleMessage = loot::SelectMessageContent(
        loot::Message(loot::MessageType::say, d.GetDetail()).GetContent(), m_Language);
    if (simpleMessage.has_value()) {
      set(o, "info", QString::fromStdString(simpleMessage.value().GetText()));
    } else {
      set(o, "info", QString::fromStdString(""));
    }

    array.push_back(o);
  }

  return array;
}

QJsonValue
LOOTWorker::createClean(const std::vector<loot::PluginCleaningData>& data) const
{
  QJsonArray array;

  for (const auto& d : data) {
    QJsonObject o{
        {"crc", static_cast<qint64>(d.GetCRC())},
    };

    set(o, "cleaningUtility", QString::fromStdString(d.GetCleaningUtility()));
    auto simpleMessage = loot::SelectMessageContent(
        loot::Message(loot::MessageType::say, d.GetDetail()).GetContent(), m_Language);
    if (simpleMessage.has_value()) {
      set(o, "info", QString::fromStdString(simpleMessage.value().GetText()));
    } else {
      set(o, "info", QString::fromStdString(""));
    }

    array.push_back(o);
  }

  return array;
}

QJsonValue
LOOTWorker::createIncompatibilities(loot::GameInterface& game,
                                    const std::vector<loot::File>& data) const
{
  QJsonArray array;

  for (auto&& f : data) {
    const auto n = static_cast<std::string>(f.GetName());
    if (!game.GetPlugin(n)) {
      continue;
    }

    const auto name        = QString::fromStdString(n);
    const auto displayName = QString::fromStdString(f.GetDisplayName());

    QJsonObject o{{"name", name}};

    if (displayName != name) {
      set(o, "displayName", displayName);
    }

    array.push_back(std::move(o));
  }

  return array;
}

QJsonValue LOOTWorker::createMissingMasters(loot::GameInterface& game,
                                            const std::string& pluginName) const
{
  QJsonArray array;

  for (auto&& master : game.GetPlugin(pluginName)->GetMasters()) {
    if (!game.GetPlugin(master)) {
      array.push_back(QString::fromStdString(master));
    }
  }

  return array;
}

void LOOTWorker::progress(Progress p)
{
  std::cout << "[progress] " << static_cast<int>(p) << "\n";
  std::cout.flush();
}

void LOOTWorker::log(loot::LogLevel level, const std::string_view message) const
{
  if (level < m_LogLevel) {
    return;
  }

  const auto ll        = fromLootLogLevel(level);
  const auto levelName = logLevelToString(ll);

  // Mod Organizer reads the output line by line, each line needs the level
  std::size_t start = 0;
  while (start < message.size()) {
    auto end = message.find_first_of("\r\n", start);
    if (end == std::string_view::npos) {
      end = message.size();
    }

    if (end > start) {
      std::cout << "[" << levelName << "] " << message.substr(start, end - start)
                << "\n";
    }

    start = end + 1;
  }

  std::cout.flush();
}

loot::LogLevel toLootLogLevel(lootcli::LogLevels level)
{
  using L  = loot::LogLevel;
  using LC = lootcli::LogLevels;

  switch (level) {
  case LC::Trace:
    return L::trace;
  case LC::Debug:
    return L::debug;
  case LC::Info:
    return L::info;
  case LC::Warning:
    return L::warning;
  case LC::Error:
    return L::error;
  default:
    return L::info;
  }
}

lootcli::LogLevels fromLootLogLevel(loot::LogLevel level)
{
  using L  = loot::LogLevel;
  using LC = lootcli::LogLevels;

  switch (level) {
  case L::trace:
    return LC::Trace;

  case L::debug:
    return LC::Debug;

  case L::info:
    return LC::Info;

  case L::warning:
    return LC::Warning;

  case L::error:
    return LC::Error;

  default:
    return LC::Info;
  }
}

}  // namespace lootcli
