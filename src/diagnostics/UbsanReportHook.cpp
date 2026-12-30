#if defined(__linux__)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

extern "C" void __ubsan_get_current_report_data(const char **, const char **,
    const char **, unsigned *, unsigned *, char **) __attribute__((weak));

namespace
{
  char reportPrefix[4096]{};

  __attribute__((constructor)) void capture_report_destination()
  {
    // Vix adds these variables only for this invocation. Do not expose the
    // preload request to the user's program or programs it may launch.
    const char *value = std::getenv("VIX_UBSAN_REPORT_PREFIX");
    if (!value) return;
    const auto size = std::strlen(value);
    if (size > 0 && size < sizeof(reportPrefix))
      std::memcpy(reportPrefix, value, size + 1);
    ::unsetenv("VIX_UBSAN_REPORT_PREFIX");
    ::unsetenv("LD_PRELOAD");
  }
}

// GCC's combined ASan/UBSan runtime does not honor UBSAN_OPTIONS=log_path.
// Capture the runtime callback in the invocation's private report directory.
extern "C" void __ubsan_on_report()
{
  // Keep this preloadable callback independent of the CLI and its libraries.
  if (!reportPrefix[0] || !__ubsan_get_current_report_data) return;
  const char *kind = nullptr, *message = nullptr, *file = nullptr;
  unsigned line = 0, column = 0;
  char *address = nullptr;
  __ubsan_get_current_report_data(&kind, &message, &file, &line, &column, &address);
  if (!kind || !message || !file || !line) return;
  char path[4096];
  const int pathLength = std::snprintf(path, sizeof(path), "%s.%ld",
      reportPrefix, static_cast<long>(::getpid()));
  if (pathLength < 0 || static_cast<std::size_t>(pathLength) >= sizeof(path)) return;
  const int descriptor = ::open(path, O_WRONLY | O_APPEND | O_CREAT |
      O_CLOEXEC | O_NOFOLLOW, 0600);
  if (descriptor < 0) return;
  // A single bounded write keeps each callback record intact for concurrent
  // reporter threads. The original runtime report remains available on stderr.
  char record[4096];
  const int length = std::snprintf(record, sizeof(record),
      "%.*s:%u:%u: runtime error: %.*s\n",
      1024, file, line, column, 2048, message);
  if (length > 0 && static_cast<std::size_t>(length) < sizeof(record))
  {
    const char *marker = std::strstr(record, "runtime error: ");
    if (marker)
    {
      const auto offset = static_cast<std::size_t>(marker - record);
      char &first = record[offset + sizeof("runtime error: ") - 1];
      if (first >= 'A' && first <= 'Z') first = static_cast<char>(first - 'A' + 'a');
    }
    for (int i = 0; i < length - 1; ++i)
      if (record[i] == '\n' || record[i] == '\r') record[i] = ' ';
    std::size_t remaining = static_cast<std::size_t>(length);
    const char *cursor = record;
    while (remaining)
    {
      const auto written = ::write(descriptor, cursor, remaining);
      if (written <= 0) break;
      cursor += written;
      remaining -= static_cast<std::size_t>(written);
    }
  }
  ::close(descriptor);
}
#endif
