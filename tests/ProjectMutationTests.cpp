#include <vix/cli/util/ProjectMutation.hpp>
#include <cassert>
#include <filesystem>
#include <fstream>
namespace fs=std::filesystem;
static std::string read(const fs::path&p){std::ifstream in(p,std::ios::binary);return std::string((std::istreambuf_iterator<char>(in)),{});}
int main(){const fs::path root=fs::temp_directory_path()/"vix mutation test";fs::remove_all(root);fs::create_directories(root);std::ofstream(root/"a")<<"old\n";std::string e;
 {vix::cli::util::ProjectMutationTransaction t(root);assert(t.stage_write(root/"a","new",e));assert(t.stage_write(root/"b","two",e));assert(t.commit(e));assert(read(root/"a")=="new"&&read(root/"b")=="two");}
 {vix::cli::util::ProjectMutationTransaction t(root);assert(t.stage_write(root/"a","bad",e));assert(t.stage_write(root/"c","three",e));t.fail_publish_at_for_test(1);assert(!t.commit(e));assert(read(root/"a")=="new"&&!fs::exists(root/"c"));}
 {vix::cli::util::ProjectMutationTransaction t(root);assert(t.stage_delete(root/"b",e));t.rollback();assert(read(root/"b")=="two");}
 {std::ofstream(root/"unrelated",std::ios::binary)<<"keep";vix::cli::util::ProjectMutationTransaction t(root);assert(t.stage_write(root/"a","interrupted",e));assert(t.stage_write(root/"missing","created",e));t.abandon_publish_at_for_test(1);assert(!t.commit(e));assert(read(root/"a")=="interrupted");assert(!fs::exists(root/"missing"));}

 {vix::cli::util::ProjectMutationLock recovery(root);assert(recovery.acquired());assert(read(root/"a")=="new");assert(!fs::exists(root/"missing"));assert(read(root/"unrelated")=="keep");}
 {vix::cli::util::ProjectMutationLock a(root);assert(a.acquired());vix::cli::util::ProjectMutationLock b(root);assert(!b.acquired());}
 {vix::cli::util::ProjectMutationLock b(root);assert(b.acquired());}

 {
   vix::cli::util::ProjectMutationTransaction t(root);
   assert(t.stage_write(root / "a", "conflict", e));
   std::ofstream(root / "a") << "editor";
   assert(!t.commit(e));
   assert(read(root / "a") == "editor");
 }
 {
   const auto originalPermissions = fs::status(root / "a").permissions();
   vix::cli::util::ProjectMutationTransaction t(root);
   assert(t.stage_delete(root / "a", e));
   assert(t.stage_write(root / "new-last", "last", e));
   t.abandon_publish_at_for_test(1);
   assert(!t.commit(e));
   assert(!fs::exists(root / "a"));
   vix::cli::util::ProjectMutationLock recovery(root);
   assert(recovery.acquired());
   assert(read(root / "a") == "editor");
   assert(fs::status(root / "a").permissions() == originalPermissions);
   assert(!fs::exists(root / "new-last"));
 }
 {
   vix::cli::util::ProjectMutationTransaction t(root);
   assert(t.stage_write(root / "a", "published", e));
   assert(t.stage_write(root / "later", "later", e));
   t.abandon_publish_at_for_test(1);
   assert(!t.commit(e));
   std::ofstream(root / "a") << "external after interruption";
   vix::cli::util::ProjectMutationLock recovery(root);
   assert(!recovery.acquired());
   assert(read(root / "a") == "external after interruption");
 }
 // Isolate intentionally unrecoverable journals from the next adversarial case.
 fs::remove_all(root / ".vix" / "transactions");
 {
   const auto outside = root.parent_path() / "vix-mutation-preserved";
   std::ofstream(outside) << "preserved";
   const auto journal = root / ".vix" / "transactions" / "unsafe";
   fs::create_directories(journal);
   std::ofstream(journal / "state") << "publishing\n";
   std::ofstream(journal / "meta") << "W 1 0 \"../vix-mutation-preserved\"\n";
   std::ofstream(journal / "original-0") << "wrong";
   std::ofstream(journal / "candidate-0") << "preserved";
   {
     vix::cli::util::ProjectMutationLock recovery(root);
     assert(!recovery.acquired());
   }
   assert(read(outside) == "preserved");
   fs::remove(outside);
 }
 fs::remove_all(root);}
