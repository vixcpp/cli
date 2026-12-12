#include <vix/cli/commands/fmt/Formatting.hpp>
#include <charconv>
#include <stdexcept>

namespace vix::cli::formatting
{
  namespace
  {
    void require(bool condition, const char *message)
    {
      if (!condition)
        throw std::runtime_error(message);
    }
    void whitespace(std::string_view &text)
    {
      const auto first = text.find_first_not_of(" \r\n\t");
      text.remove_prefix(first == text.npos ? text.size() : first);
    }
    std::size_t number(std::string_view value)
    {
      std::size_t result{};
      const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
      require(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size(),
              "Invalid replacement integer");
      return result;
    }
    std::string decode(std::string_view value)
    {
      for (const char character : value)
      {
        const auto byte = static_cast<unsigned char>(character);
        require(byte >= 32 || byte == '\t' || byte == '\r' || byte == '\n',
                "Invalid XML text character");
      }
      std::string result;
      while (!value.empty())
      {
        const auto entity = value.find('&');
        result.append(value.substr(0, entity));
        if (entity == value.npos)
          break;
        value.remove_prefix(entity);
        const auto end = value.find(';');
        require(end != value.npos && end < 16, "Invalid XML entity");
        const auto name = value.substr(1, end - 1);
        if (name == "lt")
          result += '<';
        else if (name == "gt")
          result += '>';
        else if (name == "amp")
          result += '&';
        else if (name == "quot")
          result += '"';
        else if (name == "apos")
          result += '\'';
        else if (!name.empty() && name.front() == '#')
        {
          unsigned code{};
          const bool hex = name.size() > 1 && name[1] == 'x';
          const auto digits = name.substr(hex ? 2 : 1);
          const auto parsed =
              std::from_chars(digits.data(), digits.data() + digits.size(), code, hex ? 16 : 10);
          require(parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size() &&
                      (code == 9 || code == 10 || code == 13 || code >= 32) && code <= 0x10ffff &&
                      !(code >= 0xd800 && code <= 0xdfff) && code != 0xfffe && code != 0xffff,
                  "Invalid XML character");
          if (code < 0x80)
            result += static_cast<char>(code);
          else
          {
            if (code < 0x800)
              result += static_cast<char>(0xc0U | (code >> 6));
            else
            {
              if (code < 0x10000)
                result += static_cast<char>(0xe0U | (code >> 12));
              else
              {
                result += static_cast<char>(0xf0U | (code >> 18));
                result += static_cast<char>(0x80U | ((code >> 12) & 0x3fU));
              }
              result += static_cast<char>(0x80U | ((code >> 6) & 0x3fU));
            }
            result += static_cast<char>(0x80U | (code & 0x3fU));
          }
        }
        else
          throw std::runtime_error("Unsupported XML entity");
        value.remove_prefix(end + 1);
      }
      return result;
    }
  } // namespace
  std::vector<std::string_view> documents(std::string_view xml)
  {
    if (xml.size() > xmlLimit)
      throw std::runtime_error("Formatter XML exceeds the capture limit");
    std::vector<std::string_view> result;
    whitespace(xml);
    while (!xml.empty())
    {
      require(xml.starts_with("<?xml "), "Missing formatter XML declaration");
      const auto end = xml.find("</replacements>");
      require(end != xml.npos && result.size() < 16, "Incomplete or excessive formatter documents");
      result.push_back(xml.substr(0, end + 15));
      xml.remove_prefix(end + 15);
      whitespace(xml);
    }
    return result;
  }
  std::string replacements(std::string_view xml, std::string_view original)
  {
    require(original.size() <= inputLimit && xml.size() <= xmlLimit,
            "Formatting resource limit exceeded");
    const auto declaration = xml.find("?>");
    require(xml.starts_with("<?xml ") && declaration != xml.npos, "Invalid formatter declaration");
    xml.remove_prefix(declaration + 2);
    whitespace(xml);
    const auto rootEnd = xml.find('>');
    require(xml.starts_with("<replacements ") && rootEnd != xml.npos,
            "Invalid replacement document");
    const auto root = xml.substr(0, rootEnd);
    require(root == "<replacements xml:space='preserve' incomplete_format='false'" ||
                root == "<replacements xml:space=\"preserve\" incomplete_format=\"false\"",
            "Formatter returned incomplete or unrecognized replacement metadata");
    xml.remove_prefix(rootEnd + 1);
    std::string output;
    std::size_t cursor = 0, count = 0;
    while (true)
    {
      whitespace(xml);
      if (xml.starts_with("</replacements>"))
      {
        xml.remove_prefix(15);
        whitespace(xml);
        require(xml.empty(), "Unexpected data after replacements");
        break;
      }
      require(xml.starts_with("<replacement offset='"), "Unexpected replacement markup");
      xml.remove_prefix(21);
      auto end = xml.find('\'');
      require(end != xml.npos, "Missing replacement offset");
      const auto offset = number(xml.substr(0, end));
      xml.remove_prefix(end + 1);
      require(xml.starts_with(" length='"), "Missing replacement extent");
      xml.remove_prefix(9);
      end = xml.find('\'');
      require(end != xml.npos, "Missing replacement length");
      const auto length = number(xml.substr(0, end));
      xml.remove_prefix(end + 1);
      require(xml.starts_with(">"), "Unexpected replacement attribute");
      xml.remove_prefix(1);
      end = xml.find("</replacement>");
      require(end != xml.npos && xml.substr(0, end).find('<') == xml.npos,
              "Invalid replacement content");
      require(offset >= cursor && offset <= original.size() && length <= original.size() - offset &&
                  ++count <= 131072,
              "Invalid or excessive replacement extents");
      const auto value = decode(xml.substr(0, end));
      require(offset - cursor <= outputLimit - output.size(), "Formatted output exceeds limit");
      output.append(original.substr(cursor, offset - cursor));
      require(value.size() <= outputLimit - output.size(), "Formatted output exceeds limit");
      output += value;
      cursor = offset + length;
      xml.remove_prefix(end + 14);
    }
    require(original.size() - cursor <= outputLimit - output.size(),
            "Formatted output exceeds limit");
    output.append(original.substr(cursor));
    return output;
  }
} // namespace vix::cli::formatting
