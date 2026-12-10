#include <vix/cli/diagnostics/SanitizerDiagnostic.hpp>
#include <charconv>
#include <regex>
#include <string_view>

namespace vix::cli::diagnostics
{
  namespace
  {
    std::optional<SourceLocation> location(std::string_view line)
    {
      // Report coordinates only. No source search, invented column, or reopening
      // source that may have changed since the instrumented executable was built.
      static const std::regex prefix(R"(^(.+?):([0-9]+)(?::([0-9]+))?: runtime error:)");
      static const std::regex absolute(R"((?:^|[ \t])((?:[A-Za-z]:)?[/\\][^\r\n]*?):([0-9]+)(?::([0-9]+))?)");
      static const std::regex relative(R"(([^\s():]+):([0-9]+)(?::([0-9]+))?)");
      std::match_results<std::string_view::const_iterator> match;
      if (!std::regex_search(line.begin(), line.end(), match, prefix) &&
          !std::regex_search(line.begin(), line.end(), match, absolute) &&
          !std::regex_search(line.begin(), line.end(), match, relative)) return {};
      SourceLocation result;
      result.file = match[1].str();
      auto number = [&](std::size_t index) -> std::optional<std::size_t> {
        const auto text = match[index].str();
        std::size_t value = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value == 0)
          return {};
        return value;
      };
      result.line = number(2);
      if (!result.line) return {};
      if (match[3].matched) result.column = number(3);
      return result;
    }
  }

  DiagnosticBatch sanitizer_diagnostics(const ReportInspection &report, SanitizerKind kind)
  {
    DiagnosticBatch batch;
    if (report.status != ReportStatus::corroborated) return batch;
    batch.complete = report.complete;
    const std::string_view evidence(report.evidence);
    for (std::size_t index = 0; index < report.findings.size(); ++index)
    {
      const auto span = report.findings[index];
      if (span.offset > evidence.size() || span.length > evidence.size() - span.offset)
      { batch.complete = false; break; }
      const auto previousNewline = evidence.rfind('\n', span.offset);
      const auto begin = previousNewline == std::string_view::npos ? 0 : previousNewline + 1;
      auto end = evidence.size();
      if (index + 1 < report.findings.size())
      {
        const auto next = report.findings[index + 1].offset;
        if (next > evidence.size()) { batch.complete = false; break; }
        const auto newline = evidence.rfind('\n', next);
        end = newline == std::string_view::npos ? next : newline + 1;
      }
      if (end < begin) { batch.complete = false; break; }
      const auto title = evidence.substr(span.offset, span.length);
      if (title.size() > 4096) { batch.complete = false; continue; }
      Diagnostic diagnostic;
      diagnostic.identity = "runtime.unrecognized";
      diagnostic.basis = ClaimBasis::backend_reported;
      diagnostic.origin = kind == SanitizerKind::address ? "AddressSanitizer" :
        kind == SanitizerKind::thread ? "ThreadSanitizer" : "UndefinedBehaviorSanitizer";
      diagnostic.title = title;
      if (kind == SanitizerKind::address && title.find("heap-use-after-free") != title.npos)
      {
        diagnostic.identity = "runtime.address_use_after_free";
        diagnostic.title = "use of freed heap memory";
        diagnostic.helps = {"check dangling pointers and ownership",
          "prefer smart pointers and avoid storing raw pointers/views into freed storage"};
      }
      else if (kind == SanitizerKind::undefined && title.find(": signed integer overflow") != title.npos)
      {
        diagnostic.identity = "runtime.undefined_signed_overflow";
        diagnostic.title = "signed integer overflow";
        diagnostic.helps = {"use wider integer types or check bounds before arithmetic"};
        diagnostic.notes = {"signed overflow is undefined behavior"};
      }
      else if (kind == SanitizerKind::undefined &&
               (title.find("load of null pointer") != title.npos ||
                title.find("store to null pointer") != title.npos ||
                title.find("member access within null pointer") != title.npos))
      {
        diagnostic.identity = "runtime.null_pointer_access";
        diagnostic.title = "null pointer access";
      }
      else if (kind == SanitizerKind::address &&
               title.find("heap-buffer-overflow") != title.npos)
      {
        diagnostic.identity = "runtime.heap_buffer_overflow";
        diagnostic.title = "heap buffer overflow";
      }
      else if (kind == SanitizerKind::undefined &&
               title.find(": division by zero") != title.npos)
      {
        diagnostic.identity = "runtime.division_by_zero";
        diagnostic.title = "division by zero";
      }
      else if (kind == SanitizerKind::thread && title.find("data race") != title.npos)
        {
        diagnostic.identity = "runtime.thread_data_race";
        diagnostic.title = "data race";
      }
      else if (kind == SanitizerKind::thread &&
               title.find("unlock of an unlocked mutex (or by a wrong thread)") != title.npos)
      {
        diagnostic.identity = "runtime.mutex_unlock_without_ownership";
        diagnostic.title = "mutex unlock without established ownership";
      }
      else if (kind == SanitizerKind::thread &&
               title.find("lock-order-inversion (potential deadlock)") != title.npos)
      {
        diagnostic.identity = "runtime.lock_order_inversion";
        diagnostic.title = "lock-order inversion";
      }
      std::string role = "access";
      std::size_t lockOrderSection = 0;
      bool roleHasLocation = false;
      SourceLocation *selected = nullptr;
      const auto runtimeFrame = [](const SourceLocation &source) {
        return source.file.find("libsanitizer/") != std::string::npos ||
          source.file.find("compiler-rt/") != std::string::npos ||
          source.file.find("/usr/include/") != std::string::npos;
      };
      for (std::size_t cursor = begin; cursor < end;)
      {
        auto newline = evidence.find('\n', cursor);
        if (newline == evidence.npos || newline > end) newline = end;
        const auto line = evidence.substr(cursor, newline - cursor);
        cursor = newline + 1;
        if (line.size() > 4096) { batch.complete = false; continue; }
        std::string nextRole = role;
        if (line.find("freed by thread") != line.npos) nextRole = "deallocation";
        else if (line.find("previously allocated") != line.npos) nextRole = "allocation";
        else if (line.find("Previous write") != line.npos || line.find("Previous read") != line.npos)
          nextRole = "conflicting access";
        else if (line.find("created by") != line.npos) nextRole = "thread creation";
        else if (line.find("Location is") != line.npos) nextRole = "object location";
        else if (line.find("acquired here while holding mutex") != line.npos)
        {
          ++lockOrderSection;
          nextRole = lockOrderSection == 1 ? "lock order A" : "lock order B";
        }
        else if (line.find("SUMMARY:") != line.npos) continue;
        if (nextRole != role) { role = std::move(nextRole); roleHasLocation = false; selected = nullptr; }
        // Preserve the first reported source position in each semantic section;
        // deep library stacks cannot consume the budget before the free/access.
        if (roleHasLocation && selected && !runtimeFrame(*selected)) continue;
        auto source = location(line);
        if (!source) continue;
        source->role = role;
        if (roleHasLocation && selected)
        {
          if (!runtimeFrame(*source)) *selected = std::move(*source);
          continue;
        }
        roleHasLocation = true;
        if (!diagnostic.primary)
        { diagnostic.primary = std::move(source); selected = &*diagnostic.primary; }
        else if (diagnostic.related.size() < 16)
        { diagnostic.related.push_back({std::move(*source), role}); selected = &diagnostic.related.back().location; }
        else batch.complete = false;
      }
      diagnostic.evidence.push_back({diagnostic.origin + " invocation report", begin, end - begin, report.complete});
      if (!batch.add(std::move(diagnostic))) batch.complete = false;
    }
    return batch;
  }
}
