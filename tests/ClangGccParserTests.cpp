#include <vix/cli/errors/ClangGccParser.hpp>

#include <iostream>
#include <stdexcept>
#include <string>

int main()
{
  try
  {
    const std::string withRange =
        "/tmp/example.cpp:12:9: error: invalid expression\n"
        "   12 |   bad_call()\n"
        "      |   ^~~~~~~~\n";
    const auto ranged = vix::cli::errors::ClangGccParser::parse(withRange);
    if (ranged.size() != 1 || ranged[0].column != 9 || ranged[0].endColumn != 16)
      throw std::runtime_error("compiler underline range was not preserved");

    const std::string singleColumn =
        "/tmp/example.cpp:7:4: error: invalid expression\n";
    const auto fallback = vix::cli::errors::ClangGccParser::parse(singleColumn);
    if (fallback.size() != 1 || fallback[0].column != 4 || fallback[0].endColumn != 0)
      throw std::runtime_error("single-column diagnostic gained an invented range");

    const std::string templateLog =
        "/tmp/first.cpp: In instantiation of 'struct ValueReader<int>':\n"
        "/tmp/first.cpp:11:19:   required from here\n"
        "/tmp/first.cpp:6:9: error: 'int' is not a class, struct, or union type\n"
        "/tmp/first.cpp:12:9: error: 'value' was not declared in this scope\n";
    vix::cli::errors::BoundedParseLimits limits;
    limits.includeRelatedNotes = true;
    const auto templateResult =
        vix::cli::errors::ClangGccParser::parse_bounded(templateLog, limits);
    if (!templateResult.complete || templateResult.errors.size() != 2)
      throw std::runtime_error("independent GCC template errors were lost");
    const auto &primary = templateResult.errors[0];
    if (primary.relatedNotes.size() != 2 ||
        primary.relatedNotes[0].message.find("In instantiation of") != 0 ||
        primary.relatedNotes[1].file != "/tmp/first.cpp" ||
        primary.relatedNotes[1].line != 11 ||
        primary.relatedNotes[1].column != 19 ||
        primary.relatedNotes[1].message != "required from here")
      throw std::runtime_error("GCC supplied template context was not retained");
    if (!templateResult.errors[1].relatedNotes.empty())
      throw std::runtime_error("template context leaked into an independent error");

    limits.relatedNotes = 1;
    const auto truncated =
        vix::cli::errors::ClangGccParser::parse_bounded(templateLog, limits);
    if (truncated.complete || truncated.errors.size() != 2 ||
        truncated.errors[0].relatedNotes.size() != 1)
      throw std::runtime_error("bounded template context truncation was not reported");

    const std::string systemHeaderLog =
        "/tmp/user.cpp:9:5: required from here\n"
        "/usr/include/c++/13/vector:123:7: error: invalid type\n";
    limits.relatedNotes = 16;
    const auto reanchored =
        vix::cli::errors::ClangGccParser::parse_bounded(systemHeaderLog, limits);
    if (!reanchored.complete || reanchored.errors.size() != 1 ||
        reanchored.errors[0].file != "/tmp/user.cpp" ||
        reanchored.errors[0].line != 9 ||
        reanchored.errors[0].relatedNotes.size() != 2 ||
        reanchored.errors[0].relatedNotes[0].file != "/usr/include/c++/13/vector" ||
        reanchored.errors[0].relatedNotes[0].line != 123)
      throw std::runtime_error("system header re-anchoring lost the compiler's error site");

    const std::string msvcLog =
        "C:\\project with spaces\\main.cpp(7,11): error C2065: 'missing': undeclared identifier\n"
        "C:\\project with spaces\\main.cpp(8): error C2143: syntax error: missing ';' before '}'\n"
        "C:\\project with spaces\\header.hpp(3): fatal error C1083: Cannot open include file: 'absent.hpp': No such file or directory\n";
    const auto msvc = vix::cli::errors::ClangGccParser::parse_bounded(msvcLog);
    if (!msvc.complete || msvc.errors.size() != 3 ||
        msvc.errors[0].file != "C:\\project with spaces\\main.cpp" ||
        msvc.errors[0].line != 7 || msvc.errors[0].column != 11 ||
        msvc.errors[0].endColumn != 0 ||
        msvc.errors[0].message.find("C2065:") != 0 ||
        msvc.errors[1].column != 0 ||
        msvc.errors[2].severity != "fatal error")
      throw std::runtime_error("MSVC source location or diagnostic identity was lost");
  }
  catch (const std::exception &error)
  {
    std::cerr << "ClangGccParserTests: " << error.what() << "\n";
    return 1;
  }
}
