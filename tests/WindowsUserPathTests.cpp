#include "../src/distribution/WindowsUserPath.hpp"
#include <iostream>
#include <stdexcept>
namespace d = vix::cli::distribution::detail;
void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
int main() try
{
  const std::u16string directory = u"C:\\Users\\fixture é\\Programs\\Vix\\bin";
  const auto fresh = d::plan_windows_user_path(directory, {});
  require(fresh.valid() && fresh.value->changed() && !fresh.value->before && fresh.value->after->text == directory &&
      !fresh.value->after->expand, "fresh PATH selection changed missing/empty or expansion semantics");
  const d::WindowsUserPathValue original{true, u"%USERPROFILE%\\tools;C:\\Windows\\System32"};
  const auto update = d::plan_windows_user_path(directory, original);
  require(update.valid() && update.value->after->expand && update.value->after->text == directory + u';' + original.text,
      "existing PATH order or expansion policy was lost");
  const auto repeated = d::plan_windows_user_path(directory, update.value->after);
  require(repeated.valid() && !repeated.value->changed(), "unchanged user PATH was duplicated");
  const auto spelling = d::plan_windows_user_path(u"c:\\users\\fixture é\\Programs\\Vix\\bin\\",
      d::WindowsUserPathValue{false, u"\"C:/Users/fixture é/Programs/Vix/bin\";C:\\other"});
  require(spelling.valid() && !spelling.value->changed(), "Windows ASCII case/separator/quote aliases were duplicated");
  const auto empty = d::plan_windows_user_path(directory, d::WindowsUserPathValue{false, {}});
  require(empty.valid() && empty.value->before && empty.value->after->text == directory,
      "empty PATH introduced an implicit current-directory segment");
  for (const auto &path : {std::u16string{}, std::u16string{u"relative\\bin"}, std::u16string{u"C:\\invalid;split\\bin"},
      std::u16string{u"C:\\invalid\"quote\\bin"}, std::u16string{u"C:\\bad\0path", 11}, std::u16string(4090, u'x')})
    require(!d::plan_windows_user_path(path, {}).valid(), "unrepresentable managed directory was accepted");
  const auto expansion = d::plan_windows_user_path(u"C:\\%USERPROFILE%\\Vix", original);
  require(!expansion.valid() && expansion.error->message.find("expandable PATH policy") != std::string::npos,
      "literal managed path silently changed expansion policy or reported an unrelated cause");
  require(!d::plan_windows_user_path(directory, d::WindowsUserPathValue{false, std::u16string(32766,u'x')}).valid(),
      "oversized composed PATH was accepted");
  require(!d::valid_user_path_text(std::u16string{char16_t{0xd800}}), "unpaired UTF-16 unit was repaired or accepted");
  const auto encoded = d::serialize_windows_user_path_intent(*update.value);
  const auto decoded = encoded.valid() ? d::parse_windows_user_path_intent(*encoded.value) : decltype(d::parse_windows_user_path_intent({})){};
  require(encoded.valid() && decoded.valid() && *decoded.value == *update.value, "recovery intent lost original UTF-16/registry type");
  for (const auto &bytes : {std::string{}, std::string{"format=2"}, std::string(1024*1024+1,'x'),
      *encoded.value + "\nunknown=true\n"})
    require(!d::parse_windows_user_path_intent(bytes).valid(), "invalid recovery intent was accepted");
  auto changed = *update.value; changed.after->text += u";unrelated";
  require(!d::serialize_windows_user_path_intent(changed).valid(), "intent certified an unrelated PATH edit");
  require(!d::user_path_unhex("d800") && !d::user_path_unhex("0000") && !d::user_path_unhex("not-hex"),
      "malformed UTF-16 recovery encoding was accepted");
  const auto restore = d::plan_windows_user_path_removal(*update.value, update.value->after);
  require(restore.valid() && *restore.value == update.value->before, "unchanged managed PATH did not restore its exact prior value");
  const auto missing = d::plan_windows_user_path_removal(*fresh.value, fresh.value->after);
  require(missing.valid() && !missing.value->has_value(), "removing a newly created PATH did not restore missing state");
  const auto restoreEmpty = d::plan_windows_user_path_removal(*empty.value, empty.value->after);
  require(restoreEmpty.valid() && *restoreEmpty.value == empty.value->before, "original empty PATH was deleted");
  const d::WindowsUserPathValue edited{false, u"C:\\new;" + update.value->after->text + u";;C:\\last"};
  const auto keepEdits = d::plan_windows_user_path_removal(*update.value, edited);
  require(keepEdits.valid() && *keepEdits.value == std::optional{d::WindowsUserPathValue{false,
      u"C:\\new;" + original.text + u";;C:\\last"}}, "managed removal lost unrelated PATH edits, empty segments or type");
  const auto alreadyRemoved = d::plan_windows_user_path_removal(*update.value, original);
  require(alreadyRemoved.valid() && *alreadyRemoved.value == std::optional{original}, "PATH removal is not idempotent");
  const auto duplicate = d::plan_windows_user_path_removal(*update.value,
      d::WindowsUserPathValue{false, directory + u';' + directory});
  require(!duplicate.valid() && duplicate.error->message.find("ambiguous duplicate") != std::string::npos,
      "ambiguous user PATH entries were removed without ownership proof");
  std::cout << "Windows user PATH composition and recovery-intent fixtures PASS; real registry execution NOT RUN\n";
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
