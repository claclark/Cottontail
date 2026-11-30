# Monitor a file tree for search

Use `cottontail::Monitor` when a search service needs to keep its index in
step with a directory. It gives you a queue of filenames such as
`./docs/guide.txt`. Take a name, look it up under your watched root, and
index the current contents if it is a regular file. If it has disappeared or
become another kind of entry, erase your indexed copy. One editor save can
produce several filesystem events and still give you just one filename.

## Try it

From this checkout, build the example and point it at a directory. Quote
patterns so your shell passes them to Monitor.

```sh
bazel build //apps:monitor
./bazel-bin/apps/monitor ./documents '/index-cache/' '*.tmp'
```

The example starts with an empty inventory, so it prints existing eligible
files first or alongside live updates. Edit a file and wait a second to see
its name again. The example reads `.gitignore` and `.ignore` in the tree.
Press Ctrl-C to quit.

## Use the library

Include `monitor/monitor.h` and depend on the Bazel C++ target `//monitor`.
The library uses C++20, POSIX filesystem calls, and efsw 1.6.3. You can
use it on its own. With efsw installed on Linux, put the four library files
(`monitor.{cc,h}` and `ignore.{cc,h}`) in a `monitor/` directory beside
your application. Save the example below as `watch.cc` and run this command
from its directory.

```sh
c++ -std=c++20 -I. watch.cc monitor/monitor.cc monitor/ignore.cc -lefsw -pthread -o watch
```

If efsw is installed in a custom prefix, add its include and library
directories to the compiler and linker search paths. The bundled efsw
target lists the additional frameworks for macOS.

```cpp
#include "monitor/monitor.h"

#include <filesystem>
#include <iostream>

int main() {
  namespace fs = std::filesystem;
  const fs::path root = "./documents";
  std::string error;
  auto watch = cottontail::Monitor::make(
      root.string(),
      {},                         // Filenames already in your index.
      {"/index-cache/"},          // Explicit patterns relative to root.
      {".gitignore", ".ignore"},  // Later filenames have higher priority.
      fs::file_time_type::min(),  // Recheck every tracked file at startup.
      &error);
  if (!watch) {
    std::cerr << error << '\n';
    return 1;
  }
  for (;;) {
    auto name = watch->pop();
    if (name.empty())
      break;
    // Sync this index key with the current regular file under root.
    std::cout << name << '\n';
  }
}
```

**Restarting an existing index.** Pass the names you already store, relative
to the root, and a cutoff in the filesystem clock. Monitor reports tracked
files with modification times at or after the cutoff, missing tracked files,
and newly discovered eligible files of any age. Use a conservative cutoff
if your last update was interrupted. A timestamp check cannot detect an edit
that preserves an older modification time. A fresh index can pass an empty
list. Monitor installs the watch before its initial walk.

**Choosing files.** Paths returned by Monitor always begin with `./`.
In Git pattern syntax, `/build/` means the directory directly under
the pattern's root, while `build/` can match a directory at any depth.
Explicit rules are consulted first. In the example, `.ignore` outranks
`.gitignore`. Within a given kind of file, nearer directories win, and the
last matching rule in one file wins. Rules govern admission. A tracked file
continues to report changes even inside an ignored directory. Keep your own
index directory out of the tracked list and exclude it with an explicit
pattern if you store it under the watched root.

**Consuming updates.** `pop()` waits for a name and removes it. `first()`
peeks immediately, returning an empty string when nothing is ready. A single
consumer can pop one file, peek at the next, and build a batch without
waiting to fill it. Call `stop()` from another thread to wake a blocked
consumer. Ready entries can be drained, then `pop()` returns an empty string.

Monitor reports current or former regular files. Directory moves expand
into file paths, and symlinks are skipped. Recheck the type when consuming a
name. The tree may change between notification and read. A consumer that
must stay under the root should open paths relative to its root directory
descriptor without following symlinks.

[Library interface](monitor.h) · [Bazel targets](BUILD) ·
[efsw dependency](../third_party/efsw/BUILD.bazel)

Run the library's own tests with
`bazel test //monitor:ignore_test //monitor:monitor_test`.

The library uses the [Apache 2.0 license](../LICENSE). The bundled efsw
sources have their own [MIT license](../third_party/efsw/LICENSE).
