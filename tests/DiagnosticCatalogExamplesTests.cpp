#include <vix/cli/diagnostics/Catalog.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace d = vix::cli::diagnostics;

static std::string render(d::ColorMode color)
{
  std::ostringstream output;
  for (const auto &entry : d::catalog)
  {
    d::Diagnostic finding;
    finding.identity = entry.identity;
    finding.title = entry.description;
    finding.origin = "constructed semantic example";
    finding.basis = d::ClaimBasis::backend_reported;
    if (entry.code == "C0005") finding.severity = d::Severity::warning;
    if (entry.code == "C0002")
    {
      finding.title = "expected an expression\nbefore ';'";
      finding.primary = d::SourceLocation{"example.cpp", 12, 13, 14,
        d::ClaimBasis::backend_reported, "primary", "int value = ;", true,
        "an expression is required\nprovide the intended value"};
      finding.notes = {"the compiler reported this source range\nno source search was performed"};
      finding.helps = {"check the initializer\nchoose the value required by the program"};
    }
    if (entry.code == "R0001")
    {
      finding.primary = d::SourceLocation{"example.cpp", 5, std::nullopt,
        std::nullopt, d::ClaimBasis::backend_reported, "access", std::nullopt, false, {}};
      finding.related.push_back({d::SourceLocation{"example.cpp", 4, std::nullopt,
        std::nullopt, d::ClaimBasis::backend_reported, "deallocation", std::nullopt, false, {}},
        "deallocation"});
      finding.related.push_back({d::SourceLocation{"example.cpp", 3, std::nullopt,
        std::nullopt, d::ClaimBasis::backend_reported, "allocation", std::nullopt, false, {}},
        "allocation"});
    }
    if (entry.code == "R0002")
      finding.primary = d::SourceLocation{"example.cpp", 2, 59, std::nullopt,
        d::ClaimBasis::backend_reported, "access", std::nullopt, false, {}};
    if (entry.code == "R0003")
    {
      finding.primary = d::SourceLocation{"race.cpp", 9, std::nullopt,
        std::nullopt, d::ClaimBasis::backend_reported, "access", std::nullopt, false, {}};
      finding.related.push_back({d::SourceLocation{"race.cpp", 4, std::nullopt,
        std::nullopt, d::ClaimBasis::backend_reported, "conflicting access", std::nullopt, false, {}},
        "previous write"});
    }
    d::present_diagnostic(finding, entry.category, output, {color, false});
    output << '\n';
  }
  d::Diagnostic note;
  note.identity = "compiler.unrecognized";
  note.severity = d::Severity::note;
  note.title = "candidate declared here";
  note.primary = d::SourceLocation{"candidate.hpp", 4, std::nullopt,
    std::nullopt, d::ClaimBasis::backend_reported, "candidate", std::nullopt, false, {}};
  d::present_diagnostic(note, d::Category::compiler, output, {color, false});
  return output.str();
}

int main(int argc, char **argv)
{
  try
  {
    // The real renderer still honors NO_COLOR. Clear it only in this private
    // fixture process so the ANSI golden is reproducible in every CI shell.
#ifdef _WIN32
    if (_putenv_s("NO_COLOR", "") != 0) throw std::runtime_error("clear fixture NO_COLOR");
#else
    if (::unsetenv("NO_COLOR") != 0) throw std::runtime_error("clear fixture NO_COLOR");
#endif
    if (argc == 2)
    {
      const std::string mode(argv[1]);
      if (mode != "--dump-plain" && mode != "--dump-color") return 2;
      std::cout << render(mode == "--dump-color" ? d::ColorMode::always : d::ColorMode::never);
      return std::cout ? 0 : 1;
    }
    for (const auto color : {d::ColorMode::never, d::ColorMode::always})
    {
      const auto path = std::filesystem::path(__FILE__).parent_path() / "golden" /
        (color == d::ColorMode::always ? "diagnostic-catalog.ansi.txt" : "diagnostic-catalog.plain.txt");
      std::ifstream input(path, std::ios::binary);
      if (!input) throw std::runtime_error("missing catalog golden: " + path.string());
      const std::string expected((std::istreambuf_iterator<char>(input)), {});
      if (render(color) != expected) throw std::runtime_error("catalog golden mismatch: " + path.string());
    }
  }
  catch (const std::exception &error)
  {
    std::cerr << "DiagnosticCatalogExamplesTests: " << error.what() << '\n';
    return 1;
  }
}
