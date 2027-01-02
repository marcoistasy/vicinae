#include "program-db/program-db.hpp"
#include "fuzzy/fuzzy-searchable.hpp"
#include "vicinae.hpp"
#include <algorithm>
#include <filesystem>
#include <qnamespace.h>
#include <QtConcurrent/QtConcurrent>
#include <ranges>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#include <array>
#include <cwchar>
#include <memory>
#include <span>
#else
#include "xdgpp/desktop-entry/exec.hpp"
#endif

namespace fs = std::filesystem;

namespace {

#ifdef Q_OS_WIN
// Subset of PATHEXT that CreateProcess can start: .vbs, .msc and the like need a shell association.
constexpr auto EXECUTABLE_EXTENSIONS = std::to_array<const wchar_t *>({L".com", L".exe", L".bat", L".cmd"});

bool isProgram(const fs::path &path) {
  const auto extension = path.extension();
  const auto matches = [&](const wchar_t *ext) { return _wcsicmp(extension.c_str(), ext) == 0; };
  if (std::ranges::none_of(EXECUTABLE_EXTENSIONS, matches)) return false;

  // Does not follow reparse points, so App Execution Aliases (winget, wt...) are found.
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}
#else
bool isProgram(const fs::path &path) {
  std::error_code ec;
  return fs::is_regular_file(path, ec);
}
#endif

std::optional<fs::path> resolveProgram(const fs::path &path) {
  if (isProgram(path)) return path;

#ifdef Q_OS_WIN
  for (const auto *ext : EXECUTABLE_EXTENSIONS) {
    auto candidate = path;
    candidate += ext;
    if (isProgram(candidate)) return candidate;
  }
#endif

  return std::nullopt;
}

} // namespace

ProgramDb::ProgramDb() {
  connect(m_watcher, &Watcher::finished, this, [this]() {
    if (m_watcher->isCanceled()) { return; }

    m_progs = m_watcher->result();
    emit backgroundScanFinished();
  });
}

std::optional<fs::path> ProgramDb::programPath(std::string_view name) {
  if (auto program = resolveProgram(name)) return program;

  for (const auto &path : Omnicast::systemPaths()) {
    if (auto program = resolveProgram(path / name)) return program;
  }

  return std::nullopt;
}

std::vector<std::string> ProgramDb::parseCommandLine(std::string_view commandLine) {
#ifdef Q_OS_WIN
  const auto wide = QString::fromUtf8(commandLine).trimmed().toStdWString();
  // CommandLineToArgvW returns the path of the current executable for an empty string.
  if (wide.empty()) return {};

  const auto free = [](LPWSTR *argv) { LocalFree(argv); };
  int argc = 0;
  const std::unique_ptr<LPWSTR[], decltype(free)> argv(CommandLineToArgvW(wide.c_str(), &argc), free);
  if (!argv) return {};

  std::vector<std::string> args;
  args.reserve(argc);
  for (const auto *arg : std::span(argv.get(), argc)) {
    args.emplace_back(QString::fromWCharArray(arg).toStdString());
  }
  return args;
#else
  return xdgpp::ExecParser("").parse(commandLine);
#endif
}

std::vector<Scored<fs::path>> ProgramDb::search(std::string_view query, int limit) const {
  std::vector<Scored<fs::path>> filtered;

  filtered.reserve(m_progs.size());

  fuzzy::Query const fuzzyQuery{query};
  for (const auto &prog : m_progs) {
    auto const m = fuzzy::scoreWeighted({{prog.string(), 1.0}}, fuzzyQuery);
    if (m.accepted() || query.empty()) { filtered.push_back({prog, m.score}); }
  }

  std::ranges::stable_sort(filtered, std::greater{});

  return filtered;
}

void ProgramDb::scanSync() { m_progs = scan(); }

void ProgramDb::backgroundScan() { m_watcher->setFuture(QtConcurrent::run(&ProgramDb::scan)); }

const std::vector<std::filesystem::path> &ProgramDb::programs() const { return m_progs; }

std::vector<fs::path> ProgramDb::scan() {
  std::vector<fs::path> results;

  results.reserve(1000);

  for (const auto &path : Omnicast::systemPaths()) {
    std::error_code ec;

    for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
      if (isProgram(it->path())) results.emplace_back(it->path());
    }
  }

  return results;
}
