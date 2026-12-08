#include <vix/cli/commands/fmt/Formatting.hpp>
#include <iostream>
#include <stdexcept>

namespace f = vix::cli::formatting;
int main()
{
  try
  {
    const std::string prefix =
        "<?xml version='1.0'?>\n<replacements xml:space='preserve' incomplete_format='false'>\n";
    const std::string suffix = "</replacements>\n";
    const auto valid =
        prefix + "<replacement offset='1' length='1'>&lt;&amp;&#13;&#10;&#x3bb;</replacement>" +
        suffix;
    if (f::replacements(valid, "abc") != "a<&\r\n\xce\xbb"
                                         "c")
      throw std::runtime_error("replacement/entity decoding");
    if (f::documents(valid + valid).size() != 2)
      throw std::runtime_error("batch attribution");
    if (f::replacements(prefix + suffix, "unchanged") != "unchanged")
      throw std::runtime_error("empty replacements");
    for (const auto &bad :
         {prefix +
              "<replacement offset='99999999999999999999999999999' length='0'>x</replacement>" +
              suffix,
          prefix + "<replacement offset='2' length='9'>x</replacement>" + suffix,
          prefix + "<replacement offset='-1' length='0'>x</replacement>" + suffix,
          prefix + "<replacement offset='1' length='1'>&unknown;</replacement>" + suffix,
          prefix + "<replacement offset='1' length='1'>&#0;</replacement>" + suffix,
          prefix + "<replacement offset='1' length='1'>&#xD800;</replacement>" + suffix,
          prefix +
              "<replacement offset='2' length='0'>x</replacement><replacement offset='1' "
              "length='0'>x</replacement>" +
              suffix,
          prefix + "<replacement offset='0' length='0'>&#1;</replacement>" + suffix,
          prefix + "<replacement offset='0' length='0'>\x01</replacement>" + suffix,
          prefix + "<unexpected/>" + suffix, prefix + suffix + "trailing",
          std::string("<?xml version='1.0'?><replacements xml:space='preserve' "
                      "incomplete_format='true'></replacements>")})
    {
      bool rejected = false;
      try
      {
        (void)f::replacements(bad, "abc");
      }
      catch (const std::exception &)
      {
        rejected = true;
      }
      if (!rejected)
        throw std::runtime_error("malformed replacement accepted");
    }
    bool rejected = false;
    try
    {
      (void)f::documents(std::string(f::xmlLimit + 1, 'x'));
    }
    catch (const std::exception &)
    {
      rejected = true;
    }
    if (!rejected)
      throw std::runtime_error("XML budget");
    std::cout << "Format replacement checks passed\n";
    return 0;
  }
  catch (const std::exception &error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
