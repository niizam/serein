// ARM64 hook of upstream's guest loader: no ARM64-specific linker callbacks.

#include <string>

#include "berberis/base/macros.h"
#include "berberis/guest_loader/guest_loader.h"
#include "berberis/tiny_loader/loaded_elf_file.h"

namespace berberis {

bool InitializeLinkerCallbacksArch(LinkerCallbacks* linker_callbacks,
                                   const LoadedElfFile& linker_elf_file,
                                   std::string* error_msg) {
  UNUSED(linker_callbacks, linker_elf_file, error_msg);
  return true;
}

}  // namespace berberis
