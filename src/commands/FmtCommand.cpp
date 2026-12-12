#include <vix/cli/commands/FmtCommand.hpp>
#include <vix/cli/commands/fmt/Formatting.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/cli/Style.hpp>
#include <vix/engine/Process.hpp>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace vix::commands::FmtCommand
{
  namespace
  {
    namespace f = vix::cli::formatting;
    namespace d = vix::cli::diagnostics;
    struct Options
    {
      f::fs::path base{"."}, operand;
      bool check{false}, verbose{false}, quiet{false}, showHelp{false};
    };
    void diagnostic(const std::string &title, const std::string &detail,
                    d::Category category = d::Category::toolchain)
    {
      d::Diagnostic finding;
      finding.title = title.substr(0, 4096);
      if (!detail.empty())
        finding.notes.push_back(detail.substr(0, 4096));
      d::present_diagnostic(finding, category, std::cerr);
    }
    std::string label(const f::fs::path &path)
    {
      // Progress is not a diagnostic; make untrusted path controls visible.
      std::ostringstream out;
      out << '"';
      for (const char character : path.string())
      {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 32 || byte == 127)
          out << "\\x" << std::hex << std::setw(2) << std::setfill('0')
              << static_cast<unsigned>(byte);
        else if (byte == '"' || byte == '\\')
          out << '\\' << static_cast<char>(byte);
        else
          out << static_cast<char>(byte);
      }
      return out.str() + '"';
    }
    Options parse(const std::vector<std::string> &args)
    {
      Options options;
      bool directory = false;
      for (std::size_t i = 0; i < args.size(); ++i)
      {
        const auto &arg = args[i];
        if (arg == "--help" || arg == "-h")
          options.showHelp = true;
        else if (arg == "--check")
          options.check = true;
        else if (arg == "--verbose")
          options.verbose = true;
        else if (arg == "--quiet" || arg == "-q")
          options.quiet = true;
        else if (arg == "--dir" || arg == "-d")
        {
          if (directory || i + 1 == args.size() || args[i + 1].empty() ||
              args[i + 1].starts_with('-'))
            throw std::runtime_error("--dir requires one directory value");
          directory = true;
          options.base = args[++i];
        }
        else if (arg.starts_with("--dir="))
        {
          if (directory || arg.size() == 6)
            throw std::runtime_error("--dir requires one directory value");
          directory = true;
          options.base = arg.substr(6);
        }
        else if (arg.empty() || arg.starts_with('-'))
          throw std::runtime_error("Unknown formatting option: " + arg);
        else if (!options.operand.empty())
          throw std::runtime_error("fmt accepts one optional file or directory");
        else
          options.operand = arg;
      }
      if (options.quiet && options.verbose)
        throw std::runtime_error("--quiet and --verbose cannot be combined");
      return options;
    }
    std::string backend(std::vector<std::string> args)
    {
      namespace process = vix::engine::process;
      args.insert(args.begin(), "clang-format");
      process::Command command;
      command.argv = std::move(args);
      command.mergeStdErr = false;
      struct Capture
      {
        std::string out, err;
        std::atomic<bool> stop{false};
        std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
      } capture;
      process::ObservationOptions options;
      options.retainedBytes = 0;
      options.stopRequested = &capture.stop;
#ifndef _WIN32
      options.ownProcessGroup = true;
#endif
      options.stopContext = &capture;
      options.pollStop = [](void *context) noexcept
      {
        return std::chrono::steady_clock::now() - static_cast<Capture *>(context)->start >
               std::chrono::seconds(15);
      };
      options.sink = {
          &capture, [](void *context, process::OutputStream stream, std::string_view bytes) noexcept
          {
            auto &state = *static_cast<Capture *>(context);
            const bool out = stream == process::OutputStream::stdout_stream;
            auto &target = out ? state.out : state.err;
            const std::size_t limit = out ? f::xmlLimit : 64 * 1024;
            if (bytes.size() > limit - target.size())
            {
              state.stop.store(true);
              return false;
            }
            try
            {
              target.append(bytes);
              return true;
            }
            catch (...)
            {
              state.stop.store(true);
              return false;
            }
          }};
      const auto result = process::observe(command, options);
      if (result.exitCode != 0 || !result.started || !result.captureComplete || result.sinkClosed)
        throw std::runtime_error("clang-format failed or exceeded execution/capture limits. " +
                                 result.errorMessage + "\n" + capture.err);
      return capture.out;
    }
    struct Counts
    {
      std::size_t formatted{}, unchanged{}, required{}, failed{};
    };
    void classify(const f::fs::path &file, const f::Snapshot &before, std::string_view xml,
                  const Options &options, Counts &counts)
    {
      const auto output = f::replacements(xml, before.bytes);
      f::verify(file, before);
      std::string outcome;
      if (output == before.bytes)
      {
        ++counts.unchanged;
        outcome = "Unchanged";
      }
      else if (options.check)
      {
        ++counts.required;
        outcome = "Requires formatting";
      }
      else
      {
        f::commit(file, before, output);
        ++counts.formatted;
        outcome = "Formatted";
      }
      if (options.verbose || (options.check && outcome == "Requires formatting" && !options.quiet))
        vix::cli::style::info(outcome + ": " + label(file));
    }
    void individual(const f::fs::path &file, const Options &options, Counts &counts)
    {
      try
      {
        const auto before = f::snapshot(file);
        const auto xml = backend(
            {"--Werror", "--output-replacements-xml", "--style=" + f::style(file), file.string()});
        const auto documents = f::documents(xml);
        if (documents.size() != 1)
          throw std::runtime_error("Missing or ambiguous formatter result");
        classify(file, before, documents.front(), options, counts);
      }
      catch (const std::exception &error)
      {
        ++counts.failed;
        diagnostic("Unable to format " + file.string(), error.what());
      }
    }
  } // namespace
  int run(const std::vector<std::string> &args)
  {
    if (args.size() == 1 && (args.front() == "--help" || args.front() == "-h"))
      return help();
    Options options;
    try
    {
      options = parse(args);
    }
    catch (const std::exception &error)
    {
      diagnostic("Invalid formatting arguments", error.what(), d::Category::arguments);
      return 2;
    }
    if (options.showHelp)
      return help();
    try
    {
      f::no_links(options.base);
      options.base = f::fs::absolute(options.base).lexically_normal();
      const auto files = f::select(options.base, options.operand);
      if (files.empty())
      {
        if (!options.quiet)
          vix::cli::style::info("0 formatted, 0 unchanged, 0 require formatting, 0 failed");
        return 0;
      }
      const auto version = backend({"--version"});
      const auto marker = version.find("clang-format version 18.");
      if (marker == version.npos)
        throw std::runtime_error(
            "fmt requires clang-format 18.x; install a supported backend explicitly");
      if (options.verbose)
        vix::cli::style::info("Using " + version.substr(0, version.find('\n')));
      Counts counts;
      for (std::size_t i = 0; i < files.size();)
      {
        const auto end = options.check ? std::min(files.size(), i + 16) : i + 1;
        bool batched = false;
        Counts pending;
        std::vector<std::string> messages;
        if (end - i > 1)
        {
          try
          {
            const auto policy = f::style(files[i]);
            std::vector<f::Snapshot> before;
            std::vector<std::string> command{"--Werror", "--output-replacements-xml",
                                             "--style=" + policy};
            std::size_t pathBytes = 0;
            for (auto n = i; n < end; ++n)
            {
              if (f::style(files[n]) != policy || (pathBytes += files[n].string().size()) > 8192)
                throw std::runtime_error("Batch policy differs");
              before.push_back(f::snapshot(files[n]));
              command.push_back(files[n].string());
            }
            const auto xml = backend(std::move(command));
            const auto docs = f::documents(xml);
            if (docs.size() != before.size())
              throw std::runtime_error("Incomplete batch");
            // Validate the whole batch before recording any outcomes; fallback cannot double-count.
            for (auto n = i; n < end; ++n)
            {
              (void)f::replacements(docs[n - i], before[n - i].bytes);
              f::verify(files[n], before[n - i]);
            }
            auto silent = options;
            silent.quiet = true;
            silent.verbose = false;
            for (auto n = i; n < end; ++n)
            {
              const auto required = pending.required;
              classify(files[n], before[n - i], docs[n - i], silent, pending);
              if (options.verbose || (!options.quiet && pending.required != required))
                messages.push_back(std::string(pending.required != required
                                                   ? "Requires formatting: "
                                                   : "Unchanged: ") +
                                   label(files[n]));
            }
            batched = true;
          }
          catch (const std::exception &)
          { /* Per-file attribution is authoritative on ambiguous batches. */
          }
        }
        if (batched)
        {
          counts.required += pending.required;
          counts.unchanged += pending.unchanged;
          for (const auto &message : messages)
            vix::cli::style::info(message);
        }
        if (!batched)
          for (auto n = i; n < end; ++n)
            individual(files[n], options, counts);
        i = end;
      }
      if (!options.quiet)
        vix::cli::style::info(std::to_string(counts.formatted) + " formatted, " +
                              std::to_string(counts.unchanged) + " unchanged, " +
                              std::to_string(counts.required) + " require formatting, " +
                              std::to_string(counts.failed) + " failed");
      return counts.failed ? 2 : counts.required ? 1 : 0;
    }
    catch (const std::exception &error)
    {
      diagnostic("Formatting unavailable", error.what());
      return 2;
    }
  }
  int help()
  {
    std::cout
        << "Usage:\n  vix fmt [file|directory] [options]\n\n"
           "Format owned C++ sources, or select a file or directory explicitly.\n"
           "Uses clang-format 18.x without changing include order or project configuration.\n\n"
           "Options:\n  -d, --dir <path>  Resolve the project and relative selection here\n"
           "  --check           Report formatting differences without writing\n"
           "  --verbose         Show backend version and each file result\n"
           "  -q, --quiet       Hide progress and summaries, not failures\n"
           "  -h, --help        Show this help\n\n"
           "Examples:\n  vix fmt\n  vix fmt main.cpp\n  vix fmt src/ --check\n"
           "\nExit status: 0 success, 1 check differences, 2 operational or partial failure.\n";
    return 0;
  }
} // namespace vix::commands::FmtCommand
